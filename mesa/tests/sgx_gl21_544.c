/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/*
 * sgx_gl21_544: desktop OpenGL 2.1 on the SGX544 through a surfaceless EGL context (no window,
 * a 64 x 64 pbuffer), one case a run:
 *
 *   version   GL_VERSION and GL_SHADING_LANGUAGE_VERSION are at least 2.1 and 1.20, and the
 *             extensions their gates need are there (ARB_shadow, EXT_texture_sRGB, ...)
 *   quads     glBegin(GL_QUADS), GL_QUAD_STRIP and GL_POLYGON with fixed-function colours,
 *             and a glDrawArrays of GL_QUADS from a client array: each fills its cell
 *   depthtex  a GL_DEPTH_COMPONENT24 texture of four depths sampled by a GLSL 1.20 program as a
 *             sampler2D (DEPTH_TEXTURE_MODE LUMINANCE: the depth in R, G and B)
 *   depthrt   a depth texture rendered into, a plane sloped both ways over several blocks of the
 *             stored depth, then sampled: each pixel's depth (needs SGX_DEPTH_RT_TEXTURE=1)
 *   shadow    the same texture through sampler2DShadow / shadow2D with GL_COMPARE_R_TO_TEXTURE,
 *             LEQUAL and GREATER: 1 where the reference passes, 0 where it fails
 *   flat      glShadeModel(GL_FLAT): triangles and a quad whose vertices have different
 *             colours take their provoking (last) vertex's colour in every pixel
 *   zls       depth and stencil kept across renders: a red quad behind the first render's
 *             green stays hidden, and a stencil-EQUAL blue quad lands only where it wrote
 *   border    CLAMP_TO_BORDER: outside the texture is the border colour, inside the texture, with
 *             NEAREST and LINEAR filters, and LINEAR is half of each on the edge
 *   logicop   glLogicOp: all sixteen, four at a time, over a clear colour, and one with a colour
 *             mask
 *   stipple   glPolygonStipple: every pixel of a full quad against a pattern with no symmetry (not
 *             with SGX_DISCARD=0)
 *   tex3d     3D textures: the nearest slice, two mixed, r repeated, and s at its edge for each wrap
 *   tex3dmip  a mipmapped 3D texture, each level its own red and each slice its own green: every filter,
 *             an uneven size, a base level, a bias, generated levels, against the same worked out here
 *   depthonly a framebuffer of a depth texture alone (a shadow map), then sampled
 *   zlsread1600x1200, zlstime1600x1200  (any size) a rendered depth texture's stored words read in place
 *             (SGX_DEPTH_RAW), each against the CPU's view of them; and the time of such a read. Without
 *             the switch: the same on a texture of its own, and the time over the sampled copy
 *   depthin, depthin1600x1200  (any size) a rendered depth texture read with every wrap, filter and compare,
 *             plain and projected, against glReadPixels' depths. In place (SGX_DEPTH_INPLACE=1, the default)
 *             and from the sampled copy (0) must both pass. G21_DEPTHIN="S T F C P" draws one of them
 *   depthinsteady  60 frames that render a shadow map, some of them empty, and read it in three draws: right
 *             in every frame, and after the first ones no program is made (the driver's statistics)
 *   keptcoord  a read at a varying's own s or t beside a worked out one, for a compiler fault it had
 *   fborows   framebuffers of depth and stencil alone, and targets first written by an upload, a copy or a
 *             blit: what a render writes into them, and what it leaves
 *   derivs    dFdx, dFdy and fwidth of computed values, the same in every pixel of two triangles
 *   linestipple  glLineStipple: along each axis both ways, at a slope, with a factor, in perspective,
 *             blended, and each segment of a strip from its own start
 *   discardlines  lines and points whose alpha test fails for half of them, over a clear colour, and
 *             with a depth buffer written
 *   polymode  glPolygonMode: GL_LINE draws a quad's outline with no diagonal and a triangle
 *             strip's with it, GL_POINT its corners alone, and GL_FILL again fills
 *   zlsflat   a depth clear nothing wrote over, which no render stores: still there in the next ones
 *             (a process of its own: the pbuffer's first render)
 *   polyoffset  glPolygonOffset: units and factor, each way, by how much, and off again after
 *
 *   query     occlusion queries: drawn, hidden, half hidden, nothing drawn, over two renders, more in a
 *             frame than the hardware has result words, and draws outside a query
 *   msaa64, msaa256, msaa1024  a 4x renderbuffer of that size resolved by glBlitFramebuffer: a
 *             chequer of 16 x 16 colours over all of it, edges a quarter of a pixel apart on both
 *             axes, and depth kept over renders. Prints the edges' pixels
 *   pounits   prints how far a unit of glPolygonOffset moves a flat quad, in float32 steps, at four
 *             depths; never fails
 *
 *   visindex  one visible quad in a query of its own, a render each, for SGX544_PROBE_VIS_INDEX and the
 *             module's probe_vis_log (the results are in dmesg); never fails
 *   viscost   prints the time of a frame of 8 draws with no query, one around them all and one each,
 *             small draws and full ones; never fails
 *   mscost    prints the time of a frame of 8 full draws at 1x and at 4x, 64, 256 and 1024 pixels a
 *             side (sgx544_msaa=1); never fails
 *   miplevel  the mip level a read takes, every level its own grey, as the texels a pixel grow by an
 *             eighth of a level a step: plain, at a computed coordinate, projected, and with biases,
 *             of a 2D texture and a cube map. Prints each read's levels; a step within a quarter of a
 *             level of a switch may go either way
 *
 * Prints each wrong cell and one RESULT line; exit 0 when every cell is right and no GL error
 * was raised.
 *
 * Build (armhf, musl, against an -Dopengl=true Mesa):
 *   zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 -O2 \
 *     -I<mesa armhf install>/usr/include mesa/tests/sgx_gl21_544.c \
 *     -L<mesa armhf install>/usr/lib -lEGL -o sgx_gl21_544
 * Run with EGL_PLATFORM=surfaceless:
 *   sgx_gl21_544 CASE
 */

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define G21_EGL_PLATFORM_SURFACELESS 0x31DD /* EGL_PLATFORM_SURFACELESS_MESA */
#define G21_SIZE_PX     64
#define G21_CHANNELS    4
#define G21_CELLS       4                     /* a row of four cells, each a quarter wide */
#define G21_CELL_PX     (G21_SIZE_PX / G21_CELLS)
#define G21_BORDER_PX   2                     /* cell edges not checked */
#define G21_TOL         2                     /* per channel, of 255 */
#define G21_FULL        0xff
/* the texture unit's LINEAR weight is 6 bits of a position a hair low (sgx544-a31.md "NPOT linear
 * filtering is a fixed-point lerp"): halfway between two texels it is 32 or 31 */
#define G21_FILTER_ONE  64
#define G21_FILTER_HALF 32
#define G21_WANT_MAJOR  2
#define G21_WANT_MINOR  1
#define G21_WANT_GLSL_MAJOR 1
#define G21_WANT_GLSL_MINOR 20
/* the depth texture: 4 x 1 texels, one a cell, as 24-bit depths */
#define G21_DEPTH_TEXELS 4
#define G21_DEPTH_MAX_U32 0xffffffffu         /* GL_UNSIGNED_INT's 1.0 */
/* the shadow case's reference, between the second and third texel's depths */
#define G21_SHADOW_REF  0.5f
/* the ZLS case: its two depths (clip z; window 0.5 and 0.75) and its stencil reference */
#define G21_ZLS_NEAR_Z  0.0f
#define G21_ZLS_FAR_Z   0.5f
#define G21_ZLS_STENCIL_REF  1
#define G21_ZLS_STENCIL_MASK 0xff
/* the depth-bias probe: its rows, the base window depth, the sloped cells' depth change across
 * a cell, and the offsets (units, factor) its cells use */
#define G21_ZLSFLAT_FAR_Z  0.5f /* eye z: window depths 0.75, 0.4 and 0.25 */
#define G21_ZLSFLAT_MID_Z  -0.2f
#define G21_ZLSFLAT_NEAR_Z -0.5f
#define G21_PO_DEPTH 0.5f
#define G21_QUERIES      20   /* in one frame: past the winsys's 8 result words, twice */
#define G21_VC_DRAWS     8u   /* the cost case: a query each is the winsys's 8 result words */
#define G21_VC_WARMUP    20
#define G21_VC_FRAMES    200
#define G21_QUERY_POLLS  2000 /* 1 ms apart */
#define G21_PU_MAX_STEPS (1l << 20) /* the largest shift tried, in float32 steps at the depth */
#define G21_PO_SLOPE 0.0625f /* over a cell */
#define G21_PO_STEPS 3
#define G21_PO_UNIT_LOG2 (-21) /* a unit from 0.5 up: 8 float32 steps of 2^-24 (the kernel's SGX544_DEPTH_BIAS_OURS) */
/* the 4x case: the samples asked for, its chequer's cells a side, the pixel its edges cross and how
 * far from a quarter a pixel's value may be */
#define G21_MS_SAMPLES 4
#define G21_MS_CELLS   16
#define G21_MS_EDGE_PX 9
#define G21_MS_TOL     6
#define G21_MS_LEVELS  7 /* the chequer's values a channel */
/* the mip level case: the texture's side and levels, the steps tried and how many a level, the
 * greys between two levels, and how near a switch (in levels) a step is not judged */
#define G21_ML_SIZE       64
#define G21_ML_LEVELS     7
#define G21_ML_STEPS      49
#define G21_ML_PER_LEVEL  8
#define G21_ML_CUBE_STEPS 33 /* to level 4: past it the next pixel is on another face */
#define G21_ML_GREY       36
#define G21_ML_MARGIN     0.25f
#define G21_CUBE_FACES    6
/* the rendered depth texture: its size, and its plane's depth at the origin and rise over each side */
#define G21_DRT_W     96
#define G21_DRT_H     64
#define G21_DRT_BASE  0.1f
#define G21_DRT_RISE  0.4f
/* the 3D texture case's textures, texels a side */
#define G21_3D_SIZE 4
/* the stipple case's pattern: its rows and columns, and the bytes of a row */
#define G21_STIPPLE_PX  32
#define G21_STIPPLE_ROW (G21_STIPPLE_PX / 8)
/* the logic op case: how many ops there are */
#define G21_LOP_OPS 16
/* the border case's texture, a square */
#define G21_BORDER_TEX 4
/* the polygon mode case: how far inside its cell each quad is, a point's size and how near an edge
 * or a corner its pixels are */
#define G21_PM_INSET_PX 4
#define G21_PM_POINT_PX 3.0f
#define G21_PM_NEAR_PX  2
/* the alpha test case's reference */
#define G21_ALPHA_REF 0.5f
/* the point coordinate case's point */
#define G21_POINT_PX 32
/* the half-float case: a texel value v is drawn as v * scale + bias; its type; a channel not stored */
#define G21_HF_SCALE 0.25f
#define G21_HF_BIAS  0.5f
#define G21_HF_ZERO  (-1)
#define G21_HF_ONE   (-2)
#define G21_HALF_FLOAT_OES 0x8D61 /* GL_HALF_FLOAT_OES */
/* an IEEE half */
#define G21_HALF_SIGN_SHIFT 15
#define G21_HALF_EXP_SHIFT  10
#define G21_HALF_EXP_BIAS   15

/* the GL entry points, from eglGetProcAddress (no libGL in an EGL-only build) */
#define G21_FUNCS(X)                                                                           \
   X(const GLubyte *, glGetString, (GLenum))                                                   \
   X(GLenum, glGetError, (void))                                                               \
   X(void, glViewport, (GLint, GLint, GLsizei, GLsizei))                                       \
   X(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))                                 \
   X(void, glClear, (GLbitfield))                                                              \
   X(void, glFinish, (void))                                                                   \
   X(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *))             \
   X(void, glBegin, (GLenum))                                                                  \
   X(void, glEnd, (void))                                                                      \
   X(void, glVertex2f, (GLfloat, GLfloat))                                                     \
   X(void, glVertex3f, (GLfloat, GLfloat, GLfloat))                                            \
   X(void, glEnable, (GLenum))                                                                 \
   X(void, glGenQueries, (GLsizei, GLuint *))                                                  \
   X(void, glDeleteQueries, (GLsizei, const GLuint *))                                         \
   X(void, glBeginQuery, (GLenum, GLuint))                                                     \
   X(void, glEndQuery, (GLenum))                                                               \
   X(void, glGetQueryObjectuiv, (GLuint, GLenum, GLuint *))                                    \
   X(void, glFlush, (void))                                                                    \
   X(void, glDisable, (GLenum))                                                                \
   X(void, glCopyTexSubImage2D, (GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei))  \
   X(void, glDrawBuffer, (GLenum))                                                              \
   X(void, glGenerateMipmap, (GLenum))                                                          \
   X(void, glReadBuffer, (GLenum))                                                              \
   X(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei))                           \
   X(void, glScissor, (GLint, GLint, GLsizei, GLsizei))                                         \
   X(void, glDepthFunc, (GLenum))                                                              \
   X(void, glDepthMask, (GLboolean))                                                           \
   X(void, glClearDepth, (GLdouble))                                                           \
   X(void, glClearStencil, (GLint))                                                            \
   X(void, glStencilFunc, (GLenum, GLint, GLuint))                                             \
   X(void, glStencilOp, (GLenum, GLenum, GLenum))                                              \
   X(void, glPolygonOffset, (GLfloat, GLfloat))                                                \
   X(void, glFrontFace, (GLenum))                                                              \
   X(void, glColor4f, (GLfloat, GLfloat, GLfloat, GLfloat))                                    \
   X(void, glAlphaFunc, (GLenum, GLfloat))                                                     \
   X(void, glClipPlane, (GLenum, const GLdouble *))                                            \
   X(void, glColor3f, (GLfloat, GLfloat, GLfloat))                                             \
   X(void, glShadeModel, (GLenum))                                                             \
   X(void, glPolygonMode, (GLenum, GLenum))                                                    \
   X(void, glPolygonStipple, (const GLubyte *))                                                \
   X(void, glTexCoord3f, (GLfloat, GLfloat, GLfloat))                                          \
   X(void, glTexImage3D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
   X(void, glLogicOp, (GLenum))                                                                \
   X(void, glColorMask, (GLboolean, GLboolean, GLboolean, GLboolean))                          \
   X(void, glEnableClientState, (GLenum))                                                      \
   X(void, glDisableClientState, (GLenum))                                                     \
   X(void, glVertexPointer, (GLint, GLenum, GLsizei, const void *))                            \
   X(void, glDrawArrays, (GLenum, GLint, GLsizei))                                             \
   X(void, glGenTextures, (GLsizei, GLuint *))                                                 \
   X(void, glBindTexture, (GLenum, GLuint))                                                    \
   X(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,       \
                          const void *))                                                       \
   X(void, glPointSize, (GLfloat))                                                             \
   X(void, glTexEnvi, (GLenum, GLenum, GLint))                                                 \
   X(void, glGenFramebuffers, (GLsizei, GLuint *))                                             \
   X(void, glBindFramebuffer, (GLenum, GLuint))                                                \
   X(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))                    \
   X(GLenum, glCheckFramebufferStatus, (GLenum))                                               \
   X(void, glPixelStorei, (GLenum, GLint))                                                     \
   X(void, glTexParameteri, (GLenum, GLenum, GLint))                                           \
   X(void, glTexParameterfv, (GLenum, GLenum, const GLfloat *))                                \
   X(void, glTexCoord2f, (GLfloat, GLfloat))                                                   \
   X(void, glBlendFunc, (GLenum, GLenum)) \
   X(void, glVertex4f, (GLfloat, GLfloat, GLfloat, GLfloat)) \
   X(void, glLineStipple, (GLint, GLushort)) \
   X(void, glDeleteTextures, (GLsizei, const GLuint *))                                        \
   X(void, glDeleteRenderbuffers, (GLsizei, const GLuint *))                                   \
   X(void, glDeleteFramebuffers, (GLsizei, const GLuint *))                                    \
   X(void, glGenRenderbuffers, (GLsizei, GLuint *))                                            \
   X(void, glBindRenderbuffer, (GLenum, GLuint))                                               \
   X(void, glRenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei))      \
   X(void, glGetRenderbufferParameteriv, (GLenum, GLenum, GLint *))                            \
   X(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint))                        \
   X(void, glBlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
   X(void, glGetIntegerv, (GLenum, GLint *))                                                   \
   X(GLuint, glCreateShader, (GLenum))                                                         \
   X(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *))            \
   X(void, glCompileShader, (GLuint))                                                          \
   X(void, glGetShaderiv, (GLuint, GLenum, GLint *))                                           \
   X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))                         \
   X(GLuint, glCreateProgram, (void))                                                          \
   X(void, glAttachShader, (GLuint, GLuint))                                                   \
   X(void, glBindAttribLocation, (GLuint, GLuint, const GLchar *))                             \
   X(void, glLinkProgram, (GLuint))                                                            \
   X(void, glGetProgramiv, (GLuint, GLenum, GLint *))                                          \
   X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))                        \
   X(void, glUseProgram, (GLuint))                                                             \
   X(GLint, glGetUniformLocation, (GLuint, const GLchar *))                                    \
   X(void, glUniform1i, (GLint, GLint))                                                        \
   X(void, glGetQueryiv, (GLenum, GLenum, GLint *))                                            \
   X(void, glUniform1f, (GLint, GLfloat))                                                      \
   X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))   \
   X(void, glDisableVertexAttribArray, (GLuint))                                               \
   X(void, glEnableVertexAttribArray, (GLuint))

#define G21_DECL(ret, name, args) static ret(*p_##name) args;
G21_FUNCS(G21_DECL)

static int bad_cells;

static void
load_funcs(void)
{
#define G21_LOAD(ret, name, args)                                                              \
   p_##name = (ret(*) args)eglGetProcAddress(#name);                                           \
   if (!p_##name) {                                                                            \
      fprintf(stderr, "no %s\n", #name);                                                       \
      exit(2);                                                                                 \
   }
   G21_FUNCS(G21_LOAD)
}

static int
context(int es2)
{
   PFNEGLGETPLATFORMDISPLAYEXTPROC gpd =
      (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
   EGLDisplay dpy = gpd ? gpd(G21_EGL_PLATFORM_SURFACELESS, EGL_DEFAULT_DISPLAY, NULL)
                        : EGL_NO_DISPLAY;
   const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
                              es2 ? EGL_OPENGL_ES2_BIT : EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                              EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 24,
                              EGL_STENCIL_SIZE, 8, EGL_NONE};
   const EGLint pb_attr[] = {EGL_WIDTH, G21_SIZE_PX, EGL_HEIGHT, G21_SIZE_PX, EGL_NONE};
   const EGLint es2_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
   EGLConfig cfg;
   EGLint n = 0;

   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL) ||
       !eglBindAPI(es2 ? EGL_OPENGL_ES_API : EGL_OPENGL_API) || !eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || !n) {
      fprintf(stderr, "no surfaceless config\n");
      return 0;
   }
   EGLSurface s = eglCreatePbufferSurface(dpy, cfg, pb_attr);
   EGLContext c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, es2 ? es2_attr : NULL);

   if (s == EGL_NO_SURFACE || c == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, s, s, c)) {
      fprintf(stderr, "no GL context (0x%x)\n", eglGetError());
      return 0;
   }
   load_funcs();
   p_glViewport(0, 0, G21_SIZE_PX, G21_SIZE_PX);
   return 1;
}

/* every pixel of cell k (away from its edges) is want (R, G, B), within G21_TOL */
static void
check_cell(const char *what, unsigned k, const unsigned char want[3])
{
   static unsigned char px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];
   unsigned wrong = 0, first = 0;

   p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (unsigned y = G21_BORDER_PX; y < G21_SIZE_PX - G21_BORDER_PX; y++) {
      for (unsigned x = k * G21_CELL_PX + G21_BORDER_PX;
           x < (k + 1) * G21_CELL_PX - G21_BORDER_PX; x++) {
         const unsigned char *p = px + (y * G21_SIZE_PX + x) * G21_CHANNELS;

         for (unsigned c = 0; c < 3; c++) {
            if (abs((int)p[c] - (int)want[c]) > G21_TOL) {
               if (!wrong++)
                  first = (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16;
               break;
            }
         }
      }
   }
   if (wrong) {
      printf("%s cell %u: %u pixels wrong, first 0x%06x, want 0x%02x%02x%02x (BGR)\n", what,
             k, wrong, first, want[2], want[1], want[0]);
      bad_cells++;
   }
}

