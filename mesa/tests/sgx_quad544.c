/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/*
 * sgx_quad544: one frame of N screen-covering quads on the SGX544, to find
 * the frame size at which a frame stops drawing or the GPU resets
 * (docs/porting/glmark2-resets.md). A glmark2 effect2d or pulsar frame at
 * 800 x 600 is 1 or 5 draws over the whole target, and resets; this probe
 * grows the number of quads, and so the draws, vertices, indices and the
 * TA's binned objects and tile streams, one step at a time.
 *
 *   sgx_quad544 [quads] [draws|single] [size=WxH] [frames=F]
 *
 * quads is the number of quads covering the target in a grid (default 64).
 * draws gives each quad its own glDrawElements (the per-frame draw count,
 * as glmark2's pulsar does); single puts all quads in one glDrawElements
 * (the same geometry and binned objects without the draw count). size is
 * the pbuffer target, 800x600 by default (glmark2's window). frames is how
 * many frames are rendered and waited for (default 1).
 *
 * Prints ms a frame, glGetError, the reset status, and the colour of three
 * pixels: the centre, the first quad's cell and the last quad's cell. A
 * frame is drawn in red on a blue clear. Past SGX544_TA_DRAWS_MAX draws a
 * frame's later draws are dropped by the winsys (sgx_frame544_rec.c), so
 * the last quad's pixel is reported separately and is not a failure.
 *
 * Exit 0 when every frame finished with no GL error or reset and the first
 * quad and the centre are red; 1 otherwise.
 *
 * Build (armhf, musl):
 *   zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 -O2 \
 *     -I<mesa armhf install>/usr/include mesa/tests/sgx_quad544.c \
 *     -L<mesa armhf install>/usr/lib -lEGL -lGLESv2 -o sgx_quad544
 * Run with EGL_PLATFORM=surfaceless (or the default display):
 *   sgx_quad544 256 draws
 */

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* EGL_PLATFORM_SURFACELESS_MESA: the surfaceless platform's enum value
 * (EGL/eglext.h's EGL_PLATFORM_SURFACELESS_MESA). */
#define PROBE_EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#define PROBE_QUADS_DEFAULT 64u
#define PROBE_QUADS_MAX 4096u
#define PROBE_TARGET_W_DEFAULT 800u
#define PROBE_TARGET_H_DEFAULT 600u
#define PROBE_TARGET_PX_MAX 2048u
#define PROBE_FRAMES_DEFAULT 1u
#define PROBE_FRAMES_MAX 16u
#define PROBE_DRAWS_MAX_EXPECTED 128u /* SGX544_TA_DRAWS_MAX (sgx_frame544.h) */
#define PROBE_VERTICES_PER_QUAD 4u
#define PROBE_INDICES_PER_QUAD 6u
#define PROBE_VERTEX_FLOATS 7u /* x, y, z, r, g, b, a */
#define PROBE_INDEX_BYTES 2u
#define PROBE_VERTEX_Z 0.0f
#define PROBE_COLOUR_R 1.0f
#define PROBE_COLOUR_G 0.0f
#define PROBE_COLOUR_B 0.0f
#define PROBE_COLOUR_A 1.0f
#define PROBE_CLEAR_R 0.0f
#define PROBE_CLEAR_G 0.0f
#define PROBE_CLEAR_B 1.0f
#define PROBE_CLEAR_A 1.0f
#define PROBE_PIXEL_TOL 2
#define PROBE_WANT_RED_R 255
#define PROBE_WANT_RED_G 0
#define PROBE_WANT_RED_B 0
#define PROBE_GL_CONTEXT_LOST 0x0507 /* GL_CONTEXT_LOST (robustness) */
#define PROBE_MS_PER_SEC 1000.0

static const char vs_src[] =
   "attribute vec3 a_pos;\n"
   "attribute vec4 a_col;\n"
   "varying vec4 v_col;\n"
   "void main() { gl_Position = vec4(a_pos, 1.0); v_col = a_col; }\n";
static const char fs_src[] =
   "precision mediump float;\n"
   "varying vec4 v_col;\n"
   "void main() { gl_FragColor = v_col; }\n";

static GLuint
compile_shader(GLenum type, const char *src)
{
   GLuint s = glCreateShader(type);
   GLint ok = 0;

   glShaderSource(s, 1, &src, NULL);
   glCompileShader(s);
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      char log[512];

      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      fprintf(stderr, "sgx_quad544: shader compile failed: %s\n", log);
      glDeleteShader(s);
      return 0;
   }
   return s;
}

