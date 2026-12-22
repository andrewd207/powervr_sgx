/*
 * Copyright © 2026 Andrew Haines
 * SPDX-License-Identifier: MIT
 */

/*
 * sgx_seam544: the NPOT REPEAT seam on the SGX544 (sgx544-a31.md "A repeated NPOT texture does not
 * wrap its last tap"): which texels a LINEAR read takes beside a wrap, and what the driver's
 * padding fill (SGX_NPOT_PAD) changes. A surfaceless EGL context, desktop OpenGL 2.1, one case a run:
 *
 *   probe   for each of 17x13, 63x57, 64x57 (one axis a power of two) and 100x75, without mipmaps and
 *           with them (LINEAR_MIPMAP_NEAREST), three reads: plain (texture2D at the varying: the
 *           PDS's sample), dep (at the varying plus a uniform: the program's smp) and bias (a
 *           uniform bias: smp); each with REPEAT, CLAMP_TO_EDGE and MIRRORED_REPEAT; magnified
 *           ("mag"), minified at level 0 ("min", no mipmaps) or at levels 1 and 2 ("l1", "l2"); along
 *           s and along t. Every pixel of the 64 x 64 target is a read near or across a wrap (the
 *           rows are a fraction of a texel apart), against GL's filter worked out here.
 *   cost    the time of a frame that uploads a 1500 x 1000 NPOT image with REPEAT and draws with it
 *           ("upload"), that uploads its column 0 alone ("col0"), and that fills 1024 x 1024 with it
 *           ("fill"): what SGX_NPOT_PAD=1 costs against 0. Never fails.
 *
 * The probe's texels: R holds a code of the column, G of the row, B the level (LEVEL_STEP each),
 * A 255. Column 0's code is CODE_FIRST, the last column's CODE_LAST, the others a ramp between. With
 * SGX_NPOT_PAD=2 the driver marks the padding (sgx_tex544.h SGX544_PAD_MARK_*): R and B by the
 * padding column, G by the padding row, A 0. Each wrong pixel is matched against the texel pairs a
 * sampler might have taken, and named by them:
 *   WRAPS        (in a name with another) one tap the right one
 *   LAST-AGAIN   past the last texel's centre, the last texel with itself (or clamped to it: the two
 *                give the same value)
 *   FIRST-AGAIN  before the first texel's centre, the first texel with itself
 *   PAD-NEXT     the first padding column (row): the tap past the last texel is not wrapped and
 *                reads the padding. SGX_NPOT_PAD=1 puts column 0 there, so this is what it fixes
 *   PAD-END      the last padding column (row): the tap before the first texel wraps at the padded size
 *   PAD-MID      another padding column (row)
 *   OTHER        none of them
 * With SGX_NPOT_PAD=0 the padding holds the last texel, so LAST-AGAIN and PAD-NEXT look the same (both
 * names are given); with 1 the first padding column holds the first texel. Run it with 2 to tell
 * them apart, then with 1 to see the fix: every REPEAT line 0 wrong; CLAMP and MIRROR lines must stay
 * 0 wrong (a clamped or mirrored tap that read the first padding column would now be wrong).
 *
 * Prints a SIZE line a texture, a SUMMARY a wrap, the RESULT line, then a line a draw (a run on the tablet
 * keeps the first 80 lines); exit 0 when every read is right.
 *
 * Build (armhf, musl, against an -Dopengl=true Mesa):
 *   zig cc -target arm-linux-musleabihf -mcpu=cortex_a8 -O2 \
 *     -I<mesa armhf install>/usr/include mesa/tests/sgx_seam544.c \
 *     -L<mesa armhf install>/usr/lib -lEGL -lm -o sgx_seam544
 * Run with EGL_PLATFORM=surfaceless:
 *   SGX_NPOT_PAD=0|1|2 sgx_seam544 probe|cost
 * Since the program filters such axes itself (SGX_NPOT_WRAP, default on) every line must be 0 wrong;
 * SGX_NPOT_WRAP=0 shows the sampler's fault again, and SGX_NPOT_CHAIN=0 the old mipmap layout.
 */

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SM_EGL_PLATFORM_SURFACELESS 0x31DD /* EGL_PLATFORM_SURFACELESS_MESA */
#define SM_PX           64u                /* the target's side */
#define SM_CHANNELS     4u
#define SM_FULL         255
/* the texel codes: column 0, the last column, the ramp between, a level's blue */
#define CODE_FIRST      0
#define CODE_LAST       128
#define CODE_RAMP_LO    24
#define CODE_RAMP_HI    104
#define LEVEL_STEP      40
/* the driver's padding marks (sgx_tex544.h SGX544_PAD_MARK_*) and SGX_NPOT_PAD's modes */
#define MARK_NEXT       0xff
#define MARK_END        0xc0
#define MARK_MID        0xe0
#define MARK_ALPHA      0x00
#define PAD_ENV         "SGX_NPOT_PAD"
/* the driver's switches of the program's own filter (sgx544-a31.md "The program filters a repeated NPOT
 * axis itself") and of the chain's layout, printed for the log */
