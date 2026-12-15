/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * sgx_tri544: the SGX544's first Mesa triangle (docs/porting/cores/
 * sgx544-mesa-plan.md, M2). Clears a 64x64 RGBA texture (stored BGRA8888)
 * to blue through an FBO, draws one red triangle (8,8) (60,8) (8,60) with
 * a constant-colour program, reads the pixels back and counts them.
 *
 * The SGX544's draws have no viewport transform yet, so the vertex shader
 * passes window pixels through as gl_Position (w 1). z is 0.5, the depth of
 * the hardware's own working draw of this triangle (the blit's j1, vz
 * 0.5); z=<f> sets another (1.0, the far plane, drew 1404 pixels in
 * sgx544-a31.md round 21). w1 takes w from the program, a literal 1.0, as
 * the blit's vertex task does, instead of the attribute. By default the
 * draw is glDrawElements with the indices 1, 0, 2, the order the
 * hardware's own run drew this triangle in (sgx544-a31.md, round 14);
 * "arrays" draws 0, 1, 2 with glDrawArrays instead (the other winding).
 *
 *   sgx_tri544 [arrays] [z=<f>] [w1]
 *
 * Prints the pixels that differ from the clear colour, the ones of the
 * triangle's colour, and their box, then each row whose run differs from
 * the expected one. Exit 0 when 1326 pixels (51 * 52 / 2 under the fill
 * rule) differ and all of them are red; the box should be (8,8)-(58,58) (rows counted from the top
 * of the target's memory: (8,5)-(58,55) would be the same triangle read
 * upside down).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#define SIZE_PX        64
#define WANT_PIXELS    1326
#define WANT_BOX_LO    8
#define WANT_BOX_HI    58
/* row y's expected run: x from WANT_BOX_LO to WANT_ROW_SUM - y */
#define WANT_ROW_SUM   (WANT_BOX_LO + WANT_BOX_HI)
#define ROWS_SHOWN_MAX 16
#define DEFAULT_Z      0.5f

static const char vs_src[] =
   "attribute vec4 a_pos;\n"
   "void main() { gl_Position = a_pos; }\n";
static const char vs_w1_src[] =
   "attribute vec4 a_pos;\n"
   "void main() { gl_Position = vec4(a_pos.xyz, 1.0); }\n";
static const char fs_src[] =
   "precision mediump float;\n"
   "void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }\n";

/* x, y (pixels), z (set from z=), w */
static GLfloat verts[3][4] = {
   {8.0f, 8.0f, DEFAULT_Z, 1.0f},
   {60.0f, 8.0f, DEFAULT_Z, 1.0f},
   {8.0f, 60.0f, DEFAULT_Z, 1.0f},
};
static const GLushort indices[3] = {1, 0, 2};

static GLuint
shader(GLenum type, const char *src)
{
   GLuint s = glCreateShader(type);
   GLint ok = 0;
   char log[512];

   glShaderSource(s, 1, &src, NULL);
   glCompileShader(s);
   glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      glGetShaderInfoLog(s, sizeof(log), NULL, log);
      fprintf(stderr, "sgx_tri544: shader: %s\n", log);
      exit(2);
   }
   return s;
}