/* cell k's x range in NDC */
static float
cell_x(unsigned k, unsigned edge)
{
   return -1.0f + 2.0f * (float)(k + edge) / G21_CELLS;
}

static int
case_version(void)
{
   const char *v = (const char *)p_glGetString(GL_VERSION);
   const char *sl = (const char *)p_glGetString(GL_SHADING_LANGUAGE_VERSION);
   const char *ext = (const char *)p_glGetString(GL_EXTENSIONS);
   static const char *const need[] = {"GL_ARB_shadow", "GL_ARB_depth_texture",
                                      "GL_EXT_texture_sRGB", "GL_ARB_vertex_shader",
                                      "GL_ARB_fragment_shader",
                                      "GL_ARB_texture_non_power_of_two",
                                      "GL_EXT_blend_equation_separate",
                                      "GL_EXT_stencil_two_side", "GL_ARB_point_sprite",
                                      "GL_ARB_pixel_buffer_object"};
   int major = 0, minor = 0, smaj = 0, smin = 0;

   printf("GL_VERSION %s\nGL_SHADING_LANGUAGE_VERSION %s\nGL_RENDERER %s\n", v ? v : "-",
          sl ? sl : "-", (const char *)p_glGetString(GL_RENDERER));
   if (!v || sscanf(v, "%d.%d", &major, &minor) != 2 || !sl ||
       sscanf(sl, "%d.%d", &smaj, &smin) != 2)
      return 0;
   if (major * 10 + minor < G21_WANT_MAJOR * 10 + G21_WANT_MINOR) {
      printf("version %d.%d below 2.1\n", major, minor);
      bad_cells++;
   }
   if (smaj * 100 + smin < G21_WANT_GLSL_MAJOR * 100 + G21_WANT_GLSL_MINOR) {
      printf("GLSL %d.%d below 1.20\n", smaj, smin);
      bad_cells++;
   }
   for (unsigned i = 0; i < sizeof(need) / sizeof(need[0]); i++) {
      const char *p = ext ? strstr(ext, need[i]) : NULL;
      size_t l = strlen(need[i]);

      while (p && p[l] && p[l] != ' ')
         p = strstr(p + l, need[i]);
      if (!p) {
         printf("missing %s\n", need[i]);
         bad_cells++;
      }
   }
   return 1;
}

static int
case_quads(void)
{
   static const unsigned char red[3] = {G21_FULL, 0, 0}, green[3] = {0, G21_FULL, 0},
                              blue[3] = {0, 0, G21_FULL}, white[3] = {G21_FULL, G21_FULL, G21_FULL};
   float arr[8];

   p_glClearColor(0, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   /* cell 0: GL_QUADS, two quads splitting the cell top and bottom */
   p_glColor3f(1, 0, 0);
   p_glBegin(GL_QUADS);
   p_glVertex2f(cell_x(0, 0), -1);
   p_glVertex2f(cell_x(0, 1), -1);
   p_glVertex2f(cell_x(0, 1), 0);
   p_glVertex2f(cell_x(0, 0), 0);
   p_glVertex2f(cell_x(0, 0), 0);
   p_glVertex2f(cell_x(0, 1), 0);
   p_glVertex2f(cell_x(0, 1), 1);
   p_glVertex2f(cell_x(0, 0), 1);
   p_glEnd();
   /* cell 1: GL_QUAD_STRIP of two quads */
   p_glColor3f(0, 1, 0);
   p_glBegin(GL_QUAD_STRIP);
   p_glVertex2f(cell_x(1, 0), -1);
   p_glVertex2f(cell_x(1, 1), -1);
   p_glVertex2f(cell_x(1, 0), 0);
   p_glVertex2f(cell_x(1, 1), 0);
   p_glVertex2f(cell_x(1, 0), 1);
   p_glVertex2f(cell_x(1, 1), 1);
   p_glEnd();
   /* cell 2: GL_POLYGON, a pentagon covering the cell (the fifth vertex on its right edge) */
   p_glColor3f(0, 0, 1);
   p_glBegin(GL_POLYGON);
   p_glVertex2f(cell_x(2, 0), -1);
   p_glVertex2f(cell_x(2, 1), -1);
   p_glVertex2f(cell_x(2, 1), 0);
   p_glVertex2f(cell_x(2, 1), 1);
   p_glVertex2f(cell_x(2, 0), 1);
   p_glEnd();
   /* cell 3: glDrawArrays(GL_QUADS) from a client array */
   arr[0] = cell_x(3, 0), arr[1] = -1, arr[2] = cell_x(3, 1), arr[3] = -1;
   arr[4] = cell_x(3, 1), arr[5] = 1, arr[6] = cell_x(3, 0), arr[7] = 1;
   p_glColor3f(1, 1, 1);
   p_glEnableClientState(GL_VERTEX_ARRAY);
   p_glVertexPointer(2, GL_FLOAT, 0, arr);
   p_glDrawArrays(GL_QUADS, 0, 4);
   p_glDisableClientState(GL_VERTEX_ARRAY);
   p_glFinish();
   check_cell("quads", 0, red);
   check_cell("quad_strip", 1, green);
   check_cell("polygon", 2, blue);
   check_cell("drawarrays_quads", 3, white);
   return 1;
}

static GLuint
shader(GLenum type, const char *src)
{
   GLuint s = p_glCreateShader(type);
   GLint ok = 0;
   char log[512];

   p_glShaderSource(s, 1, &src, NULL);
   p_glCompileShader(s);
   p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      p_glGetShaderInfoLog(s, sizeof(log), NULL, log);
      printf("compile: %s\n", log);
   }
   return s;
}

static GLuint
program(const char *fs)
{
   static const char *vs = "#version 120\n"
                           "attribute vec2 pos;\n"
                           "varying vec2 uv;\n"
                           "void main() { uv = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }\n";
   GLuint p = p_glCreateProgram();
   GLint ok = 0;
   char log[512];

   p_glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
   p_glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
   p_glBindAttribLocation(p, 0, "pos");
   p_glLinkProgram(p);
   p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      p_glGetProgramInfoLog(p, sizeof(log), NULL, log);
      printf("link: %s\n", log);
      return 0;
   }
   return p;
}

/* a 4 x 1 depth texture, depths 0.125, 0.375, 0.625 and 0.875 (one a cell) */
static const float depth_vals[G21_DEPTH_TEXELS] = {0.125f, 0.375f, 0.625f, 0.875f};

static void
depth_texture(void)
{
   GLuint t;
   unsigned d[G21_DEPTH_TEXELS];

   for (unsigned i = 0; i < G21_DEPTH_TEXELS; i++)
      d[i] = (unsigned)(depth_vals[i] * (double)G21_DEPTH_MAX_U32);
   p_glGenTextures(1, &t);
   p_glBindTexture(GL_TEXTURE_2D, t);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, G21_DEPTH_TEXELS, 1, 0,
                  GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, d);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   p_glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
}

static void
draw_full(void)
{
   static const float q[8] = {-1, -1, 1, -1, -1, 1, 1, 1};

   p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, q);
   p_glEnableVertexAttribArray(0);
   p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   p_glFinish();
}

static int
case_depthtex(void)
{
   GLuint p = program("#version 120\n"
                      "uniform sampler2D s;\n"
                      "varying vec2 uv;\n"
                      "void main() { gl_FragColor = vec4(texture2D(s, uv).rgb, 1.0); }\n");

   if (!p)
      return 0;
   depth_texture();
   p_glUseProgram(p);
   p_glUniform1i(p_glGetUniformLocation(p, "s"), 0);
   draw_full();
   for (unsigned k = 0; k < G21_CELLS; k++) {
      unsigned char v = (unsigned char)(depth_vals[k] * G21_FULL + 0.5f);
      const unsigned char want[3] = {v, v, v};

      check_cell("depthtex", k, want);
   }
   return 1;
}

/* the plane's window depth at (u, v) of the target, both 0 to 1 */
static float
drt_depth(float u, float v)
{
   return G21_DRT_BASE + G21_DRT_RISE * (u + v);
}

static int
case_depthrt(void)
{
   static unsigned char px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];
   static const float corner[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
   GLuint p = program("#version 120\n"
                      "uniform sampler2D s;\n"
                      "varying vec2 uv;\n"
                      "void main() { gl_FragColor = vec4(texture2D(s, uv).rgb, 1.0); }\n");
   GLuint fbo, t[2];
   unsigned wrong = 0;

   if (!p)
      return 0;
   p_glGenTextures(2, t);
   for (unsigned i = 0; i < 2; i++) {
      p_glBindTexture(GL_TEXTURE_2D, t[i]);
      p_glTexImage2D(GL_TEXTURE_2D, 0, i ? GL_DEPTH_COMPONENT24 : GL_RGBA, G21_DRT_W, G21_DRT_H, 0,
                     i ? GL_DEPTH_COMPONENT : GL_RGBA, i ? GL_UNSIGNED_INT : GL_UNSIGNED_BYTE, NULL);
      p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   }
   p_glGenFramebuffers(1, &fbo);
   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[0], 0);
   p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, t[1], 0);
   if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      printf("depthrt: no framebuffer with a depth texture\n");
      return 0;
   }
   p_glViewport(0, 0, G21_DRT_W, G21_DRT_H);
   p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   p_glBegin(GL_QUADS);
   for (unsigned i = 0; i < 4; i++)
      p_glVertex3f(2.0f * corner[i][0] - 1.0f, 2.0f * corner[i][1] - 1.0f,
                   2.0f * drt_depth(corner[i][0], corner[i][1]) - 1.0f);
   p_glEnd();
   p_glDisable(GL_DEPTH_TEST);
   p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
   p_glViewport(0, 0, G21_SIZE_PX, G21_SIZE_PX);
   p_glUseProgram(p);
   p_glUniform1i(p_glGetUniformLocation(p, "s"), 0);
   draw_full();
   p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (unsigned y = 0; y < G21_SIZE_PX; y++)
      for (unsigned x = 0; x < G21_SIZE_PX; x++) {
         const unsigned tx = (2 * x + 1) * G21_DRT_W / (2 * G21_SIZE_PX);
         const unsigned ty = (2 * y + 1) * G21_DRT_H / (2 * G21_SIZE_PX);
         const float d = drt_depth((tx + 0.5f) / G21_DRT_W, (ty + 0.5f) / G21_DRT_H);
         const int want = (int)(d * G21_FULL + 0.5f);
         const int got = px[(y * G21_SIZE_PX + x) * G21_CHANNELS];

         if (abs(got - want) > G21_TOL && !wrong++)
            printf("depthrt: first wrong pixel %u, %u (texel %u, %u): %d, want %d\n", x, y, tx, ty,
                   got, want);
      }
   printf("depthrt: %u of %u pixels wrong\n", wrong, G21_SIZE_PX * G21_SIZE_PX);
   bad_cells += wrong != 0;
   return 1;
}

static int
case_miplevel(void)
{
   static const struct {
      const char *name, *read;
      int cube;
      float bias;
   } t[] = {
      {"2D plain", "texture2D(s, uv)", 0, 0.0f},
      {"2D computed", "texture2D(s, uv * one)", 0, 0.0f},
      {"2D projected", "texture2DProj(s, vec3(uv * 1.5, 1.5 * one))", 0, 0.0f},
      {"2D bias 0", "texture2D(s, uv, bias)", 0, 0.0f},
      {"2D bias 1", "texture2D(s, uv, bias)", 0, 1.0f},
      {"2D bias -1", "texture2D(s, uv, bias)", 0, -1.0f},
      {"2D bias 2.5", "texture2D(s, uv, bias)", 0, 2.5f},
      {"cube computed", "textureCube(c, vec3(one, uv))", 1, 0.0f},
      {"cube bias 1", "textureCube(c, vec3(one, uv), bias)", 1, 1.0f},
      {"cube bias -1", "textureCube(c, vec3(one, uv), bias)", 1, -1.0f},
   };
   static const char *vs = "#version 120\n"
                           "attribute vec2 pos;\n"
                           "uniform float scale;\n"
                           "varying vec2 uv;\n"
                           "void main() { uv = pos * scale; gl_Position = vec4(pos, 0.0, 1.0); }\n";
   static unsigned char grey[G21_ML_SIZE * G21_ML_SIZE * G21_CHANNELS];
   GLuint tex[2];

   p_glGenTextures(2, tex);
   for (unsigned i = 0; i < 2; i++) {
      const GLenum target = i ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;

      p_glBindTexture(target, tex[i]);
      for (unsigned l = 0; l < G21_ML_LEVELS; l++) {
         memset(grey, G21_ML_GREY * l, sizeof(grey));
         for (unsigned face = 0; face < (i ? G21_CUBE_FACES : 1u); face++)
            p_glTexImage2D(i ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : GL_TEXTURE_2D, l, GL_RGBA,
                           G21_ML_SIZE >> l, G21_ML_SIZE >> l, 0, GL_RGBA, GL_UNSIGNED_BYTE, grey);
      }
      p_glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
      p_glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   }
   for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
      char fs[512], got[G21_ML_STEPS + 1];
      GLuint p = p_glCreateProgram();
      GLint ok = 0;
      const unsigned steps = t[i].cube ? G21_ML_CUBE_STEPS : G21_ML_STEPS;
      unsigned wrong = 0;

      snprintf(fs, sizeof(fs), "#version 120\nuniform sampler2D s;\nuniform samplerCube c;\n"
                               "uniform float one, bias;\nvarying vec2 uv;\n"
                               "void main() { gl_FragColor = %s; }\n", t[i].read);
      p_glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
      p_glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
      p_glBindAttribLocation(p, 0, "pos");
      p_glLinkProgram(p);
      p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
      if (!ok) {
         printf("miplevel: %s does not link\n", t[i].name);
         return 0;
      }
      p_glUseProgram(p);
      p_glBindTexture(t[i].cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D, tex[t[i].cube]);
      p_glUniform1i(p_glGetUniformLocation(p, "s"), 0);
      p_glUniform1i(p_glGetUniformLocation(p, "c"), 0);
      p_glUniform1f(p_glGetUniformLocation(p, "one"), 1.0f);
      p_glUniform1f(p_glGetUniformLocation(p, "bias"), t[i].bias);
      for (unsigned n = 0; n < steps; n++) {
         const float lod = (float)n / G21_ML_PER_LEVEL, at = lod + t[i].bias;
         const float below = floorf(at + 0.5f - G21_ML_MARGIN), above = floorf(at + 0.5f + G21_ML_MARGIN);
         unsigned char px[G21_CHANNELS];
         int level;

         /* uv runs over 2 * scale in the viewport, that is 2^lod texels a pixel; a cube's face is two
          * wide, and only its part in reach is seen (the middle pixel, at 0) */
         p_glUniform1f(p_glGetUniformLocation(p, "scale"),
                       powf(2.0f, lod) * G21_SIZE_PX / G21_ML_SIZE * (t[i].cube ? 1.0f : 0.5f));
         p_glClear(GL_COLOR_BUFFER_BIT);
         draw_full();
         p_glReadPixels(G21_SIZE_PX / 2, G21_SIZE_PX / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
         level = (px[0] + G21_ML_GREY / 2) / G21_ML_GREY;
         got[n] = '0' + level;
         wrong += abs(px[0] - level * G21_ML_GREY) > G21_TOL ||
                  (level != (int)fminf(fmaxf(below, 0.0f), G21_ML_LEVELS - 1) &&
                   level != (int)fminf(fmaxf(above, 0.0f), G21_ML_LEVELS - 1));
      }
      got[steps] = 0;
      printf("miplevel %-13s %s%s\n", t[i].name, got, wrong ? " WRONG" : "");
      bad_cells += wrong != 0;
   }
   return 1;
}

static int
case_shadow(GLenum func, const char *name)
{
   GLuint p = program("#version 120\n"
                      "uniform sampler2DShadow s;\n"
                      "uniform float ref;\n"
                      "varying vec2 uv;\n"
                      "void main() { gl_FragColor = vec4(shadow2D(s, vec3(uv, ref)).rgb, 1.0); }\n");

   if (!p)
      return 0;
   depth_texture();
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, func);
   p_glUseProgram(p);
   p_glUniform1i(p_glGetUniformLocation(p, "s"), 0);
   p_glUniform1f(p_glGetUniformLocation(p, "ref"), G21_SHADOW_REF);
   draw_full();
   for (unsigned k = 0; k < G21_CELLS; k++) {
      /* GL: the result is 1 when ref FUNC texel holds */
      int pass = func == GL_LEQUAL ? G21_SHADOW_REF <= depth_vals[k]
                                   : G21_SHADOW_REF > depth_vals[k];
      unsigned char v = pass ? G21_FULL : 0;
      const unsigned char want[3] = {v, v, v};

      check_cell(name, k, want);
   }
   return 1;
}

static void
flat_tri(unsigned k, const float c[3][3])
{
   /* two triangles covering cell k, each with three colours, the last the provoking one */
   p_glBegin(GL_TRIANGLES);
   for (unsigned t = 0; t < 2; t++) {
      p_glColor3f(c[0][0], c[0][1], c[0][2]);
      p_glVertex2f(cell_x(k, t), t ? 1.0f : -1.0f);
      p_glColor3f(c[1][0], c[1][1], c[1][2]);
      p_glVertex2f(cell_x(k, 1), -1.0f);
      p_glColor3f(c[2][0], c[2][1], c[2][2]);
      p_glVertex2f(cell_x(k, 0), 1.0f);
   }
   p_glEnd();
}