#define WRAP_ENV        "SGX_NPOT_WRAP"
#define CHAIN_ENV       "SGX_NPOT_CHAIN"
#define PAD_MODE_LAST   0
#define PAD_MODE_WRAP   1
#define PAD_MODE_MARK   2
/* how far from the worked-out value a channel may be (of 255): the sampler's weights are in 64ths of
 * codes at most CODE_LAST apart, and a pair matches within PAIR_TOL at a weight a 64th either way */
#define SM_TOL          3
#define PAIR_TOL        2
#define WEIGHT_STEPS    64
#define WEIGHT_SLACK    1
/* the reads' spans, in level-0 texels over the target's width, and the rows' drift (in texels of the
 * level read) from the top row to the bottom one */
#define SPAN_MAG        3.0f
#define LOD_MIN         0.75f /* min, l1: level 0 minified, or level 1 by NEAREST mip */
#define LOD_L2          1.75f
#define ROW_DRIFT       1.0f
#define LEVELS_MAX      8u
#define NAMES_MAX       8u    /* the distinct names of a draw's wrong pixels, counted */
#define NAME_CHARS      48u
#define EXAMPLE_CHARS   160u
#define LOG_CHARS       512u
/* cost */
#define COST_W          1500u
#define COST_H          1000u
#define COST_FILL_PX    1024u
#define COST_WARMUP     3u
#define COST_FRAMES     20u
#define US_PER_S        1e6
#define NS_PER_US       1e3

#define SM_FUNCS(X)                                                                            \
   X(const GLubyte *, glGetString, (GLenum))                                                   \
   X(GLenum, glGetError, (void))                                                               \
   X(void, glViewport, (GLint, GLint, GLsizei, GLsizei))                                       \
   X(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat))                                 \
   X(void, glClear, (GLbitfield))                                                              \
   X(void, glFinish, (void))                                                                   \
   X(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *))             \
   X(void, glPixelStorei, (GLenum, GLint))                                                     \
   X(void, glGenTextures, (GLsizei, GLuint *))                                                 \
   X(void, glDeleteTextures, (GLsizei, const GLuint *))                                        \
   X(void, glBindTexture, (GLenum, GLuint))                                                    \
   X(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum,       \
                          const void *))                                                       \
   X(void, glTexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum,    \
                             const void *))                                                    \
   X(void, glTexParameteri, (GLenum, GLenum, GLint))                                           \
   X(void, glGenFramebuffers, (GLsizei, GLuint *))                                             \
   X(void, glDeleteFramebuffers, (GLsizei, const GLuint *))                                    \
   X(void, glBindFramebuffer, (GLenum, GLuint))                                                \
   X(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))                    \
   X(GLenum, glCheckFramebufferStatus, (GLenum))                                               \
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
   X(void, glUniform2f, (GLint, GLfloat, GLfloat))                                             \
   X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))   \
   X(void, glEnableVertexAttribArray, (GLuint))                                                \
   X(void, glDrawArrays, (GLenum, GLint, GLsizei))

#define SM_DECL(ret, name, args) static ret(*p_##name) args;
SM_FUNCS(SM_DECL)

static int bad;     /* wrong reads and failed steps */
/* the probe's line a draw, printed after the RESULT line (a run keeps the first lines of the output) */
static FILE *detail;
static char *detail_buf;
static size_t detail_len;
static int pad_mode; /* SGX_NPOT_PAD as the driver reads it */

