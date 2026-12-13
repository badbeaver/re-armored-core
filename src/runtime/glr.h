/* OpenGL renderer: hi-res VRAM on the GPU and frame presentation (glr.c). */
#ifndef GLR_H
#define GLR_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct SDL_Window;

/* A polygon vertex: position in hi-res pixels (sub-pixel), texture coordinate,
 * colour 0-255. */
typedef struct { float fx, fy; int u, v, r, g, b; float dx, dy, z, q, iz; } GlrVtx;   /* dx, dy, z: see glr_record; q: 1 / depth (any scale), 0: unknown; iz: 1 / depth (interp_unit) if machine */

/* The camera's movement: a fixed point p in camera space was at r * p + t in the previous
 * picture. Screen position: of + (x * xscale, y) * h / z, native pixels. */
typedef struct { int on; float r[9], t[3], h, xscale, ofx, ofy; } GlrCamera;

typedef struct {
    int textured, raw, shaded, semi, semi_mode;
    int tpx, tpy, depth, clut_x, clut_y;
    int tw_mask_x, tw_mask_y, tw_off_x, tw_off_y;
    int seam;                /* large semi-transparent polygons of one surface: GLR_BODY or GLR_BORDER, else 0 */
    int machine;             /* part of an AC, MT or prop, all depths known (iz) */
} GlrPrim;

/* A thin border drawn around a large semi-transparent polygon closes the crack to its
 * neighbour. A pixel must not be blended twice there: the border is drawn only where no
 * such polygon is yet, and a polygon skips its neighbours' borders. (Per blend mode:
 * a surface can have several layers.) */
enum { GLR_BORDER = 1, GLR_BODY = 2 };

extern int g_draw_area[4];   /* x1, y1, x2, y2 (inclusive, native pixels) */

int glr_init(struct SDL_Window *win);
int glr_ready(void);
/* CRT look (settings; see glr.c) */
extern int g_crt, g_crt_mask;
extern float g_crt_scanlines, g_crt_mask_strength, g_crt_glow, g_crt_curve, g_crt_soft;

/* smoothed textures (settings): the world's, menu pictures and icons, text and cockpit display */
extern int g_smooth_textures, g_smooth_menus, g_smooth_text;

extern int g_model_depth;    /* setting: machine parts hide each other by depth (see draw_machine) */

int glr_set_scale(int s, int msaa);  /* s 0/1 turns the hi-res target off; returns the scale used */
int glr_samples(void);       /* MSAA samples in use (1: none) */
int glr_scale(void);
void *glr_context(void);

void glr_dirty(int x0, int y0, int x1, int y1);   /* the CPU changed these native pixels */
void glr_triangle(const GlrVtx *a, const GlrVtx *b, const GlrVtx *c, const GlrPrim *p);
void glr_rect(int x, int y, int w, int h, int u0, int v0, int r, int g, int b, int semi, const GlrPrim *p, int flip_x, int flip_y);
/* Until the next call, rectangles and blocks are drawn x, y hi-res pixels further, and dx, dy
 * leads from there to their place in the previous picture (as in GlrVtx). */
void glr_shift(float x, float y, float dx, float dy);
void glr_block(int x, int y, int r, int g, int b, int semi, int semi_mode);
void glr_fill(int x, int y, int w, int h, uint16_t c);
void glr_upload(int x, int y, int w, int h);
void glr_copy(int sx, int sy, int dx, int dy, int w, int h);
void glr_flush(void);

/* Menus in widescreen: call before the first tile of the menus' background is drawn. The
 * picture in that buffer then gets a 16:9 canvas (see glr.c); returns whether it has one. */
extern int g_wide_menus;     /* allowed now */
int glr_wide_begin(void);
int glr_frame_wide(void);    /* the shown picture has one */

/* Frame interpolation (interp.c): record what is drawn into the buffer whose top
 * row is y (-1: stop); a polygon vertex's dx, dy is where it was in the previous
 * frame, relative to now (hi-res pixels); with z > 0 it is fixed scenery at that depth
 * instead, and moves as the camera (cam) does. glr_interp(a) then shows the recorded
 * frame of the shown buffer with vertices moved (1 - a) of the way back (a >= 1
 * or nothing recorded: the picture itself). */
void glr_record(int y, const GlrCamera *cam);
void glr_record_cancel(void);     /* the frame being recorded is not to be interpolated */
void glr_interp(float a);

void glr_frame_vram(int x, int y, int w, int h, int ox, int oy, int pw, int ph);
void glr_frame_rgba(const uint32_t *rgba, int w, int h);
void glr_present_to_window(int ww, int wh, int px, int py, int pw, int ph, int linear);
int glr_read_frame(uint32_t **rgba, size_t *cap, int *w, int *h);
int glr_read_window(uint32_t *rgba, int ww, int wh);

#ifdef __cplusplus
}
#endif
#endif
