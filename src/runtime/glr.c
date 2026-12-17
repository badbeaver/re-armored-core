/* OpenGL renderer (M7): draws the hi-res copy of VRAM on the graphics card and
 * presents frames (also the software renderer's) and the settings overlay.
 *
 * gpu.c keeps the native 1024x512 VRAM authoritative and drawn by the CPU at 1x;
 * this module mirrors every drawing operation into an S-times larger RGBA8
 * render target (`hi`), the GPU equivalent of the CPU hi-res path:
 *   - textures, palettes and uploads are read from native VRAM, kept in an R16UI
 *     texture (`nat`) that is updated from the CPU copy in 16x16 blocks, only
 *     when a primitive is about to read a block that changed;
 *   - polygons use their exact (sub-pixel) positions; sprites, lines and
 *     uploads become S x S blocks; fills are scissored clears; copies copy hi-res
 *     pixels, so pictures the game moves around keep their resolution;
 *   - anti-aliasing: the target can be multisampled (MSAA); it is resolved into
 *     the texture that is shown once per frame. Copies between multisampled
 *     targets keep every sample;
 *   - colours are the PS1's 5 bits per channel (as the CPU path), semi-
 *     transparency uses GL blending; textured semi-transparent primitives are
 *     drawn in two passes (opaque texels, then blended ones).
 * Hi-res row y is VRAM row y / S; texture row 0 is the top of the picture. */
#include "hw.h"
#include "glr.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

extern uint16_t vram[512][1024];
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ---- function loading ------------------------------------------------------------ */