static int
case_flat(void)
{
   static const float rgb[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
   static const float bgr[3][3] = {{0, 0, 1}, {0, 1, 0}, {1, 0, 0}};
   static const unsigned char blue[3] = {0, 0, G21_FULL}, red[3] = {G21_FULL, 0, 0},
                              green[3] = {0, G21_FULL, 0};

   p_glClearColor(0, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   p_glShadeModel(GL_FLAT);
   flat_tri(0, rgb);
   flat_tri(1, bgr);
   /* cell 2: a quad, provoking vertex its fourth (green) */
   p_glBegin(GL_QUADS);
   p_glColor3f(1, 0, 0);
   p_glVertex2f(cell_x(2, 0), -1);
   p_glColor3f(0, 0, 1);
   p_glVertex2f(cell_x(2, 1), -1);
   p_glColor3f(1, 1, 1);
   p_glVertex2f(cell_x(2, 1), 1);
   p_glColor3f(0, 1, 0);
   p_glVertex2f(cell_x(2, 0), 1);
   p_glEnd();
   p_glFinish();
   check_cell("flat_triangles", 0, blue);
   check_cell("flat_triangles_bgr", 1, red);
   check_cell("flat_quad", 2, green);
   return 1;
}

/* a quad over cells [k0, k1) at depth z (window depth (z + 1) / 2), in colour c */
static void
zls_quad(unsigned k0, unsigned k1, float z, const float c[3])
{
   p_glColor3f(c[0], c[1], c[2]);
   p_glBegin(GL_QUADS);
   p_glVertex3f(cell_x(k0, 0), -1, z);
   p_glVertex3f(cell_x(k1 - 1, 1), -1, z);
   p_glVertex3f(cell_x(k1 - 1, 1), 1, z);
   p_glVertex3f(cell_x(k0, 0), 1, z);
   p_glEnd();
}

/*
 * Depth and stencil kept across renders (ZLS): each readback ends a render. Render 1 draws
 * green at depth 0.5 everywhere, writing stencil 1 in cells 0 and 1; render 2 draws red at 0.75
 * with LESS, which the loaded depth rejects; render 3 draws blue with stencil EQUAL 1 and no
 * depth test, which the loaded stencil passes in cells 0 and 1 only. Without the load, render 2
 * is red everywhere and render 3 draws nothing.
 */
static int
case_zls(void)
{
   static const float green_f[3] = {0, 1, 0}, red_f[3] = {1, 0, 0}, blue_f[3] = {0, 0, 1};
   static const unsigned char green[3] = {0, G21_FULL, 0}, blue[3] = {0, 0, G21_FULL};

   p_glClearColor(0, 0, 0, 1);
   p_glClearDepth(1.0);
   p_glClearStencil(0);
   p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   p_glEnable(GL_STENCIL_TEST);
   p_glStencilFunc(GL_ALWAYS, G21_ZLS_STENCIL_REF, G21_ZLS_STENCIL_MASK);
   p_glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
   zls_quad(0, G21_CELLS / 2, G21_ZLS_NEAR_Z, green_f);
   p_glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
   zls_quad(G21_CELLS / 2, G21_CELLS, G21_ZLS_NEAR_Z, green_f);
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("zls_render1", k, green);
   zls_quad(0, G21_CELLS, G21_ZLS_FAR_Z, red_f);
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("zls_depth_loaded", k, green);
   p_glDisable(GL_DEPTH_TEST);
   p_glStencilFunc(GL_EQUAL, G21_ZLS_STENCIL_REF, G21_ZLS_STENCIL_MASK);
   zls_quad(0, G21_CELLS, G21_ZLS_FAR_Z, blue_f);
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("zls_stencil_loaded", k, k < G21_CELLS / 2 ? blue : green);
   p_glDisable(GL_STENCIL_TEST);
   return 1;
}

/*
 * A depth buffer that only a clear wrote (sgxws_zls_flat): render 1 clears depth to 0.5 and draws
 * nothing; render 2 draws red at 0.75 with LESS, rejected by that depth; render 3 draws green at
 * 0.25 where the stencil is 0, as it is where nothing wrote it, in cells 0 and 1, and writes its
 * depth; render 4 draws blue at 0.4, rejected there and not in cells 2 and 3.
 */
static int
case_zlsflat(void)
{
   static const float green_f[3] = {0, 1, 0}, red_f[3] = {1, 0, 0}, blue_f[3] = {0, 0, 1};
   static const unsigned char black[3] = {0, 0, 0}, green[3] = {0, G21_FULL, 0},
                              blue[3] = {0, 0, G21_FULL};

   p_glClearColor(0, 0, 0, 1);
   p_glClearDepth(0.5);
   p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("zlsflat_cleared", k, black);
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   p_glDepthMask(GL_FALSE);
   zls_quad(0, G21_CELLS, G21_ZLSFLAT_FAR_Z, red_f);
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("zlsflat_kept", k, black);
   p_glDepthMask(GL_TRUE);
   p_glEnable(GL_STENCIL_TEST);
   p_glStencilFunc(GL_EQUAL, 0, G21_ZLS_STENCIL_MASK);
   p_glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
   zls_quad(0, G21_CELLS / 2, G21_ZLSFLAT_NEAR_Z, green_f);
   p_glDisable(GL_STENCIL_TEST);
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("zlsflat_stencil", k, k < G21_CELLS / 2 ? green : black);
   zls_quad(0, G21_CELLS, G21_ZLSFLAT_MID_Z, blue_f);
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("zlsflat_stored", k, k < G21_CELLS / 2 ? green : blue);
   p_glDisable(GL_DEPTH_TEST);
   return 1;
}

/* a quad over cell k, window depth d0 at its left edge and d0 + slope at its right */
static void
offset_quad(unsigned k, float d0, float slope)
{
   const float z0 = 2.0f * d0 - 1.0f, z1 = 2.0f * (d0 + slope) - 1.0f;

   p_glBegin(GL_QUADS);
   p_glVertex3f(cell_x(k, 0), -1, z0);
   p_glVertex3f(cell_x(k, 1), -1, z1);
   p_glVertex3f(cell_x(k, 1), 1, z1);
   p_glVertex3f(cell_x(k, 0), 1, z0);
   p_glEnd();
}

/*
 * glPolygonOffset: in each cell a green quad, then a red one with the cell's offset (4 units nearer,
 * 4 farther, a factor of 1 nearer, 1 farther; the factor's quads slope along x) and depth writes
 * off, its own depth moved the other way by nothing, half the offset and twice it: red for the first
 * two, green for the third. Then a blue one without an offset at the green one's depth, which must
 * lose: a draw's offset does not stay for the next.
 */
static int
case_polyoffset(void)
{
   static const unsigned char green[3] = {0, G21_FULL, 0}, red[3] = {G21_FULL, 0, 0};
   static const struct {
      float factor, units;
      GLenum func;
   } t[G21_CELLS] = {{0, -4, GL_LESS}, {0, 4, GL_GREATER}, {-1, 0, GL_LESS}, {1, 0, GL_GREATER}};
   static const float part[G21_PO_STEPS] = {0.0f, 0.5f, 2.0f};

   p_glEnable(GL_DEPTH_TEST);
   p_glClearColor(0, 0, 0, 1);
   for (unsigned i = 0; i < G21_PO_STEPS; i++) {
      p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      for (unsigned k = 0; k < G21_CELLS; k++) {
         /* (the sloped quads lie above 0.5 too) */
         const float slope = t[k].factor != 0 ? G21_PO_SLOPE : 0.0f;
         const float moved = t[k].units * ldexpf(1.0f, G21_PO_UNIT_LOG2) + t[k].factor * slope / G21_CELL_PX;
         const float base = G21_PO_DEPTH + ldexpf(1.0f, -6);

         p_glDepthFunc(GL_ALWAYS);
         p_glColor3f(0, 1, 0);
         offset_quad(k, base, slope);
         p_glDepthFunc(t[k].func);
         p_glDepthMask(GL_FALSE);
         p_glEnable(GL_POLYGON_OFFSET_FILL);
         p_glPolygonOffset(t[k].factor, t[k].units);
         p_glColor3f(1, 0, 0);
         offset_quad(k, base - part[i] * moved, slope);
         p_glDisable(GL_POLYGON_OFFSET_FILL);
         p_glColor3f(0, 0, 1);
         offset_quad(k, base, slope);
         p_glDepthMask(GL_TRUE);
      }
      p_glFinish();
      for (unsigned k = 0; k < G21_CELLS; k++) {
         char what[40];

         snprintf(what, sizeof(what), "polyoffset moved back %.1f", part[i]);
         check_cell(what, k, part[i] < 1.0f ? red : green);
      }
   }
   p_glDisable(GL_DEPTH_TEST);
   return 1;
}

/* the cells of pounits: each one's window depth, and a float32's step there as a power of two */
static const struct {
   float depth;
   int ulp_log2;
} pu_cell[G21_CELLS] = {{0.515625f, -24}, {0.265625f, -25}, {0.140625f, -26}, {0.765625f, -24}};

/* in each cell a red quad with that many units, moved by steps[k] float32 steps, over a green one,
 * depth LESS: the cells red wins, a bit each */
static unsigned
pounits_win(int units, const long steps[G21_CELLS])
{
   unsigned char px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];
   unsigned win = 0;

   p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      p_glDepthFunc(GL_ALWAYS);
      p_glColor3f(0, 1, 0);
      offset_quad(k, pu_cell[k].depth, 0.0f);
      p_glDepthFunc(GL_LESS);
      if (units)
         p_glEnable(GL_POLYGON_OFFSET_FILL);
      p_glPolygonOffset(0.0f, units);
      p_glColor3f(1, 0, 0);
      offset_quad(k, pu_cell[k].depth + ldexpf(steps[k], pu_cell[k].ulp_log2), 0.0f);
      p_glDisable(GL_POLYGON_OFFSET_FILL);
   }
   p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      const unsigned x = G21_CELL_PX * k + G21_CELL_PX / 2;

      win |= (px[(G21_SIZE_PX / 2 * G21_SIZE_PX + x) * G21_CHANNELS] == G21_FULL) << k;
   }
   return win;
}

/* by bisection in each cell. Units 0, the control: the fewest steps nearer that win, which is the
 * smallest difference the depth test sees. Fewer units: the most steps farther that still win */
static int
case_pounits(void)
{
   static const int units[] = {0, -1, -2, -4, -8, -16};

   p_glEnable(GL_DEPTH_TEST);
   p_glClearColor(0, 0, 0, 1);
   for (unsigned u = 0; u < sizeof(units) / sizeof(units[0]); u++) {
      const long sign = units[u] ? 1 : -1;
      /* lo wins and hi loses, or for the control the other way */
      long lo[G21_CELLS] = {0}, hi[G21_CELLS], at[G21_CELLS];
      unsigned first, end;

      for (unsigned k = 0; k < G21_CELLS; k++)
         at[k] = 0, hi[k] = G21_PU_MAX_STEPS;
      first = pounits_win(units[u], at);
      for (unsigned k = 0; k < G21_CELLS; k++)
         at[k] = sign * hi[k];
      end = pounits_win(units[u], at);
      for (long span = G21_PU_MAX_STEPS; span > 1; span /= 2) {
         unsigned win;

         for (unsigned k = 0; k < G21_CELLS; k++)
            at[k] = sign * ((lo[k] + hi[k]) / 2);
         win = pounits_win(units[u], at);
         for (unsigned k = 0; k < G21_CELLS; k++) {
            if ((win >> k & 1) == (units[u] != 0))
               lo[k] = (lo[k] + hi[k]) / 2;
            else
               hi[k] = (lo[k] + hi[k]) / 2;
         }
      }
      printf("POUNITS units %d (unmoved wins 0x%x, moved most 0x%x): %s", units[u], first, end,
             units[u] ? "wins up to" : "fewest steps nearer that win");
      for (unsigned k = 0; k < G21_CELLS; k++)
         printf(" %ld at %g%s", units[u] ? lo[k] : hi[k], pu_cell[k].depth,
                k + 1 < G21_CELLS ? "," : "\n");
   }
   p_glDisable(GL_DEPTH_TEST);
   return 1;
}

static void
check_query(const char *what, GLuint q, unsigned want)
{
   GLuint got = ~0u;

   p_glGetQueryObjectuiv(q, GL_QUERY_RESULT, &got);
   if ((got != 0) != want) {
      printf("query %s: %u, want %s\n", what, got, want ? "a sample passed" : "0");
      bad_cells++;
   }
}

/* cells k0 to k1 - 1 at window depth d, without ending the render */
static void
query_quads(unsigned k0, unsigned k1, float d)
{
   for (unsigned k = k0; k < k1; k++)
      offset_quad(k, d, 0.0f);
}

/*
 * Occlusion queries over a green wall at depth 0.5 in cells 0 and 1. SAMPLES_PASSED and
 * ANY_SAMPLES_PASSED both, as either is 0 or not 0 whatever the hardware counts.
 */
static int
case_query(void)
{
   static const GLenum target[2] = {GL_SAMPLES_PASSED, GL_ANY_SAMPLES_PASSED};
   GLuint q[G21_QUERIES], ready = 0;
   GLint bits[2] = {-1, -1};

   /* the hardware does not count: no bits for a count, and one for whether any passed */
   p_glGetQueryiv(GL_SAMPLES_PASSED, GL_QUERY_COUNTER_BITS, &bits[0]);
   p_glGetQueryiv(GL_ANY_SAMPLES_PASSED, GL_QUERY_COUNTER_BITS, &bits[1]);
   if (bits[0] != 0 || bits[1] != 1) {
      printf("query: %d and %d counter bits, want 0 and 1\n", bits[0], bits[1]);
      bad_cells++;
   }
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   p_glClearColor(0, 0, 0, 1);
   for (unsigned i = 0; i < 2; i++) {
      /* (a query object keeps the target it was first begun with) */
      p_glGenQueries(G21_QUERIES, q);
      p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      p_glColor3f(0, 1, 0);
      query_quads(0, 2, 0.5f);
      p_glBeginQuery(target[i], q[0]); /* hidden */
      query_quads(0, 2, 0.75f);
      p_glEndQuery(target[i]);
      query_quads(2, 3, 0.75f); /* seen, in no query */
      p_glBeginQuery(target[i], q[1]); /* in front */
      query_quads(0, 1, 0.25f);
      p_glEndQuery(target[i]);
      p_glBeginQuery(target[i], q[2]); /* a hidden quad and one beside the wall */
      query_quads(1, 2, 0.75f);
      query_quads(3, 4, 0.75f);
      p_glEndQuery(target[i]);
      p_glBeginQuery(target[i], q[3]); /* nothing */
      p_glEndQuery(target[i]);
      /* over two renders: seen in the first alone, then hidden in both */
      p_glBeginQuery(target[i], q[4]);
      query_quads(1, 2, 0.4f);
      p_glFlush();
      query_quads(1, 2, 0.75f);
      p_glEndQuery(target[i]);
      p_glBeginQuery(target[i], q[5]);
      query_quads(1, 2, 0.75f);
      p_glFlush();
      query_quads(1, 2, 0.75f);
      p_glEndQuery(target[i]);
      /* the result comes without being waited for */
      for (unsigned n = 0; n < G21_QUERY_POLLS && !ready; n++) {
         p_glGetQueryObjectuiv(q[5], GL_QUERY_RESULT_AVAILABLE, &ready);
         usleep(1000);
      }
      if (!ready) {
         printf("query: not available after %u ms\n", G21_QUERY_POLLS);
         bad_cells++;
      }
      ready = 0;
      check_query("hidden", q[0], 0);
      check_query("in front", q[1], 1);
      check_query("half hidden", q[2], 1);
      check_query("empty", q[3], 0);
      check_query("two renders, the first seen", q[4], 1);
      check_query("two renders, hidden", q[5], 0);
      /* every third one seen */
      p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      query_quads(0, 2, 0.5f);
      for (unsigned n = 0; n < G21_QUERIES; n++) {
         p_glBeginQuery(target[i], q[n]);
         query_quads(0, 1, n % 3 ? 0.75f : 0.45f - 0.01f * n);
         p_glEndQuery(target[i]);
      }
      for (unsigned n = 0; n < G21_QUERIES; n++) {
         char what[32];

         snprintf(what, sizeof(what), "%u of %u", n, G21_QUERIES);
         check_query(what, q[n], n % 3 == 0);
      }
      p_glDeleteQueries(G21_QUERIES, q);
   }
   p_glDisable(GL_DEPTH_TEST);
   return 1;
}

static int
case_visindex(void)
{
   GLuint q[G21_QUERIES];

   p_glGenQueries(G21_QUERIES, q);
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   for (unsigned n = 0; n < G21_QUERIES; n++) {
      p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      p_glBeginQuery(GL_ANY_SAMPLES_PASSED, q[n]);
      query_quads(0, 1, 0.5f);
      p_glEndQuery(GL_ANY_SAMPLES_PASSED);
      p_glFinish();
   }
   p_glDisable(GL_DEPTH_TEST);
   return 1;
}

/* the time of a frame, waited for, in microseconds: G21_VC_DRAWS draws of cells k0 to k1 - 1, with a
 * query around every per_query of them (0: none) */
static double
viscost_us(unsigned k0, unsigned k1, unsigned per_query, const GLuint *q)
{
   struct timespec a, b;

   for (unsigned f = 0; f < G21_VC_WARMUP + G21_VC_FRAMES; f++) {
      if (f == G21_VC_WARMUP)
         clock_gettime(CLOCK_MONOTONIC, &a);
      p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      for (unsigned n = 0; n < G21_VC_DRAWS; n++) {
         if (per_query && n % per_query == 0)
            p_glBeginQuery(GL_ANY_SAMPLES_PASSED, q[n / per_query]);
         query_quads(k0, k1, 0.9f - 0.1f * n);
         if (per_query && n % per_query == per_query - 1)
            p_glEndQuery(GL_ANY_SAMPLES_PASSED);
      }
      p_glFinish();
   }
   clock_gettime(CLOCK_MONOTONIC, &b);
   return ((b.tv_sec - a.tv_sec) * 1e6 + (b.tv_nsec - a.tv_nsec) * 1e-3) / G21_VC_FRAMES;
}

static int
case_viscost(void)
{
   GLuint q[G21_VC_DRAWS];

   p_glGenQueries(G21_VC_DRAWS, q);
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   /* each set twice, so that the spread shows */
   for (unsigned pass = 0; pass < 2; pass++)
      for (unsigned full = 0; full < 2; full++) {
         const unsigned k1 = full ? G21_CELLS : 1;

         printf("VISCOST %s: no query %.1f us, one %.1f us, %u %.1f us\n", full ? "full draws" : "quarter draws",
                viscost_us(0, k1, 0, q), viscost_us(0, k1, G21_VC_DRAWS, q), G21_VC_DRAWS,
                viscost_us(0, k1, 1, q));
      }
   p_glDisable(GL_DEPTH_TEST);
   return 1;
}

/* vertex texture fetch: a 4 x 1 RGBA texture of red, green, blue and white, read in the vertex
 * program at each cell's texel (texture2DLod in cells 0-1, texture2D in cells 2-3) and passed on
 * as the colour */
static const unsigned char vtf_texels[G21_CELLS][G21_CHANNELS] = {
   {G21_FULL, 0, 0, G21_FULL}, {0, G21_FULL, 0, G21_FULL},
   {0, 0, G21_FULL, G21_FULL}, {G21_FULL, G21_FULL, G21_FULL, G21_FULL}};
/* ... and the same in another order, for the second texture */
static const unsigned char vtf_swapped[G21_CELLS][G21_CHANNELS] = {
   {0, 0, G21_FULL, G21_FULL}, {G21_FULL, G21_FULL, G21_FULL, G21_FULL},
   {G21_FULL, 0, 0, G21_FULL}, {0, G21_FULL, 0, G21_FULL}};

static int
case_vtf(void)
{
   static const char *vs[2] = {
      "#version 120\n"
      "attribute vec2 pos;\n"
      "uniform sampler2D s;\n"
      "uniform float u;\n"
      "varying vec4 col;\n"
      "void main() { col = texture2DLod(s, vec2(u, 0.5), 0.0); gl_Position = vec4(pos, 0.0, 1.0); }\n",
      "#version 120\n"
      "attribute vec2 pos;\n"
      "uniform sampler2D s;\n"
      "uniform float u;\n"
      "varying vec4 col;\n"
      "void main() { col = texture2D(s, vec2(u, 0.5)); gl_Position = vec4(pos, 0.0, 1.0); }\n"};
   static const char *fs = "#version 120\n"
                           "varying vec4 col;\n"
                           "void main() { gl_FragColor = col; }\n";
   GLuint t, t2, p[2];

   for (unsigned v = 0; v < 2; v++) {
      GLint ok = 0;
      char log[512];

      p[v] = p_glCreateProgram();
      p_glAttachShader(p[v], shader(GL_VERTEX_SHADER, vs[v]));
      p_glAttachShader(p[v], shader(GL_FRAGMENT_SHADER, fs));
      p_glBindAttribLocation(p[v], 0, "pos");
      p_glLinkProgram(p[v]);
      p_glGetProgramiv(p[v], GL_LINK_STATUS, &ok);
      if (!ok) {
         p_glGetProgramInfoLog(p[v], sizeof(log), NULL, log);
         printf("link: %s\n", log);
         return 0;
      }
   }
   p_glGenTextures(1, &t);
   p_glBindTexture(GL_TEXTURE_2D, t);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, G21_CELLS, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, vtf_texels);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   p_glClearColor(0, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      const GLuint pk = p[k >= G21_CELLS / 2];
      const float q[8] = {cell_x(k, 0), -1, cell_x(k, 1), -1, cell_x(k, 0), 1, cell_x(k, 1), 1};

      p_glUseProgram(pk);
      p_glUniform1i(p_glGetUniformLocation(pk, "s"), 0);
      p_glUniform1f(p_glGetUniformLocation(pk, "u"), ((float)k + 0.5f) / G21_CELLS);
      p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, q);
      p_glEnableVertexAttribArray(0);
      p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   }
   p_glFinish();
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell(k < G21_CELLS / 2 ? "vtf_lod" : "vtf", k, vtf_texels[k]);
   /* the same program and uniforms with another texture a draw: texel 0 of the first, red, and of
    * the second, which holds blue there */
   p_glGenTextures(1, &t2);
   p_glBindTexture(GL_TEXTURE_2D, t2);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, G21_CELLS, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                  vtf_swapped);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   p_glClear(GL_COLOR_BUFFER_BIT);
   p_glUseProgram(p[0]);
   p_glUniform1f(p_glGetUniformLocation(p[0], "u"), 0.5f / G21_CELLS);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      const float q[8] = {cell_x(k, 0), -1, cell_x(k, 1), -1, cell_x(k, 0), 1, cell_x(k, 1), 1};

      p_glBindTexture(GL_TEXTURE_2D, k & 1 ? t2 : t);
      p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, q);
      p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   }
   p_glFinish();
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("vtf_rebind", k, k & 1 ? vtf_swapped[0] : vtf_texels[0]);
   return 1;
}

/* cell k as a quad wound counter-clockwise, or clockwise */
static void
facing_quad(unsigned k, int ccw)
{
   p_glBegin(GL_QUADS);
   p_glVertex2f(cell_x(k, 0), -1);
   p_glVertex2f(cell_x(k, ccw ? 1 : 0), ccw ? -1.0f : 1.0f);
   p_glVertex2f(cell_x(k, 1), 1);
   p_glVertex2f(cell_x(k, ccw ? 0 : 1), ccw ? 1.0f : -1.0f);
   p_glEnd();
}

/* counter-clockwise and clockwise quads with glFrontFace(GL_CCW), cells 0-1, then GL_CW, cells
 * 2-3: the front colour (green) in cells 0 and 3, the back colour (red) in cells 1 and 2.
 * two_side: the colours are gl_FrontColor and gl_BackColor with GL_VERTEX_PROGRAM_TWO_SIDE, else
 * the pixel program selects on gl_FrontFacing */