static void
load_funcs(void)
{
#define SM_LOAD(ret, name, args)                                                               \
   p_##name = (ret(*) args)eglGetProcAddress(#name);                                           \
   if (!p_##name) {                                                                            \
      fprintf(stderr, "no %s\n", #name);                                                       \
      exit(2);                                                                                 \
   }
   SM_FUNCS(SM_LOAD)
}

static int
context(void)
{
   PFNEGLGETPLATFORMDISPLAYEXTPROC gpd =
      (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
   EGLDisplay dpy = gpd ? gpd(SM_EGL_PLATFORM_SURFACELESS, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
   const EGLint cfg_attr[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                              EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                              EGL_NONE};
   const EGLint pb_attr[] = {EGL_WIDTH, SM_PX, EGL_HEIGHT, SM_PX, EGL_NONE};
   EGLConfig cfg;
   EGLint n = 0;

   if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API) ||
       !eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || !n) {
      fprintf(stderr, "no surfaceless config\n");
      return 0;
   }
   EGLSurface s = eglCreatePbufferSurface(dpy, cfg, pb_attr);
   EGLContext c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);

   if (s == EGL_NO_SURFACE || c == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, s, s, c)) {
      fprintf(stderr, "no GL context (0x%x)\n", eglGetError());
      return 0;
   }
   load_funcs();
   return 1;
}

static GLuint
shader(GLenum type, const char *src)
{
   GLuint s = p_glCreateShader(type);
   GLint ok = 0;
   char log[LOG_CHARS];

   p_glShaderSource(s, 1, &src, NULL);
   p_glCompileShader(s);
   p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
   if (!ok) {
      p_glGetShaderInfoLog(s, sizeof(log), NULL, log);
      printf("compile: %s\n", log);
      bad++;
   }
   return s;
}

/* ---- the reads ---- */

enum sm_kind { SM_PLAIN, SM_DEP, SM_BIAS, SM_KINDS };
static const char *const kind_names[SM_KINDS] = {"plain", "dep", "bias"};

/* uv = o + dx * x + dy * y over the target (x, y from 0 to 1) */
static const char *const sm_vs = "attribute vec2 pos;\n"
                                 "uniform vec2 o, dx, dy;\n"
                                 "varying vec2 uv;\n"
                                 "void main() { uv = o + dx * (pos.x * 0.5 + 0.5) + dy * (pos.y * 0.5 + 0.5);"
                                 " gl_Position = vec4(pos, 0.0, 1.0); }\n";
static const char *const sm_fs[SM_KINDS] = {
   "uniform sampler2D s;\nvarying vec2 uv;\n"
   "void main() { gl_FragColor = texture2D(s, uv); }\n",
   /* (shift is 0: a coordinate worked out in the program) */
   "uniform sampler2D s;\nuniform vec2 shift;\nvarying vec2 uv;\n"
   "void main() { gl_FragColor = texture2D(s, uv + shift); }\n",
   /* (bias is 0) */
   "uniform sampler2D s;\nuniform float bias;\nvarying vec2 uv;\n"
   "void main() { gl_FragColor = texture2D(s, uv, bias); }\n",
};

static GLuint
program(enum sm_kind k)
{
   GLuint p = p_glCreateProgram();
   GLint ok = 0;
   char log[LOG_CHARS];

   p_glAttachShader(p, shader(GL_VERTEX_SHADER, sm_vs));
   p_glAttachShader(p, shader(GL_FRAGMENT_SHADER, sm_fs[k]));
   p_glBindAttribLocation(p, 0, "pos");
   p_glLinkProgram(p);
   p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
   if (!ok) {
      p_glGetProgramInfoLog(p, sizeof(log), NULL, log);
      printf("link: %s\n", log);
      bad++;
   }
   return p;
}

static void
quad(void)
{
   static const float q[] = {-1, -1, 1, -1, -1, 1, 1, 1};

   p_glEnableVertexAttribArray(0);
   p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, q);
   p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* ---- the texels ---- */

static unsigned
level_size(unsigned n, unsigned l)
{
   return n >> l ? n >> l : 1u;
}

