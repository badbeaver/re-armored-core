/* Host side: SDL window, frame presentation, input polling, screenshots. */
#include "hw.h"

#include <SDL3/SDL.h>

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static int tex_w, tex_h;
static uint32_t frame_rgba[512 * 1024];
static int last_w = 320, last_h = 240;

int g_headless;
int g_frame_limit;           /* exit after this many frames (0 = no limit) */
const char *g_dump_path;     /* write the final frame here as BMP */
static int frame_count;

static void ensure_window(int w, int h) {
    if (g_headless) return;
    if (!win) {
        win = SDL_CreateWindow("armored-core-recomp", 960, 720, SDL_WINDOW_RESIZABLE);
        ren = SDL_CreateRenderer(win, NULL);
        SDL_SetRenderVSync(ren, 0);
        SDL_SetRenderLogicalPresentation(ren, 320, 240, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    }
    if (!tex || tex_w != w || tex_h != h) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XBGR8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
        tex_w = w; tex_h = h;
    }
}

static void dump_bmp(void) {
    if (!g_dump_path) return;
    SDL_Surface *s = SDL_CreateSurfaceFrom(last_w, last_h, SDL_PIXELFORMAT_XBGR8888, frame_rgba, last_w * 4);
    if (s) { SDL_SaveBMP(s, g_dump_path); SDL_DestroySurface(s); }
}

void host_present(const uint16_t *vram_base, int x, int y, int w, int h, int rgb24, int enabled) {
    if (h > 256 && !(h == 512)) h = 256;
    for (int j = 0; j < h; j++) {
        const uint16_t *row = vram_base + ((y + j) & 511) * 1024;
        uint32_t *out = frame_rgba + j * w;
        if (!enabled) { for (int i = 0; i < w; i++) out[i] = 0; continue; }
        if (rgb24) {
            const uint8_t *b = (const uint8_t *)row;
            for (int i = 0; i < w; i++) {
                int o = (x * 2 + i * 3) & 2047;
                out[i] = (uint32_t)b[o] | ((uint32_t)b[(o + 1) & 2047] << 8) | ((uint32_t)b[(o + 2) & 2047] << 16);
            }
        } else {
            for (int i = 0; i < w; i++) {
                uint16_t p = row[(x + i) & 1023];
                uint32_t r = (p & 31) << 3, g = ((p >> 5) & 31) << 3, b = ((p >> 10) & 31) << 3;
                out[i] = r | (g << 8) | (b << 16);
            }
        }
    }
    last_w = w; last_h = h;
    frame_count++;
    if (!g_headless) {
        ensure_window(w, h);
        SDL_SetRenderLogicalPresentation(ren, w, h > 256 ? h / 2 : h, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        SDL_UpdateTexture(tex, NULL, frame_rgba, w * 4);
        SDL_RenderClear(ren);
        SDL_RenderTexture(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
    }
    if (g_frame_limit && frame_count >= g_frame_limit) {
        dump_bmp();
        fprintf(stderr, "[host] frame limit %d reached\n", g_frame_limit);
        fflush(stderr);
        exit(0);
    }
}

int host_poll(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT) { dump_bmp(); return 1; }
    }
    return 0;
}

/* Keyboard to PS1 digital pad (active-low bits). Gamepad and remapping come in M4. */
uint16_t host_pad_buttons(int port) {
    if (port != 0 || g_headless) return 0xFFFF;
    const bool *k = SDL_GetKeyboardState(NULL);
    static const struct { SDL_Scancode key; int bit; } map[] = {
        {SDL_SCANCODE_BACKSPACE, 0},  /* Select */
        {SDL_SCANCODE_RETURN, 3},     /* Start */
        {SDL_SCANCODE_UP, 4}, {SDL_SCANCODE_RIGHT, 5}, {SDL_SCANCODE_DOWN, 6}, {SDL_SCANCODE_LEFT, 7},
        {SDL_SCANCODE_Q, 10},         /* L1 */
        {SDL_SCANCODE_E, 11},         /* R1 */
        {SDL_SCANCODE_1, 8},          /* L2 */
        {SDL_SCANCODE_3, 9},          /* R2 */
        {SDL_SCANCODE_W, 12},         /* Triangle */
        {SDL_SCANCODE_D, 13},         /* Circle */
        {SDL_SCANCODE_S, 14},         /* Cross */
        {SDL_SCANCODE_A, 15},         /* Square */
    };
    uint16_t b = 0xFFFF;
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (k[map[i].key]) b &= (uint16_t)~(1u << map[i].bit);
    return b;
}