static int
case_facing(int two_side)
{
   static const unsigned char green[3] = {0, G21_FULL, 0}, red[3] = {G21_FULL, 0, 0};
   static const char *vs_face = "#version 120\n"
                                "void main() { gl_Position = gl_Vertex; }\n";
   static const char *fs_face = "#version 120\n"
                                "void main() { gl_FragColor = gl_FrontFacing ?\n"
                                "   vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0); }\n";
   static const char *vs_side = "#version 120\n"
                                "void main() { gl_Position = gl_Vertex;\n"
                                "   gl_FrontColor = vec4(0.0, 1.0, 0.0, 1.0);\n"
                                "   gl_BackColor = vec4(1.0, 0.0, 0.0, 1.0); }\n";
   static const char *fs_side = "#version 120\n"
                                "void main() { gl_FragColor = gl_Color; }\n";
   GLuint p = p_glCreateProgram();
   GLint ok = 0;

   p_glAttachShader(p, shader(GL_VERTEX_SHADER, two_side ? vs_side : vs_face));
   p_glAttachShader(p, shader(GL_FRAGMENT_SHADER, two_side ? fs_side : fs_face));
   p_glLinkProgram(p);
   p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      printf("link failed\n");
      return 0;
   }
   p_glUseProgram(p);
   if (two_side)
      p_glEnable(GL_VERTEX_PROGRAM_TWO_SIDE);
   p_glClearColor(0, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      p_glFrontFace(k < G21_CELLS / 2 ? GL_CCW : GL_CW);
      facing_quad(k, !(k & 1));
   }
   p_glFinish();
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell(two_side ? "two_side" : "facing", k, k == 0 || k == 3 ? green : red);
   return 1;
}

/* a value a half holds exactly (zero, or normal with at most ten mantissa bits) as its bits */
static unsigned short
half(float v)
{
   int e;
   float m = frexpf(fabsf(v), &e); /* 0.5 <= m < 1 */

   if (v == 0.0f)
      return 0;
   return (unsigned short)((v < 0.0f) << G21_HALF_SIGN_SHIFT |
                           (e - 1 + G21_HALF_EXP_BIAS) << G21_HALF_EXP_SHIFT |
                           (int)((m * 2.0f - 1.0f) * (1 << G21_HALF_EXP_SHIFT)));
}

/* a half-float texture of each GL_OES_texture_half_float format (an ES 2 context): four texels,
 * one a cell, with values past 1.0 and below 0, drawn as value * G21_HF_SCALE + G21_HF_BIAS */
static int
case_hfloat(void)
{
   static const char *vs = "attribute vec2 pos;\n"
                           "varying vec2 tc;\n"
                           "void main() { tc = pos * 0.5 + 0.5; gl_Position = vec4(pos, 0.0, 1.0); }\n";
   static const char *fs = "precision highp float;\n"
                           "uniform sampler2D s;\n"
                           "uniform float alpha;\n"
                           "varying vec2 tc;\n"
                           "void main() { vec4 t = texture2D(s, tc) * 0.25 + 0.5;\n"
                           "   gl_FragColor = vec4(mix(t.rgb, t.aaa, alpha), 1.0); }\n";
   static const float value[G21_CELLS][G21_CHANNELS] = {
      {2.0f, -2.0f, 0.0f, 1.0f}, {-1.0f, 1.5f, 1.0f, -2.0f},
      {0.5f, 2.0f, -1.5f, 2.0f}, {-2.0f, 0.0f, 2.0f, -0.5f}};
   static const struct {
      const char *name;
      GLenum format;
      unsigned n;
      int from[G21_CHANNELS]; /* the stored channel each of R, G, B, A reads, or G21_HF_ZERO/ONE */
   } fmt[] = {
      {"rgba16f", GL_RGBA, 4, {0, 1, 2, 3}},
      {"rgb16f", GL_RGB, 3, {0, 1, 2, G21_HF_ONE}},
      {"la16f", GL_LUMINANCE_ALPHA, 2, {0, 0, 0, 1}},
      {"l16f", GL_LUMINANCE, 1, {0, 0, 0, G21_HF_ONE}},
      {"a16f", GL_ALPHA, 1, {G21_HF_ZERO, G21_HF_ZERO, G21_HF_ZERO, 0}},
   };
   static const float quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
   const char *ext = (const char *)p_glGetString(GL_EXTENSIONS);
   GLuint p = p_glCreateProgram(), t;
   GLint ok = 0;

   if (!ext || !strstr(ext, "GL_OES_texture_half_float")) {
      printf("no GL_OES_texture_half_float\n");
      return 0;
   }
   p_glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
   p_glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs));
   p_glBindAttribLocation(p, 0, "pos");
   p_glLinkProgram(p);
   p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      printf("link failed\n");
      return 0;
   }
   p_glUseProgram(p);
   p_glUniform1i(p_glGetUniformLocation(p, "s"), 0);
   p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
   p_glEnableVertexAttribArray(0);
   p_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   p_glGenTextures(1, &t);
   p_glBindTexture(GL_TEXTURE_2D, t);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   for (unsigned f = 0; f < sizeof(fmt) / sizeof(fmt[0]); f++) {
      unsigned short h[G21_CELLS * G21_CHANNELS];

      for (unsigned k = 0; k < G21_CELLS; k++)
         for (unsigned c = 0; c < fmt[f].n; c++)
            h[k * fmt[f].n + c] = half(value[k][c]);
      p_glTexImage2D(GL_TEXTURE_2D, 0, (GLint)fmt[f].format, G21_CELLS, 1, 0, fmt[f].format,
                     G21_HALF_FLOAT_OES, h);
      for (unsigned alpha = 0; alpha < 2; alpha++) {
         p_glUniform1f(p_glGetUniformLocation(p, "alpha"), (float)alpha);
         p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
         p_glFinish();
         for (unsigned k = 0; k < G21_CELLS; k++) {
            unsigned char want[3];
            char what[32];

            for (unsigned c = 0; c < 3; c++) {
               int from = fmt[f].from[alpha ? 3 : c];
               float v = from == G21_HF_ZERO ? 0.0f : from == G21_HF_ONE ? 1.0f : value[k][from];

               want[c] = (unsigned char)lrintf((v * G21_HF_SCALE + G21_HF_BIAS) * G21_FULL);
            }
            snprintf(what, sizeof(what), "%s%s", fmt[f].name, alpha ? ".a" : "");
            check_cell(what, k, want);
         }
      }
   }
   return 1;
}

/* fixed function, the alpha test: four green quads whose alpha is below, at and above the
 * reference, over a red clear; GL_GREATER passes the last two cells only */
static int
case_alphatest(void)
{
   static const float alpha[G21_CELLS] = {0.0f, 0.25f, 0.75f, 1.0f};
   static const unsigned char green[3] = {0, G21_FULL, 0}, red[3] = {G21_FULL, 0, 0};

   p_glClearColor(1, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   p_glEnable(GL_ALPHA_TEST);
   p_glAlphaFunc(GL_GREATER, G21_ALPHA_REF);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      p_glColor4f(0, 1, 0, alpha[k]);
      facing_quad(k, 1);
   }
   p_glFinish();
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("alphatest", k, alpha[k] > G21_ALPHA_REF ? green : red);
   return 1;
}

/* fixed function, glPolygonStipple: a green quad over red, its rows bottom up and each byte's
 * highest bit leftmost, checked pixel by pixel */
static int
case_stipple(void)
{
   static unsigned char px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];
   unsigned char pattern[G21_STIPPLE_PX * G21_STIPPLE_ROW];
   unsigned wrong = 0, wx = 0, wy = 0;

   for (unsigned i = 0; i < sizeof(pattern); i++)
      pattern[i] = (unsigned char)((i + 1) * 0x9e3779b1u >> 24);
   p_glClearColor(1, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   p_glPolygonStipple(pattern);
   p_glEnable(GL_POLYGON_STIPPLE);
   p_glColor3f(0, 1, 0);
   for (unsigned k = 0; k < G21_CELLS; k++)
      facing_quad(k, 1);
   p_glFinish();
   p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (unsigned y = 0; y < G21_SIZE_PX; y++) {
      for (unsigned x = 0; x < G21_SIZE_PX; x++) {
         const unsigned char *p = px + (y * G21_SIZE_PX + x) * G21_CHANNELS;
         const unsigned sx = x % G21_STIPPLE_PX, sy = y % G21_STIPPLE_PX;
         const int drawn = pattern[sy * G21_STIPPLE_ROW + sx / 8] >> (7 - sx % 8) & 1;

         if (p[drawn] != G21_FULL || p[!drawn] != 0) {
            if (!wrong++)
               wx = x, wy = y;
         }
      }
   }
   printf("stipple: %u pixels wrong", wrong);
   printf(wrong ? ", first at %u, %u\n" : "\n", wx, wy);
   bad_cells += wrong != 0;
   return 1;
}

/* fixed function, 3D textures of G21_3D_SIZE texels a side. The first has a colour a slice (red,
 * green, blue, white): the nearest slice, two mixed, r past 1 repeated, and the last and first slices
 * mixed at r = 0. The second has a colour a column (red, green, green, green), read at s = 0 with a
 * LINEAR filter: half of each edge's column when s repeats, the first one alone otherwise. */
/* the unit's mix of a and b with weight w of b */
static int
unit_lerp(int a, int b, int w)
{
   return (a * (G21_FILTER_ONE - w) + b * w + G21_FILTER_HALF) / G21_FILTER_ONE;
}

/* the colour at cell k's middle is halfway between red and green as the unit mixes them */
static void
check_half(const char *what, unsigned k)
{
   unsigned char px[G21_CHANNELS];
   int ok = 0;

   p_glReadPixels(G21_CELL_PX * k + G21_CELL_PX / 2, G21_SIZE_PX / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (int w = G21_FILTER_HALF - 1; w <= G21_FILTER_HALF; w++)
      ok |= (abs(px[0] - unit_lerp(G21_FULL, 0, w)) <= 1 && abs(px[1] - unit_lerp(0, G21_FULL, w)) <= 1) ||
            (abs(px[0] - unit_lerp(0, G21_FULL, w)) <= 1 && abs(px[1] - unit_lerp(G21_FULL, 0, w)) <= 1);
   printf("%s: %u, %u, %u%s\n", what, px[0], px[1], px[2], ok && px[2] <= 1 ? "" : " WRONG");
   bad_cells += !ok || px[2] > 1;
}

static int
case_tex3d(void)
{
   static const struct {
      GLint filter, wrap;
      float s, r;
      unsigned char want[3];
   } t[2][G21_CELLS] = {
      {{GL_NEAREST, GL_CLAMP_TO_EDGE, 0.5f, 0.375f, {0, G21_FULL, 0}},
       {GL_LINEAR, GL_CLAMP_TO_EDGE, 0.5f, 0.25f, {G21_FULL / 2, G21_FULL / 2, 0}},
       {GL_NEAREST, GL_REPEAT, 0.5f, 1.625f, {0, 0, G21_FULL}},
       {GL_LINEAR, GL_REPEAT, 0.5f, 0.0f, {G21_FULL, G21_FULL / 2, G21_FULL / 2}}},
      {{GL_LINEAR, GL_REPEAT, 0.0f, 0.5f, {G21_FULL / 2, G21_FULL / 2, 0}},
       {GL_LINEAR, GL_CLAMP_TO_EDGE, 0.0f, 0.5f, {G21_FULL, 0, 0}},
       {GL_LINEAR, GL_MIRRORED_REPEAT, 0.0f, 0.5f, {G21_FULL, 0, 0}},
       {GL_NEAREST, GL_REPEAT, 0.375f, 0.5f, {0, G21_FULL, 0}}},
   };
   static const unsigned char slice[G21_3D_SIZE][3] = {
      {G21_FULL, 0, 0}, {0, G21_FULL, 0}, {0, 0, G21_FULL}, {G21_FULL, G21_FULL, G21_FULL}};
   unsigned char texel[G21_3D_SIZE * G21_3D_SIZE * G21_3D_SIZE][G21_CHANNELS];
   GLuint tex[2], control;

   p_glGenTextures(2, tex);
   p_glGenTextures(1, &control);
   p_glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
   p_glEnable(GL_TEXTURE_3D);
   p_glClearColor(0, 0, 0, 1);
   for (unsigned n = 0; n < 2; n++) {
      for (unsigned i = 0; i < G21_3D_SIZE * G21_3D_SIZE * G21_3D_SIZE; i++) {
         const unsigned x = i % G21_3D_SIZE, z = i / (G21_3D_SIZE * G21_3D_SIZE);

         memcpy(texel[i], slice[n ? x != 0 : z], sizeof(slice[0]));
         texel[i][3] = G21_FULL;
      }
      p_glBindTexture(GL_TEXTURE_3D, tex[n]);
      p_glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA, G21_3D_SIZE, G21_3D_SIZE, G21_3D_SIZE, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, texel);
      p_glClear(GL_COLOR_BUFFER_BIT);
      for (unsigned k = 0; k < G21_CELLS; k++) {
         p_glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, t[n][k].filter);
         p_glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, t[n][k].filter);
         p_glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, t[n][k].wrap);
         p_glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, t[n][k].wrap);
         p_glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, t[n][k].wrap);
         p_glTexCoord3f(t[n][k].s, 0.5f, t[n][k].r);
         facing_quad(k, 1);
      }
      p_glFinish();
      for (unsigned k = 0; k < G21_CELLS; k++) {
         /* the columns' half is the texture unit's mix, the slices' the pixel program's */
         if (n && !k)
            check_half("tex3d columns, halfway", k);
         else
            check_cell(n ? "tex3d columns" : "tex3d slices", k, t[n][k].want);
      }
   }
   /* the same lookup of the same columns in a 2D texture, the control */
   p_glDisable(GL_TEXTURE_3D);
   p_glEnable(GL_TEXTURE_2D);
   p_glBindTexture(GL_TEXTURE_2D, control);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, G21_3D_SIZE, G21_3D_SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   p_glTexCoord2f(0.0f, 0.5f);
   facing_quad(0, 1);
   check_half("tex3d 2D control, halfway", 0);
   p_glDisable(GL_TEXTURE_2D);
   return 1;
}

/* a pixel of the last glReadPixels of the whole window */
static unsigned char window_px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];

static int
px_is(int x, int y, int r, int g, int b)
{
   const unsigned char *p = window_px + (y * G21_SIZE_PX + x) * G21_CHANNELS;

   return abs(p[0] - r) <= G21_TOL && abs(p[1] - g) <= G21_TOL && abs(p[2] - b) <= G21_TOL;
}

/* window coordinates at clip w */
static void
window_vertex(float x, float y, float w)
{
   p_glVertex4f((x * 2.0f / G21_SIZE_PX - 1.0f) * w, (y * 2.0f / G21_SIZE_PX - 1.0f) * w, 0.0f, w);
}

/* each line: its pixels one after another along its longer axis, all but the last, follow the pattern
 * from its start; where the two axes tie on a slope the pixel may be either side. Only pixels the same
 * line covers without a stipple count: with its ends on pixel centres the SGX544 leaves out the one
 * at the right or lower end, whichever the line's direction */
static int
case_linestipple(void)
{
#define LS_PATTERN 0x1c47 /* no symmetry */
   static const struct {
      const char *name;
      float x0, y0, x1, y1;
      int factor;
      float w0, w1;
      int blend, strip;
   } t[] = {
      {"right", 4.5f, 10.5f, 60.5f, 10.5f, 1, 1, 1},
      {"left", 60.5f, 20.5f, 4.5f, 20.5f, 1, 1, 1},
      {"up", 10.5f, 4.5f, 10.5f, 60.5f, 1, 1, 1},
      {"down", 20.5f, 60.5f, 20.5f, 4.5f, 1, 1, 1},
      {"a factor of 3", 4.5f, 10.5f, 60.5f, 10.5f, 3, 1, 1},
      {"a slope", 4.5f, 10.5f, 60.5f, 31.5f, 2, 1, 1},
      {"a steep slope, down", 40.5f, 60.5f, 26.5f, 4.5f, 1, 1, 1},
      {"in perspective", 4.5f, 10.5f, 60.5f, 10.5f, 2, 1, 4},
      {"blended", 4.5f, 10.5f, 60.5f, 10.5f, 1, 1, 1, 1},
      {"a strip", 4.5f, 10.5f, 34.5f, 10.5f, 1, 1, 1, 0, 1},
   };

   p_glClearColor(0, 0, 1, 1);
   p_glEnable(GL_LINE_STIPPLE);
   for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
      const float dx = t[i].x1 - t[i].x0, dy = t[i].y1 - t[i].y0;
      const int n = (int)(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy));
      const int red = t[i].blend ? G21_FULL / 2 : G21_FULL, blue = t[i].blend ? G21_FULL / 2 : 0;
      static unsigned char solid[G21_SIZE_PX][G21_SIZE_PX];
      int wrong = 0, first = -1, lit = 0, total = 0, left_out = 0;

      p_glLineStipple(t[i].factor, LS_PATTERN);
      if (t[i].blend) {
         p_glEnable(GL_BLEND);
         p_glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
      }
      p_glColor4f(1, 0, 0, t[i].blend ? 0.5f : 1.0f);
      for (int stippled = 0; stippled < 2; stippled++) {
         if (stippled)
            p_glEnable(GL_LINE_STIPPLE);
         else
            p_glDisable(GL_LINE_STIPPLE);
         p_glClear(GL_COLOR_BUFFER_BIT);
         p_glBegin(t[i].strip ? GL_LINE_STRIP : GL_LINES);
         window_vertex(t[i].x0, t[i].y0, t[i].w0);
         window_vertex(t[i].x1, t[i].y1, t[i].w1);
         if (t[i].strip)
            window_vertex(t[i].x1, t[i].y1 + n, t[i].w1);
         p_glEnd();
         p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, window_px);
         for (int k = 0; !stippled && k < G21_SIZE_PX * G21_SIZE_PX; k++)
            solid[k / G21_SIZE_PX][k % G21_SIZE_PX] =
               !px_is(k % G21_SIZE_PX, k / G21_SIZE_PX, 0, 0, G21_FULL);
      }
      p_glDisable(GL_BLEND);
      for (int s = 0; s < t[i].strip + 1; s++) {
         for (int k = 0; k < n; k++) {
            const float x = s ? t[i].x1 : t[i].x0 + dx * k / n;
            const float y = s ? t[i].y1 + k : t[i].y0 + dy * k / n;
            const int on = LS_PATTERN >> k / t[i].factor % 16 & 1;
            int drawn = 0, covered = 0;

            /* (either side of the line on the shorter axis, where it is half way) */
            for (int side = -1; side <= 1; side += 2) {
               const float o = side * 0.01f;
               const int px = (int)floorf(x + (fabsf(dx) > fabsf(dy) && !s ? 0 : o));
               const int py = (int)floorf(y + (fabsf(dx) > fabsf(dy) && !s ? o : 0));

               drawn |= px_is(px, py, red, 0, blue);
               covered |= solid[py][px];
            }
            left_out += !covered;
            if (drawn != (on && covered) && !wrong++)
               first = k + s * n;
         }
      }
      for (int k = 0; k < G21_SIZE_PX * G21_SIZE_PX; k++)
         lit += !px_is(k % G21_SIZE_PX, k / G21_SIZE_PX, 0, 0, G21_FULL);
      for (int k = 0; k < n * (t[i].strip + 1); k++)
         total += LS_PATTERN >> k % n / t[i].factor % 16 & 1;
      printf("linestipple %s: ", t[i].name);
      /* (the last pixel may be drawn, and a tie's first one not) */
      if (wrong || abs(lit - total) > 1 || left_out > 1)
         printf("WRONG at %d of %d, the first %d; %d pixels drawn, not %d\n", wrong,
                n * (t[i].strip + 1), first, lit, total);
      else
         printf("%d pixels drawn of %d\n", lit, n * (t[i].strip + 1));
      bad_cells += wrong || abs(lit - total) > 1 || left_out > 1;
   }
   p_glDisable(GL_LINE_STIPPLE);
   return 1;
#undef LS_PATTERN
}