static unsigned
pot(unsigned n)
{
   unsigned p = 1;

   while (p < n)
      p *= 2;
   return p;
}

/* the code of column (row) i of n */
static int
code(unsigned i, unsigned n)
{
   if (i == 0)
      return CODE_FIRST;
   if (i == n - 1)
      return CODE_LAST;
   return CODE_RAMP_LO + (int)((i - 1) * (CODE_RAMP_HI - CODE_RAMP_LO) / (n > 3 ? n - 3 : 1));
}

static void
upload_levels(unsigned w, unsigned h, unsigned levels)
{
   unsigned char *t = malloc((size_t)w * h * SM_CHANNELS);

   for (unsigned l = 0; l < levels; l++) {
      const unsigned lw = level_size(w, l), lh = level_size(h, l);

      for (unsigned y = 0; y < lh; y++)
         for (unsigned x = 0; x < lw; x++) {
            unsigned char *c = t + ((size_t)y * lw + x) * SM_CHANNELS;

            c[0] = (unsigned char)code(x, lw);
            c[1] = (unsigned char)code(y, lh);
            c[2] = (unsigned char)(l * LEVEL_STEP);
            c[3] = SM_FULL;
         }
      p_glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
   }
   free(t);
}

/* ---- the reference and the names ---- */

/* the texel of tap index i (any integer) of an axis of n, as the wrap has it */
static int
wrap_index(GLenum wrap, int i, int n)
{
   if (wrap == GL_CLAMP_TO_EDGE)
      return i < 0 ? 0 : i >= n ? n - 1 : i;
   if (wrap == GL_MIRRORED_REPEAT) {
      int m = ((i % (2 * n)) + 2 * n) % (2 * n);

      return m < n ? m : 2 * n - 1 - m;
   }
   return ((i % n) + n) % n;
}

/* a texel a tap might have read: its axis code and alpha */
struct tap {
   const char *name;
   int code, alpha;
};

/* what padding column (row) i of n real ones padded to p holds on the axis, in this pad mode */
static struct tap
pad_tap(const char *name, unsigned i, unsigned n, unsigned p)
{
   struct tap t = {name, CODE_LAST, SM_FULL};

   if (pad_mode == PAD_MODE_MARK) {
      t.code = i == n ? MARK_NEXT : i == p - 1 ? MARK_END : MARK_MID;
      t.alpha = MARK_ALPHA;
   } else if (pad_mode == PAD_MODE_WRAP && i == n) {
      t.code = CODE_FIRST;
   }
   return t;
}

/* the 6-bit lerp of the sampler (sgx544-a31.md "NPOT linear filtering is a fixed-point lerp") */
static int
lerp6(int a, int b, int w)
{
   return (a * (WEIGHT_STEPS - w) + b * w + WEIGHT_STEPS / 2) / WEIGHT_STEPS;
}

/* the names of the pairs of taps that give what was read at weight w (64ths), joined by '|' */
static void
name_pair(const struct tap *first, unsigned nf, const struct tap *second, unsigned ns, int w, int got,
          int got_alpha, char *out)
{
   out[0] = 0;
   for (unsigned i = 0; i < nf; i++)
      for (unsigned j = 0; j < ns; j++) {
         int match = 0;

         /* (the right pair was judged already: wrong) */
         if (!strcmp(first[i].name, "WRAPS") && !strcmp(second[j].name, "WRAPS"))
            continue;
         for (int ww = w - WEIGHT_SLACK; ww <= w + WEIGHT_SLACK && !match; ww++) {
            const int k = ww < 0 ? 0 : ww > WEIGHT_STEPS ? WEIGHT_STEPS : ww;

            match = abs(lerp6(first[i].code, second[j].code, k) - got) <= PAIR_TOL &&
                    abs(lerp6(first[i].alpha, second[j].alpha, k) - got_alpha) <= PAIR_TOL;
         }
         if (!match)
            continue;
         /* the name of the pair is the name of its tap that is not the right one */
         const char *n = strcmp(first[i].name, "WRAPS") ? first[i].name : second[j].name;

         if (!strstr(out, n) && strlen(out) + strlen(n) + 2 < NAME_CHARS) {
            if (out[0])
               strcat(out, "|");
            strcat(out, n);
         }
      }
   if (!out[0])
      strcpy(out, "OTHER");
}