static GLuint
make_program(void)
{
   GLuint vs = compile_shader(GL_VERTEX_SHADER, vs_src);
   GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fs_src);
   GLuint p;
   GLint ok = 0;

   if (!vs || !fs)
      return 0;
   p = glCreateProgram();
   glAttachShader(p, vs);
   glAttachShader(p, fs);
   glBindAttribLocation(p, 0, "a_pos");
   glBindAttribLocation(p, 1, "a_col");
   glLinkProgram(p);
   glGetProgramiv(p, GL_LINK_STATUS, &ok);
   glDeleteShader(vs);
   glDeleteShader(fs);
   if (!ok) {
      char log[512];

      glGetProgramInfoLog(p, sizeof(log), NULL, log);
      fprintf(stderr, "sgx_quad544: program link failed: %s\n", log);
      glDeleteProgram(p);
      return 0;
   }
   return p;
}

static double
now_ms(void)
{
   struct timespec t;

   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * PROBE_MS_PER_SEC + t.tv_nsec / 1e6;
}

/* Read one pixel and say whether it is the quads' red. */
static int
read_red(GLint x, GLint y, unsigned char px[4])
{
   int ok = 1;

   glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
   if (abs((int)px[0] - PROBE_WANT_RED_R) > PROBE_PIXEL_TOL ||
       abs((int)px[1] - PROBE_WANT_RED_G) > PROBE_PIXEL_TOL ||
       abs((int)px[2] - PROBE_WANT_RED_B) > PROBE_PIXEL_TOL)
      ok = 0;
   return ok;
}