/* alpha runs from 0 to 1 along the line, and the points have 0 or 1: the test passes above a half */
static int
case_discardlines(void)
{
   p_glEnable(GL_ALPHA_TEST);
   p_glAlphaFunc(GL_GREATER, 0.5f);
   p_glClearColor(0, 0, 1, 1);
   for (int depth = 0; depth < 2; depth++) {
      int wrong = 0;

      if (depth)
         p_glEnable(GL_DEPTH_TEST);
      p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      p_glBegin(GL_LINES);
      p_glColor4f(1, 0, 0, 0);
      window_vertex(2.5f, 10.5f, 1);
      p_glColor4f(1, 0, 0, 1);
      window_vertex(62.5f, 10.5f, 1);
      p_glEnd();
      p_glBegin(GL_POINTS);
      for (int k = 0; k < G21_SIZE_PX / 2; k++) {
         p_glColor4f(0, 1, 0, k & 1);
         window_vertex(2 * k + 0.5f, 30.5f, 1);
      }
      p_glEnd();
      p_glDisable(GL_DEPTH_TEST);
      p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, window_px);
      for (int x = 3; x < 62; x++) {
         const int at = x - 2; /* of 60 */

         if (abs(at - 30) > 1)
            wrong += at > 30 ? !px_is(x, 10, G21_FULL, 0, 0) : !px_is(x, 10, 0, 0, G21_FULL);
      }
      for (int x = 0; x < G21_SIZE_PX; x++)
         wrong += x % 4 == 2 ? !px_is(x, 30, 0, G21_FULL, 0) : !px_is(x, 30, 0, 0, G21_FULL);
      printf("discardlines%s: %d pixels wrong%s\n", depth ? ", depth written" : "", wrong,
             wrong ? " WRONG" : "");
      bad_cells += wrong != 0;
   }
   p_glDisable(GL_ALPHA_TEST);
   return 1;
}

/* dFdx of a value that grows by an eighth a pixel, dFdy of one that falls by a quarter, and fwidth */
static int
case_derivs(void)
{
   static const unsigned char want[3] = {64, 191, G21_FULL};
   GLuint p = program("#version 120\n"
                      "varying vec2 uv;\n"
                      "void main() { vec2 v = uv * vec2(8.0, -16.0);\n"
                      "   gl_FragColor = vec4(dFdx(v.x) * 2.0, dFdy(v.y) * -3.0,\n"
                      "                       fwidth(uv.x + uv.y) * 32.0, 1.0); }\n");

   p_glUseProgram(p);
   p_glClearColor(0, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   draw_full();
   p_glFinish();
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("derivs", k, want);
   p_glUseProgram(0);
   return 1;
}

/* the mipmapped 3D texture case: level l's texels have red G21_MIP3_RED * l, and slice z of d the
 * green (2z + 1) / 2d */
#define G21_MIP3_RED    36
#define G21_MIP3_SIDE   16
#define G21_MIP3_TOL    4 /* a level of detail 1/10 off, with LINEAR between levels */

static int
mip3_side(int n, int l)
{
   return n >> l > 1 ? n >> l : 1;
}

/* what level l has at r (GL_REPEAT): its red and green */
static void
mip3_level(const int size[3], int l, float r, int linear, float out[2])
{
   const int d = mip3_side(size[2], l);
   const float p = (r - floorf(r)) * d - (linear ? 0.5f : 0.0f);
   const int z = (int)floorf(p), z0 = (z + d) % d, z1 = (z0 + 1) % d;
   const float w = linear ? p - z : 0.0f;

   out[0] = G21_MIP3_RED * l;
   out[1] = G21_FULL * ((1.0f - w) * (2 * z0 + 1) + w * (2 * z1 + 1)) / (2 * d);
}

static int
case_tex3dmip(void)
{
   static const struct {
      const char *name;
      int size[3];
      GLint min, mag;
      float lod, r; /* of level 0's texels, before the bias */
      float bias;
      int base, generated;
   } t[] = {
#define CUBE {G21_MIP3_SIDE, G21_MIP3_SIDE, G21_MIP3_SIDE}
#define UNEVEN {12, 10, 7}
      {"nearest, level 0", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, -0.5f, 0.3f},
      {"nearest, 0.75", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 0.75f, 0.3f},
      {"nearest, 1.25", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 1.25f, 0.3f},
      {"nearest, 2", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 2.0f, 0.3f},
      {"nearest, 3", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 3.0f, 0.3f},
      {"nearest, past the last", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 5.5f, 0.3f},
      {"linear, 1", CUBE, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR, 1.0f, 0.3f},
      {"linear, r at 0", CUBE, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR, 2.0f, 0.0f},
      {"linear, between 1 and 2", CUBE, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, 1.5f, 0.3f},
      {"linear, 2.25", CUBE, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, 2.25f, 0.7f},
      {"nearest between levels, 1.5", CUBE, GL_NEAREST_MIPMAP_LINEAR, GL_NEAREST, 1.5f, 0.3f},
      {"magnified LINEAR, else nearest: 0.25", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR, 0.25f, 0.3f},
      {"magnified LINEAR, else nearest: 1", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR, 1.0f, 0.3f},
      {"magnified nearest, else LINEAR: -1", CUBE, GL_LINEAR_MIPMAP_LINEAR, GL_NEAREST, -1.0f, 0.3f},
      {"magnified nearest, else LINEAR: 1.5", CUBE, GL_LINEAR_MIPMAP_LINEAR, GL_NEAREST, 1.5f, 0.3f},
      {"no mipmap, magnified LINEAR: -1", CUBE, GL_NEAREST, GL_LINEAR, -1.0f, 0.3f},
      {"no mipmap, minified nearest: 1", CUBE, GL_NEAREST, GL_LINEAR, 1.0f, 0.3f},
      {"a bias of 1", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 1.0f, 0.3f, 1.0f},
      {"a base level of 1", CUBE, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 2.0f, 0.3f, 0.0f, 1},
      {"a base level of 2, no mipmap", CUBE, GL_NEAREST, GL_NEAREST, 0.0f, 0.3f, 0.0f, 2},
      {"12 x 10 x 7, level 1", UNEVEN, GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, 1.0f, 0.5f},
      {"12 x 10 x 7, linear, 1.5", UNEVEN, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, 1.5f, 0.4f},
      {"generated, 2", CUBE, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR, 2.0f, 0.5f, 0.0f, 0, 1},
   };
   static unsigned char texel[G21_MIP3_SIDE * G21_MIP3_SIDE * G21_MIP3_SIDE][G21_CHANNELS];
   static unsigned char px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];
   GLuint p = program("#version 120\n"
                      "varying vec2 uv;\n"
                      "uniform sampler3D t;\n"
                      "uniform float scale, r, bias;\n"
                      "void main() { gl_FragColor = texture3D(t, vec3(uv * scale, r), bias); }\n");

   p_glUseProgram(p);
   p_glUniform1i(p_glGetUniformLocation(p, "t"), 0);
   p_glClearColor(0, 0, 1, 1);
   for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
      const int *n = t[i].size;
      const int linear_min = t[i].min == GL_LINEAR || t[i].min == GL_LINEAR_MIPMAP_NEAREST ||
                             t[i].min == GL_LINEAR_MIPMAP_LINEAR;
      const int mips = t[i].min != GL_NEAREST && t[i].min != GL_LINEAR;
      const int between = t[i].min == GL_LINEAR_MIPMAP_LINEAR || t[i].min == GL_NEAREST_MIPMAP_LINEAR;
      const int longest = n[0] > n[2] ? n[0] : n[2];
      int levels = 1, wrong = 0, first[2] = {0, 0};
      GLuint tex;

      while (longest >> levels)
         levels++;
      p_glGenTextures(1, &tex);
      p_glBindTexture(GL_TEXTURE_3D, tex);
      p_glTexParameteri(GL_TEXTURE_3D, GL_GENERATE_MIPMAP, t[i].generated);
      for (int l = 0; l < (t[i].generated ? 1 : levels); l++) {
         const int w = mip3_side(n[0], l), h = mip3_side(n[1], l), d = mip3_side(n[2], l);

         for (int k = 0; k < w * h * d; k++) {
            float c[2];

            mip3_level(n, l, (k / (w * h) + 0.5f) / d, 0, c);
            texel[k][0] = (unsigned char)c[0];
            texel[k][1] = (unsigned char)(c[1] + 0.5f);
            texel[k][2] = 0;
            texel[k][3] = G21_FULL;
         }
         p_glTexImage3D(GL_TEXTURE_3D, l, GL_RGBA, w, h, d, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
      }
      p_glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, t[i].min);
      p_glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, t[i].mag);
      p_glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_BASE_LEVEL, t[i].base);

      /* the wider side gives the level of detail, from the base level's texels */
      const float lod = t[i].lod - t[i].base + t[i].bias;
      const float c = t[i].mag == GL_LINEAR && mips && !linear_min ? 0.5f : 0.0f;
      const int magnified = lod <= c, linear = magnified ? t[i].mag == GL_LINEAR : linear_min;
      const float top = levels - 1 - t[i].base;
      const float at = magnified || !mips ? 0.0f : lod < 0.0f ? 0.0f : lod > top ? top : lod;
      const int l0 = t[i].base + (int)(between ? floorf(at) : floorf(at + 0.5f));
      const int l1 = l0 + 1 < levels ? l0 + 1 : l0;
      const float w = between ? at - floorf(at) : 0.0f;
      float a[2], b[2];
      int want[2];

      mip3_level(n, l0, t[i].r, linear, a);
      mip3_level(n, l1, t[i].r, linear, b);
      for (int k = 0; k < 2; k++)
         want[k] = (int)(a[k] * (1.0f - w) + b[k] * w + 0.5f);
      if (t[i].generated)
         want[0] = 0; /* (all made from level 0) */
      p_glUniform1f(p_glGetUniformLocation(p, "scale"), G21_SIZE_PX * exp2f(t[i].lod) / n[0]);
      p_glUniform1f(p_glGetUniformLocation(p, "r"), t[i].r);
      p_glUniform1f(p_glGetUniformLocation(p, "bias"), t[i].bias);
      p_glClear(GL_COLOR_BUFFER_BIT);
      draw_full();
      p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
      for (int k = 0; k < G21_SIZE_PX * G21_SIZE_PX; k++) {
         const unsigned char *q = px + k * G21_CHANNELS;

         if (abs(q[0] - want[0]) > G21_MIP3_TOL || abs(q[1] - want[1]) > G21_MIP3_TOL || q[2]) {
            if (!wrong++) {
               first[0] = q[0];
               first[1] = q[1];
            }
         }
      }
      printf("tex3dmip %s: ", t[i].name);
      if (wrong)
         printf("WRONG in %d pixels, the first %d, %d, not %d, %d\n", wrong, first[0], first[1], want[0],
                want[1]);
      else
         printf("%d, %d\n", want[0], want[1]);
      bad_cells += wrong != 0;
      p_glDeleteTextures(1, &tex);
   }
   p_glUseProgram(0);
   return 1;
#undef CUBE
#undef UNEVEN
}

/* fixed function, a user clip plane: x >= 0 keeps the right two cells of a full quad */
static int
case_clipplane(void)
{
   static const GLdouble plane[4] = {1, 0, 0, 0};
   static const unsigned char green[3] = {0, G21_FULL, 0}, red[3] = {G21_FULL, 0, 0};

   p_glClearColor(1, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   p_glClipPlane(GL_CLIP_PLANE0, plane);
   p_glEnable(GL_CLIP_PLANE0);
   p_glColor3f(0, 1, 0);
   p_glBegin(GL_QUADS);
   p_glVertex2f(-1, -1);
   p_glVertex2f(1, -1);
   p_glVertex2f(1, 1);
   p_glVertex2f(-1, 1);
   p_glEnd();
   p_glFinish();
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("clipplane", k, k >= G21_CELLS / 2 ? green : red);
   return 1;
}

/* one point of G21_POINT_PX at the target's centre, coloured (s, t, 0) from gl_PointCoord or from
 * a replaced gl_TexCoord[0]; t is 0 at the point's top edge (GL_UPPER_LEFT), in the window and
 * in a framebuffer object (whose rows gallium holds the other way up) */
static void
check_point(const char *what)
{
   static unsigned char px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];
   const int lo = (G21_SIZE_PX - G21_POINT_PX) / 2;
   unsigned wrong = 0;
   int bad[4] = {0};

   p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (int y = 0; y < G21_SIZE_PX; y++) {
      for (int x = 0; x < G21_SIZE_PX; x++) {
         const unsigned char *p = px + (y * G21_SIZE_PX + x) * G21_CHANNELS;
         int in = x >= lo && x < lo + G21_POINT_PX && y >= lo && y < lo + G21_POINT_PX;
         int s = in ? (int)lrintf((x - lo + 0.5f) / G21_POINT_PX * G21_FULL) : 0;
         int t = in ? (int)lrintf((1.0f - (y - lo + 0.5f) / G21_POINT_PX) * G21_FULL) : 0;

         if ((abs(p[0] - s) > G21_TOL || abs(p[1] - t) > G21_TOL) && !wrong++) {
            bad[0] = x;
            bad[1] = y;
            bad[2] = p[0] | p[1] << 8;
            bad[3] = s | t << 8;
         }
      }
   }
   if (wrong) {
      printf("%s: %u pixels wrong, first (%d, %d) 0x%04x, want 0x%04x (t, s)\n", what, wrong,
             bad[0], bad[1], bad[2], bad[3]);
      bad_cells++;
   }
}

static int
case_pointcoord(void)
{
   static const char *vs = "#version 120\n"
                           "void main() { gl_Position = gl_Vertex; gl_TexCoord[0] = vec4(0.25); }\n";
   static const char *fs[2] = {
      "#version 120\n"
      "void main() { gl_FragColor = vec4(gl_PointCoord, 0.0, 1.0); }\n",
      "#version 120\n"
      "void main() { gl_FragColor = vec4(gl_TexCoord[0].st, 0.0, 1.0); }\n"};
   static const char *name[2][2] = {{"pointcoord", "coord_replace"},
                                    {"pointcoord.fbo", "coord_replace.fbo"}};
   GLuint fbo, t;

   p_glGenTextures(1, &t);
   p_glBindTexture(GL_TEXTURE_2D, t);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, G21_SIZE_PX, G21_SIZE_PX, 0, GL_RGBA,
                  GL_UNSIGNED_BYTE, NULL);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glGenFramebuffers(1, &fbo);
   p_glPointSize(G21_POINT_PX);
   p_glEnable(GL_POINT_SPRITE);
   p_glTexEnvi(GL_POINT_SPRITE, GL_COORD_REPLACE, GL_TRUE);
   p_glClearColor(0, 0, 0, 1);
   for (unsigned f = 0; f < 2; f++) {
      if (f) {
         p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
         p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
         if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            printf("framebuffer incomplete\n");
            return 0;
         }
      }
      for (unsigned k = 0; k < 2; k++) {
         GLuint p = p_glCreateProgram();

         p_glAttachShader(p, shader(GL_VERTEX_SHADER, vs));
         p_glAttachShader(p, shader(GL_FRAGMENT_SHADER, fs[k]));
         p_glLinkProgram(p);
         p_glUseProgram(p);
         p_glClear(GL_COLOR_BUFFER_BIT);
         p_glBegin(GL_POINTS);
         p_glVertex2f(0, 0);
         p_glEnd();
         p_glFinish();
         check_point(name[f][k]);
      }
   }
   return 1;
}

/* whether a pixel within G21_PM_NEAR_PX of (x, y) was drawn (the clear is black) */
static int
drawn_near(const unsigned char *px, int x, int y)
{
   for (int j = y - G21_PM_NEAR_PX; j <= y + G21_PM_NEAR_PX; j++)
      for (int i = x - G21_PM_NEAR_PX; i <= x + G21_PM_NEAR_PX; i++)
         if (i >= 0 && j >= 0 && i < G21_SIZE_PX && j < G21_SIZE_PX &&
             px[(j * G21_SIZE_PX + i) * G21_CHANNELS + 1] > G21_FULL / 2)
            return 1;
   return 0;
}

/* fixed function, glLogicOp: a quad a cell, every op in turn, its colour's bytes G21_LOP_SRC over a
 * clear to G21_LOP_DST; GL_CLEAR to GL_SET are 0x1500 to 0x150f, in the order GL's table 4.2 lists
 * them, so the wanted bits are worked out from the table. Then GL_XOR with green masked off. */
static int
case_logicop(void)
{
   /* GL's result for (source, destination) bits 00, 01, 10, 11, from GL_CLEAR on, as bits 0 to 3 */
   static const unsigned char table[G21_LOP_OPS] = {0x0, 0x8, 0x4, 0xc, 0x2, 0xa, 0x6, 0xe,
                                                    0x1, 0x9, 0x5, 0xd, 0x3, 0xb, 0x7, 0xf};
   static const unsigned char src[3] = {0xcc, 0xf0, 0x33}, dst[3] = {0xaa, 0x3c, 0x0f};

   p_glEnable(GL_COLOR_LOGIC_OP);
   p_glClearColor((float)dst[0] / G21_FULL, (float)dst[1] / G21_FULL, (float)dst[2] / G21_FULL, 1);
   p_glColor3f((float)src[0] / G21_FULL, (float)src[1] / G21_FULL, (float)src[2] / G21_FULL);
   for (unsigned op = 0; op <= G21_LOP_OPS; op += G21_CELLS) {
      const int masked = op == G21_LOP_OPS;

      p_glClear(GL_COLOR_BUFFER_BIT);
      p_glColorMask(1, !masked, 1, 1);
      for (unsigned k = 0; k < G21_CELLS; k++) {
         p_glLogicOp(masked ? GL_XOR : GL_CLEAR + op + k);
         facing_quad(k, 1);
      }
      p_glColorMask(1, 1, 1, 1);
      p_glFinish();
      for (unsigned k = 0; k < G21_CELLS; k++) {
         const unsigned char f = table[masked ? GL_XOR - GL_CLEAR : op + k];
         unsigned char want[3] = {0, 0, 0};
         char what[32];

         for (unsigned c = 0; c < 3; c++)
            for (unsigned bit = 0; bit < 8; bit++)
               want[c] |= (f >> ((src[c] >> bit & 1) << 1 | (dst[c] >> bit & 1)) & 1) << bit;
         if (masked)
            want[1] = dst[1];
         snprintf(what, sizeof(what), masked ? "logicop masked" : "logicop 0x%x", GL_CLEAR + op + k);
         check_cell(what, k, want);
      }
   }
   return 1;
}

/* fixed function, a 4x4 red texture with a green border, a cell each: all outside it (NEAREST),
 * all outside it (LINEAR), inside it (LINEAR), and on its left edge (LINEAR), where half of each
 * texel is the border */
static int
case_border(void)
{
   static const struct {
      GLint filter;
      float s0, s1;
      unsigned char want[3];
   } t[G21_CELLS] = {
      {GL_NEAREST, -0.9f, -0.5f, {0, G21_FULL, 0}},
      {GL_LINEAR, 1.5f, 1.9f, {0, G21_FULL, 0}},
      {GL_LINEAR, 0.3f, 0.7f, {G21_FULL, 0, 0}},
      {GL_LINEAR, 0.0f, 0.0f, {G21_FULL / 2, G21_FULL / 2, 0}},
   };
   static const GLfloat green[4] = {0, 1, 0, 1};
   unsigned char texel[G21_BORDER_TEX * G21_BORDER_TEX][G21_CHANNELS];
   GLuint tex;

   for (unsigned i = 0; i < G21_BORDER_TEX * G21_BORDER_TEX; i++) {
      texel[i][0] = texel[i][3] = G21_FULL;
      texel[i][1] = texel[i][2] = 0;
   }
   p_glGenTextures(1, &tex);
   p_glBindTexture(GL_TEXTURE_2D, tex);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, G21_BORDER_TEX, G21_BORDER_TEX, 0, GL_RGBA,
                  GL_UNSIGNED_BYTE, texel);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
   p_glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, green);
   p_glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
   p_glEnable(GL_TEXTURE_2D);
   p_glClearColor(0, 0, 1, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, t[k].filter);
      p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, t[k].filter);
      p_glBegin(GL_QUADS);
      p_glTexCoord2f(t[k].s0, 0.5f);
      p_glVertex2f(cell_x(k, 0), -1);
      p_glTexCoord2f(t[k].s1, 0.5f);
      p_glVertex2f(cell_x(k, 1), -1);
      p_glTexCoord2f(t[k].s1, 0.5f);
      p_glVertex2f(cell_x(k, 1), 1);
      p_glTexCoord2f(t[k].s0, 0.5f);
      p_glVertex2f(cell_x(k, 0), 1);
      p_glEnd();
   }
   p_glFinish();
   for (unsigned k = 0; k < G21_CELLS; k++)
      check_cell("border", k, t[k].want);
   return 1;
}

/* fixed function, glPolygonMode: a quad as lines, a two-triangle strip as lines, a quad as points
 * and a filled one, a cell each, G21_PM_INSET_PX inside it */
