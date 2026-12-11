/* Host side: SDL window, frame presentation, audio output, input polling, screenshots. */
#include "hw.h"

#include <SDL3/SDL.h>
#include <string.h>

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
int g_shot_every;            /* with g_dump_path: also save FILE-NNNNN.bmp every N frames */
int g_turbo;                 /* run as fast as possible (window mode) */
int g_trace_from;            /* turn tracing on at this frame */
const char *g_wav_path;      /* also write all audio to this WAV file */
int g_mute;                  /* no audio device */

/* ---- audio ------------------------------------------------------------------- */

static SDL_AudioStream *astream;
static FILE *wav;
static uint32_t wav_bytes;
static int audio_tried;

static void wav_header(uint32_t data) {
    uint8_t h[44] = {'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,2,0,
                     0x44,0xAC,0,0, 0x10,0xB1,2,0, 4,0,16,0,'d','a','t','a',0,0,0,0};
    uint32_t riff = data + 36;
    memcpy(h + 4, &riff, 4); memcpy(h + 40, &data, 4);
    fseek(wav, 0, SEEK_SET); fwrite(h, 1, 44, wav); fseek(wav, 0, SEEK_END);
}

void host_audio_close(void) {
    spu_flush();
    if (wav) { wav_header(wav_bytes); fclose(wav); wav = NULL; }
    if (astream) { SDL_DestroyAudioStream(astream); astream = NULL; }
}

static void audio_open(void) {
    audio_tried = 1;
    if (g_wav_path && (wav = fopen(g_wav_path, "wb")) != NULL) wav_header(0);
    if (!g_headless && !g_mute) {
        SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, 44100};
        astream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
        if (astream) SDL_ResumeAudioStreamDevice(astream);
        else fprintf(stderr, "[audio] no output device: %s\n", SDL_GetError());
    }
    atexit(host_audio_close);
}

void host_audio_push(const int16_t *stereo, int frames) {
    if (!audio_tried) audio_open();
    if (wav) { fwrite(stereo, 4, (size_t)frames, wav); wav_bytes += (uint32_t)frames * 4; }
    if (astream) {
        /* Keep at most ~120 ms queued: when fast-forwarding, drop audio instead of lagging. */
        if (SDL_GetAudioStreamQueued(astream) > 44100 * 4 / 8) return;
        SDL_PutAudioStreamData(astream, stereo, frames * 4);
    }
}

/* Scripted input for headless tests: --press FRAME:BUTTON[:N] holds BUTTON for N frames (default 6). */
#define MAX_PRESSES 256
static struct { int frame; int bit; int len; } presses[MAX_PRESSES];
static int n_presses;
static int quiet_from;       /* first frame after the last scripted press */

/* --aim FRAME:DX:DY:N: move the "mouse" by DX,DY counts every frame for N frames (tests). */
#define MAX_AIMS 64
static struct { int frame, n; float dx, dy; } aims[MAX_AIMS];
static int n_aims;
int host_add_aim(const char *spec) {
    if (n_aims >= MAX_AIMS) return 0;
    if (sscanf(spec, "%d:%f:%f:%d", &aims[n_aims].frame, &aims[n_aims].dx, &aims[n_aims].dy, &aims[n_aims].n) != 4) return 0;
    if (aims[n_aims].frame + aims[n_aims].n > quiet_from) quiet_from = aims[n_aims].frame + aims[n_aims].n;
    n_aims++;
    return 1;
}