/* the counts of a draw's names */
struct names {
   char name[NAMES_MAX][NAME_CHARS];
   unsigned count[NAMES_MAX], n;
};

static void
names_add(struct names *ns, const char *name)
{
   for (unsigned i = 0; i < ns->n; i++)
      if (!strcmp(ns->name[i], name)) {
         ns->count[i]++;
         return;
      }
   if (ns->n < NAMES_MAX) {
      strcpy(ns->name[ns->n], name);
      ns->count[ns->n++] = 1;
   }
}

/* a wrap's totals over all its draws: wrong pixels by name, and by read kind */
static struct names totals[3];
static unsigned total_wrong[3][SM_KINDS], total_judged[3][SM_KINDS];

static unsigned
wrap_slot(GLenum wrap)
{
   return wrap == GL_REPEAT ? 0 : wrap == GL_CLAMP_TO_EDGE ? 1 : 2;
}

static const char *
wrap_name(GLenum wrap)
{
   return wrap == GL_REPEAT ? "repeat" : wrap == GL_CLAMP_TO_EDGE ? "clamp" : "mirror";
}

/* ---- the probe ---- */

struct read_case {
   const char *name;
   int mip;     /* 0: without mipmaps only, 1: with them only, -1: both */
   float lod;   /* < 0: magnified */
   unsigned level;
};

static const struct read_case read_cases[] = {
   {"mag", -1, -1.0f, 0},
   {"min", 0, LOD_MIN, 0},
   {"l1", 1, LOD_MIN, 1},
   {"l2", 1, LOD_L2, 2},
};