static int
case_polymode(void)
{
   static const struct {
      const char *what;
      GLenum mode, prim;
      int sides, middle, corners;
   } t[G21_CELLS] = {
      {"line quad", GL_LINE, GL_QUADS, 1, 0, 1},
      {"line strip", GL_LINE, GL_TRIANGLE_STRIP, 1, 1, 1},
      {"point quad", GL_POINT, GL_QUADS, 0, 0, 1},
      {"filled quad", GL_FILL, GL_QUADS, 1, 1, 1},
   };
   static unsigned char px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];
   const int y0 = G21_PM_INSET_PX, y1 = G21_SIZE_PX - G21_PM_INSET_PX;
   const float ny0 = -1.0f + 2.0f * (float)y0 / G21_SIZE_PX, ny1 = -ny0;

   p_glClearColor(0, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   p_glColor3f(0, 1, 0);
   p_glPointSize(G21_PM_POINT_PX);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      const float inset = 2.0f * (float)G21_PM_INSET_PX / G21_SIZE_PX;
      const float x0 = cell_x(k, 0) + inset, x1 = cell_x(k, 1) - inset;
      const int strip = t[k].prim == GL_TRIANGLE_STRIP;

      p_glPolygonMode(GL_FRONT_AND_BACK, t[k].mode);
      p_glBegin(t[k].prim);
      p_glVertex2f(x0, ny0);
      p_glVertex2f(x1, ny0);
      p_glVertex2f(strip ? x0 : x1, ny1);
      p_glVertex2f(strip ? x1 : x0, ny1);
      p_glEnd();
   }
   p_glFinish();
   p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      const int x0 = (int)(k * G21_CELL_PX) + G21_PM_INSET_PX;
      const int x1 = (int)((k + 1) * G21_CELL_PX) - G21_PM_INSET_PX;
      const int xm = (x0 + x1) / 2, ym = (y0 + y1) / 2, yq = (y0 + ym) / 2;
      /* (the sides away from the corners and from the strip's diagonal) */
      const int sides = drawn_near(px, x0, yq) + drawn_near(px, x1, ym + ym - yq);
      const int corners = drawn_near(px, x0, y0) + drawn_near(px, x1, y0) +
                          drawn_near(px, x0, y1) + drawn_near(px, x1, y1);
      const int centre = (ym * G21_SIZE_PX + xm) * G21_CHANNELS + 1;
      int middle = 0;

      /* the middle column and those beside it, the height of the cell but its ends */
      for (int y = y0 + G21_PM_INSET_PX; y < y1 - G21_PM_INSET_PX; y++)
         middle += px[(y * G21_SIZE_PX + xm) * G21_CHANNELS + 1] > G21_FULL / 2;
      if (sides != 2 * t[k].sides || corners != 4 * t[k].corners || !!middle != t[k].middle) {
         printf("polymode %s: %d of 2 sides, %d of 4 corners, %d middle pixels (centre %u)\n",
                t[k].what, sides, corners, middle, px[centre]);
         bad_cells++;
      }
   }
   return 1;
}

/* a rectangle in pixels of an n x n target, at window depth d */
static void
ms_rect(unsigned n, float x0, float y0, float x1, float y1, float d)
{
   const float s = 2.0f / n, z = 2.0f * d - 1.0f;

   p_glBegin(GL_QUADS);
   p_glVertex3f(x0 * s - 1.0f, y0 * s - 1.0f, z);
   p_glVertex3f(x1 * s - 1.0f, y0 * s - 1.0f, z);
   p_glVertex3f(x1 * s - 1.0f, y1 * s - 1.0f, z);
   p_glVertex3f(x0 * s - 1.0f, y1 * s - 1.0f, z);
   p_glEnd();
}

/* the 4x framebuffer fbo[0] resolved into fbo[1] and read */
static void
ms_read(const GLuint fbo[2], unsigned n, unsigned char *px)
{
   p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[0]);
   p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo[1]);
   p_glBlitFramebuffer(0, 0, n, n, 0, 0, n, n, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
   p_glReadPixels(0, 0, n, n, GL_RGBA, GL_UNSIGNED_BYTE, px);
   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
}

static void
ms_colour(unsigned i, unsigned j, unsigned char c[3])
{
   c[0] = i * G21_FULL / (G21_MS_CELLS - 1);
   c[1] = j * G21_FULL / (G21_MS_CELLS - 1);
   c[2] = (i + j) % G21_MS_LEVELS * G21_FULL / (G21_MS_LEVELS - 1);
}

static void
ms_check(const char *what, unsigned got, unsigned want)
{
   printf("msaa %s: %u, want %u\n", what, got, want);
   if (abs((int)got - (int)want) > G21_MS_TOL)
      bad_cells++;
}

/* the time of a frame, waited for, in microseconds: G21_VC_DRAWS full draws with depth into an n x n
 * buffer of that many samples (0: one), or a negative number without one */
static double
mscost_us(unsigned n, unsigned samples)
{
   struct timespec a, b;
   GLuint fbo, rb[2];
   double us = -1.0;

   p_glGenFramebuffers(1, &fbo);
   p_glGenRenderbuffers(2, rb);
   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   p_glBindRenderbuffer(GL_RENDERBUFFER, rb[0]);
   p_glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, n, n);
   p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
   p_glBindRenderbuffer(GL_RENDERBUFFER, rb[1]);
   p_glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH24_STENCIL8, n, n);
   p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
   if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
      p_glViewport(0, 0, n, n);
      for (unsigned f = 0; f < G21_VC_WARMUP + G21_VC_FRAMES; f++) {
         if (f == G21_VC_WARMUP) {
            p_glFinish();
            clock_gettime(CLOCK_MONOTONIC, &a);
         }
         p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
         for (unsigned d = 0; d < G21_VC_DRAWS; d++) {
            p_glColor3f(d & 1, 1, 0);
            ms_rect(n, 0, 0, n, n, 0.9f - 0.1f * d);
         }
         p_glFinish();
      }
      clock_gettime(CLOCK_MONOTONIC, &b);
      us = ((b.tv_sec - a.tv_sec) * 1e6 + (b.tv_nsec - a.tv_nsec) * 1e-3) / G21_VC_FRAMES;
   }
   p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
   p_glDeleteRenderbuffers(2, rb);
   p_glDeleteFramebuffers(1, &fbo);
   return us;
}

static int
case_mscost(void)
{
   static const unsigned size[] = {64, 256, 1024};

   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   for (unsigned i = 0; i < sizeof(size) / sizeof(size[0]); i++) {
      const double one = mscost_us(size[i], 0), four = mscost_us(size[i], G21_MS_SAMPLES);

      printf("MSCOST %u x %u: 1x %.1f us, 4x %.1f us\n", size[i], size[i], one, four);
   }
   p_glDisable(GL_DEPTH_TEST);
   return 1;
}

static int
case_msaa(unsigned n)
{
   unsigned char *px = malloc((size_t)n * n * G21_CHANNELS);
   const unsigned cell = n / G21_MS_CELLS;
   unsigned wrong = 0;
   GLuint fbo[2], rb[3];
   GLint max = 0, got = 0;

   if (!px)
      return 0;
   p_glGetIntegerv(GL_MAX_SAMPLES, &max);
   p_glGenFramebuffers(2, fbo);
   p_glGenRenderbuffers(3, rb);
   for (unsigned i = 0; i < 2; i++) {
      p_glBindFramebuffer(GL_FRAMEBUFFER, fbo[i]);
      p_glBindRenderbuffer(GL_RENDERBUFFER, rb[i]);
      p_glRenderbufferStorageMultisample(GL_RENDERBUFFER, i ? 0 : G21_MS_SAMPLES, GL_RGBA8, n, n);
      p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[i]);
   }
   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo[0]);
   p_glBindRenderbuffer(GL_RENDERBUFFER, rb[2]);
   p_glRenderbufferStorageMultisample(GL_RENDERBUFFER, G21_MS_SAMPLES, GL_DEPTH24_STENCIL8, n, n);
   p_glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_SAMPLES, &got);
   p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[2]);
   printf("msaa %u x %u: GL_MAX_SAMPLES %d, the buffer's samples %d\n", n, n, max, got);
   if (got != G21_MS_SAMPLES ||
       p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      printf("no complete 4x framebuffer\n");
      free(px);
      return 0;
   }
   p_glViewport(0, 0, n, n);

   /* every tile in its place: a chequer */
   p_glClearColor(0, 0, 0, 1);
   p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
   for (unsigned j = 0; j < G21_MS_CELLS; j++)
      for (unsigned i = 0; i < G21_MS_CELLS; i++) {
         unsigned char c[3];

         ms_colour(i, j, c);
         p_glColor3f(c[0] / (float)G21_FULL, c[1] / (float)G21_FULL, c[2] / (float)G21_FULL);
         ms_rect(n, i * cell, j * cell, (i + 1) * cell, (j + 1) * cell, 0.5f);
      }
   ms_read(fbo, n, px);
   for (unsigned y = 0; y < n; y++)
      for (unsigned x = 0; x < n; x++) {
         const unsigned char *p = px + (y * n + x) * G21_CHANNELS;
         unsigned char c[3];

         ms_colour(x / cell, y / cell, c);
         for (unsigned k = 0; k < 3; k++)
            if (abs((int)p[k] - (int)c[k]) > G21_TOL) {
               if (!wrong++)
                  printf("msaa chequer: first wrong pixel %u, %u: %u %u %u, want %u %u %u\n", x, y,
                         p[0], p[1], p[2], c[0], c[1], c[2]);
               break;
            }
      }
   printf("msaa chequer: %u of %u pixels wrong\n", wrong, n * n);
   bad_cells += wrong != 0;

   /* an edge q quarters into a pixel leaves 4 - q of its samples covered, on each axis */
   for (unsigned axis = 0; axis < 2; axis++)
      for (unsigned q = 0; q < G21_MS_SAMPLES; q++) {
         const float e = G21_MS_EDGE_PX + q / (float)G21_MS_SAMPLES;
         const unsigned x = axis ? n / 2 : G21_MS_EDGE_PX, y = axis ? G21_MS_EDGE_PX : n / 2;
         char what[32];

         p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
         p_glColor3f(1, 1, 1);
         ms_rect(n, axis ? 0 : e, axis ? e : 0, n, n, 0.5f);
         ms_read(fbo, n, px);
         snprintf(what, sizeof(what), "edge %c + %u/4", axis ? 'y' : 'x', q);
         ms_check(what, px[(y * n + x) * G21_CHANNELS], (G21_MS_SAMPLES - q) * G21_FULL / G21_MS_SAMPLES);
      }

   /* depth kept: near red in the left half, read (which ends the render), then far green over all */
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
   p_glColor3f(1, 0, 0);
   ms_rect(n, 0, 0, n / 2, n, 0.25f);
   ms_read(fbo, n, px);
   p_glColor3f(0, 1, 0);
   ms_rect(n, 0, 0, n, n, 0.75f);
   ms_read(fbo, n, px);
   p_glDisable(GL_DEPTH_TEST);
   wrong = 0;
   for (unsigned y = 0; y < n; y++)
      for (unsigned x = 0; x < n; x++)
         wrong += (px[(y * n + x) * G21_CHANNELS + (x >= n / 2)] != G21_FULL);
   printf("msaa depth over two renders: %u of %u pixels wrong\n", wrong, n * n);
   bad_cells += wrong != 0;
   free(px);
   return 1;
}

/* A framebuffer of a depth texture alone, as a shadow map is made: a quad a cell at its own depth, the
 * last cell the clear's, then sampled as depthtex does. */
static int
case_depthonly(void)
{
   GLuint p = program("#version 120\n"
                      "uniform sampler2D s;\n"
                      "varying vec2 uv;\n"
                      "void main() { gl_FragColor = vec4(texture2D(s, uv).rgb, 1.0); }\n");
   GLuint fbo, t;

   if (!p)
      return 0;
   p_glGenTextures(1, &t);
   p_glBindTexture(GL_TEXTURE_2D, t);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, G21_SIZE_PX, G21_SIZE_PX, 0, GL_DEPTH_COMPONENT,
                  GL_UNSIGNED_INT, NULL);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   p_glGenFramebuffers(1, &fbo);
   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, t, 0);
   p_glDrawBuffer(GL_NONE);
   p_glReadBuffer(GL_NONE);
   if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      printf("depthonly: no framebuffer of a depth texture alone\n");
      return 0;
   }
   p_glClearDepth(depth_vals[G21_CELLS - 1]);
   p_glClear(GL_DEPTH_BUFFER_BIT);
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   p_glBegin(GL_QUADS);
   for (unsigned k = 0; k < G21_CELLS; k++) {
      /* (the last one behind the clear) */
      const float z = 2.0f * (k == G21_CELLS - 1 ? 1.0f : depth_vals[k]) - 1.0f;

      p_glVertex3f(cell_x(k, 0), -1, z), p_glVertex3f(cell_x(k, 1), -1, z);
      p_glVertex3f(cell_x(k, 1), 1, z), p_glVertex3f(cell_x(k, 0), 1, z);
   }
   p_glEnd();
   p_glDisable(GL_DEPTH_TEST);
   p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
   p_glUseProgram(p);
   p_glUniform1i(p_glGetUniformLocation(p, "s"), 0);
   draw_full();
   for (unsigned k = 0; k < G21_CELLS; k++) {
      unsigned char v = (unsigned char)(depth_vals[k] * G21_FULL + 0.5f);
      const unsigned char want[3] = {v, v, v};

      check_cell("depthonly", k, want);
   }
   return 1;
}

/* Framebuffers and textures whose rows, which a render writes, are made when something needs them:
 * depth or stencil alone, and targets first written by an upload, a copy or a blit. Each step leaves
 * one colour in the left half and another in the right, or says which it is not. */
#define G21_ROWS_LARGE 128
#define G21_ROWS_REF   1
#define G21_ROWS_MASK  0xff

enum { ROWS_RED, ROWS_GREEN, ROWS_BLUE, ROWS_YELLOW };
static const unsigned char rows_colour[][G21_CHANNELS] = {
   {G21_FULL, 0, 0, G21_FULL}, {0, G21_FULL, 0, G21_FULL}, {0, 0, G21_FULL, G21_FULL},
   {G21_FULL, G21_FULL, 0, G21_FULL}};

static void
rows_expect(const char *step, unsigned size, unsigned left, unsigned right)
{
   static unsigned char px[G21_ROWS_LARGE * G21_ROWS_LARGE][G21_CHANNELS];
   unsigned wrong[2] = {0, 0};

   p_glReadPixels(0, 0, size, size, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (unsigned i = 0; i < size * size; i++) {
      const unsigned half = i % size >= size / 2;

      wrong[half] += memcmp(px[i], rows_colour[half ? right : left], 3) != 0;
   }
   if (wrong[0] || wrong[1]) {
      printf("fborows %s: %u pixels wrong at the left, %u at the right (of %u)\n", step, wrong[0],
             wrong[1], size * size / 2);
      bad_cells++;
   }
}

static void
rows_quad(unsigned colour, float z, float right)
{
   const unsigned char *c = rows_colour[colour];

   p_glColor3f(c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f);
   p_glBegin(GL_QUADS);
   p_glVertex3f(-1, -1, z), p_glVertex3f(right, -1, z), p_glVertex3f(right, 1, z), p_glVertex3f(-1, 1, z);
   p_glEnd();
}

static void
rows_clear_right(unsigned size, unsigned colour)
{
   const unsigned char *c = rows_colour[colour];

   p_glEnable(GL_SCISSOR_TEST);
   p_glScissor(size / 2, 0, size / 2, size);
   p_glClearColor(c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, 1);
   p_glClear(GL_COLOR_BUFFER_BIT);
   p_glDisable(GL_SCISSOR_TEST);
}

/* a texture of one colour, or of nothing yet (colour negative) */
static GLuint
rows_texture(unsigned size, int colour)
{
   static unsigned char t[G21_ROWS_LARGE * G21_ROWS_LARGE][G21_CHANNELS];
   GLuint tex;

   for (unsigned i = 0; colour >= 0 && i < size * size; i++)
      memcpy(t[i], rows_colour[colour], G21_CHANNELS);
   p_glGenTextures(1, &tex);
   p_glBindTexture(GL_TEXTURE_2D, tex);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                  colour >= 0 ? t : NULL);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   return tex;
}

/* a framebuffer of a colour texture (0: none) and a depth and stencil buffer (0: none) */
static int
rows_fbo(unsigned size, GLuint tex, GLuint zs)
{
   GLuint fbo;

   p_glGenFramebuffers(1, &fbo);
   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   if (tex)
      p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
   if (zs) {
      p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, zs);
      p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, zs);
   }
   p_glDrawBuffer(tex ? GL_COLOR_ATTACHMENT0 : GL_NONE);
   p_glReadBuffer(tex ? GL_COLOR_ATTACHMENT0 : GL_NONE);
   p_glViewport(0, 0, size, size);
   if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      printf("fborows: no framebuffer of %s%s\n", tex ? "colour " : "", zs ? "depth and stencil" : "");
      return 0;
   }
   return 1;
}

static int
case_fborows(void)
{
   GLuint tex;

   /* what is drawn into depth and stencil alone counts in a later framebuffer with a colour; the
    * second size makes the private colour buffer again */
   for (unsigned size = G21_SIZE_PX; size <= G21_ROWS_LARGE; size *= 2) {
      GLuint zs, q[2], passed[2] = {0, 0};

      p_glGenRenderbuffers(1, &zs);
      p_glBindRenderbuffer(GL_RENDERBUFFER, zs);
      p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, size, size);
      if (!rows_fbo(size, 0, zs))
         return 0;
      p_glClearDepth(1);
      p_glClearStencil(0);
      p_glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
      p_glEnable(GL_STENCIL_TEST);
      p_glStencilFunc(GL_ALWAYS, G21_ROWS_REF, G21_ROWS_MASK);
      p_glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
      rows_quad(ROWS_RED, 0.5f, 0);
      p_glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
      if (!rows_fbo(size, rows_texture(size, ROWS_BLUE), zs))
         return 0;
      p_glStencilFunc(GL_EQUAL, G21_ROWS_REF, G21_ROWS_MASK);
      rows_quad(ROWS_GREEN, 0, 1);
      p_glDisable(GL_STENCIL_TEST);
      rows_expect("stencil alone", size, ROWS_GREEN, ROWS_BLUE);

      if (!rows_fbo(size, 0, zs))
         return 0;
      p_glClear(GL_DEPTH_BUFFER_BIT);
      p_glEnable(GL_DEPTH_TEST);
      p_glDepthFunc(GL_LESS);
      p_glGenQueries(2, q);
      p_glBeginQuery(GL_SAMPLES_PASSED, q[0]);
      rows_quad(ROWS_RED, -0.5f, 0);
      p_glEndQuery(GL_SAMPLES_PASSED);
      p_glBeginQuery(GL_SAMPLES_PASSED, q[1]);
      rows_quad(ROWS_RED, 0, 0);
      p_glEndQuery(GL_SAMPLES_PASSED);
      if (!rows_fbo(size, rows_texture(size, ROWS_BLUE), zs))
         return 0;
      rows_quad(ROWS_YELLOW, 0, 1);
      p_glDisable(GL_DEPTH_TEST);
      rows_expect("depth alone", size, ROWS_BLUE, ROWS_YELLOW);
      for (unsigned i = 0; i < 2; i++)
         p_glGetQueryObjectuiv(q[i], GL_QUERY_RESULT, &passed[i]);
      if (!passed[0] || passed[1]) {
         printf("fborows depth alone: queries of a visible and a hidden quad gave %u and %u\n",
                passed[0], passed[1]);
         bad_cells++;
      }
   }

   /* attached and read, never drawn into; then drawn into in part */
   if (!rows_fbo(G21_SIZE_PX, rows_texture(G21_SIZE_PX, ROWS_RED), 0))
      return 0;
   rows_expect("uploaded, never drawn", G21_SIZE_PX, ROWS_RED, ROWS_RED);
   rows_clear_right(G21_SIZE_PX, ROWS_GREEN);
   rows_expect("uploaded, then drawn", G21_SIZE_PX, ROWS_RED, ROWS_GREEN);

   /* that one copied, by a texture copy and by a blit, into textures nothing was drawn into: their
    * own rows are not there yet. Then a part drawn into each */
   for (unsigned blit = 0; blit < 2; blit++) {
      GLint from = 0;

      if (!rows_fbo(G21_SIZE_PX, rows_texture(G21_SIZE_PX, ROWS_RED), 0))
         return 0;
      rows_clear_right(G21_SIZE_PX, ROWS_GREEN);
      p_glGetIntegerv(GL_FRAMEBUFFER_BINDING, &from);
      tex = rows_texture(G21_SIZE_PX, -1);
      if (!blit)
         p_glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, G21_SIZE_PX, G21_SIZE_PX);
      if (!rows_fbo(G21_SIZE_PX, tex, 0))
         return 0;
      if (blit) {
         p_glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
         p_glBlitFramebuffer(0, 0, G21_SIZE_PX, G21_SIZE_PX, 0, 0, G21_SIZE_PX, G21_SIZE_PX,
                             GL_COLOR_BUFFER_BIT, GL_NEAREST);
         p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &from);
         p_glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
      }
      rows_expect(blit ? "blitted to" : "copied to", G21_SIZE_PX, ROWS_RED, ROWS_GREEN);
      rows_clear_right(G21_SIZE_PX, ROWS_YELLOW);
      rows_expect(blit ? "blitted to, then drawn" : "copied to, then drawn", G21_SIZE_PX, ROWS_RED,
                  ROWS_YELLOW);
   }

   /* mipmaps generated from an upload, sampled at level 1 */
   tex = rows_texture(G21_SIZE_PX, ROWS_YELLOW);
   p_glGenerateMipmap(GL_TEXTURE_2D);
   if (!rows_fbo(G21_SIZE_PX, rows_texture(G21_SIZE_PX, ROWS_BLUE), 0))
      return 0;
   p_glBindTexture(GL_TEXTURE_2D, tex);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
   p_glEnable(GL_TEXTURE_2D);
   p_glColor3f(1, 1, 1);
   p_glBegin(GL_QUADS);
   p_glTexCoord2f(0, 0), p_glVertex2f(-1, -1), p_glTexCoord2f(1, 0), p_glVertex2f(0, -1);
   p_glTexCoord2f(1, 2), p_glVertex2f(0, 1), p_glTexCoord2f(0, 2), p_glVertex2f(-1, 1);
   p_glEnd();
   p_glDisable(GL_TEXTURE_2D);
   rows_expect("mipmaps of an upload", G21_SIZE_PX, ROWS_YELLOW, ROWS_BLUE);
   p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
   p_glViewport(0, 0, G21_SIZE_PX, G21_SIZE_PX);
   return 1;
}