int
main(int argc, char **argv)
{
   int arrays = 0, w1 = 0, shown = 0;
   float z = DEFAULT_Z;
   EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
   static const EGLint cattr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
                                  EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                  EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
   static const EGLint sattr[] = {EGL_WIDTH, SIZE_PX, EGL_HEIGHT, SIZE_PX, EGL_NONE};
   static const EGLint xattr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
   static unsigned char px[SIZE_PX * SIZE_PX * 4];
   unsigned differ = 0, red = 0, x0 = SIZE_PX, y0 = SIZE_PX, x1 = 0, y1 = 0;
   EGLConfig cfg;
   EGLSurface surf;
   EGLContext ctx;
   EGLint n = 0;
   GLuint tex, fbo, prog;

   for (int i = 1; i < argc; i++) {
      if (!strcmp(argv[i], "arrays"))
         arrays = 1;
      else if (!strcmp(argv[i], "w1"))
         w1 = 1;
      else if (!strncmp(argv[i], "z=", 2))
         z = strtof(argv[i] + 2, NULL);
      else {
         fprintf(stderr, "usage: sgx_tri544 [arrays] [z=<f>] [w1]\n");
         return 2;
      }
   }
   for (unsigned v = 0; v < 3; v++)
      verts[v][2] = z;

   if (!eglInitialize(dpy, NULL, NULL) || !eglChooseConfig(dpy, cattr, &cfg, 1, &n) || !n) {
      fprintf(stderr, "sgx_tri544: no EGL config\n");
      return 2;
   }
   eglBindAPI(EGL_OPENGL_ES_API);
   surf = eglCreatePbufferSurface(dpy, cfg, sattr);
   ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, xattr);
   if (!surf || !ctx || !eglMakeCurrent(dpy, surf, surf, ctx)) {
      fprintf(stderr, "sgx_tri544: no context\n");
      return 2;
   }

   glGenTextures(1, &tex);
   glBindTexture(GL_TEXTURE_2D, tex);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIZE_PX, SIZE_PX, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   glGenFramebuffers(1, &fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      fprintf(stderr, "sgx_tri544: the FBO is incomplete\n");
      return 2;
   }

   prog = glCreateProgram();
   glAttachShader(prog, shader(GL_VERTEX_SHADER, w1 ? vs_w1_src : vs_src));
   glAttachShader(prog, shader(GL_FRAGMENT_SHADER, fs_src));
   glBindAttribLocation(prog, 0, "a_pos");
   glLinkProgram(prog);
   glUseProgram(prog);

   glViewport(0, 0, SIZE_PX, SIZE_PX);
   glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
   glClear(GL_COLOR_BUFFER_BIT);
   glEnableVertexAttribArray(0);
   glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, verts);
   if (arrays)
      glDrawArrays(GL_TRIANGLES, 0, 3);
   else
      glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, indices);
   glReadPixels(0, 0, SIZE_PX, SIZE_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);

   for (unsigned y = 0; y < SIZE_PX; y++) {
      for (unsigned x = 0; x < SIZE_PX; x++) {
         const unsigned char *p = px + 4 * (y * SIZE_PX + x);

         if (p[0] == 0 && p[1] == 0 && p[2] == 255 && p[3] == 255)
            continue; /* the clear */
         differ++;
         red += p[0] == 255 && p[1] == 0 && p[2] == 0 && p[3] == 255;
         x0 = x < x0 ? x : x0, y0 = y < y0 ? y : y0;
         x1 = x > x1 ? x : x1, y1 = y > y1 ? y : y1;
      }
   }
   printf("sgx_tri544 (%s, z %g%s): %u pixels differ from the clear, %u red, box (%u,%u)-(%u,%u); "
          "pixel (0,0) %02x%02x%02x%02x, (16,16) %02x%02x%02x%02x; glGetError %#x\n",
          arrays ? "glDrawArrays 0 1 2" : "glDrawElements 1 0 2", z,
          w1 ? ", w 1.0 in the program" : "", differ, red, x0, y0, x1, y1,
          px[0], px[1], px[2], px[3], px[4 * (16 * SIZE_PX + 16)],
          px[4 * (16 * SIZE_PX + 16) + 1], px[4 * (16 * SIZE_PX + 16) + 2],
          px[4 * (16 * SIZE_PX + 16) + 3], glGetError());
   /* the rows whose run of differing pixels isn't the expected one */
   for (unsigned y = 0; y < SIZE_PX && shown < ROWS_SHOWN_MAX; y++) {
      int lo = -1, hi = -1, n_row = 0;
      int want_lo = y >= WANT_BOX_LO && y <= WANT_BOX_HI ? WANT_BOX_LO : -1;
      int want_hi = want_lo < 0 ? -1 : WANT_ROW_SUM - (int)y;

      for (unsigned x = 0; x < SIZE_PX; x++) {
         const unsigned char *p = px + 4 * (y * SIZE_PX + x);

         if (p[0] == 0 && p[1] == 0 && p[2] == 255 && p[3] == 255)
            continue;
         lo = lo < 0 ? (int)x : lo;
         hi = (int)x;
         n_row++;
      }
      if (lo == want_lo && hi == want_hi && n_row == hi - lo + 1)
         continue;
      printf("  row %u: %d differ, x %d-%d (expected %d-%d)\n", y, n_row, lo, hi, want_lo,
             want_hi);
      shown++;
   }
   if (differ == WANT_PIXELS && (x0 != WANT_BOX_LO || x1 != WANT_BOX_HI ||
                                 y0 != WANT_BOX_LO || y1 != WANT_BOX_HI))
      printf("sgx_tri544: the count is right, the box (%u,%u)-(%u,%u) not\n", WANT_BOX_LO,
             WANT_BOX_LO, WANT_BOX_HI, WANT_BOX_HI);
   return differ == WANT_PIXELS && red == WANT_PIXELS ? 0 : 1;
}