#define GLFUNCS(X) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, Clear, (GLbitfield)) \
    X(void, Enable, (GLenum)) \
    X(void, Disable, (GLenum)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, BlendFunc, (GLenum, GLenum)) \
    X(void, StencilFunc, (GLenum, GLint, GLuint)) \
    X(void, StencilOp, (GLenum, GLenum, GLenum)) \
    X(void, StencilMask, (GLuint)) \
    X(void, ClearStencil, (GLint)) \
    X(void, ClearDepth, (GLdouble)) \
    X(void, DepthFunc, (GLenum)) \
    X(void, DepthMask, (GLboolean)) \
    X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, BlendEquation, (GLenum)) \
    X(void, BlendColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, GenTextures, (GLsizei, GLuint *)) \
    X(void, DeleteTextures, (GLsizei, const GLuint *)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    X(void, GenFramebuffers, (GLsizei, GLuint *)) \
    X(void, DeleteFramebuffers, (GLsizei, const GLuint *)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, BlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) \
    X(void, BindVertexArray, (GLuint)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, BufferSubData, (GLenum, GLintptr, GLsizeiptr, const void *)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, VertexAttribIPointer, (GLuint, GLint, GLenum, GLsizei, const void *)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, DisableVertexAttribArray, (GLuint)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, BindAttribLocation, (GLuint, GLuint, const GLchar *)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, UseProgram, (GLuint)) \
    X(GLint, GetUniformLocation, (GLuint, const GLchar *)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(void, Uniform1f, (GLint, GLfloat)) \
    X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(GLenum, GetError, (void)) \
    X(const GLubyte *, GetString, (GLenum)) \
    X(void, GetIntegerv, (GLenum, GLint *)) \
    X(void, GenRenderbuffers, (GLsizei, GLuint *)) \
    X(void, DeleteRenderbuffers, (GLsizei, const GLuint *)) \
    X(void, BindRenderbuffer, (GLenum, GLuint)) \
    X(void, RenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, FramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint))

#define DECL(ret, name, args) typedef ret (APIENTRY *PFN_##name) args; static PFN_##name gl##name##_;
GLFUNCS(DECL)
#undef DECL
#define GL(name) gl##name##_

static int load_functions(void) {
#define LOAD(ret, name, args) \
    if (!(gl##name##_ = (PFN_##name)SDL_GL_GetProcAddress("gl" #name))) { fprintf(stderr, "[gl] missing gl" #name "\n"); return 0; }
    GLFUNCS(LOAD)
#undef LOAD
    return 1;
}

/* ---- state -------------------------------------------------------------------------- */

static SDL_GLContext ctx;
static int ready;               /* context and objects made */
static int S;                   /* scale of the hi-res target (0: none) */
static GLuint nat_tex;          /* native VRAM, R16UI 1024x512 */
static GLuint hi_tex, hi_fbo;   /* hi-res VRAM, RGBA8 1024S x 512S (drawn into without MSAA) */
static int samples;             /* MSAA samples of the drawing target (1: none) */
static GLuint ms_rb, ms_fbo;    /* with MSAA: the multisampled target drawn into */
static int need_resolve;
static GLuint hi_st, itp_st;    /* their stencil buffers: see set_stencil */
static GLuint tmp_tex, tmp_fbo, tmp_rb; /* scratch for overlapping copies */
static int tmp_w, tmp_h;
static GLuint shot_tex, shot_fbo; /* picture for read-back (tests, screenshots) */
static int shot_w, shot_h;
static GLuint cpu_tex;          /* software renderer's frames */
static int cpu_w, cpu_h;
static GLuint draw_prog, show_prog, vao, vbo;
static GLint u_draw_size, u_draw_pass, u_draw_bias, u_draw_clip, u_show_rect, u_show_src, u_show_smooth;
static GLuint draw_fbo(void) { return samples > 1 ? ms_fbo : hi_fbo; }
static GLuint itp_tex, itp_fbo, itp_rb, itp_ms_fbo;   /* interpolated picture (and its MSAA target) */
static int itp_w, itp_h, itp_samples, show_itp;

/* What to show: the hi-res VRAM region (in native pixels: x, y, w, h) placed at
 * (ox, oy) in a picture of pw x ph native pixels; or, from the software path, a
 * finished RGBA picture. */
static struct { int gl, x, y, w, h, ox, oy, pw, ph, wide; } frame;

/* native VRAM blocks changed by the CPU since they were last uploaded */
#define BLK 16
static uint8_t dirty[512 / BLK][1024 / BLK];
static int any_dirty;

/* ---- shaders ------------------------------------------------------------------------- */

/* Vertex: position in hi-res pixels, colour 0-255, texture coordinate, and
 * per-primitive words: tex = page x/64 | page y/256 << 4 | depth << 5;
 * clut = x/16 | y << 6; win = texture window mask/offset (5 bits each);
 * flags (see F_ below) | sprite base u << 16 | base v << 24.
 * F_PERSP (textures with correct perspective): u, v are multiplied by q = 1 / depth, and
 * lim holds the triangle's texture rectangle (umin | vmin << 8 | umax << 16 | vmax << 24):
 * with MSAA a pixel's centre can lie outside, where the division overshoots quickly. */
typedef struct {
    float x, y, u, v;
    uint8_t r, g, b, a;
    uint32_t tex, clut, win, flags;
    float q;
    uint32_t lim;
    float iz;                    /* machines: 1 / depth (pixels per unit * 65536); else 0 */
} GV;

enum { F_TEXTURED = 1, F_RAW = 2, F_SPRITE = 4, F_FLIPX = 8, F_FLIPY = 16, F_DIRECT = 32, F_SHADED = 64, F_PERSP = 128,
       F_SMOOTH = 256, F_CUBIC = 512 };   /* texels mixed with their neighbours; F_CUBIC: 4 x 4 of them */

static const char *DRAW_VS =
    "#version 330 core\n"
    "layout(location=0) in vec2 a_pos; layout(location=1) in vec2 a_uv; layout(location=2) in vec4 a_col;\n"
    "layout(location=3) in uvec4 a_info; layout(location=4) in float a_q; layout(location=5) in uint a_lim;\n"
    "layout(location=7) in float a_iz; layout(location=6) in vec4 a_clip;   /* frame interpolation only (glr_interp) */\n"
    "uniform vec2 u_size; uniform float u_bias; uniform int u_clip;\n"
    "noperspective out vec2 v_uv; noperspective out vec3 v_col; flat out uvec4 v_info; flat out vec3 v_flat;\n"
    "noperspective out float v_q; flat out uint v_lim; out float gl_ClipDistance[4];\n"
    "void main() {\n"
    "  gl_Position = vec4(a_pos / u_size * 2.0 - 1.0, a_iz * u_bias / 140000.0 * 2.0 - 1.0, 1.0);\n"
    "  v_uv = a_uv; v_col = a_col.rgb * 255.0; v_flat = a_col.rgb * 255.0; v_info = a_info; v_q = a_q; v_lim = a_lim;\n"
    "  for (int i = 0; i < 4; i++) gl_ClipDistance[i] = u_clip != 0 ? a_clip[i] : 1.0;\n"
    "}\n";

static const char *DRAW_FS =
    "#version 330 core\n"
    "uniform usampler2D u_vram;\n"
    "uniform int u_pass;   /* 0 all texels, 1 opaque texels only, 2 semi-transparent texels only */\n"
    "noperspective in vec2 v_uv; noperspective in vec3 v_col; flat in uvec4 v_info; flat in vec3 v_flat;\n"
    "noperspective in float v_q; flat in uint v_lim;\n"
    "out vec4 o_col;\n"
    "uint px(int x, int y) { return texelFetch(u_vram, ivec2(x & 1023, y & 511), 0).r; }\n"
    "vec4 out5(uvec3 c) { return vec4(vec3(c << 3u) / 255.0, 1.0); }\n"
    "/* the texel at u, v: texture window, page and palette applied; 0: transparent */\n"
    "uint texel(int u, int v) {\n"
    "  uint win = v_info.z;\n"
    "  int mx = int(win & 31u), my = int((win >> 5) & 31u), ox = int((win >> 10) & 31u), oy = int((win >> 15) & 31u);\n"
    "  u = (u & ~(mx * 8)) | ((ox & mx) * 8); v = (v & ~(my * 8)) | ((oy & my) * 8);\n"
    "  u &= 255; v &= 255;\n"
    "  uint tex = v_info.x;\n"
    "  int tpx = int(tex & 15u) * 64, tpy = int((tex >> 4) & 1u) * 256, depth = int((tex >> 5) & 3u);\n"
    "  int cx = int(v_info.y & 63u) * 16, cy = int((v_info.y >> 6) & 511u);\n"
    "  if (depth == 0) { uint w = px(tpx + (u >> 2), tpy + v); return px(cx + int((w >> uint((u & 3) * 4)) & 15u), cy); }\n"
    "  if (depth == 1) { uint w = px(tpx + (u >> 1), tpy + v); return px(cx + int((w >> uint((u & 1) * 8)) & 255u), cy); }\n"
    "  return px(tpx + u, tpy + v);\n"
    "}\n"
    "vec4 cubic(float f) {                  /* Catmull-Rom weights for texels -1 to 2 */\n"
    "  return vec4(((-0.5 * f + 1.0) * f - 0.5) * f, (1.5 * f - 2.5) * f * f + 1.0, ((-1.5 * f + 2.0) * f + 0.5) * f, (0.5 * f - 0.5) * f * f);\n"
    "}\n"
    "/* Texture colour (5-bit scale, fractions kept) at p, where texel centres are whole numbers,\n"
    " * mixed from the texels around it inside lo-hi. kind: 0 sprite (p counts from its corner),\n"
    " * 1 polygon, 2 upload. */\n"
    "vec3 smooth_texel(vec2 p, ivec2 lo, ivec2 hi, int kind, uint flags) {\n"
    "  p = clamp(p, vec2(lo), vec2(hi));\n"
    "  ivec2 i = ivec2(floor(p)); vec2 f = p - vec2(i);\n"
    "  bool four = (flags & 512u) != 0u;\n"
    "  vec4 wx = four ? cubic(f.x) : vec4(0.0, 1.0 - f.x, f.x, 0.0), wy = four ? cubic(f.y) : vec4(0.0, 1.0 - f.y, f.y, 0.0);\n"
    "  vec3 sum = vec3(0.0), mn = vec3(31.0), mx = vec3(0.0); float a = 0.0, stp = 0.0;\n"
    "  for (int y = four ? 0 : 1; y < (four ? 4 : 3); y++)\n"
    "    for (int x = four ? 0 : 1; x < (four ? 4 : 3); x++) {\n"
    "      ivec2 c = clamp(i + ivec2(x, y) - 1, lo, hi);\n"
    "      if (kind == 0) c = ivec2(int((flags >> 16) & 255u), int(flags >> 24)) + ivec2((flags & 8u) != 0u ? -c.x : c.x, (flags & 16u) != 0u ? -c.y : c.y);\n"
    "      uint t = kind == 2 ? px(c.x, c.y) : texel(c.x, c.y);\n"
    "      if (t == 0u && kind != 2) continue;\n"
    "      float w = wx[x] * wy[y];\n"
    "      vec3 k = vec3(t & 31u, (t >> 5) & 31u, (t >> 10) & 31u);\n"
    "      a += w; sum += k * w; mn = min(mn, k); mx = max(mx, k);\n"
    "      if ((t & 0x8000u) != 0u) stp += w;\n"
    "    }\n"
    "  if (a < 0.499) discard;\n"
    "  if (kind != 2 && u_pass == 1 && stp >= a * 0.5) discard;\n"
    "  if (kind != 2 && u_pass == 2 && stp < a * 0.5) discard;\n"
    "  return clamp(sum / a, mn, mx);\n"
    "}\n"
    "void main() {\n"
    "  uint flags = v_info.w;\n"
    "  if ((flags & 32u) != 0u) {          /* upload: native pixels as they are */\n"
    "    if ((flags & 256u) != 0u) {\n"
    "      vec3 c = smooth_texel(v_uv - 0.5, ivec2(v_info.xy & 0xFFFFu), ivec2(v_info.xy >> 16u), 2, flags);\n"
    "      o_col = vec4(c * 8.0 / 255.0, 1.0); return;\n"
    "    }\n"
    "    uint t = px(int(floor(v_uv.x)), int(floor(v_uv.y)));\n"
    "    o_col = out5(uvec3(t & 31u, (t >> 5) & 31u, (t >> 10) & 31u)); return;\n"
    "  }\n"
    "  if ((flags & 1u) == 0u) {           /* untextured */\n"
    "    uvec3 c = (flags & 64u) != 0u ? uvec3(floor(v_col + 1e-3)) : uvec3(v_flat + 0.5);\n"
    "    o_col = out5(c >> 3u); return;\n"
    "  }\n"
    "  if ((flags & 256u) != 0u) {         /* smoothed */\n"
    "    bool sprite = (flags & 4u) != 0u, persp = (flags & 128u) != 0u;\n"
    "    /* Textures of neighbouring polygons usually end and begin with whole texels (0-63, 0-63):\n"
    "     * with perspective texel centres are at whole numbers, so the picture runs on across. */\n"
    "    vec2 p = v_uv - 0.5; ivec2 lo = ivec2(v_lim & 255u, (v_lim >> 8) & 255u), hi = ivec2((v_lim >> 16) & 255u, v_lim >> 24);\n"
    "    if (persp) p = v_uv / max(v_q, 1e-6);\n"
    "    if (sprite) { lo = ivec2(0); hi = ivec2(v_lim & 0xFFFFu, v_lim >> 16); }\n"
    "    vec3 c = smooth_texel(p, lo, hi, sprite ? 0 : 1, flags);\n"
    "    if ((flags & 2u) == 0u) c = min(c * ((flags & 64u) != 0u ? v_col : v_flat) / 128.0, vec3(31.0));\n"
    "    o_col = vec4(c * 8.0 / 255.0, 1.0); return;\n"
    "  }\n"
    "  int u, v;\n"
    "  if ((flags & 4u) != 0u) {           /* sprite: base +- whole native pixels */\n"
    "    int bu = int((flags >> 16) & 255u), bv = int(flags >> 24);\n"
    "    int ou = int(floor(v_uv.x)), ov = int(floor(v_uv.y));\n"
    "    u = (flags & 8u) != 0u ? bu - ou : bu + ou;\n"
    "    v = (flags & 16u) != 0u ? bv - ov : bv + ov;\n"
    "  } else {\n"
    "    vec2 t = v_uv;\n"
    "    if ((flags & 128u) != 0u)\n"
    "      t = clamp(t / max(v_q, 1e-6), vec2(v_lim & 255u, (v_lim >> 8) & 255u), vec2((v_lim >> 16) & 255u, v_lim >> 24));\n"
    "    u = int(floor(t.x + 1e-3)); v = int(floor(t.y + 1e-3));\n"
    "  }\n"
    "  uint t = texel(u, v);\n"
    "  if (t == 0u) discard;\n"
    "  bool stp = (t & 0x8000u) != 0u;\n"
    "  if (u_pass == 1 && stp) discard;\n"
    "  if (u_pass == 2 && !stp) discard;\n"
    "  uvec3 c = uvec3(t & 31u, (t >> 5) & 31u, (t >> 10) & 31u);\n"
    "  if ((flags & 2u) == 0u) {           /* modulated by the vertex colour */\n"
    "    uvec3 m = (flags & 64u) != 0u ? uvec3(floor(v_col + 1e-3)) : uvec3(v_flat + 0.5);\n"
    "    c = min((c * m) >> 7u, uvec3(31u));\n"
    "  }\n"
    "  o_col = out5(c);\n"
    "}\n";

static const char *SHOW_VS =
    "#version 330 core\n"
    "uniform vec4 u_rect;  /* destination: x0, y0, x1, y1 in clip space */\n"
    "uniform vec4 u_src;   /* source: u0, v0, u1, v1 normalised */\n"
    "out vec2 v_uv;\n"
    "void main() {\n"
    "  vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "  gl_Position = vec4(mix(u_rect.xy, u_rect.zw, c), 0.0, 1.0);\n"
    "  v_uv = mix(u_src.xy, u_src.zw, c);\n"
    "}\n";

/* Shown smooth (linear filter): each window pixel averages the part of the picture
 * it covers (up to 8 x 8 bilinear taps), so a picture larger than the window is
 * shrunk without shimmer instead of skipping pixels. */
static const char *SHOW_FS =
    "#version 330 core\n"
    "uniform sampler2D u_tex; uniform int u_smooth;\n"
    "in vec2 v_uv; out vec4 o_col;\n"
    "void main() {\n"
    "  if (u_smooth == 0) { o_col = vec4(texture(u_tex, v_uv).rgb, 1.0); return; }\n"
    "  vec2 fp = vec2(abs(dFdx(v_uv.x)), abs(dFdy(v_uv.y)));\n"
    "  ivec2 n = clamp(ivec2(ceil(fp * vec2(textureSize(u_tex, 0)) - 0.01)), ivec2(1), ivec2(8));\n"
    "  vec3 sum = vec3(0.0);\n"
    "  for (int j = 0; j < n.y; j++)\n"
    "    for (int i = 0; i < n.x; i++)\n"
    "      sum += texture(u_tex, v_uv + fp * ((vec2(i, j) + 0.5) / vec2(n) - 0.5)).rgb;\n"
    "  o_col = vec4(sum / float(n.x * n.y), 1.0);\n"
    "}\n";

static GLuint compile(GLenum type, const char *src) {
    GLuint s = GL(CreateShader)(type);
    GL(ShaderSource)(s, 1, &src, NULL);
    GL(CompileShader)(s);
    GLint ok = 0;
    GL(GetShaderiv)(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[2048]; GL(GetShaderInfoLog)(s, sizeof log, NULL, log); fprintf(stderr, "[gl] shader: %s\n", log); return 0; }
    return s;
}

static GLuint program(const char *vs, const char *fs) {
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 0;
    GLuint p = GL(CreateProgram)();
    GL(AttachShader)(p, v);
    GL(AttachShader)(p, f);
    GL(LinkProgram)(p);
    GLint ok = 0;
    GL(GetProgramiv)(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; GL(GetProgramInfoLog)(p, sizeof log, NULL, log); fprintf(stderr, "[gl] link: %s\n", log); return 0; }
    return p;
}

static void make_target(GLuint *tex, GLuint *fbo, int w, int h, GLenum filter) {
    if (!*tex) GL(GenTextures)(1, tex);
    GL(BindTexture)(GL_TEXTURE_2D, *tex);
    GL(TexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (!*fbo) GL(GenFramebuffers)(1, fbo);
    GL(BindFramebuffer)(GL_FRAMEBUFFER, *fbo);
    GL(FramebufferTexture2D)(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
    if (GL(CheckFramebufferStatus)(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) fprintf(stderr, "[gl] render target %dx%d incomplete\n", w, h);
}

static void make_ms_target(GLuint *rb, GLuint *fbo, int w, int h, int n) {
    if (!*rb) GL(GenRenderbuffers)(1, rb);
    GL(BindRenderbuffer)(GL_RENDERBUFFER, *rb);
    GL(RenderbufferStorageMultisample)(GL_RENDERBUFFER, n, GL_RGBA8, w, h);
    if (!*fbo) GL(GenFramebuffers)(1, fbo);
    GL(BindFramebuffer)(GL_FRAMEBUFFER, *fbo);
    GL(FramebufferRenderbuffer)(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, *rb);
    if (GL(CheckFramebufferStatus)(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) fprintf(stderr, "[gl] %dx MSAA target %dx%d incomplete\n", n, w, h);
}

/* A stencil and depth buffer for a target (the bound framebuffer). */
static void add_stencil(GLuint *rb, int w, int h, int n) {
    static const GLenum kinds[2][2] = {{GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL_ATTACHMENT}, {GL_STENCIL_INDEX8, GL_STENCIL_ATTACHMENT}};
    for (int k = 0; k < 2; k++) {
        if (*rb) GL(DeleteRenderbuffers)(1, rb);
        GL(GenRenderbuffers)(1, rb);
        GL(BindRenderbuffer)(GL_RENDERBUFFER, *rb);
        GL(RenderbufferStorageMultisample)(GL_RENDERBUFFER, n > 1 ? n : 0, kinds[k][0], w, h);
        GL(FramebufferRenderbuffer)(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
        GL(FramebufferRenderbuffer)(GL_FRAMEBUFFER, kinds[k][1], GL_RENDERBUFFER, *rb);
        if (GL(CheckFramebufferStatus)(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) return;
    }
    fprintf(stderr, "[gl] no stencil buffer\n");   /* tests then always pass */
    GL(FramebufferRenderbuffer)(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0);
}

int glr_init(SDL_Window *win) {
    if (ready) return 1;
    ctx = SDL_GL_CreateContext(win);
    if (!ctx) { fprintf(stderr, "[gl] no OpenGL 3.3 context: %s\n", SDL_GetError()); return 0; }
    SDL_GL_MakeCurrent(win, ctx);
    SDL_GL_SetSwapInterval(0);
    if (!load_functions()) return 0;
    draw_prog = program(DRAW_VS, DRAW_FS);
    show_prog = program(SHOW_VS, SHOW_FS);
    if (!draw_prog || !show_prog) return 0;
    u_draw_size = GL(GetUniformLocation)(draw_prog, "u_size");
    u_draw_pass = GL(GetUniformLocation)(draw_prog, "u_pass");
    u_draw_bias = GL(GetUniformLocation)(draw_prog, "u_bias");
    u_draw_clip = GL(GetUniformLocation)(draw_prog, "u_clip");
    u_show_rect = GL(GetUniformLocation)(show_prog, "u_rect");
    u_show_src = GL(GetUniformLocation)(show_prog, "u_src");
    u_show_smooth = GL(GetUniformLocation)(show_prog, "u_smooth");
    GL(UseProgram)(draw_prog);
    GL(Uniform1i)(GL(GetUniformLocation)(draw_prog, "u_vram"), 1);
    GL(UseProgram)(show_prog);
    GL(Uniform1i)(GL(GetUniformLocation)(show_prog, "u_tex"), 0);

    GL(GenVertexArrays)(1, &vao);
    GL(BindVertexArray)(vao);
    GL(GenBuffers)(1, &vbo);
    GL(BindBuffer)(GL_ARRAY_BUFFER, vbo);
    GL(VertexAttribPointer)(0, 2, GL_FLOAT, GL_FALSE, sizeof(GV), (void *)offsetof(GV, x));
    GL(VertexAttribPointer)(1, 2, GL_FLOAT, GL_FALSE, sizeof(GV), (void *)offsetof(GV, u));
    GL(VertexAttribPointer)(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GV), (void *)offsetof(GV, r));
    GL(VertexAttribIPointer)(3, 4, GL_UNSIGNED_INT, sizeof(GV), (void *)offsetof(GV, tex));
    GL(VertexAttribPointer)(4, 1, GL_FLOAT, GL_FALSE, sizeof(GV), (void *)offsetof(GV, q));
    GL(VertexAttribIPointer)(5, 1, GL_UNSIGNED_INT, sizeof(GV), (void *)offsetof(GV, lim));
    GL(VertexAttribPointer)(7, 1, GL_FLOAT, GL_FALSE, sizeof(GV), (void *)offsetof(GV, iz));
    GL(EnableVertexAttribArray)(7);
    for (int i = 0; i < 6; i++) GL(EnableVertexAttribArray)(i);

    GL(GenTextures)(1, &nat_tex);
    GL(ActiveTexture)(GL_TEXTURE1);
    GL(BindTexture)(GL_TEXTURE_2D, nat_tex);
    GL(TexImage2D)(GL_TEXTURE_2D, 0, GL_R16UI, 1024, 512, 0, GL_RED_INTEGER, GL_UNSIGNED_SHORT, vram);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    GL(ActiveTexture)(GL_TEXTURE0);
    memset(dirty, 0, sizeof dirty);
    any_dirty = 0;
    fprintf(stderr, "[gl] %s, %s\n", (const char *)GL(GetString)(GL_RENDERER), (const char *)GL(GetString)(GL_VERSION));
    ready = 1;
    return 1;
}

int glr_ready(void) { return ready; }

/* ---- native VRAM upload --------------------------------------------------------------- */

void glr_dirty(int x0, int y0, int x1, int y1) {
    if (!ready) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 1023) x1 = 1023;
    if (y1 > 511) y1 = 511;
    if (x0 > x1 || y0 > y1) return;
    for (int by = y0 / BLK; by <= y1 / BLK; by++)
        for (int bx = x0 / BLK; bx <= x1 / BLK; bx++) dirty[by][bx] = 1;
    any_dirty = 1;
}

static int region_dirty(int x0, int y0, int x1, int y1) {
    if (!any_dirty) return 0;
    for (int y = y0; y <= y1; y += BLK)
        for (int x = x0; x <= x1; x += BLK)
            if (dirty[(y & 511) / BLK][(x & 1023) / BLK]) return 1;
    for (int y = y0; y <= y1; y += BLK) if (dirty[(y & 511) / BLK][(x1 & 1023) / BLK]) return 1;
    for (int x = x0; x <= x1; x += BLK) if (dirty[(y1 & 511) / BLK][(x & 1023) / BLK]) return 1;
    return dirty[(y1 & 511) / BLK][(x1 & 1023) / BLK];
}

/* Upload every changed block row by row (runs of dirty blocks in one call). */
static void upload_dirty(void) {
    if (!any_dirty) return;
    GL(ActiveTexture)(GL_TEXTURE1);
    GL(BindTexture)(GL_TEXTURE_2D, nat_tex);
    GL(PixelStorei)(GL_UNPACK_ROW_LENGTH, 1024);
    GL(PixelStorei)(GL_UNPACK_ALIGNMENT, 2);
    for (int by = 0; by < 512 / BLK; by++)
        for (int bx = 0; bx < 1024 / BLK; bx++) {
            if (!dirty[by][bx]) continue;
            int run = bx;
            while (run < 1024 / BLK && dirty[by][run]) dirty[by][run++] = 0;
            GL(TexSubImage2D)(GL_TEXTURE_2D, 0, bx * BLK, by * BLK, (run - bx) * BLK, BLK, GL_RED_INTEGER, GL_UNSIGNED_SHORT,
                              &vram[by * BLK][bx * BLK]);
            bx = run;
        }
    GL(PixelStorei)(GL_UNPACK_ROW_LENGTH, 0);
    GL(ActiveTexture)(GL_TEXTURE0);
    any_dirty = 0;
}

/* ---- batching --------------------------------------------------------------------------- */

/* blend: 0 none, 1-4 PS1 semi-transparency mode 0-3; split: textured semi-
 * transparent (drawn as opaque texels, then blended texels) */
typedef struct { int blend, split, x0, y0, x1, y1, seam, depth, wide; } State;   /* depth: solid polygons of machines */
static State cur, want;
static GV *verts;
static float *deltas;           /* per vertex: dx, dy, z (frame interpolation) */
#define ND 3
static int n_verts, cap_verts;

/* ---- menus in widescreen ---------------------------------------------------------------- */

/* The menus are 320 x 256 (NTSC: 240) pictures, one above the other in VRAM. A wide one is drawn with
 * everything narrowed to 3/4 around its middle and shown 16:9, as missions are: things keep
 * their size, and 53 more columns appear on each side. The game fills a buffer first and then
 * draws the background's tiles, so from the first tile on the whole picture is wide, until
 * the next fill. Only this hi-res copy is narrowed; VRAM stays as the game draws it. */
#define MENU_W 320
#define MENU_SIDE 64            /* what spans the picture goes on this far past its edges */
int g_wide_menus;
static int wide[2];             /* per buffer (y 0 and 256; NTSC 0 and 240) */
#define BUF2_Y (GI->pal ? 256 : 240)

static int wide_area(void) { return wide[g_draw_area[1] >= BUF2_Y] && g_draw_area[2] < MENU_W; }
static float narrow(float x) { float c = (float)(MENU_W / 2 * S); return floorf(c + (x - c) * 0.75f + 0.5f); }

int glr_wide_begin(void) {
    if (S && g_wide_menus && g_draw_area[0] == 0 && g_draw_area[2] == MENU_W - 1) wide[g_draw_area[1] >= BUF2_Y] = 1;
    return wide_area();
}

static void wide_end(int x, int y, int w, int h) {   /* the buffers are overwritten there */
    if (x >= MENU_W || w < MENU_W / 2 || h < 100) return;
    if (y < BUF2_Y) wide[0] = 0;
    if (y + h > BUF2_Y) wide[1] = 0;
}

/* Scissor for a state, with the target's origin at ox, oy. */
static void scissor(const State *st, int ox, int oy) {
    int x0 = st->x0 * S, x1 = (st->x1 + 1) * S;
    if (st->wide) {
        if (st->x0 > 0) x0 = (int)narrow((float)x0);
        if (st->x1 < MENU_W - 1) x1 = (int)narrow((float)x1);
    }
    GL(Scissor)(x0 - ox, st->y0 * S - oy, x1 - x0, (st->y1 - st->y0 + 1) * S);
}

/* ---- recording (frame interpolation) ----------------------------------------------- */

typedef struct { int fill; State st; int first, count; uint16_t color; } RecOp;
typedef struct {
    int y, valid;
    RecOp *ops; int n_ops, cap_ops;
    GV *v; float *d; int n_v, cap_v;
    GlrCamera cam;
    unsigned seq;               /* counts pictures */
} Rec;
static Rec recs[3];            /* the one being recorded, the shown one and the one before that */
static unsigned rec_seq = 1;
static Rec *rec;                /* being recorded (NULL: none) */
#define REC_MAX_VERTS (1 << 20)

static RecOp *rec_op(void) {
    if (rec->n_ops == rec->cap_ops) { rec->cap_ops = rec->cap_ops ? rec->cap_ops * 2 : 256; rec->ops = realloc(rec->ops, sizeof(RecOp) * (size_t)rec->cap_ops); }
    return &rec->ops[rec->n_ops++];
}

static void rec_batch(void) {
    if (!rec || !rec->valid) return;
    if (rec->n_v + n_verts > REC_MAX_VERTS) { rec->valid = 0; return; }
    if (rec->n_v + n_verts > rec->cap_v) {
        rec->cap_v = (rec->n_v + n_verts) * 2;
        rec->v = realloc(rec->v, sizeof(GV) * (size_t)rec->cap_v);
        rec->d = realloc(rec->d, sizeof(float) * ND * (size_t)rec->cap_v);
    }
    memcpy(rec->v + rec->n_v, verts, sizeof(GV) * (size_t)n_verts);
    memcpy(rec->d + ND * rec->n_v, deltas, sizeof(float) * ND * (size_t)n_verts);
    RecOp *o = rec_op();
    o->fill = 0; o->st = cur; o->first = rec->n_v; o->count = n_verts;
    rec->n_v += n_verts;
}

static void rec_fill(int x, int y, int w, int h, uint16_t c) {
    if (!rec || !rec->valid) return;
    RecOp *o = rec_op();
    o->fill = 1; o->st.x0 = x; o->st.y0 = y; o->st.x1 = x + w - 1; o->st.y1 = y + h - 1; o->color = c;
}

static void set_blend(int mode) {
    if (mode == 0) { GL(Disable)(GL_BLEND); return; }
    GL(Enable)(GL_BLEND);
    switch (mode - 1) {
    /* only the alpha matters, but WSL's driver (Mesa on D3D12) blends with the colour part */
    case 0: GL(BlendColor)(0.5f, 0.5f, 0.5f, 0.5f); GL(BlendEquation)(GL_FUNC_ADD); GL(BlendFunc)(GL_CONSTANT_ALPHA, GL_CONSTANT_ALPHA); break;
    case 1: GL(BlendEquation)(GL_FUNC_ADD); GL(BlendFunc)(GL_ONE, GL_ONE); break;
    case 2: GL(BlendEquation)(GL_FUNC_REVERSE_SUBTRACT); GL(BlendFunc)(GL_ONE, GL_ONE); break;
    default: GL(BlendColor)(0.25f, 0.25f, 0.25f, 0.25f); GL(BlendEquation)(GL_FUNC_ADD); GL(BlendFunc)(GL_CONSTANT_ALPHA, GL_ONE); break;
    }
}

/* Stencil: GLR_BORDER / GLR_BODY where the last large semi-transparent polygon on a pixel
 * was a border or a polygon itself, and DRAWN wherever anything was drawn (only used when
 * a picture is drawn again for frame interpolation).
 * Two bits for each of the blend modes 0, 1 and 3. */
#define DRAWN 0x80
#define OLD 0x40      /* showing a solid piece of the previous picture (glr_interp) */
static void set_stencil(const State *st, int drawn) {
    int seam = st ? st->seam : 0, at = !seam || st->blend <= 1 ? 0 : st->blend == 2 ? 2 : 4;
    if (!seam && !drawn) { GL(Disable)(GL_STENCIL_TEST); return; }
    GL(Enable)(GL_STENCIL_TEST);
    GL(StencilOp)(GL_KEEP, GL_KEEP, GL_REPLACE);
    GL(StencilMask)(seam ? DRAWN | 3 << at : DRAWN);
    if (seam == GLR_BORDER) GL(StencilFunc)(GL_GREATER, DRAWN | GLR_BORDER << at, 3 << at);      /* 1 > s: nothing yet */
    else if (seam == GLR_BODY) GL(StencilFunc)(GL_EQUAL, DRAWN | GLR_BODY << at, GLR_BORDER << at); /* not a border */
    else GL(StencilFunc)(GL_ALWAYS, DRAWN, 0xFF);
}
static void clear_target(uint16_t c, int stencil) {
    GL(ClearColor)((float)((c & 31) << 3) / 255.0f, (float)(((c >> 5) & 31) << 3) / 255.0f, (float)(((c >> 10) & 31) << 3) / 255.0f, 1);
    GL(StencilMask)(0xFF);
    GL(ClearStencil)(stencil);
    GL(ClearDepth)(0);
    GL(Clear)(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

/* Depth between machine parts. The PS1 draws back to front, sorted by each polygon's average
 * depth: where a small part sits on a large panel the two averages are almost the same, and
 * the panel covered the part at some angles (the boosters on the player's back blinked out
 * while looking up or down). So a solid polygon of a machine (interp_model) does not cover
 * one that is clearly nearer (DEPTH_SLACK) at that pixel. The game's order still decides
 * for everything closer together than that (markings on a plate), for scenery, and for
 * see-through things; other solid polygons drawn over a machine reset the depth there.
 * The slack is for testing only, so each polygon is drawn twice: colour, then its true depth;
 * polygons that don't overlap go together. */
#define DEPTH_SLACK 1.004f
static int overlap(const GV *a, const GV *b) {
    const GV *p[2] = {a, b};
    for (int t = 0; t < 2; t++)          /* apart along the normal of some edge? */
        for (int i = 0; i < 3; i++) {
            const GV *e = &p[t][i], *f = &p[t][(i + 1) % 3], *g = &p[t][(i + 2) % 3];
            float nx = f->y - e->y, ny = e->x - f->x, in = (g->x - e->x) * nx + (g->y - e->y) * ny;
            int out = 1;
            for (int k = 0; k < 3; k++) if (((p[!t][k].x - e->x) * nx + (p[!t][k].y - e->y) * ny) * in > 0) out = 0;
            if (out) return 0;
        }
    return 1;
}
static void draw_machine(const GV *v, int first, int count) {
    GL(DepthFunc)(GL_GEQUAL);
    for (int i = first, end = first + count, next; i < end; i = next) {
        for (next = i + 3; next < end && next < i + 3 * 64; next += 3) {
            int hit = 0;
            for (int k = i; k < next && !hit; k += 3) hit = overlap(v + next, v + k);
            if (hit) break;
        }
        GL(Uniform1f)(u_draw_bias, DEPTH_SLACK);
        GL(DepthMask)(0);
        GL(DrawArrays)(GL_TRIANGLES, i, next - i);
        GL(Uniform1f)(u_draw_bias, 1);
        GL(DepthMask)(1);
        GL(ColorMask)(0, 0, 0, 0);
        GL(DrawArrays)(GL_TRIANGLES, i, next - i);
        GL(ColorMask)(1, 1, 1, 1);
    }
}
/* Draw vertices (v: the array in the buffer) with a state's blending and passes. */
static void draw_part(const State *st, const GV *v, int first, int count) {
    if (st->depth) {
        GL(Uniform1i)(u_draw_pass, 0);
        set_blend(0);
        GL(Enable)(GL_DEPTH_TEST);
        draw_machine(v, first, count);
        GL(Disable)(GL_DEPTH_TEST);
        return;
    }
    if (!st->blend && g_model_depth) { GL(Enable)(GL_DEPTH_TEST); GL(DepthFunc)(GL_ALWAYS); }   /* resets the depth */
    if (st->split) {
        GL(Uniform1i)(u_draw_pass, 1);
        set_blend(0);
        GL(DrawArrays)(GL_TRIANGLES, first, count);
        GL(Uniform1i)(u_draw_pass, 2);
    } else GL(Uniform1i)(u_draw_pass, 0);
    set_blend(st->blend);
    GL(DrawArrays)(GL_TRIANGLES, first, count);
    GL(Disable)(GL_DEPTH_TEST);
}

static void bind_hi(void) {
    need_resolve = 1;
    GL(BindFramebuffer)(GL_FRAMEBUFFER, draw_fbo());
    GL(Viewport)(0, 0, 1024 * S, 512 * S);
}

void glr_flush(void) {
    if (!n_verts) return;
    bind_hi();
    GL(UseProgram)(draw_prog);
    GL(Uniform2f)(u_draw_size, 1024.0f * S, 512.0f * S);
    GL(BindVertexArray)(vao);
    GL(BindBuffer)(GL_ARRAY_BUFFER, vbo);
    GL(BufferData)(GL_ARRAY_BUFFER, (GLsizeiptr)n_verts * sizeof(GV), verts, GL_STREAM_DRAW);
    GL(Enable)(GL_SCISSOR_TEST);
    scissor(&cur, 0, 0);
    set_stencil(&cur, 0);
    draw_part(&cur, verts, 0, n_verts);
    GL(Disable)(GL_SCISSOR_TEST);
    set_blend(0);
    set_stencil(NULL, 0);
    rec_batch();
    n_verts = 0;
}

/* Make room for n vertices drawn with the state in `want`. */
static GV *reserve(int n) {
    if (n_verts && memcmp(&cur, &want, sizeof cur)) glr_flush();
    cur = want;
    if (n_verts + n > cap_verts) {
        cap_verts = (n_verts + n) * 2;
        verts = realloc(verts, sizeof(GV) * (size_t)cap_verts);
        deltas = realloc(deltas, sizeof(float) * ND * (size_t)cap_verts);
    }
    memset(deltas + ND * n_verts, 0, sizeof(float) * ND * (size_t)n);
    GV *v = verts + n_verts;
    n_verts += n;
    return v;
}

/* Texture state words and the VRAM rectangle a primitive may read. */
static void tex_words(const GlrPrim *p, uint32_t *tex, uint32_t *clut, uint32_t *win) {
    *tex = (uint32_t)(p->tpx / 64) | ((uint32_t)(p->tpy / 256) << 4) | ((uint32_t)p->depth << 5);
    *clut = (uint32_t)(p->clut_x / 16) | ((uint32_t)p->clut_y << 6);
    *win = (uint32_t)p->tw_mask_x | ((uint32_t)p->tw_mask_y << 5) | ((uint32_t)p->tw_off_x << 10) | ((uint32_t)p->tw_off_y << 15);
}

/* Before a textured primitive reads VRAM the CPU changed: draw what was queued
 * (it read the old contents), then upload. */
static void sync_texture(const GlrPrim *p, int umin, int vmin, int umax, int vmax) {
    if (!any_dirty) return;
    if (p->tw_mask_x || p->tw_mask_y || umin < 0 || vmin < 0 || umax > 255 || vmax > 255) { umin = vmin = 0; umax = vmax = 255; }
    int shift = p->depth == 0 ? 2 : p->depth == 1 ? 1 : 0;
    int dirty_tex = region_dirty(p->tpx + (umin >> shift), p->tpy + vmin, p->tpx + (umax >> shift), p->tpy + vmax);
    int dirty_clut = p->depth < 2 && region_dirty(p->clut_x, p->clut_y, p->clut_x + (p->depth == 0 ? 15 : 255), p->clut_y);
    if (dirty_tex || dirty_clut) { glr_flush(); upload_dirty(); }
}

/* How to enlarge a texture (settings): world textures, pictures and icons in menus, and
 * text and the cockpit display each have their own switch. persp: on a 3D polygon. */
static uint32_t smooth_flags(const GlrPrim *p, int persp, int w, int h) {
    if (persp) return !aim_in_mission() ? (g_smooth_menus ? F_SMOOTH | F_CUBIC : 0) : g_smooth_textures ? F_SMOOTH : 0;
    if (p->depth == 2 || (w >= 64 && h >= 64)) return g_smooth_menus ? F_SMOOTH | F_CUBIC : 0;
    return g_smooth_text ? F_SMOOTH : 0;
}

static void set_state(int semi, int semi_mode, int textured, int split_ok) {
    want.blend = semi ? semi_mode + 1 : 0;
    want.split = semi && textured && split_ok;
    want.seam = 0; want.depth = 0;
    want.wide = wide_area();
    want.x0 = g_draw_area[0]; want.y0 = g_draw_area[1]; want.x1 = g_draw_area[2]; want.y1 = g_draw_area[3];
}

int g_draw_area[4] = {0, 0, 1023, 511};

void glr_triangle(const GlrVtx *a, const GlrVtx *b, const GlrVtx *c, const GlrPrim *p) {
    if (!S) return;
    uint32_t tex = 0, clut = 0, win = 0, lim = 0;
    uint32_t flags = (p->textured ? F_TEXTURED : 0) | (p->raw ? F_RAW : 0) | (p->shaded ? F_SHADED : 0);
    if (p->textured) {
        int umin = a->u, umax = a->u, vmin = a->v, vmax = a->v;
        const GlrVtx *vs[3] = {a, b, c};
        for (int i = 1; i < 3; i++) {
            if (vs[i]->u < umin) umin = vs[i]->u; if (vs[i]->u > umax) umax = vs[i]->u;
            if (vs[i]->v < vmin) vmin = vs[i]->v; if (vs[i]->v > vmax) vmax = vs[i]->v;
        }
        sync_texture(p, umin, vmin, umax, vmax);
        tex_words(p, &tex, &clut, &win);
        if (a->q > 0 && b->q > 0 && c->q > 0) {
            flags |= F_PERSP;
        }
        flags |= smooth_flags(p, flags & F_PERSP, umax - umin, vmax - vmin);
        if (!(flags & F_PERSP)) {   /* an even width: the last column is the next letter's */
            if (umax > umin && !((umax - umin) & 1)) umax--;
            if (vmax > vmin && !((vmax - vmin) & 1)) vmax--;
        }
        lim = (uint32_t)umin | (uint32_t)vmin << 8 | (uint32_t)umax << 16 | (uint32_t)vmax << 24;
    }
    set_state(p->semi, p->semi_mode, p->textured, 1);
    want.seam = p->seam;
    want.depth = p->machine && !p->semi;
    GV *o = reserve(3);
    const GlrVtx *vs[3] = {a, b, c};
    float right = (float)((MENU_W - 1) * S);
    /* fades and the like: over the whole picture */
    int spans = want.wide && !p->textured && (a->fx <= 0 || b->fx <= 0 || c->fx <= 0) && (a->fx >= right || b->fx >= right || c->fx >= right);
    for (int i = 0; i < 3; i++) {
        /* +0.5: the PS1 samples pixel x at x, GL at its centre x + 0.5. Not with
         * MSAA: its samples are spread over the pixel, so a shifted edge would
         * cover part of the row or column past it (seen as stray texels under
         * the loading screen's picture); there edges stay on pixel boundaries. */
        float sh = samples > 1 ? 0.0f : 0.5f;
        float x = vs[i]->fx;
        if (spans) x = x <= 0 ? x - (float)(MENU_SIDE * S) : x >= right ? x + (float)(MENU_SIDE * S) : x;
        o[i].x = (want.wide ? narrow(x) : x) + sh; o[i].y = vs[i]->fy + sh;
        float q = flags & F_PERSP ? vs[i]->q : 1.0f;
        o[i].u = (float)vs[i]->u * q; o[i].v = (float)vs[i]->v * q; o[i].q = q; o[i].lim = lim; o[i].iz = want.depth ? vs[i]->iz : 0;
        o[i].r = (uint8_t)vs[i]->r; o[i].g = (uint8_t)vs[i]->g; o[i].b = (uint8_t)vs[i]->b; o[i].a = 255;
        o[i].tex = tex; o[i].clut = clut; o[i].win = win; o[i].flags = flags;
        float *d = deltas + ND * (o - verts + i);
        d[0] = vs[i]->dx; d[1] = vs[i]->dy; d[2] = vs[i]->z;
    }
    if (!p->shaded) for (int i = 1; i < 3; i++) { o[i].r = o[0].r; o[i].g = o[0].g; o[i].b = o[0].b; }
}

static float shift[4];
void glr_shift(float x, float y, float dx, float dy) { shift[0] = x; shift[1] = y; shift[2] = dx; shift[3] = dy; }

/* A quad over native pixels [x, x+w) x [y, y+h); (u0,v0)-(u1,v1) at its corners. */
static void quad(int x, int y, int w, int h, float u0, float v0, float u1, float v1, int r, int g, int b,
                 uint32_t tex, uint32_t clut, uint32_t win, uint32_t flags, uint32_t lim) {
    GV *o = reserve(6);
    float X0 = (float)(x * S), Y0 = (float)(y * S), X1 = (float)((x + w) * S), Y1 = (float)((y + h) * S);
    if (want.wide) {
        if (!(flags & F_TEXTURED) && x <= 0 && x + w >= MENU_W - 1) { X0 -= (float)(MENU_SIDE * S); X1 += (float)(MENU_SIDE * S); }
        X0 = narrow(X0); X1 = narrow(X1);
    }
    X0 += shift[0]; X1 += shift[0]; Y0 += shift[1]; Y1 += shift[1];
    GV c[4] = {{X0, Y0, u0, v0}, {X1, Y0, u1, v0}, {X0, Y1, u0, v1}, {X1, Y1, u1, v1}};
    static const int idx[6] = {0, 1, 2, 1, 3, 2};
    for (int i = 0; i < 6; i++) {
        o[i] = c[idx[i]];
        o[i].r = (uint8_t)r; o[i].g = (uint8_t)g; o[i].b = (uint8_t)b; o[i].a = 255;
        o[i].tex = tex; o[i].clut = clut; o[i].win = win; o[i].flags = flags; o[i].lim = lim;
        float *d = deltas + ND * (o - verts + i);
        d[0] = shift[2]; d[1] = shift[3];
    }
}

void glr_rect(int x, int y, int w, int h, int u0, int v0, int r, int g, int b, int semi, const GlrPrim *p, int flip_x, int flip_y) {
    if (!S || w <= 0 || h <= 0) return;
    uint32_t tex = 0, clut = 0, win = 0, flags = 0;
    if (p->textured) {
        int umin = flip_x ? u0 - w + 1 : u0, umax = flip_x ? u0 : u0 + w - 1;
        int vmin = flip_y ? v0 - h + 1 : v0, vmax = flip_y ? v0 : v0 + h - 1;
        sync_texture(p, umin, vmin, umax, vmax);
        tex_words(p, &tex, &clut, &win);
        flags = F_TEXTURED | F_SPRITE | (p->raw ? F_RAW : 0) | (flip_x ? F_FLIPX : 0) | (flip_y ? F_FLIPY : 0) |
                ((uint32_t)(u0 & 255) << 16) | ((uint32_t)(v0 & 255) << 24) | smooth_flags(p, 0, w, h);
    }
    set_state(semi, p->semi_mode, p->textured, 1);
    quad(x, y, w, h, 0, 0, (float)w, (float)h, r, g, b, tex, clut, win, flags, (uint32_t)(w - 1) | (uint32_t)(h - 1) << 16);
}

void glr_block(int x, int y, int r, int g, int b, int semi, int semi_mode) {
    if (!S) return;
    set_state(semi, semi_mode, 0, 0);
    quad(x, y, 1, 1, 0, 0, 0, 0, r, g, b, 0, 0, 0, 0, 0);
}

void glr_fill(int x, int y, int w, int h, uint16_t c) {
    if (!S) return;
    glr_flush();
    rec_fill(x, y, w, h, c);
    wide_end(x, y, w, h);
    bind_hi();
    GL(Enable)(GL_SCISSOR_TEST);
    int x1 = x + w > 1024 ? 1024 : x + w, y1 = y + h > 512 ? 512 : y + h;
    GL(Scissor)(x * S, y * S, (x1 - x) * S, (y1 - y) * S);
    clear_target(c, 0);
    GL(Disable)(GL_SCISSOR_TEST);
}

/* Native pixels [x, x+w) x [y, y+h) (already in VRAM) as S x S blocks. */
void glr_upload(int x, int y, int w, int h) {
    if (!S) return;
    glr_flush();
    wide_end(x, y, w, h);
    upload_dirty();
    want.blend = 0; want.split = 0; want.seam = 0; want.depth = 0; want.wide = 0; want.x0 = 0; want.y0 = 0; want.x1 = 1023; want.y1 = 511;
    int w1 = x + w > 1024 ? 1024 - x : w, h1 = y + h > 512 ? 512 - y : h;
    quad(x, y, w1, h1, (float)x, (float)y, (float)(x + w1), (float)(y + h1), 0, 0, 0,
         (uint32_t)x | (uint32_t)(x + w1 - 1) << 16, (uint32_t)y | (uint32_t)(y + h1 - 1) << 16, 0, F_DIRECT | (g_smooth_menus ? F_SMOOTH | F_CUBIC : 0), 0);
    glr_flush();
}

void glr_copy(int sx, int sy, int dx, int dy, int w, int h) {
    if (!S) return;
    glr_flush();
    if (sx + w > 1024) w = 1024 - sx;
    if (dx + w > 1024) w = 1024 - dx;
    if (sy + h > 512) h = 512 - sy;
    if (dy + h > 512) h = 512 - dy;
    if (w <= 0 || h <= 0) return;
    if (tmp_w < w * S || tmp_h < h * S) {
        tmp_w = tmp_w > w * S ? tmp_w : w * S; tmp_h = tmp_h > h * S ? tmp_h : h * S;
        if (samples > 1) make_ms_target(&tmp_rb, &tmp_fbo, tmp_w, tmp_h, samples);
        else make_target(&tmp_tex, &tmp_fbo, tmp_w, tmp_h, GL_NEAREST);
    }
    need_resolve = 1;
    GLuint hi = draw_fbo();
    GL(BindFramebuffer)(GL_READ_FRAMEBUFFER, hi);
    GL(BindFramebuffer)(GL_DRAW_FRAMEBUFFER, tmp_fbo);
    GL(BlitFramebuffer)(sx * S, sy * S, (sx + w) * S, (sy + h) * S, 0, 0, w * S, h * S, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    GL(BindFramebuffer)(GL_READ_FRAMEBUFFER, tmp_fbo);
    GL(BindFramebuffer)(GL_DRAW_FRAMEBUFFER, hi);
    GL(BlitFramebuffer)(0, 0, w * S, h * S, dx * S, dy * S, (dx + w) * S, (dy + h) * S, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    GL(BindFramebuffer)(GL_FRAMEBUFFER, 0);
}

/* (Re)create the hi-res target at scale s with n MSAA samples (0/1: none) and
 * fill it with native VRAM. Samples are limited to what the driver offers and
 * to 512 MB for the multisampled target. */
int glr_set_scale(int s, int n) {
    if (!ready) return 0;
    glr_flush();
    if (s <= 1) { S = 0; return 1; }
    GLint max = 0, max_samples = 1;
    GL(GetIntegerv)(GL_MAX_TEXTURE_SIZE, &max);
    GL(GetIntegerv)(GL_MAX_SAMPLES, &max_samples);
    while (s > 1 && 1024 * s > max) s--;
    S = s;
    if (n > max_samples) n = max_samples;
    while (n > 1 && (double)1024 * S * 512 * S * 4 * n > 512.0 * 1024 * 1024) n /= 2;
    samples = n > 1 ? n : 1;
    make_target(&hi_tex, &hi_fbo, 1024 * S, 512 * S, GL_LINEAR);
    if (samples > 1) {
        make_ms_target(&ms_rb, &ms_fbo, 1024 * S, 512 * S, samples);
    } else if (ms_rb) {
        GL(DeleteRenderbuffers)(1, &ms_rb); ms_rb = 0;
    }
    GL(BindFramebuffer)(GL_FRAMEBUFFER, draw_fbo());
    add_stencil(&hi_st, 1024 * S, 512 * S, samples);
    if (tmp_rb) { GL(DeleteRenderbuffers)(1, &tmp_rb); tmp_rb = 0; }
    if (tmp_fbo) { GL(DeleteFramebuffers)(1, &tmp_fbo); tmp_fbo = 0; }
    if (tmp_tex) { GL(DeleteTextures)(1, &tmp_tex); tmp_tex = 0; }
    tmp_w = tmp_h = 0;
    recs[0].valid = recs[1].valid = recs[2].valid = 0;   /* recorded at the old scale */
    rec = NULL;
    fprintf(stderr, "[gl] picture at %dx (%dx%d)%s", S, 1024 * S, 512 * S, samples > 1 ? "" : "\n");
    if (samples > 1) fprintf(stderr, ", %dx MSAA\n", samples);
    any_dirty = 1;
    memset(dirty, 1, sizeof dirty);
    glr_upload(0, 0, 1024, 512);
    return S;
}

int glr_scale(void) { return S; }
int glr_samples(void) { return S ? samples : 0; }

static void resolve(void);
static void show(GLuint tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, int linear);

/* ---- frame interpolation ----------------------------------------------------------- */

void glr_record(int y, const GlrCamera *cam) {
    if (!ready || !S) { rec = NULL; return; }
    glr_flush();
    rec_seq++;
    if (y < 0) {   /* a picture that isn't recorded (the area map): older ones are no longer what is shown */
        for (int k = 0; k < 3; k++) recs[k].valid = 0;
        rec = NULL;
        return;
    }
    rec = &recs[0];
    for (int k = 1; k < 3; k++) if (recs[k].seq < rec->seq) rec = &recs[k];   /* the oldest */
    rec->seq = rec_seq;
    rec->y = y; rec->valid = 1; rec->n_ops = 0; rec->n_v = 0;
    rec->cam = *cam;
}

/* The camera's movement in part (back 0: none, 1: all of it): the same turn about the
 * same axis, by that part of its angle, and that part of the way. */
static void camera_part(const GlrCamera *c, float back, float *r, float *t) {
    float ax = c->r[7] - c->r[5], ay = c->r[2] - c->r[6], az = c->r[3] - c->r[1];
    float sn = sqrtf(ax * ax + ay * ay + az * az) / 2, cs = (c->r[0] + c->r[4] + c->r[8] - 1) / 2;
    float a = atan2f(sn, cs) * back, s = sinf(a), k = 1 - cosf(a);
    if (sn > 1e-6f) { ax /= 2 * sn; ay /= 2 * sn; az /= 2 * sn; } else s = k = 0;
    r[0] = 1 - k * (ay * ay + az * az); r[1] = k * ax * ay - s * az; r[2] = k * ax * az + s * ay;
    r[3] = k * ax * ay + s * az; r[4] = 1 - k * (ax * ax + az * az); r[5] = k * ay * az - s * ax;
    r[6] = k * ax * az - s * ay; r[7] = k * ay * az + s * ax; r[8] = 1 - k * (ax * ax + ay * ay);
    for (int i = 0; i < 3; i++) t[i] = c->t[i] * back;
}

/* A vertex of fixed scenery at depth z, seen from a camera moved by r, t. Whole hi-res
 * pixels, as when drawn. cy, ncy: the screen centre's row where it was and where it goes.
 * Returns how much nearer it is now (old depth / new). */
static float move_fixed(GV *v, float z, const float *r, const float *t, float cx, float cy, float ncy, float fx, float fy, float zmin) {
    float bx = floorf(v->x), by = floorf(v->y);
    float px = (bx - cx) / fx * z, py = (by - cy) / fy * z;
    float nx = r[0] * px + r[1] * py + r[2] * z + t[0], ny = r[3] * px + r[4] * py + r[5] * z + t[1];
    float nz = r[6] * px + r[7] * py + r[8] * z + t[2];
    if (nz < zmin) nz = zmin;   /* behind that camera */
    v->x = floorf(cx + nx / nz * fx + 0.5f) + (v->x - bx);
    v->y = floorf(ncy + ny / nz * fy + 0.5f) + (v->y - by);
    if (v->flags & F_PERSP) { float m = z / nz; v->u *= m; v->v *= m; v->q *= m; }
    return z / nz;
}

/* Clip distances that keep a moved piece to what was on the screen (x0, y0, x1, y1) it was
 * drawn for: x, y = where it was. The distance to a plane through the old camera is
 * linear in space, so divided by the new depth it is linear on the new screen. */
static void clip_to(float *c, float x, float y, float closer, const float *scr) {
    c[0] = (x - scr[0]) * closer; c[1] = (y - scr[1]) * closer;
    c[2] = (scr[2] - x) * closer; c[3] = (scr[3] - y) * closer;
}

/* Switched in the shader: with Mesa (Linux) pieces stay cut after glDisable. */
static void clip_on(int on) { GL(Uniform1i)(u_draw_clip, on); }

void glr_record_cancel(void) {
    glr_flush();
    if (rec) rec->valid = 0;
}

/* Draw the shown buffer's recorded frame again, each vertex moved (1 - a) of the
 * way back to where it was the frame before, into itp_tex (the shown part only:
 * the viewport is shifted so hi-res coordinates work unchanged). */
void glr_interp(float a) {
    show_itp = 0;
    if (!ready || !S || a >= 1.0f || !frame.gl || frame.w <= 0 || frame.h <= 0) return;
    Rec *r = NULL;
    for (int k = 0; k < 3; k++) if (recs[k].seq && recs[k].y == frame.y && (!r || recs[k].seq > r->seq)) r = &recs[k];
    if (!r || !r->valid || !r->n_ops) return;
    glr_flush();
    upload_dirty();
    resolve();
    int w = frame.w * S, h = frame.h * S;
    if (itp_w != w || itp_h != h || itp_samples != samples) {
        make_target(&itp_tex, &itp_fbo, w, h, GL_LINEAR);
        if (samples > 1) make_ms_target(&itp_rb, &itp_ms_fbo, w, h, samples);
        add_stencil(&itp_st, w, h, samples);
        itp_w = w; itp_h = h; itp_samples = samples;
    }
    int ox = frame.x * S, oy = frame.y * S;
    GL(BindFramebuffer)(GL_FRAMEBUFFER, samples > 1 ? itp_ms_fbo : itp_fbo);
    GL(Viewport)(-ox, -oy, 1024 * S, 512 * S);
    GL(UseProgram)(draw_prog);
    GL(Uniform2f)(u_draw_size, 1024.0f * S, 512.0f * S);
    GL(BindVertexArray)(vao);
    GL(BindBuffer)(GL_ARRAY_BUFFER, vbo);
    GL(Enable)(GL_SCISSOR_TEST);
    static GV *tmp;
    static float *clip;         /* per vertex: 4 clip distances */
    static int tmp_cap;
    const Rec *old = NULL;      /* the picture before */
    for (int k = 0; k < 3; k++) if (recs[k].valid && recs[k].seq == r->seq - 1 && r->cam.on) old = &recs[k];
    int need = r->n_v + (old ? old->n_v : 0);
    if (tmp_cap < need) { tmp_cap = need; tmp = realloc(tmp, sizeof(GV) * (size_t)tmp_cap); clip = realloc(clip, sizeof(float) * 4 * (size_t)tmp_cap); }
    float back = 1.0f - a, cr[9], ct[3];
    const GlrCamera *cam = &r->cam;
    if (cam->on) camera_part(cam, back, cr, ct);
    float cx = cam->ofx * S, cy = (cam->ofy + (float)r->y) * S, fy = cam->h * S, fx = fy * cam->xscale;
    /* Where the previous picture's scenery shows, this one's counts only as far as its
     * own screen reached: pieces go on past it, but what lay on them out there was not drawn
     * (the trench's glow: a dark patch). Solid pieces are cut there; see-through ones
     * go by whose solid piece they are on (cut too, they would not line up: they lie at
     * another depth). */
    const float scr[4] = {(float)ox, (float)(r->y * S), (float)(ox + w), (float)(r->y * S + h)};
    for (int i = 0; i < r->n_v; i++) {
        tmp[i] = r->v[i];
        for (int c = 0; c < 4; c++) clip[4 * i + c] = 1;
        float dx = r->d[ND * i], dy = r->d[ND * i + 1], z = r->d[ND * i + 2];
        if (z > 0 && cam->on) {
            float closer = move_fixed(&tmp[i], z, cr, ct, cx, cy, cy, fx, fy, cam->h / 8);
            if (old) clip_to(clip + 4 * i, r->v[i].x, r->v[i].y, closer, scr);
        } else if (dx != 0.0f || dy != 0.0f) {   /* whole hi-res pixels, as when drawn (no seams) */
            float bx = floorf(tmp[i].x), by = floorf(tmp[i].y);
            tmp[i].x = floorf(bx + dx * back + 0.5f) + (tmp[i].x - bx);
            tmp[i].y = floorf(by + dy * back + 0.5f) + (tmp[i].y - by);
        }
    }
    /* The previous picture's fixed scenery goes underneath, from the same camera:
     * on the way here it saw things this picture no longer has (a strip at the edge of
     * the screen, a wall just stepped past). Its see-through pieces only where they lie on
     * solid ones: water over nothing would be blended onto itself. */
    int n_v = r->n_v;
    static RecOp *under;
    static int cap_under;
    int n_under = 0;
    if (old) {
        if (cap_under < old->n_ops) { cap_under = old->n_ops; under = realloc(under, sizeof(RecOp) * (size_t)cap_under); }
        float fr[9], ft[3], m[9], t[3];   /* its space -> this picture's -> the in-between camera's */
        camera_part(cam, 1, fr, ft);
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) m[i * 3 + j] = cr[i * 3] * fr[j * 3] + cr[i * 3 + 1] * fr[j * 3 + 1] + cr[i * 3 + 2] * fr[j * 3 + 2];
        for (int i = 0; i < 3; i++) t[i] = ct[i] - (m[i * 3] * ft[0] + m[i * 3 + 1] * ft[1] + m[i * 3 + 2] * ft[2]);
        float ocy = cy + (float)((old->y - r->y) * S);
        const float oscr[4] = {scr[0], (float)(old->y * S), scr[2], (float)(old->y * S + h)};
        for (int k = 0; k < old->n_ops; k++) {
            const RecOp *o = &old->ops[k];
            if (o->fill || o->st.seam == GLR_BORDER) continue;
            int first = n_v;
            for (int i = o->first; i + 2 < o->first + o->count; i += 3) {
                const float *d = old->d + ND * i;
                if (d[2] <= 0 || d[ND + 2] <= 0 || d[2 * ND + 2] <= 0) continue;
                for (int c = 0; c < 3; c++, n_v++) {
                    tmp[n_v] = old->v[i + c];
                    float closer = move_fixed(&tmp[n_v], d[ND * c + 2], m, t, cx, ocy, cy, fx, fy, cam->h / 8);
                    clip_to(clip + 4 * n_v, old->v[i + c].x, old->v[i + c].y, closer, oscr);
                }
            }
            if (n_v == first) continue;
            RecOp *u = &under[n_under++];
            *u = *o; u->first = first; u->count = n_v - first;
            u->st.y0 += r->y - old->y; u->st.y1 += r->y - old->y;
        }
    }
    GL(BufferData)(GL_ARRAY_BUFFER, (GLsizeiptr)n_v * (sizeof(GV) + 4 * sizeof(float)), NULL, GL_STREAM_DRAW);
    GL(BufferSubData)(GL_ARRAY_BUFFER, 0, (GLsizeiptr)n_v * sizeof(GV), tmp);
    GL(BufferSubData)(GL_ARRAY_BUFFER, (GLsizeiptr)n_v * sizeof(GV), (GLsizeiptr)n_v * 4 * sizeof(float), clip);
    GL(VertexAttribPointer)(6, 4, GL_FLOAT, GL_FALSE, 0, (void *)((size_t)n_v * sizeof(GV)));
    GL(EnableVertexAttribArray)(6);
    for (int i = 0; i < 4; i++) GL(Enable)(GL_CLIP_DISTANCE0 + i);
    clip_on(0);
    GL(Disable)(GL_SCISSOR_TEST);
    clear_target(0, 0);
    GL(Enable)(GL_SCISSOR_TEST);
    for (int k = 0; k < r->n_ops; k++) {
        const RecOp *o = &r->ops[k];
        GL(Scissor)(o->st.x0 * S - ox, o->st.y0 * S - oy, (o->st.x1 - o->st.x0 + 1) * S, (o->st.y1 - o->st.y0 + 1) * S);
        if (o->fill && o->st.x0 <= frame.x && o->st.y0 <= frame.y && o->st.x1 >= frame.x + frame.w - 1 && o->st.y1 >= frame.y + frame.h - 1) {
            clear_target(o->color, 0);   /* the picture's clear */
            clip_on(1);
            for (int u = 0; u < n_under; u++) {
                const State *st = &under[u].st;
                GL(Scissor)(st->x0 * S - ox, st->y0 * S - oy, (st->x1 - st->x0 + 1) * S, (st->y1 - st->y0 + 1) * S);
                set_stencil(NULL, 1);
                GL(StencilMask)(DRAWN | OLD);
                GL(StencilFunc)(GL_ALWAYS, DRAWN | OLD, 0xFF);
                set_blend(0);
                GL(Uniform1i)(u_draw_pass, st->split ? 1 : 0);
                if (st->split || !st->blend) GL(DrawArrays)(GL_TRIANGLES, under[u].first, under[u].count);
                if (!st->blend) continue;
                GL(Uniform1i)(u_draw_pass, st->split ? 2 : 0);
                GL(StencilFunc)(GL_EQUAL, DRAWN | OLD, DRAWN);
                set_blend(st->blend);
                clip_on(0);
                GL(DrawArrays)(GL_TRIANGLES, under[u].first, under[u].count);
                clip_on(1);
            }
            n_under = 0;
            clip_on(0);
            continue;
        }
        if (o->fill) {
            clear_target(o->color, DRAWN);
            continue;
        }
        set_stencil(&o->st, 1);
        if (!old) { draw_part(&o->st, tmp, o->first, o->count); continue; }
        for (int i = o->first, end = o->first + o->count, next; i < end; i = next) {   /* runs of scenery and of other things */
            const float *d = r->d + ND * i;
            int fixed = d[2] > 0 && d[ND + 2] > 0 && d[2 * ND + 2] > 0;
            for (next = i + 3; next < end; next += 3) {
                d = r->d + ND * next;
                if ((d[2] > 0 && d[ND + 2] > 0 && d[2 * ND + 2] > 0) != fixed) break;
            }
            int seam = o->st.seam, at = !seam || o->st.blend <= 1 ? 0 : o->st.blend == 2 ? 2 : 4;
            if (!o->st.blend) {            /* solid: no longer the previous picture's */
                GL(StencilMask)(DRAWN | OLD);
                GL(StencilFunc)(GL_ALWAYS, DRAWN, 0xFF);
                if (fixed) clip_on(1);
                draw_part(&o->st, tmp, i, next - i);
                if (!fixed) continue;
                clip_on(0);
                GL(StencilFunc)(GL_EQUAL, DRAWN, OLD);       /* past the edge: where that has nothing */
            } else {
                int old_too = fixed ? OLD : 0;               /* scenery: not on the previous picture's */
                GL(StencilMask)(seam ? DRAWN | 3 << at : DRAWN);
                if (seam == GLR_BORDER) GL(StencilFunc)(GL_GREATER, DRAWN | GLR_BORDER << at, 3 << at | old_too);
                else if (seam == GLR_BODY) GL(StencilFunc)(GL_EQUAL, DRAWN | GLR_BODY << at, GLR_BORDER << at | old_too);
                else GL(StencilFunc)(GL_EQUAL, DRAWN, old_too);
            }
            draw_part(&o->st, tmp, i, next - i);
        }
    }
    GL(DisableVertexAttribArray)(6);
    for (int i = 0; i < 4; i++) GL(Disable)(GL_CLIP_DISTANCE0 + i);
    GL(Disable)(GL_SCISSOR_TEST);
    set_blend(0);
    /* where nothing was drawn (a strip at the picture's edge, a gap between moved
     * polygons) show the picture itself. Not as the starting point of the drawing:
     * semi-transparent water would be blended onto itself and flicker. */
    GL(Enable)(GL_STENCIL_TEST);
    GL(StencilOp)(GL_KEEP, GL_KEEP, GL_KEEP);
    GL(StencilFunc)(GL_EQUAL, 0, DRAWN);
    GL(Viewport)(0, 0, w, h);
    float W = (float)(1024 * S), H = (float)(512 * S);
    static int gaps = -1;   /* AC_GAPS=1: leave them magenta */
    if (gaps < 0) gaps = getenv("AC_GAPS") != NULL;
    if (!gaps) show(hi_tex, ox / W, oy / H, (ox + w) / W, (oy + h) / H, -1, -1, 1, 1, 0);
    GL(Disable)(GL_STENCIL_TEST);
    if (samples > 1) {
        GL(BindFramebuffer)(GL_READ_FRAMEBUFFER, itp_ms_fbo);
        GL(BindFramebuffer)(GL_DRAW_FRAMEBUFFER, itp_fbo);
        GL(BlitFramebuffer)(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    GL(BindFramebuffer)(GL_FRAMEBUFFER, 0);
    show_itp = 1;
}

/* With MSAA: average the samples of the shown part into hi_tex. */
static void resolve(void) {
    if (samples <= 1 || !need_resolve || !frame.gl || frame.w <= 0 || frame.h <= 0) return;
    need_resolve = 0;
    int x0 = frame.x * S, y0 = frame.y * S, x1 = (frame.x + frame.w) * S, y1 = (frame.y + frame.h) * S;
    GL(BindFramebuffer)(GL_READ_FRAMEBUFFER, ms_fbo);
    GL(BindFramebuffer)(GL_DRAW_FRAMEBUFFER, hi_fbo);
    GL(BlitFramebuffer)(x0, y0, x1, y1, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    GL(BindFramebuffer)(GL_FRAMEBUFFER, 0);
}

/* ---- CRT look --------------------------------------------------------------------------- */

/* What a TV does to the picture, in linear light (averages of light, not of pixel values):
 *  1. line_tex: one row per TV line, as wide as the output. The hi-res picture is averaged
 *     over the line's height and blurred a little along it, as the beam does.
 *     detail_tex: the same picture at the output's full height, mixed in as far as "softness" is below 1.
 *  2. glow_tex: line_tex small and blurred: light scattered in the glass.
 *  3. Each line is a beam with a Gaussian profile, wider the brighter it is (per colour),
 *     the lines add up, and the phosphor mask splits the result into coloured stripes.
 * Neither step makes the picture darker on average: a profile's area is 1, and the mask puts
 * the light it takes from the dark stripes into the lit ones, as far as they can take it. */

static const char *CRT_LINE_FS =
    "#version 330 core\n"
    "uniform sampler2D u_tex; uniform vec4 u_src; uniform float u_px;   /* u_px: a native pixel's width in u */\n"
    "uniform float u_gamma;\n"
    "uniform int u_rows;   /* samples down a row */\n"
    "in vec2 v_uv; out vec4 o_col;\n"
    "void main() {\n"
    "  vec2 half_t = 0.5 / vec2(textureSize(u_tex, 0)), lo = u_src.xy + half_t, hi = u_src.zw - half_t;\n"
    "  float row = abs(dFdy(v_uv.y));\n"
    "  vec3 sum = vec3(0.0); float ws = 0.0;\n"
    "  for (int i = -5; i <= 5; i++) {\n"
    "    float d = float(i) * 0.22, w = exp(-d * d / (2.0 * 0.38 * 0.38));\n"
    "    for (int j = 0; j < u_rows; j++) {\n"
    "      vec2 p = v_uv + vec2(d * u_px, row * ((float(j) + 0.5) / float(u_rows) - 0.5));\n"
    "      sum += w * pow(textureLod(u_tex, clamp(p, lo, hi), 0.0).rgb, vec3(u_gamma)); ws += w;\n"
    "    }\n"
    "  }\n"
    "  o_col = vec4(sum / ws, 1.0);\n"
    "}\n";

static const char *CRT_BLUR_FS =
    "#version 330 core\n"
    "uniform sampler2D u_tex; uniform vec2 u_step;\n"
    "in vec2 v_uv; out vec4 o_col;\n"
    "void main() {\n"
    "  vec3 sum = vec3(0.0); float ws = 0.0;\n"
    "  for (int i = -8; i <= 8; i++) { float w = exp(-float(i * i) / 24.0); sum += w * texture(u_tex, v_uv + u_step * float(i)).rgb; ws += w; }\n"
    "  o_col = vec4(sum / ws, 1.0);\n"
    "}\n";

static const char *CRT_FS =
    "#version 330 core\n"
    "uniform sampler2D u_line, u_detail, u_glow;\n"
    "uniform vec4 u_set;    /* scanlines, mask strength, glow, softness */\n"
    "uniform vec4 u_geo;    /* curvature, lines, mask kind, stripe width in pixels */\n"
    "uniform vec2 u_out;    /* the picture's size in pixels */\n"
    "in vec2 v_uv; out vec4 o_col;\n"
    "/* Light at distance d (in lines) from the middle of a line of brightness l: a bell of area 1,\n"
    " * thin where dark, wide and flat-topped where bright; averaged over the pixel (px lines high). */\n"
    "vec3 beam(float d, vec3 l, float px) {\n"
    "  vec3 a = 1.414 * mix(vec3(0.5), 0.03 + 0.27 * pow(l, vec3(1.0 / 3.0)) + 0.07 * l * l * l, u_set.x);\n"
    "  vec3 b = 2.0 + 2.0 * u_set.x * pow(l, vec3(0.25)), q = 1.0 / b, sum = vec3(0.0);\n"
    "  for (int i = -1; i <= 1; i++) sum += exp(-pow(abs(vec3(d + float(i) * px / 3.0)) / a, b));\n"
    "  /* area: 2 a q Gamma(q), Gamma by a fit for 0.25-0.5 */\n"
    "  return sum / 3.0 / (2.0 * a * (1.0 + q * (-0.5772 + q * (0.9891 - q * 0.75))));\n"
    "}\n"
    "void main() {\n"
    "  vec2 c = v_uv * 2.0 - 1.0;\n"
    "  c *= 1.0 + u_geo.x * vec2(0.06, 0.08) * c.yx * c.yx;\n"
    "  vec2 uv = c * 0.5 + 0.5;\n"
    "  float edge = 1.0;\n"
    "  if (u_geo.x > 0.0) {                /* rounded corners, a soft pixel wide */\n"
    "    float r = 0.03 * u_out.y * u_geo.x;\n"
    "    vec2 q = abs(c) * u_out * 0.5 - (u_out * 0.5 - r);\n"
    "    edge = clamp(r - (length(max(q, 0.0)) + min(max(q.x, q.y), 0.0)), 0.0, 1.0);\n"
    "  }\n"
    "  float n = u_geo.y, y = uv.y * n, k0 = floor(y - 0.5);\n"
    "  vec3 own = u_set.w < 1.0 ? textureLod(u_detail, uv, 0.0).rgb : vec3(0.0), sum = vec3(0.0), tot = vec3(0.0);\n"
    "  for (int k = -1; k <= 2; k++) {\n"
    "    float line = clamp(k0 + float(k), 0.0, n - 1.0) + 0.5, d = y - (k0 + float(k) + 0.5);\n"
    "    vec3 l = mix(textureLod(u_line, vec2(uv.x, line / n), 0.0).rgb, own, 1.0 - u_set.w), b = beam(d, clamp(l, 0.0, 1.0), n / u_out.y);\n"
    "    sum += l * b; tot += b;\n"
    "  }\n"
    "  sum /= mix(tot, vec3(1.0), min(u_set.x * 4.0, 1.0));   /* no scanlines: no ripple either */\n"
    "  sum = mix(sum, textureLod(u_glow, uv, 0.0).rgb, 0.35 * u_set.z);\n"
    "  int kind = int(u_geo.z);\n"
    "  if (kind > 0) {\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy / u_geo.w);\n"
    "    float f = 1.0 / 3.0;\n"
    "    bool gap = false;\n"
    "    if (kind == 2) { gap = (p.y + ((p.x / 3) & 1) * 2) % 4 == 0; f = 0.25; }\n"
    "    if (kind == 3) p.x += ((p.y / 2) & 1) * 2;\n"
    "    int s = p.x % 3;\n"
    "    bvec3 on = gap ? bvec3(false) : bvec3(s == 0, s == 1, s == 2);\n"
    "    vec3 lit = min(sum / f, vec3(1.0)), dark = (sum - lit * f) / (1.0 - f);\n"
    "    sum = mix(sum, vec3(on.r ? lit.r : dark.r, on.g ? lit.g : dark.g, on.b ? lit.b : dark.b), u_set.y);\n"
    "  }\n"
    "  o_col = vec4(pow(clamp(sum, 0.0, 1.0), vec3(1.0 / 2.2)) * edge, 1.0);\n"
    "}\n";

static GLuint crt_line_prog, crt_blur_prog, crt_prog;
typedef struct { GLuint tex, fbo; int w, h; } Pass;
static Pass line_pass, detail_pass, glow_a, glow_b;
static int crt_source;          /* show() draws with crt_line_prog, this many samples down a row */
static float crt_native_w;      /* the picture's width in native pixels */
static float crt_blur_w, crt_gamma;   /* sideways blur (1: a TV's); the TV's gamma */

static void pass_target(Pass *p, int w, int h) {
    if (p->w != w || p->h != h) {
        if (!p->tex) GL(GenTextures)(1, &p->tex);
        GL(BindTexture)(GL_TEXTURE_2D, p->tex);
        GL(TexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_FLOAT, NULL);
        GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        if (!p->fbo) GL(GenFramebuffers)(1, &p->fbo);
        GL(BindFramebuffer)(GL_FRAMEBUFFER, p->fbo);
        GL(FramebufferTexture2D)(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p->tex, 0);
        p->w = w; p->h = h;
    }
    GL(BindFramebuffer)(GL_FRAMEBUFFER, p->fbo);
    GL(Viewport)(0, 0, w, h);
    GL(ClearColor)(0, 0, 0, 1);
    GL(Clear)(GL_COLOR_BUFFER_BIT);
}

static void draw_frame(int x, int y, int w, int h, int tw, int th, int linear, int flip);

static GLint uni(GLuint prog, const char *name) { return GL(GetUniformLocation)(prog, name); }

static void crt_quad(GLuint prog, float x0, float y0, float x1, float y1) {
    GL(Uniform4f)(uni(prog, "u_rect"), x0, y0, x1, y1);
    GL(Uniform4f)(uni(prog, "u_src"), 0, 0, 1, 1);
    GL(DrawArrays)(GL_TRIANGLE_STRIP, 0, 4);
}

static void crt_blur(const Pass *src, Pass *dst, int w, int h, float sx, float sy) {
    pass_target(dst, w, h);
    GL(UseProgram)(crt_blur_prog);
    GL(BindTexture)(GL_TEXTURE_2D, src->tex);
    GL(Uniform1i)(uni(crt_blur_prog, "u_tex"), 0);
    GL(Uniform2f)(uni(crt_blur_prog, "u_step"), sx, sy);
    crt_quad(crt_blur_prog, -1, -1, 1, 1);
}

/* Draw the current frame as a TV would into framebuffer fbo. Returns 0 if it can't. */
static int crt_frame(GLuint fbo, int x, int y, int w, int h, int tw, int th, int flip) {
    static int failed;
    float mask = g_crt_mask ? g_crt_mask_strength : 0;
    if (g_crt_scanlines <= 0 && mask <= 0 && g_crt_glow <= 0 && g_crt_curve <= 0 && g_crt_soft <= 0) return 0;   /* nothing to do */
    float most = g_crt_scanlines > mask ? g_crt_scanlines : mask;
    if (g_crt_soft > most) most = g_crt_soft;
    crt_gamma = 2.2f + 0.3f * (most < 0.5f ? most * 2 : 1);   /* a TV's contrast comes in with its other traits */
    if (failed || w <= 0 || h <= 0 || frame.pw <= 0 || frame.ph <= 0) return 0;
    if (!crt_prog) {
        crt_line_prog = program(SHOW_VS, CRT_LINE_FS);
        crt_blur_prog = program(SHOW_VS, CRT_BLUR_FS);
        crt_prog = program(SHOW_VS, CRT_FS);
        if (!crt_line_prog || !crt_blur_prog || !crt_prog) { failed = 1; crt_prog = 0; return 0; }
    }
    /* the picture's lines and columns; the software renderer's picture is larger */
    int lines = frame.ph, cols = frame.pw, s = gpu_scale();
    if (!frame.gl && s > 1 && lines % s == 0 && lines / s >= 200) { lines /= s; cols /= s; }
    crt_native_w = (float)cols;
    if (lines > 300) lines /= 2;                      /* interlaced: a field's lines */
    GL(BindVertexArray)(vao);
    GL(Disable)(GL_SCISSOR_TEST);
    GL(Disable)(GL_STENCIL_TEST);
    GL(Disable)(GL_BLEND);
    GL(ActiveTexture)(GL_TEXTURE0);
    crt_source = 4; crt_blur_w = 1;
    pass_target(&line_pass, w, lines);
    draw_frame(0, 0, w, lines, w, lines, 1, 0);
    if (g_crt_soft < 1) {
        crt_source = 1; crt_blur_w = g_crt_soft;
        pass_target(&detail_pass, w, h);
        draw_frame(0, 0, w, h, w, h, 1, 0);
    }
    crt_source = 0;
    int gh = 144, gw = gh * w / h;
    crt_blur(&line_pass, &glow_a, gw, gh, 1.0f / (float)gw, 0);
    crt_blur(&glow_a, &glow_b, gw, gh, 0, 1.0f / (float)gh);

    GL(BindFramebuffer)(GL_FRAMEBUFFER, fbo);
    GL(Viewport)(0, 0, tw, th);
    GL(UseProgram)(crt_prog);
    GL(Uniform1i)(uni(crt_prog, "u_line"), 0);
    GL(Uniform1i)(uni(crt_prog, "u_detail"), 2);
    GL(Uniform1i)(uni(crt_prog, "u_glow"), 3);
    GL(ActiveTexture)(GL_TEXTURE2); GL(BindTexture)(GL_TEXTURE_2D, detail_pass.tex);
    GL(ActiveTexture)(GL_TEXTURE3); GL(BindTexture)(GL_TEXTURE_2D, glow_b.tex);
    GL(ActiveTexture)(GL_TEXTURE0); GL(BindTexture)(GL_TEXTURE_2D, line_pass.tex);
    GL(Uniform4f)(uni(crt_prog, "u_set"), g_crt_scanlines, g_crt_mask_strength, g_crt_glow, g_crt_soft);
    GL(Uniform4f)(uni(crt_prog, "u_geo"), g_crt_curve, (float)lines, (float)g_crt_mask, (float)(th > 2400 ? th / 1200 : 1));
    GL(Uniform2f)(uni(crt_prog, "u_out"), (float)w, (float)h);
    float sx = 2.0f / (float)tw, sy = 2.0f / (float)th, x0 = (float)x * sx - 1, x1 = (float)(x + w) * sx - 1;
    float top = flip ? 1 - (float)y * sy : (float)y * sy - 1, bottom = flip ? 1 - (float)(y + h) * sy : (float)(y + h) * sy - 1;
    crt_quad(crt_prog, x0, top, x1, bottom);
    return 1;
}

/* ---- presenting -------------------------------------------------------------------------- */

static void show(GLuint tex, float u0, float v0, float u1, float v1, float x0, float y0, float x1, float y1, int linear) {
    if (crt_source) {            /* first step of the CRT look */
        GL(UseProgram)(crt_line_prog);
        GL(BindTexture)(GL_TEXTURE_2D, tex);
        GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        GL(Uniform1i)(uni(crt_line_prog, "u_tex"), 0);
        GL(Uniform4f)(uni(crt_line_prog, "u_rect"), x0, y0, x1, y1);
        GL(Uniform4f)(uni(crt_line_prog, "u_src"), u0, v0, u1, v1);
        GL(Uniform1i)(uni(crt_line_prog, "u_rows"), crt_source);
        GL(Uniform1f)(uni(crt_line_prog, "u_px"), (u1 - u0) / ((x1 - x0) * 0.5f) / crt_native_w * crt_blur_w);
        GL(Uniform1f)(uni(crt_line_prog, "u_gamma"), crt_gamma);
        GL(DrawArrays)(GL_TRIANGLE_STRIP, 0, 4);
        return;
    }
    GL(UseProgram)(show_prog);
    GL(BindVertexArray)(vao);
    GL(ActiveTexture)(GL_TEXTURE0);
    GL(BindTexture)(GL_TEXTURE_2D, tex);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    GL(Uniform4f)(u_show_rect, x0, y0, x1, y1);
    GL(Uniform4f)(u_show_src, u0, v0, u1, v1);
    GL(Uniform1i)(u_show_smooth, linear);
    GL(DrawArrays)(GL_TRIANGLE_STRIP, 0, 4);
}

void glr_frame_vram(int x, int y, int w, int h, int ox, int oy, int pw, int ph) {
    glr_flush();
    frame.gl = 1; frame.x = x; frame.y = y; frame.w = w; frame.h = h; frame.ox = ox; frame.oy = oy; frame.pw = pw; frame.ph = ph;
    frame.wide = h > 0 && x < 16 && x + w > MENU_W - 16 && x + w <= MENU_W && (y < BUF2_Y ? wide[0] : wide[1]);
}

int glr_frame_wide(void) { return frame.gl && frame.wide; }

void glr_frame_rgba(const uint32_t *rgba, int w, int h) {
    if (!cpu_tex || cpu_w != w || cpu_h != h) {
        if (!cpu_tex) GL(GenTextures)(1, &cpu_tex);
        GL(BindTexture)(GL_TEXTURE_2D, cpu_tex);
        GL(TexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        GL(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        cpu_w = w; cpu_h = h;
    }
    GL(BindTexture)(GL_TEXTURE_2D, cpu_tex);
    GL(PixelStorei)(GL_UNPACK_ALIGNMENT, 4);
    GL(TexSubImage2D)(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    frame.gl = 0; frame.pw = w; frame.ph = h;
}

/* Draw the current frame into the bound framebuffer's rectangle (x, y, w, h in
 * pixels, y down from the top of a target th pixels tall). */
static void draw_frame(int x, int y, int w, int h, int tw, int th, int linear, int flip) {
    float sx = 2.0f / tw, sy = 2.0f / th;
    float X0 = x * sx - 1, X1 = (x + w) * sx - 1;
    float Ytop = flip ? 1 - y * sy : y * sy - 1, Ybot = flip ? 1 - (y + h) * sy : (y + h) * sy - 1;
    if (!frame.gl) {
        if (cpu_tex) show(cpu_tex, 0, 0, 1, 1, X0, Ytop, X1, Ybot, linear);
        return;
    }
    if (!S || frame.w <= 0 || frame.h <= 0) return;
    /* the shown part of the picture, as a fraction of it */
    float fx0 = (float)frame.ox / frame.pw, fx1 = (float)(frame.ox + frame.w) / frame.pw;
    float fy0 = (float)frame.oy / frame.ph, fy1 = (float)(frame.oy + frame.h) / frame.ph;
    float W = (float)(1024 * S), H = (float)(512 * S);
    if (show_itp) {
        show(itp_tex, 0, 0, 1, 1, X0 + (X1 - X0) * fx0, Ytop + (Ybot - Ytop) * fy0, X0 + (X1 - X0) * fx1, Ytop + (Ybot - Ytop) * fy1, linear);
        return;
    }
    show(hi_tex, frame.x * S / W, frame.y * S / H, (frame.x + frame.w) * S / W, (frame.y + frame.h) * S / H,
         X0 + (X1 - X0) * fx0, Ytop + (Ybot - Ytop) * fy0, X0 + (X1 - X0) * fx1, Ytop + (Ybot - Ytop) * fy1, linear);
}

void glr_present_to_window(int ww, int wh, int px, int py, int pw, int ph, int linear) {
    resolve();
    GL(BindFramebuffer)(GL_FRAMEBUFFER, 0);
    GL(Viewport)(0, 0, ww, wh);
    GL(ClearColor)(0, 0, 0, 1);
    GL(Clear)(GL_COLOR_BUFFER_BIT);
    if (!g_crt || !crt_frame(0, px, py, pw, ph, ww, wh, 1)) draw_frame(px, py, pw, ph, ww, wh, linear, 1);
}

/* The current frame at its own size (picture * S, or the software picture), read
 * back top row first into rgba (XBGR8888); returns the size. */
int glr_read_frame(uint32_t **rgba, size_t *cap, int *w, int *h) {
    int W = frame.gl ? frame.pw * S : frame.pw, H = frame.gl ? frame.ph * S : frame.ph;
    static int tv_w = -1, tv_h;  /* AC_CRT_SHOT=WxH (tests): the picture with the CRT look, at this size */
    if (tv_w < 0) { const char *e = getenv("AC_CRT_SHOT"); if (!e || sscanf(e, "%dx%d", &tv_w, &tv_h) != 2) tv_w = 0; }
    int tv = g_crt && tv_w > 0;
    if (tv) { W = tv_w; H = tv_h; }
    if (W <= 0 || H <= 0) return 0;
    resolve();
    if (shot_w != W || shot_h != H) { make_target(&shot_tex, &shot_fbo, W, H, GL_NEAREST); shot_w = W; shot_h = H; }
    GL(BindFramebuffer)(GL_FRAMEBUFFER, shot_fbo);
    GL(Viewport)(0, 0, W, H);
    GL(ClearColor)(0, 0, 0, 1);
    GL(Clear)(GL_COLOR_BUFFER_BIT);
    if (!tv || !crt_frame(shot_fbo, 0, 0, W, H, W, H, 0)) draw_frame(0, 0, W, H, W, H, 0, 0);
    if ((size_t)W * H > *cap) { free(*rgba); *cap = (size_t)W * H; *rgba = malloc(*cap * 4); }
    GL(PixelStorei)(GL_PACK_ALIGNMENT, 4);
    GL(ReadPixels)(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, *rgba);
    GL(BindFramebuffer)(GL_FRAMEBUFFER, 0);
    for (uint32_t *p = *rgba, *e = p + (size_t)W * H; p < e; p++) *p |= 0xFF000000u;
    *w = W; *h = H;
    return 1;
}

/* The window's back buffer (ww x wh), top row first. */
int glr_read_window(uint32_t *rgba, int ww, int wh) {
    GL(BindFramebuffer)(GL_FRAMEBUFFER, 0);
    GL(PixelStorei)(GL_PACK_ALIGNMENT, 4);
    GL(ReadPixels)(0, 0, ww, wh, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    for (int y = 0; y < wh / 2; y++)
        for (int x = 0; x < ww; x++) {
            uint32_t t = rgba[(size_t)y * ww + x];
            rgba[(size_t)y * ww + x] = rgba[(size_t)(wh - 1 - y) * ww + x];
            rgba[(size_t)(wh - 1 - y) * ww + x] = t;
        }
    return 1;
}

void *glr_context(void) { return ctx; }