/* --ramdump FRAME:FILE: save main RAM (2 MB) at the end of FRAME. */
#define MAX_DUMPS 256
static struct { int frame; char path[256]; } ramdumps[MAX_DUMPS];
static int n_ramdumps;
int host_add_ramdump(const char *spec) {
    int frame, used = 0;
    if (n_ramdumps >= MAX_DUMPS || sscanf(spec, "%d:%n", &frame, &used) != 1 || !used) return 0;
    ramdumps[n_ramdumps].frame = frame;
    snprintf(ramdumps[n_ramdumps].path, sizeof ramdumps[n_ramdumps].path, "%s", spec + used);
    n_ramdumps++;
    return 1;
}
static void do_ramdumps(int frame) {
    for (int i = 0; i < n_ramdumps; i++) {
        if (ramdumps[i].frame != frame) continue;
        FILE *f = fopen(ramdumps[i].path, "wb");
        if (f) { fwrite(psx_ram, 1, PSX_RAM_SIZE, f); fclose(f); }
    }
}

int host_add_press(const char *spec) {
    static const char *names[16] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                    "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};
    int frame, len = 6; char name[16];
    if (n_presses >= MAX_PRESSES || sscanf(spec, "%d:%15[a-z0-9]:%d", &frame, name, &len) < 2) return 0;
    for (int b = 0; b < 16; b++)
        if (!strcmp(name, names[b])) {
            presses[n_presses].frame = frame; presses[n_presses].bit = b; presses[n_presses].len = len; n_presses++;
            if (frame + len > quiet_from) quiet_from = frame + len;
            return 1;
        }
    return 0;
}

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

static void save_bmp(const char *path) {
    SDL_Surface *s = SDL_CreateSurfaceFrom(last_w, last_h, SDL_PIXELFORMAT_XBGR8888, frame_rgba, last_w * 4);
    if (s) { SDL_SaveBMP(s, path); SDL_DestroySurface(s); }
}

static void dump_bmp(void) {
    if (g_dump_path) save_bmp(g_dump_path);
}

void host_save_shot_now(void) { dump_bmp(); }

/* rows[j]: VRAM line shown on output line j, or -1 for black. Output columns
 * [x_skip, x_skip + x_count) show VRAM from column x; the rest are black. */