/* one draw: the axis (0 s, 1 t) of a w x h texture read as rc says, every pixel judged */
static void
probe_draw(GLuint prog, enum sm_kind kind, unsigned w, unsigned h, int mip, GLenum wrap,
           const struct read_case *rc, unsigned axis, unsigned char *px)
{
   const unsigned n0 = axis ? h : w, m0 = axis ? w : h;
   const unsigned l = rc->level, n = level_size(n0, l), m = level_size(m0, l), p = pot(n);
   /* level-0 texels over the width, as periods */
   const float texels = rc->lod < 0.0f ? SPAN_MAG : SM_PX * exp2f(rc->lod);
   const float span = texels / n0, from = 1.0f - span / 2.0f;
   const float drift = ROW_DRIFT / n, still = (m / 2 + 0.5f) / m;
   unsigned judged = 0, wrong = 0, right_side = 0, left_side = 0, inner = 0, other_level = 0;
   struct names ns = {0};
   char example[EXAMPLE_CHARS] = "";

   if (n < 2)
      return;
   p_glUniform2f(p_glGetUniformLocation(prog, "o"), axis ? still : from, axis ? from : still);
   p_glUniform2f(p_glGetUniformLocation(prog, "dx"), axis ? 0.0f : span, axis ? span : 0.0f);
   p_glUniform2f(p_glGetUniformLocation(prog, "dy"), axis ? 0.0f : drift, axis ? drift : 0.0f);
   p_glClear(GL_COLOR_BUFFER_BIT);
   quad();
   p_glReadPixels(0, 0, SM_PX, SM_PX, GL_RGBA, GL_UNSIGNED_BYTE, px);

   for (unsigned y = 0; y < SM_PX; y++)
      for (unsigned x = 0; x < SM_PX; x++) {
         const unsigned char *c = px + ((size_t)y * SM_PX + x) * SM_CHANNELS;
         const double u = from + span * (x + 0.5) / SM_PX + drift * (y + 0.5) / SM_PX;
         const double pos = u * n, pm = pos - floor(u) * n;
         const int k = (int)floor(pos - 0.5);
         const double frac = pos - 0.5 - k;
         const int w6 = (int)floor(frac * WEIGHT_STEPS);
         const int a = code(wrap_index(wrap, k, n), n), b = code(wrap_index(wrap, k + 1, n), n);
         const int want = lerp6(a, b, w6), got = c[axis], got_alpha = c[3];
         const int side = pm >= n - 0.5 ? 1 : pm < 0.5 ? -1 : 0;

         judged++;
         if (got_alpha == SM_FULL && abs(c[2] - (int)(l * LEVEL_STEP)) > SM_TOL)
            other_level++;
         if (abs(got - want) <= SM_TOL && got_alpha == SM_FULL)
            continue;
         wrong++;
         right_side += side > 0;
         left_side += side < 0;
         inner += side == 0;

         /* the pairs a sampler might have read */
         struct tap first[6], second[7];
         unsigned nf = 0, nsec = 0;
         char name[NAME_CHARS];

         first[nf++] = (struct tap){"WRAPS", a, SM_FULL};
         second[nsec++] = (struct tap){"WRAPS", b, SM_FULL};
         if (side > 0) {
            second[nsec++] = (struct tap){"LAST-AGAIN", CODE_LAST, SM_FULL};
         } else if (side < 0) {
            first[nf++] = (struct tap){"FIRST-AGAIN", CODE_FIRST, SM_FULL};
         }
         if (p > n) {
            const struct tap pn = pad_tap("PAD-NEXT", n, n, p), pe = pad_tap("PAD-END", p - 1, n, p);
            const struct tap pmid = pad_tap("PAD-MID", n + 1, n, p);

            second[nsec++] = pn;
            first[nf++] = pe;
            if (p - 1 > n) {
               second[nsec++] = pe;
               first[nf++] = pn;
            }
            if (p - 1 > n + 1) {
               second[nsec++] = pmid;
               first[nf++] = pmid;
            }
         }
         name_pair(first, nf, second, nsec, w6, got, got_alpha, name);
         names_add(&ns, name);
         names_add(&totals[wrap_slot(wrap)], name);
         if (!example[0])
            snprintf(example, sizeof(example), "px (%u,%u) at texel %.3f: %d a %d for %d (taps %d,%d w %d/64)",
                     x, y, pm, got, got_alpha, want, wrap_index(wrap, k, n), wrap_index(wrap, k + 1, n), w6);
      }

   total_wrong[wrap_slot(wrap)][kind] += wrong;
   total_judged[wrap_slot(wrap)][kind] += judged;
   bad += wrong != 0;
   fprintf(detail, "seam %ux%u %s %s %s %s %c (level %ux%u, padded %u): %u of %u wrong", w, h, mip ? "mip" : "nomip",
          kind_names[kind], wrap_name(wrap), rc->name, axis ? 't' : 's', axis ? m : n, axis ? n : m, p, wrong,
          judged);
   if (wrong) {
      fprintf(detail, " (past the last centre %u, before the first %u, elsewhere %u)", right_side, left_side, inner);
      for (unsigned i = 0; i < ns.n; i++)
         fprintf(detail, " %s x%u", ns.name[i], ns.count[i]);
      fprintf(detail, "; e.g. %s", example);
   }
   if (other_level)
      fprintf(detail, " [%u read another level]", other_level);
   fprintf(detail, "\n");
}

