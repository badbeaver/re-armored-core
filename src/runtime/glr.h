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
typedef struct { float fx, fy; int u, v, r, g, b; } GlrVtx;

typedef struct {
    int textured, raw, shaded, semi, semi_mode;
    int tpx, tpy, depth, clut_x, clut_y;
    int tw_mask_x, tw_mask_y, tw_off_x, tw_off_y;
} GlrPrim;

extern int g_draw_area[4];   /* x1, y1, x2, y2 (inclusive, native pixels) */

int glr_init(struct SDL_Window *win);
int glr_ready(void);
int glr_set_scale(int s, int msaa);  /* s 0/1 turns the hi-res target off; returns the scale used */
int glr_samples(void);       /* MSAA samples in use (1: none) */
int glr_scale(void);
void *glr_context(void);

void glr_dirty(int x0, int y0, int x1, int y1);   /* the CPU changed these native pixels */
void glr_triangle(const GlrVtx *a, const GlrVtx *b, const GlrVtx *c, const GlrPrim *p);
void glr_rect(int x, int y, int w, int h, int u0, int v0, int r, int g, int b, int semi, const GlrPrim *p, int flip_x, int flip_y);
void glr_block(int x, int y, int r, int g, int b, int semi, int semi_mode);
void glr_fill(int x, int y, int w, int h, uint16_t c);
void glr_upload(int x, int y, int w, int h);
void glr_copy(int sx, int sy, int dx, int dy, int w, int h);
void glr_flush(void);

void glr_frame_vram(int x, int y, int w, int h, int ox, int oy, int pw, int ph);
void glr_frame_rgba(const uint32_t *rgba, int w, int h);
void glr_present_to_window(int ww, int wh, int px, int py, int pw, int ph, int linear);
int glr_read_frame(uint32_t **rgba, size_t *cap, int *w, int *h);
int glr_read_window(uint32_t *rgba, int ww, int wh);

#ifdef __cplusplus
}
#endif
#endif