void host_present(const uint16_t *vram_base, const int *rows, int x, int x_skip, int x_count,
                  int w, int h, int rgb24, int enabled) {
    if (h > 256 && !(h == 512)) h = 256;
    for (int j = 0; j < h; j++) {
        uint32_t *out = frame_rgba + j * w;
        memset(out, 0, (size_t)w * 4);
        if (!enabled || rows[j] < 0) continue;
        const uint16_t *row = vram_base + (rows[j] & 511) * 1024;
        out += x_skip;
        if (rgb24) {
            const uint8_t *b = (const uint8_t *)row;
            for (int i = 0; i < x_count; i++) {
                int o = (x * 2 + i * 3) & 2047;
                out[i] = (uint32_t)b[o] | ((uint32_t)b[(o + 1) & 2047] << 8) | ((uint32_t)b[(o + 2) & 2047] << 16);
            }
        } else {
            for (int i = 0; i < x_count; i++) {
                uint16_t p = row[(x + i) & 1023];
                uint32_t r = (p & 31) << 3, g = ((p >> 5) & 31) << 3, b = ((p >> 10) & 31) << 3;
                out[i] = r | (g << 8) | (b << 16);
            }
        }
    }
    last_w = w; last_h = h;
    spu_catch_up();
    aim_vblank();
    for (int i = 0; i < n_aims; i++)
        if (frame_count >= aims[i].frame && frame_count < aims[i].frame + aims[i].n) aim_mouse(aims[i].dx, aims[i].dy);
    frame_count++;
    if (g_trace_from && frame_count == g_trace_from) g_trace = 1;
    TRACE("[frame] %d\n", frame_count);
    diag_tick(frame_count);
    do_ramdumps(frame_count);
    diag_frame(frame_rgba, w * h, frame_count, quiet_from);
    if (!g_headless) {
        ensure_window(w, h);
        SDL_SetRenderLogicalPresentation(ren, w, h > 256 ? h / 2 : h, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        SDL_UpdateTexture(tex, NULL, frame_rgba, w * 4);
        SDL_RenderClear(ren);
        SDL_RenderTexture(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
        /* Pace to the PAL video rate unless fast-forwarding (Tab held or --turbo). */
        static uint64_t next_ns;
        const bool *k = SDL_GetKeyboardState(NULL);
        if (!g_turbo && !k[SDL_SCANCODE_TAB]) {
            uint64_t now = SDL_GetTicksNS(), period = 1000000000ull / 50;
            if (next_ns == 0 || now > next_ns + period * 4) next_ns = now;
            next_ns += period;
            if (next_ns > now) SDL_DelayPrecise(next_ns - now);
        } else {
            next_ns = 0;
        }
    }
    if (g_dump_path && g_shot_every && frame_count % g_shot_every == 0) {
        char path[512];
        const char *dot = strrchr(g_dump_path, '.');
        int stem = dot ? (int)(dot - g_dump_path) : (int)strlen(g_dump_path);
        snprintf(path, sizeof path, "%.*s-%05d.bmp", stem, g_dump_path, frame_count);
        save_bmp(path);
    }
    if (g_frame_limit && frame_count >= g_frame_limit) {
        dump_bmp();
        fprintf(stderr, "[host] frame limit %d reached\n", g_frame_limit);
        fflush(stderr);
        exit(0);
    }
}

static int paused;
static int captured;          /* mouse captured for aiming */

static void set_captured(int on) {
    if (!win || on == captured) return;
    captured = on;
    SDL_SetWindowRelativeMouseMode(win, on);
    input_mouse_buttons(0);
}

static void set_paused(int on) {
    if (on == paused) return;
    paused = on;
    diag_pause(on);
    if (astream) { if (on) SDL_PauseAudioStreamDevice(astream); else SDL_ResumeAudioStreamDevice(astream); }
    if (win) SDL_SetWindowTitle(win, on ? "armored-core-recomp (paused)" : "armored-core-recomp");
}

static int handle(const SDL_Event *e) {
    switch (e->type) {
    case SDL_EVENT_QUIT: dump_bmp(); return 1;
    case SDL_EVENT_GAMEPAD_ADDED: input_gamepad_added(e->gdevice.which); break;
    case SDL_EVENT_GAMEPAD_REMOVED: input_gamepad_removed(e->gdevice.which); break;
    case SDL_EVENT_WINDOW_FOCUS_LOST: case SDL_EVENT_WINDOW_MINIMIZED:
        set_captured(0);
        if (g_pause_unfocused && !g_headless) set_paused(1);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (!captured) { if (e->button.button == SDL_BUTTON_LEFT) set_captured(1); break; } /* this click only captures */
        input_mouse_buttons(SDL_GetMouseState(NULL, NULL));
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (captured) input_mouse_buttons(SDL_GetMouseState(NULL, NULL));
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (captured) aim_mouse(e->motion.xrel, e->motion.yrel);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (captured && e->wheel.y != 0) input_mouse_wheel();
        break;
    case SDL_EVENT_KEY_DOWN:
        if (e->key.scancode == SDL_SCANCODE_ESCAPE) set_captured(0);
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: case SDL_EVENT_WINDOW_RESTORED:
        set_paused(0);
        break;
    }
    return 0;
}

/* Called once per frame. While paused (window in the background), blocks here
 * without using the CPU; emulated time simply stops. */
int host_poll(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) if (handle(&e)) return 1;
    while (paused) {
        if (!SDL_WaitEvent(&e)) break;
        if (handle(&e)) return 1;
    }
    return 0;
}

/* Pad 1 (active-low bits): scripted presses plus keyboard and gamepads (input.c). */
uint16_t host_pad_buttons(int port) {
    if (port != 0) return 0xFFFF;
    uint16_t scripted = 0xFFFF;
    for (int i = 0; i < n_presses; i++)
        if (frame_count >= presses[i].frame && frame_count < presses[i].frame + presses[i].len)
            scripted &= (uint16_t)~(1u << presses[i].bit);
    if (g_headless) return scripted;
    return scripted & input_buttons();
}