static int
case_probe(void)
{
   static const struct {
      unsigned w, h;
   } sizes[] = {{17, 13}, {63, 57}, {64, 57}, {100, 75}};
   static const GLenum wraps[] = {GL_REPEAT, GL_CLAMP_TO_EDGE, GL_MIRRORED_REPEAT};
   unsigned char *px = malloc(SM_PX * SM_PX * SM_CHANNELS);
   GLuint prog[SM_KINDS], tex;

   for (unsigned k = 0; k < SM_KINDS; k++) {
      prog[k] = program(k);
      p_glUseProgram(prog[k]);
      p_glUniform1i(p_glGetUniformLocation(prog[k], "s"), 0);
      if (k == SM_DEP)
         p_glUniform2f(p_glGetUniformLocation(prog[k], "shift"), 0.0f, 0.0f);
      if (k == SM_BIAS)
         p_glUniform1f(p_glGetUniformLocation(prog[k], "bias"), 0.0f);
   }
   p_glViewport(0, 0, SM_PX, SM_PX);
   p_glClearColor(0, 0, 0, 0);
   for (unsigned si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++)
      for (int mip = 0; mip <= 1; mip++) {
         const unsigned w = sizes[si].w, h = sizes[si].h;
         unsigned levels = 1, before[3][SM_KINDS];

         memcpy(before, total_wrong, sizeof(before));
         while (mip && (level_size(w, levels - 1) > 1 || level_size(h, levels - 1) > 1) && levels < LEVELS_MAX)
            levels++;
         p_glGenTextures(1, &tex);
         p_glBindTexture(GL_TEXTURE_2D, tex);
         upload_levels(w, h, levels);
         p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
         p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mip ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR);
         p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
         for (unsigned wi = 0; wi < sizeof(wraps) / sizeof(wraps[0]); wi++) {
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wraps[wi]);
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wraps[wi]);
            for (unsigned k = 0; k < SM_KINDS; k++) {
               p_glUseProgram(prog[k]);
               for (unsigned ri = 0; ri < sizeof(read_cases) / sizeof(read_cases[0]); ri++) {
                  const struct read_case *rc = &read_cases[ri];

                  if (rc->mip >= 0 && rc->mip != mip)
                     continue;
                  for (unsigned axis = 0; axis < 2; axis++)
                     probe_draw(prog[k], k, w, h, mip, wraps[wi], rc, axis, px);
               }
            }
         }
         p_glDeleteTextures(1, &tex);
         /* this texture's wrong pixels, by wrap and read */
         printf("SIZE %ux%u %s (wrong pixels plain/dep/bias):", w, h, mip ? "mip" : "nomip");
         for (unsigned s = 0; s < 3; s++)
            printf(" %s %u/%u/%u%s", s == 0 ? "repeat" : s == 1 ? "clamp" : "mirror",
                   total_wrong[s][SM_PLAIN] - before[s][SM_PLAIN], total_wrong[s][SM_DEP] - before[s][SM_DEP],
                   total_wrong[s][SM_BIAS] - before[s][SM_BIAS], s < 2 ? "," : "\n");
      }
   for (unsigned s = 0; s < 3; s++) {
      const GLenum wrap = s == 0 ? GL_REPEAT : s == 1 ? GL_CLAMP_TO_EDGE : GL_MIRRORED_REPEAT;

      printf("SUMMARY %s SGX_NPOT_PAD=%d:", wrap_name(wrap), pad_mode);
      for (unsigned k = 0; k < SM_KINDS; k++)
         printf(" %s %u of %u wrong;", kind_names[k], total_wrong[s][k], total_judged[s][k]);
      for (unsigned i = 0; i < totals[s].n; i++)
         printf(" %s x%u", totals[s].name[i], totals[s].count[i]);
      printf("\n");
   }
   free(px);
   return 1;
}

/* ---- cost ---- */

static double
now_us(void)
{
   struct timespec ts;

   clock_gettime(CLOCK_MONOTONIC, &ts);
   return ts.tv_sec * US_PER_S + ts.tv_nsec / NS_PER_US;
}

static int
cmp_double(const void *a, const void *b)
{
   const double x = *(const double *)a, y = *(const double *)b;

   return x < y ? -1 : x > y;
}

/* the median time of COST_FRAMES frames of one kind, after COST_WARMUP */
static double
cost_frames(const char *which, GLuint fb_big, unsigned char *img, unsigned char *col)
{
   double t[COST_FRAMES];

   for (unsigned f = 0; f < COST_WARMUP + COST_FRAMES; f++) {
      const double t0 = now_us();

      img[f % COST_W * SM_CHANNELS] ^= 1; /* new bytes each frame */
      if (!strcmp(which, "upload")) {
         p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, COST_W, COST_H, GL_RGBA, GL_UNSIGNED_BYTE, img);
      } else if (!strcmp(which, "col0")) {
         col[0] ^= 1;
         p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, COST_H, GL_RGBA, GL_UNSIGNED_BYTE, col);
      }
      if (!strcmp(which, "fill")) {
         p_glBindFramebuffer(GL_FRAMEBUFFER, fb_big);
         p_glViewport(0, 0, COST_FILL_PX, COST_FILL_PX);
      } else {
         p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
         p_glViewport(0, 0, SM_PX, SM_PX);
      }
      quad();
      p_glFinish();
      if (f >= COST_WARMUP)
         t[f - COST_WARMUP] = now_us() - t0;
   }
   qsort(t, COST_FRAMES, sizeof(t[0]), cmp_double);
   return t[COST_FRAMES / 2];
}

