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
 *   shadow    the same texture through sampler2DShadow / shadow2D with GL_COMPARE_R_TO_TEXTURE,
 *             LEQUAL and GREATER: 1 where the reference passes, 0 where it fails
 *   flat      glShadeModel(GL_FLAT): triangles and a quad whose vertices have different
 *             colours take their provoking (last) vertex's colour in every pixel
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
#include <string.h>

#define G21_EGL_PLATFORM_SURFACELESS 0x31DD /* EGL_PLATFORM_SURFACELESS_MESA */
#define G21_SIZE_PX     64
#define G21_CHANNELS    4
#define G21_CELLS       4                     /* a row of four cells, each a quarter wide */
#define G21_CELL_PX     (G21_SIZE_PX / G21_CELLS)
#define G21_BORDER_PX   2                     /* cell edges not checked */
#define G21_TOL         2                     /* per channel, of 255 */
#define G21_FULL        0xff
#define G21_WANT_MAJOR  2
#define G21_WANT_MINOR  1
#define G21_WANT_GLSL_MAJOR 1
#define G21_WANT_GLSL_MINOR 20
/* the depth texture: 4 x 1 texels, one a cell, as 24-bit depths */
#define G21_DEPTH_TEXELS 4
#define G21_DEPTH_MAX_U32 0xffffffffu         /* GL_UNSIGNED_INT's 1.0 */
/* the shadow case's reference, between the second and third texel's depths */
#define G21_SHADOW_REF  0.5f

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
   X(void, glColor3f, (GLfloat, GLfloat, GLfloat))                                             \
   X(void, glShadeModel, (GLenum))                                                             \
   X(void, glEnableClientState, (GLenum))                                                      \
   X(void, glDisableClientState, (GLenum))                                                     \
   X(void, glVertexPointer, (GLint, GLenum, GLsizei, const void *))                            \
   X(void, glDrawArrays, (GLenum, GLint, GLsizei))                                             \
   X(void, glGenTextures, (GLsizei, GLuint *))                                                 \
   X(void, glBindTexture, (GLenum, GLuint))                                                    \
   X(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,       \
                          const void *))                                                       \
   X(void, glTexParameteri, (GLenum, GLenum, GLint))                                           \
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
   X(void, glUniform1f, (GLint, GLfloat))                                                      \
   X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))   \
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
context(void)
{
   PFNEGLGETPLATFORMDISPLAYEXTPROC gpd =
      (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
   EGLDisplay dpy = gpd ? gpd(G21_EGL_PLATFORM_SURFACELESS, EGL_DEFAULT_DISPLAY, NULL)
                        : EGL_NO_DISPLAY;
   const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
                              EGL_OPENGL_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                              EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
   const EGLint pb_attr[] = {EGL_WIDTH, G21_SIZE_PX, EGL_HEIGHT, G21_SIZE_PX, EGL_NONE};
   EGLConfig cfg;
   EGLint n = 0;

   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL) ||
       !eglBindAPI(EGL_OPENGL_API) || !eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || !n) {
      fprintf(stderr, "no surfaceless desktop GL config\n");
      return 0;
   }
   EGLSurface s = eglCreatePbufferSurface(dpy, cfg, pb_attr);
   EGLContext c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);

   if (s == EGL_NO_SURFACE || c == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, s, s, c)) {
      fprintf(stderr, "no desktop GL context (0x%x)\n", eglGetError());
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

int
main(int argc, char **argv)
{
   const char *c = argc > 1 ? argv[1] : "version";
   int ran;
   GLenum err;

   if (!context())
      return 2;
   if (!strcmp(c, "version"))
      ran = case_version();
   else if (!strcmp(c, "quads"))
      ran = case_quads();
   else if (!strcmp(c, "depthtex"))
      ran = case_depthtex();
   else if (!strcmp(c, "shadow"))
      ran = case_shadow(GL_LEQUAL, "shadow_lequal") && case_shadow(GL_GREATER, "shadow_greater");
   else if (!strcmp(c, "flat"))
      ran = case_flat();
   else {
      fprintf(stderr, "cases: version quads depthtex shadow flat\n");
      return 2;
   }
   err = p_glGetError();
   if (err != GL_NO_ERROR)
      printf("GL error 0x%x\n", err);
   printf("RESULT %s %s\n", c, ran && !bad_cells && err == GL_NO_ERROR ? "pass" : "FAIL");
   return ran && !bad_cells && err == GL_NO_ERROR ? 0 : 1;
}
