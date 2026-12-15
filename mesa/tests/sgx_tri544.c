/*
 * Copyright © 2026 Joseph Telaak
 * SPDX-License-Identifier: MIT
 */

/*
 * sgx_tri544: the SGX544's first Mesa triangle (docs/porting/cores/
 * sgx544-mesa-plan.md, M2). Clears a 64x64 RGBA texture through an FBO,
 * draws one flat triangle (8,8) (60,8) (8,60) with a constant-colour
 * program, reads the pixels back and counts them.
 *
 * The SGX544's draws have no viewport transform yet, so the vertex shader
 * passes window pixels through as gl_Position (w 1). By default the draw
 * is glDrawElements with the indices 1, 0, 2, the order the hardware's
 * own run drew this triangle in (sgx544-a31.md, round 14); "arrays" draws
 * 0, 1, 2 with glDrawArrays instead (the other winding).
 *
 *   sgx_tri544 [arrays]
 *
 * Prints the pixels that differ from the clear colour, the ones of the
 * triangle's colour, and their box. Exit 0 when 1326 pixels (51 * 52 / 2
 * under the fill rule) differ; the box should be (8,8)-(58,58) (rows
 * counted from the top of the target's memory: (8,5)-(58,55) would be the
 * same triangle read upside down).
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

static const char vs_src[] =
   "attribute vec4 a_pos;\n"
   "void main() { gl_Position = a_pos; }\n";
static const char fs_src[] =
   "precision mediump float;\n"
   "void main() { gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0); }\n";

/* x, y (pixels), z, w */
static const GLfloat verts[3][4] = {
   {8.0f, 8.0f, 1.0f, 1.0f},
   {60.0f, 8.0f, 1.0f, 1.0f},
   {8.0f, 60.0f, 1.0f, 1.0f},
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
   int arrays = argc > 1 && !strcmp(argv[1], "arrays");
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
   glAttachShader(prog, shader(GL_VERTEX_SHADER, vs_src));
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
   printf("sgx_tri544 (%s): %u pixels differ from the clear, %u red, box (%u,%u)-(%u,%u); "
          "pixel (0,0) %02x%02x%02x%02x, (16,16) %02x%02x%02x%02x; glGetError %#x\n",
          arrays ? "glDrawArrays 0 1 2" : "glDrawElements 1 0 2", differ, red, x0, y0, x1, y1,
          px[0], px[1], px[2], px[3], px[4 * (16 * SIZE_PX + 16)],
          px[4 * (16 * SIZE_PX + 16) + 1], px[4 * (16 * SIZE_PX + 16) + 2],
          px[4 * (16 * SIZE_PX + 16) + 3], glGetError());
   if (differ == WANT_PIXELS && (x0 != WANT_BOX_LO || x1 != WANT_BOX_HI ||
                                 y0 != WANT_BOX_LO || y1 != WANT_BOX_HI))
      printf("sgx_tri544: the count is right, the box (%u,%u)-(%u,%u) not\n", WANT_BOX_LO,
             WANT_BOX_LO, WANT_BOX_HI, WANT_BOX_HI);
   return differ == WANT_PIXELS ? 0 : 1;
}