static int
case_cost(void)
{
   unsigned char *img = malloc((size_t)COST_W * COST_H * SM_CHANNELS), *col = malloc(COST_H * SM_CHANNELS);
   GLuint prog = program(SM_PLAIN), tex, rt, fb;

   if (!img || !col)
      return 0;
   for (size_t i = 0; i < (size_t)COST_W * COST_H * SM_CHANNELS; i++)
      img[i] = (unsigned char)(i * 7 + i / 13);
   memset(col, SM_FULL / 2, COST_H * SM_CHANNELS);
   p_glUseProgram(prog);
   p_glUniform1i(p_glGetUniformLocation(prog, "s"), 0);
   /* two periods over the target, so the wrap is read */
   p_glUniform2f(p_glGetUniformLocation(prog, "o"), 0.25f, 0.25f);
   p_glUniform2f(p_glGetUniformLocation(prog, "dx"), 2.0f, 0.0f);
   p_glUniform2f(p_glGetUniformLocation(prog, "dy"), 0.0f, 2.0f);

   p_glGenTextures(1, &rt);
   p_glBindTexture(GL_TEXTURE_2D, rt);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, COST_FILL_PX, COST_FILL_PX, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   p_glGenFramebuffers(1, &fb);
   p_glBindFramebuffer(GL_FRAMEBUFFER, fb);
   p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0);
   if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      printf("cost: the 1024 x 1024 target is incomplete\n");
      bad++;
   }
   p_glBindFramebuffer(GL_FRAMEBUFFER, 0);

   p_glGenTextures(1, &tex);
   p_glBindTexture(GL_TEXTURE_2D, tex);
   p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, COST_W, COST_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
   p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

   const double up = cost_frames("upload", fb, img, col);
   const double c0 = cost_frames("col0", fb, img, col);
   const double fill = cost_frames("fill", fb, img, col);

   printf("COST SGX_NPOT_PAD=%d %ux%u repeat: upload %.0f us, col0 %.0f us, fill %ux%u %.0f us (medians of %u)\n",
          pad_mode, COST_W, COST_H, up, c0, COST_FILL_PX, COST_FILL_PX, fill, COST_FRAMES);
   p_glDeleteTextures(1, &tex);
   p_glDeleteTextures(1, &rt);
   p_glDeleteFramebuffers(1, &fb);
   free(img);
   free(col);
   return 1;
}

int
main(int argc, char **argv)
{
   const char *c = argc > 1 ? argv[1] : "probe";
   const char *pm = getenv(PAD_ENV);
   int ran = 0, cost = 0;
   GLenum err;

   pad_mode = pm ? atoi(pm) : PAD_MODE_LAST;
   if (pad_mode != PAD_MODE_WRAP && pad_mode != PAD_MODE_MARK)
      pad_mode = PAD_MODE_LAST;
   if (!context())
      return 2;
   printf("GL_RENDERER %s, GL_VERSION %s, SGX_NPOT_PAD=%d SGX_NPOT_WRAP=%s SGX_NPOT_CHAIN=%s\n",
          (const char *)p_glGetString(GL_RENDERER), (const char *)p_glGetString(GL_VERSION), pad_mode,
          getenv(WRAP_ENV) ? getenv(WRAP_ENV) : "default", getenv(CHAIN_ENV) ? getenv(CHAIN_ENV) : "default");
   detail = open_memstream(&detail_buf, &detail_len);
   if (!detail)
      return 2;
   if (!strcmp(c, "probe"))
      ran = case_probe();
   else if (!strcmp(c, "cost"))
      ran = cost = case_cost();
   else {
      fprintf(stderr, "cases: probe cost\n");
      return 2;
   }
   err = p_glGetError();
   if (err != GL_NO_ERROR)
      printf("GL error 0x%x\n", err);
   /* (cost never fails on its timings) */
   const int ok = ran && (cost || !bad) && err == GL_NO_ERROR;

   printf("RESULT %s %s\n", c, ok ? "pass" : "FAIL");
   fclose(detail);
   fputs(detail_buf, stdout);
   free(detail_buf);
   return ok ? 0 : 1;
}