/* A texel that is the colour, at a coordinate that keeps one component of its varying and works the other
 * out: the compiler once gave the kept one's register to that arithmetic, and s was wrong (sgx2_compile.c
 * s2_pa_reuse_scan). Red is the texel's column and green its row. */
#define KEPT_SCALE 4u /* of 255 a texel: 64 columns and rows */

static int
case_keptcoord(void)
{
   static const struct {
      const char *name, *coord;
   } t[] = {
      {"s kept, a sine of it added to t", "uv + vec2(0.0, sin(uv.x * 3.0) * 0.25)"},
      {"s kept, its root", "vec2(uv.x, sqrt(uv.x * 0.5 + 0.25))"},
      {"s kept, a product's root", "vec2(uv.x, sqrt(uv.x * uv.y * 0.5 + 0.25))"},
      {"t kept, its root", "vec2(sqrt(uv.y * 0.5 + 0.25), uv.y)"}, /* (right before the fix too) */
   };
   static unsigned char px[G21_SIZE_PX * G21_SIZE_PX * G21_CHANNELS];
   GLuint tex;

   for (unsigned i = 0; i < G21_SIZE_PX * G21_SIZE_PX; i++) {
      px[i * G21_CHANNELS] = (unsigned char)(i % G21_SIZE_PX * KEPT_SCALE);
      px[i * G21_CHANNELS + 1] = (unsigned char)(i / G21_SIZE_PX * KEPT_SCALE);
      px[i * G21_CHANNELS + 2] = 0;
      px[i * G21_CHANNELS + 3] = G21_FULL;
   }
   p_glGenTextures(1, &tex);
   p_glBindTexture(GL_TEXTURE_2D, tex);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, G21_SIZE_PX, G21_SIZE_PX, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   for (unsigned n = 0; n < sizeof(t) / sizeof(t[0]); n++) {
      char fs[512];
      unsigned wrong[2] = {0, 0};

      snprintf(fs, sizeof(fs), "#version 120\nuniform sampler2D s;\nvarying vec2 uv;\n"
                               "void main() { gl_FragColor = texture2D(s, %s); }\n", t[n].coord);
      const GLuint p = program(fs);

      if (!p)
         return 0;
      p_glUseProgram(p);
      p_glUniform1i(p_glGetUniformLocation(p, "s"), 0);
      p_glClear(GL_COLOR_BUFFER_BIT);
      draw_full();
      p_glReadPixels(0, 0, G21_SIZE_PX, G21_SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
      for (unsigned i = 0; i < G21_SIZE_PX * G21_SIZE_PX; i++) {
         const float u = (i % G21_SIZE_PX + 0.5f) / G21_SIZE_PX, v = (i / G21_SIZE_PX + 0.5f) / G21_SIZE_PX;
         const float at[2] = {n == 3 ? sqrtf(v * 0.5f + 0.25f) : u,
                              n == 0   ? v + sinf(u * 3.0f) * 0.25f
                              : n == 1 ? sqrtf(u * 0.5f + 0.25f)
                              : n == 2 ? sqrtf(u * v * 0.5f + 0.25f) : v};

         /* (a texel's step beside: the worked out one may fall on a texel's edge) */
         for (unsigned c = 0; c < 2; c++) {
            const int off = abs((int)px[i * G21_CHANNELS + c] / (int)KEPT_SCALE -
                                (int)(at[c] * G21_SIZE_PX) % G21_SIZE_PX);

            wrong[c] += off > 1 && off < G21_SIZE_PX - 1;
         }
      }
      if (wrong[0] || wrong[1]) {
         printf("keptcoord %s: of %u pixels, s wrong in %u, t in %u\n", t[n].name, G21_SIZE_PX * G21_SIZE_PX,
                wrong[0], wrong[1]);
         bad_cells++;
      }
   }
   return 1;
}

/* zlsreadWxH and zlstimeWxH: a rendered depth texture read where the render stored it. With SGX_DEPTH_RAW=1024
 * or 2048 (the image's width) the driver binds the stored depth as a linear 8888 image, a block of 32 x 32
 * pixels in 1024 texels of a row; SGX_DEPTH_RAW_DUMP names the file the driver writes its own view of the
 * same words to when the depth is read back. Without the switch zlsread runs on a texture of its own, made of words
 * that use every bit: the control, of this program and of an uploaded texture. */
#define G21_ZR_BLOCK          32u
#define G21_ZR_BLOCK_TEXELS   (G21_ZR_BLOCK * G21_ZR_BLOCK)
#define G21_ZR_ROUNDS         6u
#define G21_ZR_FRAMES         60u
#define G21_ZR_WARMUP         5u
#define G21_ZR_TIME_W         800u
#define G21_ZR_TIME_H         600u
#define G21_ZR_BASE           0.1f
#define G21_ZR_RISE_S         0.517f
#define G21_ZR_RISE_T         0.283f
#define G21_ZR_ROUND_STEP     0.013f
#define G21_ZR_HASH           2654435761u /* 2^32 over the golden ratio, to spread the control's words */
#define G21_ZR_HASH_FOLD_SHIFT 15
#define G21_ZR_Z24_MAX        16777215.0
#define G21_ZR_Z24_UNUSED_SHIFT 8         /* GL_UNSIGNED_INT's bits below a 24-bit depth's */
#define G21_ZR_Z24_TOL        1
#define G21_ZR_BYTES          4u

struct zr_size {
   unsigned w, h;          /* the depth texture */
   unsigned across;        /* its blocks in a row */
   unsigned iw, ih, per;   /* the image, and the blocks in a row of it */
};

static struct zr_size
zr_size(unsigned w, unsigned h, unsigned iw)
{
   struct zr_size z = {.w = w, .h = h, .iw = iw};
   const unsigned down = (h + G21_ZR_BLOCK - 1) / G21_ZR_BLOCK;

   z.across = (w + G21_ZR_BLOCK - 1) / G21_ZR_BLOCK;
   z.per = iw / G21_ZR_BLOCK_TEXELS;
   z.ih = (z.across * down + z.per - 1) / z.per;
   return z;
}

/* the word of the image that has pixel (x, y)'s depth */
static unsigned
zr_word(const struct zr_size *z, unsigned x, unsigned y)
{
   return (y / G21_ZR_BLOCK * z->across + x / G21_ZR_BLOCK) * G21_ZR_BLOCK_TEXELS +
          y % G21_ZR_BLOCK * G21_ZR_BLOCK + x % G21_ZR_BLOCK;
}

/* the same worked out in a program, the texel as the colour */
static GLuint
zr_address_program(const struct zr_size *z)
{
   char fs[1024];

   snprintf(fs, sizeof(fs),
            "#version 120\n"
            "uniform sampler2D s;\n"
            "varying vec2 uv;\n"
            "void main() {\n"
            "   vec2 p = floor(uv * vec2(%u.0, %u.0));\n"
            "   vec2 b = floor(p * (1.0 / %u.0));\n"
            "   vec2 q = p - b * %u.0;\n"
            "   float k = b.y * %u.0 + b.x;\n"
            "   float row = floor(k * (1.0 / %u.0));\n"
            "   gl_FragColor = texture2D(s, vec2(((k - row * %u.0) * %u.0 + q.y * %u.0 + q.x + 0.5) * (1.0 / %u.0),\n"
            "                                    (row + 0.5) * (1.0 / %u.0)));\n"
            "}\n",
            z->w, z->h, G21_ZR_BLOCK, G21_ZR_BLOCK, z->across, z->per, z->per, G21_ZR_BLOCK_TEXELS,
            G21_ZR_BLOCK, z->iw, z->ih);
   return program(fs);
}

static GLuint
zr_texture(GLint internal, unsigned w, unsigned h, GLenum format, GLenum type, const void *data)
{
   GLuint t;

   p_glGenTextures(1, &t);
   p_glBindTexture(GL_TEXTURE_2D, t);
   p_glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, format, type, data);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   return t;
}

/* a framebuffer of one texture, of colour or of depth alone */
static GLuint
zr_framebuffer(GLuint t, int depth)
{
   GLuint f;

   p_glGenFramebuffers(1, &f);
   p_glBindFramebuffer(GL_FRAMEBUFFER, f);
   p_glFramebufferTexture2D(GL_FRAMEBUFFER, depth ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0,
                            GL_TEXTURE_2D, t, 0);
   if (depth) {
      p_glDrawBuffer(GL_NONE);
      p_glReadBuffer(GL_NONE);
   }
   if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      printf("zls: no framebuffer of a %s texture\n", depth ? "depth" : "colour");
      return 0;
   }
   return f;
}

/* a plane sloped both ways over the whole depth texture, a little further each round, submitted by
 * what comes after it and not waited for */
static void
zr_plane(GLuint fbo, const struct zr_size *z, unsigned round)
{
   static const float corner[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};

   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   p_glViewport(0, 0, z->w, z->h);
   p_glUseProgram(0);
   p_glClear(GL_DEPTH_BUFFER_BIT);
   p_glEnable(GL_DEPTH_TEST);
   p_glDepthFunc(GL_LESS);
   p_glBegin(GL_QUADS);
   for (unsigned i = 0; i < 4; i++)
      p_glVertex3f(2.0f * corner[i][0] - 1.0f, 2.0f * corner[i][1] - 1.0f,
                   2.0f * (G21_ZR_BASE + G21_ZR_RISE_S * corner[i][0] + G21_ZR_RISE_T * corner[i][1] +
                           G21_ZR_ROUND_STEP * round) - 1.0f);
   p_glEnd();
   p_glDisable(GL_DEPTH_TEST);
}

/* a full quad into the framebuffer, not waited for */
static void
zr_draw(GLuint fbo, unsigned w, unsigned h, GLuint p)
{
   static const float q[8] = {-1, -1, 1, -1, -1, 1, 1, 1};

   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   p_glViewport(0, 0, w, h);
   p_glUseProgram(p);
   p_glUniform1i(p_glGetUniformLocation(p, "s"), 0);
   p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, q);
   p_glEnableVertexAttribArray(0);
   p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   p_glDisableVertexAttribArray(0);
}

/* the driver's own view of the words, written when the depth is read back */
static int
zr_dump(GLuint fbo, const char *name, unsigned *words, unsigned n)
{
   unsigned one;
   size_t got = 0;
   FILE *f;

   p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   p_glReadPixels(0, 0, 1, 1, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, &one);
   if ((f = fopen(name, "rb"))) {
      got = fread(words, sizeof(*words), n, f);
      fclose(f);
   }
   remove(name); /* (a dump that is not written again is noticed) */
   if (got != n)
      printf("zlsread: %u of the %u words are in %s\n", (unsigned)got, n, name);
   return got == n;
}

/* which of the word's bytes each channel has, from the pixels alone: "b0 b1 b2 b3" for the driver's blue first */
static void
zr_order(const unsigned *got, const unsigned *want, unsigned n)
{
   printf("zlsread: bytes 0 to 3 of a word come back in");
   for (unsigned b = 0; b < G21_ZR_BYTES; b++) {
      static const char *name[G21_ZR_BYTES] = {"blue", "green", "red", "alpha"};
      const char *is = "none";

      for (unsigned c = 0; c < G21_ZR_BYTES; c++) {
         unsigned same = 0;

         for (unsigned i = 0; i < n; i++)
            same += ((const unsigned char *)&got[i])[c] == ((const unsigned char *)&want[i])[b];
         if (same == n)
            is = name[c];
      }
      printf(" %s", is);
   }
   printf("\n");
}

static int
case_zlsread(unsigned w, unsigned h)
{
   const char *raw = getenv("SGX_DEPTH_RAW"), *dump = getenv("SGX_DEPTH_RAW_DUMP");
   const unsigned width = raw ? atoi(raw) : 0;
   const struct zr_size z = zr_size(w, h, width ? width : G21_ZR_BLOCK_TEXELS);
   const unsigned n = z.iw * z.ih, m = w * h;
   unsigned *got = malloc(n * sizeof(*got)), *want = malloc(n * sizeof(*want));
   unsigned *before = malloc(n * sizeof(*before)), *px = malloc(m * sizeof(*px));
   GLuint copy = program("#version 120\n"
                         "uniform sampler2D s;\n"
                         "varying vec2 uv;\n"
                         "void main() { gl_FragColor = texture2D(s, uv); }\n");
   GLuint addr = zr_address_program(&z), depth = 0, dfbo = 0, ofbo, afbo;
   unsigned bits = 0, wrong = 0, off = 0;

   if (!got || !want || !before || !px || !copy || !addr || (width && !dump)) {
      printf("zlsread: no memory, program or SGX_DEPTH_RAW_DUMP\n");
      return 0;
   }
   printf("zlsread: %u x %u depth, %u blocks a row, as %u x %u%s\n", w, h, z.across, z.iw, z.ih,
          width ? "" : " (the control: an uploaded texture)");
   ofbo = zr_framebuffer(zr_texture(GL_RGBA, z.iw, z.ih, GL_BGRA, GL_UNSIGNED_BYTE, NULL), 0);
   afbo = zr_framebuffer(zr_texture(GL_RGBA, w, h, GL_BGRA, GL_UNSIGNED_BYTE, NULL), 0);
   if (width) {
      depth = zr_texture(GL_DEPTH_COMPONENT24, w, h, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
      dfbo = zr_framebuffer(depth, 1);
   }
   if (!ofbo || !afbo || (width && !dfbo))
      return 0;
   /* every word of the image, the round's plane read by the render after it with nothing in between */
   for (unsigned r = 0; r < G21_ZR_ROUNDS; r++) {
      unsigned bad = 0, stale = 0, moved = 0, first = 0;

      if (width) {
         p_glBindTexture(GL_TEXTURE_2D, depth);
         zr_plane(dfbo, &z, r);
      } else {
         for (unsigned i = 0; i < n; i++) {
            want[i] = (i + r * n) * G21_ZR_HASH;
            want[i] ^= want[i] >> G21_ZR_HASH_FOLD_SHIFT;
         }
         depth = zr_texture(GL_RGBA, z.iw, z.ih, GL_BGRA, GL_UNSIGNED_BYTE, want);
      }
      zr_draw(ofbo, z.iw, z.ih, copy);
      p_glReadPixels(0, 0, z.iw, z.ih, GL_BGRA, GL_UNSIGNED_BYTE, got);
      if (width && !zr_dump(dfbo, dump, want, n))
         return 0;
      for (unsigned i = 0; i < n; i++) {
         bits |= want[i];
         moved += !r || want[i] != before[i];
         if (got[i] == want[i])
            continue;
         if (!bad++)
            first = i;
         stale += r && got[i] == before[i];
      }
      if (!r)
         zr_order(got, want, n);
      printf("zlsread: round %u: %u of %u words wrong, %u of them the round's before\n", r, bad, n, stale);
      if (bad)
         printf("zlsread: first at texel %u, %u: %08x, want %08x\n", first % z.iw, first / z.iw, got[first],
                want[first]);
      /* (the words of a plane that did not reach the buffer would agree too) */
      if (moved < m || !bits) {
         printf("zlsread: only %u words changed: nothing was stored\n", moved);
         wrong++;
      }
      wrong += bad;
      memcpy(before, want, n * sizeof(*want));
      if (!width && r + 1 < G21_ZR_ROUNDS)
         p_glDeleteTextures(1, &depth);
   }
   printf("zlsread: bits seen set: %08x\n", bits);
   /* the pixels in their own order: the address worked out in the program */
   p_glBindTexture(GL_TEXTURE_2D, depth);
   if (width)
      zr_plane(dfbo, &z, G21_ZR_ROUNDS);
   zr_draw(afbo, w, h, addr);
   p_glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, px);
   if (width && !zr_dump(dfbo, dump, want, n))
      return 0;
   {
      unsigned bad = 0, first = 0;

      for (unsigned i = 0; i < m; i++)
         if (px[i] != want[zr_word(&z, i % w, i / w)] && !bad++)
            first = i;
      printf("zlsread: by address: %u of %u pixels wrong\n", bad, m);
      if (bad)
         printf("zlsread: first at pixel %u, %u: %08x, want %08x\n", first % w, first / w, px[first],
                want[zr_word(&z, first % w, first / w)]);
      wrong += bad;
   }
   /* and those words are the depths GL reads back, 24 bits of them */
   if (width) {
      p_glBindFramebuffer(GL_FRAMEBUFFER, dfbo);
      p_glReadPixels(0, 0, w, h, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, got);
      for (unsigned i = 0; i < m; i++) {
         float d;

         memcpy(&d, &px[i], sizeof(d));
         off += !(fabs(d * G21_ZR_Z24_MAX - (got[i] >> G21_ZR_Z24_UNUSED_SHIFT)) <= G21_ZR_Z24_TOL);
      }
      printf("zlsread: against glReadPixels: %u of %u depths wrong\n", off, m);
   }
   bad_cells += wrong || off;
   free(got), free(want), free(before), free(px);
   return 1;
}

/* the time of a full 800 x 600 draw, waited for, of four programs over a depth texture rendered once:
 * no read, a read at a varying, one at a computed coordinate, and one at the image's address. What
 * they draw means nothing; run with SGX_DEPTH_RAW and without. Never fails */
static int
case_zlstime(unsigned w, unsigned h)
{
   const char *raw = getenv("SGX_DEPTH_RAW"), *in = getenv("SGX_DEPTH_INPLACE");
   const struct zr_size z = zr_size(w, h, raw ? atoi(raw) : G21_ZR_BLOCK_TEXELS);
   const struct {
      const char *name;
      GLuint p;
   } t[] = {
      {"no read", program("#version 120\n"
                          "varying vec2 uv;\n"
                          "void main() { gl_FragColor = vec4(uv, uv); }\n")},
      {"varying", program("#version 120\n"
                          "uniform sampler2D s;\n"
                          "varying vec2 uv;\n"
                          "void main() { gl_FragColor = texture2D(s, uv); }\n")},
      {"computed", program("#version 120\n"
                           "uniform sampler2D s;\n"
                           "varying vec2 uv;\n"
                           "void main() { gl_FragColor = texture2D(s, uv * uv.yx); }\n")},
      {"address", zr_address_program(&z)},
   };
   GLuint depth = zr_texture(GL_DEPTH_COMPONENT24, w, h, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
   GLuint dfbo = zr_framebuffer(depth, 1);
   GLuint ofbo = zr_framebuffer(zr_texture(GL_RGBA, G21_ZR_TIME_W, G21_ZR_TIME_H, GL_BGRA, GL_UNSIGNED_BYTE, NULL), 0);

   if (!dfbo || !ofbo)
      return 0;
   p_glBindTexture(GL_TEXTURE_2D, depth);
   zr_plane(dfbo, &z, 0);
   for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
      struct timespec a, b;

      if (!t[i].p)
         return 0;
      for (unsigned f = 0; f < G21_ZR_WARMUP + G21_ZR_FRAMES; f++) {
         if (f == G21_ZR_WARMUP)
            clock_gettime(CLOCK_MONOTONIC, &a);
         zr_draw(ofbo, G21_ZR_TIME_W, G21_ZR_TIME_H, t[i].p);
         p_glFinish();
      }
      clock_gettime(CLOCK_MONOTONIC, &b);
      printf("zlstime %s %ux%u: %s: %.2f ms a frame\n", raw ? raw : in && !atoi(in) ? "copy" : "in place", w, h, t[i].name,
             ((b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) * 1e-6) / G21_ZR_FRAMES);
   }
   return 1;
}