int
main(int argc, char **argv)
{
   unsigned quads = PROBE_QUADS_DEFAULT, w = PROBE_TARGET_W_DEFAULT,
            h = PROBE_TARGET_H_DEFAULT, frames = PROBE_FRAMES_DEFAULT;
   int single = 0;
   const char *mode_name = "draws";
   unsigned cols, rows, nv, ni, i;
   float *verts;
   uint16_t *idx;
   EGLDisplay dpy;
   EGLConfig cfg;
   EGLint nc = 0;
   EGLint major = 0, minor = 0;
   EGLSurface surf;
   EGLContext ctx;
   GLuint prog, vbo, ibo;
   GLint pos_loc, col_loc;
   GLenum (*get_reset_status)(void);
   PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display;
   int failed = 0;

   for (int a = 1; a < argc; a++) {
      const char *s = argv[a];

      if (!strcmp(s, "draws")) {
         single = 0;
      } else if (!strcmp(s, "single")) {
         single = 1;
         mode_name = "single";
      } else if (!strncmp(s, "size=", 5)) {
         unsigned tw = 0, th = 0;

         if (sscanf(s + 5, "%ux%u", &tw, &th) != 2 || !tw || !th ||
             tw > PROBE_TARGET_PX_MAX || th > PROBE_TARGET_PX_MAX) {
            fprintf(stderr, "sgx_quad544: bad size '%s'\n", s + 5);
            return 2;
         }
         w = tw;
         h = th;
      } else if (!strncmp(s, "frames=", 7)) {
         int f = atoi(s + 7);

         if (f < 1 || f > (int)PROBE_FRAMES_MAX) {
            fprintf(stderr, "sgx_quad544: bad frames '%s'\n", s + 7);
            return 2;
         }
         frames = (unsigned)f;
      } else if (s[0] >= '0' && s[0] <= '9') {
         long q = atol(s);

         if (q < 1 || q > (long)PROBE_QUADS_MAX) {
            fprintf(stderr, "sgx_quad544: quads %ld out of 1..%u\n", q,
                    PROBE_QUADS_MAX);
            return 2;
         }
         quads = (unsigned)q;
      } else {
         fprintf(stderr,
                 "sgx_quad544: usage: sgx_quad544 [quads] [draws|single] "
                 "[size=WxH] [frames=F]\n");
         return 2;
      }
   }

   /* A grid of quads whose cells cover the whole target. */
   cols = (unsigned)ceil(sqrt((double)quads));
   rows = (quads + cols - 1) / cols;
   nv = quads * PROBE_VERTICES_PER_QUAD;
   ni = quads * PROBE_INDICES_PER_QUAD;
   verts = calloc((size_t)nv * PROBE_VERTEX_FLOATS, sizeof(*verts));
   idx = calloc(ni, sizeof(*idx));
   if (!verts || !idx) {
      fprintf(stderr, "sgx_quad544: out of memory\n");
      return 2;
   }
   for (i = 0; i < quads; i++) {
      unsigned col = i % cols, row = i / cols;
      float x0 = -1.0f + 2.0f * (float)col / (float)cols;
      float x1 = -1.0f + 2.0f * (float)(col + 1) / (float)cols;
      float y0 = -1.0f + 2.0f * (float)row / (float)rows;
      float y1 = -1.0f + 2.0f * (float)(row + 1) / (float)rows;
      const float xy[PROBE_VERTICES_PER_QUAD][2] = {
         {x0, y0}, {x1, y0}, {x0, y1}, {x1, y1},
      };
      unsigned v;

      for (v = 0; v < PROBE_VERTICES_PER_QUAD; v++) {
         float *p = verts + ((size_t)i * PROBE_VERTICES_PER_QUAD + v) *
                              PROBE_VERTEX_FLOATS;

         p[0] = xy[v][0];
         p[1] = xy[v][1];
         p[2] = PROBE_VERTEX_Z;
         p[3] = PROBE_COLOUR_R;
         p[4] = PROBE_COLOUR_G;
         p[5] = PROBE_COLOUR_B;
         p[6] = PROBE_COLOUR_A;
      }
      {
         uint16_t *q = idx + (size_t)i * PROBE_INDICES_PER_QUAD;
         uint16_t b = (uint16_t)(i * PROBE_VERTICES_PER_QUAD);

         q[0] = b; q[1] = (uint16_t)(b + 1); q[2] = (uint16_t)(b + 2);
         q[3] = (uint16_t)(b + 2); q[4] = (uint16_t)(b + 1);
         q[5] = (uint16_t)(b + 3);
      }
   }

   get_platform_display = (PFNEGLGETPLATFORMDISPLAYEXTPROC)
      eglGetProcAddress("eglGetPlatformDisplayEXT");
   dpy = get_platform_display ?
         get_platform_display(PROBE_EGL_PLATFORM_SURFACELESS_MESA,
                              EGL_DEFAULT_DISPLAY, NULL) :
         eglGetDisplay(EGL_DEFAULT_DISPLAY);
   if (!dpy || !eglInitialize(dpy, &major, &minor)) {
      fprintf(stderr, "sgx_quad544: no EGL display\n");
      return 2;
   }
   {
      static const EGLint cattr[] = {
         EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
         EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
         EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
         EGL_ALPHA_SIZE, 8, EGL_NONE,
      };
      EGLint sattr[5] = {EGL_WIDTH, (EGLint)w, EGL_HEIGHT, (EGLint)h,
                         EGL_NONE};
      static const EGLint xattr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};

      if (!eglChooseConfig(dpy, cattr, &cfg, 1, &nc) || !nc) {
         fprintf(stderr, "sgx_quad544: no EGL config\n");
         return 2;
      }
      eglBindAPI(EGL_OPENGL_ES_API);
      surf = eglCreatePbufferSurface(dpy, cfg, sattr);
      ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xattr);
      if (!surf || !ctx || !eglMakeCurrent(dpy, surf, surf, ctx)) {
         fprintf(stderr, "sgx_quad544: no context\n");
         return 2;
      }
   }
   get_reset_status = (GLenum (*)(void))
      eglGetProcAddress("glGetGraphicsResetStatusEXT");

   glDisable(GL_DITHER);
   glDisable(GL_DEPTH_TEST);
   glDisable(GL_CULL_FACE);
   glViewport(0, 0, (GLsizei)w, (GLsizei)h);
   prog = make_program();
   if (!prog) {
      fprintf(stderr, "sgx_quad544: no program\n");
      return 2;
   }
   glUseProgram(prog);
   pos_loc = glGetAttribLocation(prog, "a_pos");
   col_loc = glGetAttribLocation(prog, "a_col");
   glGenBuffers(1, &vbo);
   glBindBuffer(GL_ARRAY_BUFFER, vbo);
   glBufferData(GL_ARRAY_BUFFER,
                (GLsizeiptr)((size_t)nv * PROBE_VERTEX_FLOATS * sizeof(float)),
                verts, GL_STATIC_DRAW);
   glGenBuffers(1, &ibo);
   glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
   glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                (GLsizeiptr)((size_t)ni * PROBE_INDEX_BYTES), idx,
                GL_STATIC_DRAW);
   if (pos_loc >= 0) {
      glEnableVertexAttribArray((GLuint)pos_loc);
      glVertexAttribPointer((GLuint)pos_loc, 3, GL_FLOAT, GL_FALSE,
                            PROBE_VERTEX_FLOATS * sizeof(float), (void *)0);
   }
   if (col_loc >= 0) {
      glEnableVertexAttribArray((GLuint)col_loc);
      glVertexAttribPointer((GLuint)col_loc, 4, GL_FLOAT, GL_FALSE,
                            PROBE_VERTEX_FLOATS * sizeof(float),
                            (void *)(3 * sizeof(float)));
   }
   glClearColor(PROBE_CLEAR_R, PROBE_CLEAR_G, PROBE_CLEAR_B, PROBE_CLEAR_A);
   printf("sgx_quad544: quads=%u mode=%s size=%ux%u frames=%u draws_max=%u\n",
          quads, mode_name, w, h, frames, PROBE_DRAWS_MAX_EXPECTED);
   for (unsigned f = 0; f < frames; f++) {
      double t0, t1;
      GLenum err, reset = GL_NO_ERROR;
      unsigned char centre[4] = {0, 0, 0, 0}, first[4] = {0, 0, 0, 0},
                    last[4] = {0, 0, 0, 0};
      int first_red, centre_red, last_red;
      GLint fx = (GLint)((w / cols) / 2), fy = (GLint)((h / rows) / 2);
      GLint lx = (GLint)(w - (w / cols) / 2 - 1),
           ly = (GLint)(h - (h / rows) / 2 - 1);

      while (glGetError() != GL_NO_ERROR)
         ;
      t0 = now_ms();
      glClear(GL_COLOR_BUFFER_BIT);
      if (single) {
         glDrawElements(GL_TRIANGLES, (GLsizei)ni, GL_UNSIGNED_SHORT,
                        (void *)0);
      } else {
         for (i = 0; i < quads; i++)
            glDrawElements(GL_TRIANGLES, (GLsizei)PROBE_INDICES_PER_QUAD,
                           GL_UNSIGNED_SHORT,
                           (void *)((size_t)i * PROBE_INDICES_PER_QUAD *
                                    PROBE_INDEX_BYTES));
      }
      glFinish();
      t1 = now_ms();
      err = glGetError();
      if (get_reset_status)
         reset = get_reset_status();
      if (fx < 0) fx = 0;
      if (fy < 0) fy = 0;
      if (lx < 0) lx = 0;
      if (ly < 0) ly = 0;
      first_red = read_red(fx, fy, first);
      centre_red = read_red((GLint)w / 2, (GLint)h / 2, centre);
      last_red = read_red(lx, ly, last);
      printf("sgx_quad544: frame %u: %.2f ms, glGetError %#x, reset %#x, "
             "first %u,%u,%u,%u %s, centre %u,%u,%u,%u %s, "
             "last %u,%u,%u,%u %s\n",
             f, t1 - t0, err, reset, first[0], first[1], first[2], first[3],
             first_red ? "red" : "not-red", centre[0], centre[1], centre[2],
             centre[3], centre_red ? "red" : "not-red", last[0], last[1],
             last[2], last[3], last_red ? "red" : "not-red");
      if (err != GL_NO_ERROR || reset != GL_NO_ERROR || !first_red ||
          !centre_red)
         failed = 1;
      if (err == PROBE_GL_CONTEXT_LOST || reset != GL_NO_ERROR)
         break;
   }
   printf("sgx_quad544: %s\n", failed ? "FAIL" : "PASS");
   glDeleteBuffers(1, &ibo);
   glDeleteBuffers(1, &vbo);
   glDeleteProgram(prog);
   free(idx);
   free(verts);
   eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
   eglDestroyContext(dpy, ctx);
   eglDestroySurface(dpy, surf);
   eglTerminate(dpy);
   return failed;
}