/* depthin and depthinWxH: a rendered depth texture sampled with every wrap, filter and compare, against the
 * depth read back and wrapped here. SGX_DEPTH_INPLACE picks how the driver reads it (in place, or a sampled
 * copy at 0); with SGX_DEPTH_PCF=1 a LINEAR one is expected filtered, else its nearest texel. G21_DEPTHIN="S T
 * F C P" (numbers of the tables below, C -1 for none) draws that one alone, for the simulator.
 * depthinsteady: frames that render the depth and read it, some without anything in it: the programs are made
 * in the first of them (SGX_DEBUG=stats counts them). */
#define G21_DI_OUT_PX     128u
#define G21_DI_SPAN       4.0f   /* the coordinate runs from -1.5 to 2.5 */
#define G21_DI_START      -1.5f
#define G21_DI_EDGE       (1.0f / 128.0f) /* texels: nearer to a texel's edge either one is right */
#define G21_DI_REF        0.5f
#define G21_DI_REF_NEAR   1e-5f
#define G21_DI_FINE       256.0f /* the second channel's scale */
#define G21_DI_TOL        3.0f   /* of 255 */
#define G21_DI_PCF_TOL    6.0f
#define G21_DI_FRAMES     60u

static const struct {
   const char *name;
   GLenum e;
} di_wrap[] = {{"clamp", GL_CLAMP_TO_EDGE}, {"repeat", GL_REPEAT}, {"mirror", GL_MIRRORED_REPEAT}},
  di_filter[] = {{"nearest", GL_NEAREST}, {"linear", GL_LINEAR}},
  di_func[] = {{"never", GL_NEVER}, {"less", GL_LESS}, {"equal", GL_EQUAL}, {"lequal", GL_LEQUAL},
               {"greater", GL_GREATER}, {"notequal", GL_NOTEQUAL}, {"gequal", GL_GEQUAL}, {"always", GL_ALWAYS}};

#define G21_DI_WRAPS (sizeof(di_wrap) / sizeof(di_wrap[0]))
#define G21_DI_FUNCS (int)(sizeof(di_func) / sizeof(di_func[0]))

static unsigned
di_texel(int i, unsigned n, unsigned wrap)
{
   const int p = 2 * (int)n;

   if (wrap == 0)
      return i < 0 ? 0 : i >= (int)n ? n - 1 : (unsigned)i;
   if (wrap == 1)
      return ((i % (int)n) + n) % n;
   i = ((i % p) + p) % p;
   return i < (int)n ? i : p - 1 - i;
}

static float
di_compare(int f, float ref, float d)
{
   switch (di_func[f].e) {
   case GL_NEVER: return 0.0f;
   case GL_LESS: return ref < d;
   case GL_EQUAL: return ref == d;
   case GL_LEQUAL: return ref <= d;
   case GL_GREATER: return ref > d;
   case GL_NOTEQUAL: return ref != d;
   case GL_GEQUAL: return ref >= d;
   default: return 1.0f;
   }
}

/* one draw's pixels against the reference: the wrong ones */
static unsigned
di_check(const unsigned char *px, const float *depth, unsigned w, unsigned h, const int s[5], int pcf)
{
   const unsigned size[2] = {w, h};
   unsigned bad = 0;

   for (unsigned i = 0; i < G21_DI_OUT_PX * G21_DI_OUT_PX; i++) {
      const unsigned at[2] = {i % G21_DI_OUT_PX, i / G21_DI_OUT_PX};
      const float red = px[i * G21_CHANNELS], green = px[i * G21_CHANNELS + 1];
      float c[2];
      int ok = 0;

      for (unsigned a = 0; a < 2; a++)
         c[a] = ((at[a] + 0.5f) / G21_DI_OUT_PX * G21_DI_SPAN + G21_DI_START) * size[a];
      if (pcf && s[2]) {
         const float bx = floorf(c[0] - 0.5f), by = floorf(c[1] - 0.5f);
         const float f[2] = {c[0] - 0.5f - bx, c[1] - 0.5f - by};
         float sum = 0.0f;
         int near = 0;

         for (unsigned k = 0; k < 4; k++) {
            const float d = depth[di_texel((int)by + (k >> 1), h, s[1]) * w + di_texel((int)bx + (k & 1), w, s[0])];

            near |= fabsf(d - G21_DI_REF) < G21_DI_REF_NEAR;
            sum += (s[3] < 0 ? d : di_compare(s[3], G21_DI_REF, d)) * (k & 1 ? f[0] : 1 - f[0]) *
                   (k >> 1 ? f[1] : 1 - f[1]);
         }
         ok = (near && s[3] >= 0) || fabsf(red - sum * 255.0f) <= G21_DI_PCF_TOL;
      } else {
         for (unsigned k = 0; k < 4 && !ok; k++) {
            const int x = (int)floorf(c[0] + (k & 1 ? G21_DI_EDGE : -G21_DI_EDGE));
            const int y = (int)floorf(c[1] + (k >> 1 ? G21_DI_EDGE : -G21_DI_EDGE));
            const float d = depth[di_texel(y, h, s[1]) * w + di_texel(x, w, s[0])];
            const float fine = (d * G21_DI_FINE - floorf(d * G21_DI_FINE)) * 255.0f;

            if (s[3] >= 0)
               ok = fabsf(d - G21_DI_REF) < G21_DI_REF_NEAR ||
                    fabsf(red - 255.0f * di_compare(s[3], G21_DI_REF, d)) <= 1.0f;
            else
               ok = fabsf(red - d * 255.0f) <= G21_DI_TOL &&
                    (fabsf(green - fine) <= G21_DI_TOL || fabsf(green - fine) >= 255.0f - G21_DI_TOL);
         }
      }
      if (!ok && !bad++)
         printf("depthin: first wrong pixel %u, %u (texels %.3f, %.3f): %g %g\n", at[0], at[1], c[0], c[1], red, green);
   }
   return bad;
}

static void
di_state(GLuint depth, const int s[5])
{
   p_glBindTexture(GL_TEXTURE_2D, depth);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, di_wrap[s[0]].e);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, di_wrap[s[1]].e);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, di_filter[s[2]].e);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, di_filter[s[2]].e);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, s[3] < 0 ? GL_NONE : GL_COMPARE_R_TO_TEXTURE);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, s[3] < 0 ? GL_LEQUAL : di_func[s[3]].e);
}

/* the programs: plain and projected, without a compare and with one */
static int
di_programs(GLuint p[2][2])
{
   static const char *const read[2][2] = {
      {"float d = texture2D(s, st).r;", "float d = shadow2D(s, vec3(st, 0.5)).r;"},
      {"float d = texture2DProj(s, vec3(st, 1.0) * 2.0).r;",
       "float d = shadow2DProj(s, vec4(st, 0.5, 1.0) * 2.0).r;"},
   };

   for (unsigned i = 0; i < 4; i++) {
      char fs[512];

      snprintf(fs, sizeof(fs),
               "#version 120\nuniform sampler2D%s s;\nvarying vec2 uv;\n"
               "void main() {\n   vec2 st = uv * 4.0 - 1.5;\n   %s\n"
               "   gl_FragColor = vec4(d, fract(d * 256.0), 0.0, 1.0);\n}\n", i & 1 ? "Shadow" : "", read[i >> 1][i & 1]);
      if (!(p[i >> 1][i & 1] = program(fs)))
         return 0;
   }
   return 1;
}

static int
case_depthin(unsigned w, unsigned h)
{
   const char *one = getenv("G21_DEPTHIN"), *e = getenv("SGX_DEPTH_PCF");
   const int pcf = e && atoi(e);
   const struct zr_size z = zr_size(w, h, G21_ZR_BLOCK_TEXELS);
   GLuint p[2][2], depth = zr_texture(GL_DEPTH_COMPONENT24, w, h, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
   GLuint dfbo = zr_framebuffer(depth, 1);
   GLuint ofbo = zr_framebuffer(zr_texture(GL_RGBA, G21_DI_OUT_PX, G21_DI_OUT_PX, GL_RGBA, GL_UNSIGNED_BYTE, NULL), 0);
   unsigned char *px = malloc(G21_DI_OUT_PX * G21_DI_OUT_PX * G21_CHANNELS);
   unsigned *u = malloc(w * h * sizeof(*u)), draws = 0, wrong = 0;
   float *d = malloc(w * h * sizeof(*d));
   int s[5];

   if (!dfbo || !ofbo || !px || !u || !d || !di_programs(p))
      return 0;
   /* what the texture holds, from a render of its own (a read-back changes where the driver has it) */
   p_glBindTexture(GL_TEXTURE_2D, depth);
   zr_plane(dfbo, &z, 0);
   p_glReadPixels(0, 0, w, h, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, u);
   for (unsigned i = 0; i < w * h; i++)
      d[i] = (u[i] >> G21_ZR_Z24_UNUSED_SHIFT) / G21_ZR_Z24_MAX;
   zr_plane(dfbo, &z, 0);
   for (unsigned i = 0; i < G21_DI_WRAPS * G21_DI_WRAPS * 2 * (G21_DI_FUNCS + 1) * 2; i++) {
      s[0] = i % G21_DI_WRAPS;
      s[1] = i / G21_DI_WRAPS % G21_DI_WRAPS;
      s[2] = i / (G21_DI_WRAPS * G21_DI_WRAPS) % 2;
      s[4] = i / (G21_DI_WRAPS * G21_DI_WRAPS * 2) % 2;
      s[3] = (int)(i / (G21_DI_WRAPS * G21_DI_WRAPS * 4)) - 1;
      /* (every pair of wraps without a compare and with <=, the other compares and the projected reads
       * with one wrap both ways) */
      if (s[0] != s[1] && (s[4] || (s[3] >= 0 && di_func[s[3]].e != GL_LEQUAL)))
         continue;
      if (one && (sscanf(one, "%d %d %d %d %d", &s[0], &s[1], &s[2], &s[3], &s[4]) != 5 || i))
         break;
      di_state(depth, s);
      zr_draw(ofbo, G21_DI_OUT_PX, G21_DI_OUT_PX, p[s[4]][s[3] >= 0]);
      p_glReadPixels(0, 0, G21_DI_OUT_PX, G21_DI_OUT_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
      draws++;
      const unsigned bad = di_check(px, d, w, h, s, pcf);

      if (bad) {
         printf("depthin %ux%u %s/%s %s %s%s: %u pixels wrong\n", w, h, di_wrap[s[0]].name, di_wrap[s[1]].name,
                di_filter[s[2]].name, s[3] < 0 ? "no compare" : di_func[s[3]].name, s[4] ? " projected" : "", bad);
         wrong++;
      }
   }
   printf("depthin %ux%u: %u of %u draws wrong\n", w, h, wrong, draws);
   bad_cells += wrong;
   free(px), free(u), free(d);
   return 1;
}

/* the mean of the first channel over the output, 0 to 1 */
static float
di_mean(void)
{
   static unsigned char px[G21_DI_OUT_PX * G21_DI_OUT_PX * G21_CHANNELS];
   unsigned sum = 0;

   p_glReadPixels(0, 0, G21_DI_OUT_PX, G21_DI_OUT_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);
   for (unsigned i = 0; i < G21_DI_OUT_PX * G21_DI_OUT_PX; i++)
      sum += px[i * G21_CHANNELS];
   return sum / 255.0f / (G21_DI_OUT_PX * G21_DI_OUT_PX);
}

static int
case_depthinsteady(void)
{
   static const int state[5] = {0, 0, 1, 3, 0}; /* a shadow map's: clamped, LINEAR, <= */
   static const int plain[5] = {0, 0, 0, -1, 0};
   static const float flat[] = {1.0f, 0.0f, 0.25f};
   const struct zr_size z = zr_size(256, 256, G21_ZR_BLOCK_TEXELS);
   GLuint p[2][2], depth = zr_texture(GL_DEPTH_COMPONENT24, z.w, z.h, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
   GLuint dfbo = zr_framebuffer(depth, 1);
   GLuint out = zr_texture(GL_RGBA, G21_DI_OUT_PX, G21_DI_OUT_PX, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   GLuint ofbo = zr_framebuffer(out, 0), both;
   float first = 0.0f, got;

   if (!dfbo || !ofbo || !di_programs(p))
      return 0;
   for (unsigned f = 0; f < G21_DI_FRAMES; f++) {
      const int empty = f % 5 == 4;

      di_state(depth, state);
      if (empty) {
         p_glBindFramebuffer(GL_FRAMEBUFFER, dfbo);
         p_glClear(GL_DEPTH_BUFFER_BIT);
      } else {
         zr_plane(dfbo, &z, 0);
      }
      /* (three draws that read it in one frame) */
      for (unsigned k = 0; k < 3; k++)
         zr_draw(ofbo, G21_DI_OUT_PX, G21_DI_OUT_PX, p[0][1]);
      got = di_mean();
      if (!f)
         first = got;
      if (empty ? got != 1.0f : got != first) {
         printf("depthinsteady: frame %u: lit %.4f, want %.4f\n", f, got, empty ? 1.0f : first);
         bad_cells++;
      }
   }
   /* the clamped plane's part that is past 0.5 is lit, and it is neither none nor all of it */
   if (first < 0.1f || first > 0.9f) {
      printf("depthinsteady: %.4f of the picture is lit\n", first);
      bad_cells++;
   }
   di_state(depth, plain);
   for (unsigned i = 0; i < sizeof(flat) / sizeof(flat[0]); i++) {
      p_glBindFramebuffer(GL_FRAMEBUFFER, dfbo);
      p_glClearDepth(flat[i]);
      p_glClear(GL_DEPTH_BUFFER_BIT);
      zr_draw(ofbo, G21_DI_OUT_PX, G21_DI_OUT_PX, p[0][0]);
      got = di_mean();
      if (fabsf(got - flat[i]) > 1.0f / 255.0f) {
         printf("depthinsteady: cleared to %.2f reads %.4f\n", flat[i], got);
         bad_cells++;
      }
   }
   p_glClearDepth(1.0);
   /* sampled while it is the depth buffer of the same framebuffer, its test off: what was there before */
   zr_plane(dfbo, &z, 0);
   p_glBindFramebuffer(GL_FRAMEBUFFER, dfbo);
   p_glReadPixels(z.w / 2, z.h / 2, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &first);
   zr_plane(dfbo, &z, 0);
   out = zr_texture(GL_RGBA, z.w, z.h, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   both = zr_framebuffer(out, 0);
   p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
   p_glDisable(GL_DEPTH_TEST);
   p_glBindTexture(GL_TEXTURE_2D, depth);
   p_glDepthMask(GL_FALSE);
   zr_draw(both, z.w, z.h, p[0][0]);
   {
      /* (uv * 4 - 1.5 is 0.5 in the middle) */
      unsigned char c[G21_CHANNELS];

      p_glReadPixels(z.w / 2, z.h / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
      if (fabsf(c[0] / 255.0f - first) > 3.0f / 255.0f) {
         printf("depthinsteady: read beside its own depth buffer: %.4f, want %.4f\n", c[0] / 255.0f, first);
         bad_cells++;
      }
   }
   p_glDepthMask(GL_TRUE);
   return 1;
}

int
main(int argc, char **argv)
{
   const char *c = argc > 1 ? argv[1] : "version";
   int ran;
   unsigned w, h;
   GLenum err;

   if (!context(!strcmp(c, "hfloat")))
      return 2;
   if (!strcmp(c, "version"))
      ran = case_version();
   else if (!strcmp(c, "quads"))
      ran = case_quads();
   else if (!strcmp(c, "depthtex"))
      ran = case_depthtex();
   else if (!strcmp(c, "depthrt"))
      ran = case_depthrt();
   else if (!strcmp(c, "visindex"))
      ran = case_visindex();
   else if (!strcmp(c, "mscost"))
      ran = case_mscost();
   else if (!strcmp(c, "viscost"))
      ran = case_viscost();
   else if (!strcmp(c, "miplevel"))
      ran = case_miplevel();
   else if (!strcmp(c, "shadow"))
      ran = case_shadow(GL_LEQUAL, "shadow_lequal") && case_shadow(GL_GREATER, "shadow_greater");
   else if (!strcmp(c, "flat"))
      ran = case_flat();
   else if (!strcmp(c, "zls"))
      ran = case_zls();
   else if (!strcmp(c, "zlsflat"))
      ran = case_zlsflat();
   else if (!strcmp(c, "query"))
      ran = case_query();
   else if (!strncmp(c, "msaa", strlen("msaa")) && atoi(c + strlen("msaa")) >= G21_SIZE_PX)
      ran = case_msaa(atoi(c + strlen("msaa")));
   else if (!strcmp(c, "pounits"))
      ran = case_pounits();
   else if (!strcmp(c, "depthonly"))
      ran = case_depthonly();
   else if (sscanf(c, "zlsread%ux%u", &w, &h) == 2 && w && h)
      ran = case_zlsread(w, h);
   else if (sscanf(c, "zlstime%ux%u", &w, &h) == 2 && w && h)
      ran = case_zlstime(w, h);
   else if (sscanf(c, "depthin%ux%u", &w, &h) == 2 && w && h)
      ran = case_depthin(w, h);
   else if (!strcmp(c, "depthin"))
      ran = case_depthin(100, 60) && case_depthin(64, 64) && case_depthin(33, 97);
   else if (!strcmp(c, "depthinsteady"))
      ran = case_depthinsteady();
   else if (!strcmp(c, "keptcoord"))
      ran = case_keptcoord();
   else if (!strcmp(c, "fborows"))
      ran = case_fborows();
   else if (!strcmp(c, "polyoffset"))
      ran = case_polyoffset();
   else if (!strcmp(c, "vtf"))
      ran = case_vtf();
   else if (!strcmp(c, "facing"))
      ran = case_facing(0);
   else if (!strcmp(c, "twoside"))
      ran = case_facing(1);
   else if (!strcmp(c, "hfloat"))
      ran = case_hfloat();
   else if (!strcmp(c, "border"))
      ran = case_border();
   else if (!strcmp(c, "logicop"))
      ran = case_logicop();
   else if (!strcmp(c, "stipple"))
      ran = case_stipple();
   else if (!strcmp(c, "tex3d"))
      ran = case_tex3d();
   else if (!strcmp(c, "tex3dmip"))
      ran = case_tex3dmip();
   else if (!strcmp(c, "linestipple"))
      ran = case_linestipple();
   else if (!strcmp(c, "discardlines"))
      ran = case_discardlines();
   else if (!strcmp(c, "derivs"))
      ran = case_derivs();
   else if (!strcmp(c, "polymode"))
      ran = case_polymode();
   else if (!strcmp(c, "alphatest"))
      ran = case_alphatest();
   else if (!strcmp(c, "clipplane"))
      ran = case_clipplane();
   else if (!strcmp(c, "pointcoord"))
      ran = case_pointcoord();
   else {
      fprintf(stderr, "cases: version quads depthtex depthrt miplevel visindex viscost mscost shadow flat zls zlsflat polyoffset pounits query msaa64 msaa256 msaa1024 vtf facing twoside "
                      "hfloat border logicop tex3d polymode alphatest clipplane stipple pointcoord depthonly fborows keptcoord zlsread800x600 zlstime800x600 "
                      "depthin depthin100x60 depthinsteady\n");
      return 2;
   }
   err = p_glGetError();
   if (err != GL_NO_ERROR)
      printf("GL error 0x%x\n", err);
   printf("RESULT %s %s\n", c, ran && !bad_cells && err == GL_NO_ERROR ? "pass" : "FAIL");
   return ran && !bad_cells && err == GL_NO_ERROR ? 0 : 1;
}
