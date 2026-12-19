/* Host side: SDL window, frame presentation, audio output, input polling, screenshots. */
#include "hw.h"
#include "glr.h"

#include <SDL3/SDL.h>
#include <string.h>

static SDL_Window *win;
static int win_shown;          /* has had a frame (a headless window never shows) */
static uint32_t *shot_rgba;    /* hi-res frame read back from the graphics card */
static size_t shot_cap;

void overlay_init(SDL_Window *win, void *gl_context);
int overlay_is_open(void);
int overlay_quit_requested(void);
void overlay_set_open(int on);
int overlay_event(const SDL_Event *e);
void overlay_draw(void);
void overlay_select_tab(int tab);
static void overlay_shot(void);
static uint32_t *frame_rgba;
static size_t frame_cap;
static int frame_ws;           /* the frame on screen was drawn widescreen */
static uint64_t host_paced_ns;  /* time spent waiting for the video rate */
static uint64_t host_show_ns;   /* time spent uploading and presenting frames */
static uint64_t gap_max_ns, last_present_ns;
static int perf_on(void) { static int on = -1; if (on < 0) on = getenv("AC_PERF") != NULL; return on; }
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
        if (astream) { SDL_ResumeAudioStreamDevice(astream); fprintf(stderr, "[audio] %s\n", SDL_GetCurrentAudioDriver()); }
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
/* Tests: --slot2 FRAME:WHICH changes the card in slot 2, as the settings do. */
static struct { int frame, which; } swaps[8];
static int n_swaps;
int host_add_slot2(const char *spec) {
    if (n_swaps >= 8 || sscanf(spec, "%d:%d", &swaps[n_swaps].frame, &swaps[n_swaps].which) != 2 ||
        swaps[n_swaps].which < 0 || swaps[n_swaps].which > 2) return 0;
    n_swaps++;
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

/* Tell the player why the program stops (tests only get the text). */
void host_error(const char *text) {
    fprintf(stderr, "%s\n", text);
    if (!g_headless) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Armored Core", text, win);
}

/* The window and its OpenGL 3.3 context; called once at start-up (before the
 * resolution is set: the graphics card's hi-res copy lives in this context).
 * Headless runs that use the graphics card get a hidden window. */
void host_video_init(void) {
    if (win) return;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    win = SDL_CreateWindow("armored-core-recomp", 960, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!win) { fprintf(stderr, "[host] no window: %s\n", SDL_GetError()); exit(1); }
    if (!glr_init(win)) {
        fprintf(stderr, "[host] no OpenGL 3.3: %s\n", SDL_GetError());
        host_error("OpenGL 3.3 is needed to show the game. Updating the graphics driver may help.");
        exit(1);
    }
    if (!g_headless) overlay_init(win, glr_context());
}

static void ensure_window(void) {
    if (g_headless || win_shown || !win) return;
    win_shown = 1;
    SDL_ShowWindow(win);
    if (g_fullscreen) SDL_SetWindowFullscreen(win, true);
}

void host_toggle_fullscreen(void) {
    g_fullscreen = !g_fullscreen;
    if (win) SDL_SetWindowFullscreen(win, g_fullscreen);
}

/* Where the picture goes in the window: the PAL TV picture is 4:3 (16:9 with the
 * widescreen hack), centred, as large as fits. */
static SDL_FRect picture_rect(void) {
    int ow = 0, oh = 0;
    SDL_GetWindowSizeInPixels(win, &ow, &oh);
    float ar = frame_ws ? 16.0f / 9.0f : 4.0f / 3.0f;
    float pw = (float)ow, ph = pw / ar;
    if (ph > (float)oh) { ph = (float)oh; pw = ph * ar; }
    SDL_FRect r = {((float)ow - pw) / 2, ((float)oh - ph) / 2, pw, ph};
    return r;
}

/* Draw the current frame (already handed to glr) into the window, with black around it. */
static void draw_window(void) {
    int ow = 0, oh = 0;
    SDL_GetWindowSizeInPixels(win, &ow, &oh);
    SDL_FRect r = picture_rect();
    glr_present_to_window(ow, oh, (int)(r.x + 0.5f), (int)(r.y + 0.5f), (int)(r.w + 0.5f), (int)(r.h + 0.5f), g_linear_filter);
}

static void save_bmp(const char *path) {
    if (g_gl_frame && glr_ready() && glr_scale() > 1) {   /* the hi-res picture from the graphics card */
        int w, h;
        if (!glr_read_frame(&shot_rgba, &shot_cap, &w, &h)) return;
        SDL_Surface *s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_XBGR8888, shot_rgba, w * 4);
        if (s) { SDL_SaveBMP(s, path); SDL_DestroySurface(s); }
        return;
    }
    SDL_Surface *s = SDL_CreateSurfaceFrom(last_w, last_h, SDL_PIXELFORMAT_XBGR8888, frame_rgba, last_w * 4);
    if (s) { SDL_SaveBMP(s, path); SDL_DestroySurface(s); }
}

static void dump_bmp(void) {
    if (g_dump_path) save_bmp(g_dump_path);
}

void host_save_shot_now(void) { dump_bmp(); }

/* Show the last software picture again (after switching away from the graphics
 * card's copy while paused; the next frame replaces it). */
void host_reshow(void) {
    g_gl_frame = 0;
    if (glr_ready() && frame_rgba) glr_frame_rgba(frame_rgba, last_w, last_h);
}

/* Missions are 16:9 by narrowing the 3D (gte.c), menus by narrowing the finished picture
 * (glr.c). The area map is part of a mission but flat text and lines around a small model:
 * shown like a menu, where that works (not at 1x nor in the software renderer). */
void ws_update(void) {
    /* AC_WS_FROM=N (tests): widescreen only from frame N, to compare one game state both ways */
    static int ws_from = -2;
    if (ws_from == -2) { const char *e = getenv("AC_WS_FROM"); ws_from = e ? atoi(e) : 0; }
    int on = g_widescreen && frame_count >= ws_from;
    int map_menu = g_map == 2 && g_gpu_renderer && glr_ready() && gpu_scale() > 1;
    g_ws_now = on && !map_menu && (g_map || aim_in_mission() || wshud_recent());
    g_wide_menus = on && !g_ws_now;
}

/* rows[j]: VRAM line shown on output line j, or -1 for black. Output columns
 * [x_skip, x_skip + x_count) show VRAM from column x; the rest are black. */
void host_present(const uint16_t *base, int stride, const int *rows, int x, int x_skip, int x_count,
                  int w, int h, int rgb24, int enabled) {
    if ((size_t)w * h > frame_cap) {
        free(frame_rgba);
        frame_cap = (size_t)w * h;
        frame_rgba = malloc(frame_cap * 4);
    }
    for (int j = 0; j < h; j++) {
        uint32_t *out = frame_rgba + j * w;
        memset(out, 0, (size_t)w * 4);
        if (!enabled || rows[j] < 0) continue;
        const uint16_t *row = base + (size_t)rows[j] * stride;
        out += x_skip;
        if (rgb24) {
            const uint8_t *b = (const uint8_t *)row;
            for (int i = 0; i < x_count; i++) {
                int o = (x * 2 + i * 3) & 2047;
                out[i] = (uint32_t)b[o] | ((uint32_t)b[(o + 1) & 2047] << 8) | ((uint32_t)b[(o + 2) & 2047] << 16);
            }
        } else {
            static uint32_t lut[32768];
            if (!lut[32767])
                for (uint32_t p = 0; p < 32768; p++)
                    lut[p] = ((p & 31) << 3) | (((p >> 5) & 31) << 11) | (((p >> 10) & 31) << 19);
            for (int i = 0, k = x; i < x_count; i++, k++) {
                if (k >= stride) k -= stride;
                out[i] = lut[row[k] & 0x7FFF];
            }
        }
    }
    last_w = w; last_h = h;
    spu_catch_up();
    frame_ws = g_ws_now || (g_map && g_wide_menus) || (g_gl_frame && glr_frame_wide());   /* (menus) */
    aim_vblank();
    discord_vblank();
    {   /* a frame the game drew nothing in (the pause screen: the last mission picture
         * stays up) keeps the widescreen choice: it is still the same picture */
        static unsigned seen = ~0u;
        if (g_gpu_cmds != seen) { seen = g_gpu_cmds; ws_update(); }
    }
    for (int i = 0; i < n_aims; i++)
        if (frame_count >= aims[i].frame && frame_count < aims[i].frame + aims[i].n) aim_mouse(aims[i].dx, aims[i].dy);
    frame_count++;
    {   /* AC_PERF=1: report the emulation time per 100 frames (excluding frame pacing) */
        static uint64_t t0;
        if (perf_on() && frame_count % 100 == 0) {
            uint64_t t = SDL_GetTicksNS();
            if (t0) fprintf(stderr, "[perf] frames %d-%d: %.2f ms/frame busy (%.2f presenting), %.2f ms apart, worst %.1f (%dx%d)\n",
                            frame_count - 100, frame_count, (double)(t - t0 - host_paced_ns) / 1e8, (double)host_show_ns / 1e8,
                            (double)(t - t0) / 1e8, (double)gap_max_ns / 1e6, w, h);
            t0 = t; host_paced_ns = host_show_ns = gap_max_ns = 0;
        }
    }
    if (g_trace_from && frame_count == g_trace_from) g_trace = 1;
    if (!g_headless) overlay_shot();
    TRACE("[frame] %d\n", frame_count);
    diag_tick(frame_count);
    do_ramdumps(frame_count);
    for (int i = 0; i < n_swaps; i++) if (swaps[i].frame == frame_count) memcard_slot2(swaps[i].which);
    diag_frame(frame_rgba, w * h, frame_count, quiet_from);
    if (glr_ready() && !g_gl_frame) glr_frame_rgba(frame_rgba, w, h);
    if (!g_headless) {
        uint64_t show0 = SDL_GetTicksNS();
        ensure_window();
        draw_window();
        /* Pace to the PAL video rate unless fast-forwarding (Tab held or --turbo):
         * the frame is ready, so wait for its slot and then show it. Showing
         * first and waiting after would make each frame late by however long
         * the next one takes to emulate, which varies a lot in this game. */
        uint64_t drawn = SDL_GetTicksNS(), waited = 0;
        static uint64_t next_ns;
        const bool *k = SDL_GetKeyboardState(NULL);
        if (!g_turbo && !k[SDL_SCANCODE_TAB]) {
            uint64_t period = 1000000000ull / g_video_fps;
            if (next_ns == 0 || drawn > next_ns + period * 4) next_ns = drawn;  /* fell far behind: restart */
            else next_ns += period;
            if (next_ns > drawn) { SDL_DelayPrecise(next_ns - drawn); waited = SDL_GetTicksNS() - drawn; }
        } else {
            next_ns = 0;
        }
        SDL_GL_SwapWindow(win);
        uint64_t shown = SDL_GetTicksNS();
        host_paced_ns += waited;
        host_show_ns += shown - show0 - waited;
        if (last_present_ns && shown - last_present_ns > gap_max_ns) gap_max_ns = shown - last_present_ns;
        if (perf_on() && last_present_ns && shown - last_present_ns > 25000000ull)
            fprintf(stderr, "[perf] frame %d shown %.1f ms after the last: emulation %.1f, drawing %.1f, waited %.1f\n",
                    frame_count, (double)(shown - last_present_ns) / 1e6, (double)(show0 - last_present_ns) / 1e6,
                    (double)(shown - show0 - waited) / 1e6, (double)waited / 1e6);
        last_present_ns = shown;
    }
    static int shots_from = -1;   /* AC_SHOTS_FROM=N: --shots only from frame N on */
    if (shots_from < 0) { const char *e = getenv("AC_SHOTS_FROM"); shots_from = e ? atoi(e) : 0; }
    if (g_dump_path && g_shot_every && frame_count >= shots_from && frame_count % g_shot_every == 0) {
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
static int recapture;         /* released because a menu came up: capture again in the mission */

static void set_captured(int on) {
    if (!win || on == captured) return;
    captured = on;
    SDL_SetWindowRelativeMouseMode(win, on);
    input_mouse_buttons(0);
}

/* The sound (and the stall watchdog) stop while the game does: in the background or with
 * the settings open. Called whenever either may have changed; the settings can also
 * close themselves (their Resume button). */
static void update_stopped(void) {
    static int stopped;
    int on = paused || overlay_is_open();
    if (on == stopped) return;
    stopped = on;
    diag_pause(on);
    if (astream) { if (on) SDL_PauseAudioStreamDevice(astream); else SDL_ResumeAudioStreamDevice(astream); }
}

static void set_paused(int on) {
    if (on == paused) return;
    paused = on;
    update_stopped();
    if (win) SDL_SetWindowTitle(win, on ? "armored-core-recomp (paused)" : "armored-core-recomp");
}

static void set_overlay(int on) {
    if (!win || on == overlay_is_open()) return;
    if (on) set_captured(0);
    overlay_set_open(on);
    update_stopped();
}

/* The last game frame (and the overlay, if open) again: used while the game is paused. */
static void redraw(void) {
    if (!win_shown) return;
    draw_window();
    overlay_draw();
    SDL_GL_SwapWindow(win);
}

/* Test aid: AC_OVERLAY_SHOT=FRAME[:TAB] opens the settings at FRAME (on tab
 * 0-4, 5: CRT, 6: Debug, 7: Sound; -1: only the game picture, without the settings), saves the window to
 * build/overlay.bmp and exits. */
static void overlay_shot(void) {
    static int at = -2, tab;
    if (at == -2) {
        const char *e = getenv("AC_OVERLAY_SHOT");
        at = -1;
        if (e) { at = atoi(e); const char *c = strchr(e, ':'); tab = c ? atoi(c + 1) : 0; }
    }
    if (at < 0 || frame_count != at) return;
    ensure_window();
    if (tab >= 0) set_overlay(1);
    for (int i = 0; i < 4; i++) {
        overlay_select_tab(tab);
        SDL_Event e;
        while (SDL_PollEvent(&e)) {}
        redraw();
    }
    /* draw once more without presenting, and read that back */
    draw_window();
    overlay_draw();
    int ow = 0, oh = 0;
    SDL_GetWindowSizeInPixels(win, &ow, &oh);
    uint32_t *px = malloc((size_t)ow * oh * 4);
    if (px && glr_read_window(px, ow, oh)) {
        SDL_Surface *shot = SDL_CreateSurfaceFrom(ow, oh, SDL_PIXELFORMAT_XBGR8888, px, ow * 4);
        if (shot) { SDL_SaveBMP(shot, "build/overlay.bmp"); SDL_DestroySurface(shot); }
    }
    free(px);
    fprintf(stderr, "[host] overlay shot saved\n");
    exit(0);
}

static int handle(const SDL_Event *e) {
    if (e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_F1 && !e->key.repeat) {
        set_overlay(!overlay_is_open());
        return 0;
    }
    if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
        (e->gbutton.button == SDL_GAMEPAD_BUTTON_START || e->gbutton.button == SDL_GAMEPAD_BUTTON_BACK)) {
        SDL_Gamepad *pad = SDL_GetGamepadFromID(e->gbutton.which);
        if (pad && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START) && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK)) {
            set_overlay(!overlay_is_open());
            return 0;
        }
    }
    if (overlay_is_open() && e->type != SDL_EVENT_QUIT && e->type != SDL_EVENT_GAMEPAD_ADDED &&
        e->type != SDL_EVENT_GAMEPAD_REMOVED) {
        if (e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_F11) host_toggle_fullscreen();
        if (e->type == SDL_EVENT_WINDOW_FOCUS_LOST || e->type == SDL_EVENT_WINDOW_MINIMIZED) {
            if (g_pause_unfocused && !g_headless) set_paused(1);
        } else if (e->type == SDL_EVENT_WINDOW_FOCUS_GAINED || e->type == SDL_EVENT_WINDOW_RESTORED) set_paused(0);
        overlay_event(e);
        return 0;
    }
    switch (e->type) {
    case SDL_EVENT_QUIT: dump_bmp(); return 1;
    case SDL_EVENT_GAMEPAD_ADDED: input_gamepad_added(e->gdevice.which); break;
    case SDL_EVENT_GAMEPAD_REMOVED: input_gamepad_removed(e->gdevice.which); break;
    case SDL_EVENT_WINDOW_FOCUS_LOST: case SDL_EVENT_WINDOW_MINIMIZED:
        set_captured(0);
        if (g_pause_unfocused && !g_headless) set_paused(1);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        /* in menus clicks are buttons; in a mission the first click only captures */
        if (!captured && !input_menu_mode()) { if (e->button.button == SDL_BUTTON_LEFT) set_captured(1); break; }
        input_mouse_buttons(SDL_GetMouseState(NULL, NULL));
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (captured || input_menu_mode()) input_mouse_buttons(SDL_GetMouseState(NULL, NULL));
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (captured) aim_mouse(e->motion.xrel, e->motion.yrel);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if ((captured || input_menu_mode()) && e->wheel.y != 0) input_mouse_wheel(e->wheel.y > 0 ? 1 : -1);
        break;
    case SDL_EVENT_KEY_DOWN:
        if (e->key.scancode == SDL_SCANCODE_ESCAPE) { set_captured(0); recapture = 0; }
        if (e->key.scancode == SDL_SCANCODE_F11 ||
            (e->key.scancode == SDL_SCANCODE_RETURN && (e->key.mod & SDL_KMOD_ALT) && !e->key.repeat))
            host_toggle_fullscreen();
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: case SDL_EVENT_WINDOW_RESTORED:
        set_paused(0);
        break;
    }
    return 0;
}

/* The mouse is not needed in menus (or the pause screen): let it go there, and
 * take it again when the mission continues, unless the player released it. */
static void menu_mouse(void) {
    if (!win || g_headless) return;
    int menu = input_menu_mode();
    if (menu && captured) { set_captured(0); recapture = 1; }
    else if (!menu && recapture && !captured && !paused && !overlay_is_open() &&
             (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS)) { set_captured(1); recapture = 0; }
}

/* Called once per frame. While paused (window in the background), blocks here
 * without using the CPU; emulated time simply stops. */
int host_poll(void) {
    SDL_Event e;
    menu_mouse();
    while (SDL_PollEvent(&e)) if (handle(&e)) return 1;
    while (paused || overlay_is_open()) {
        if (overlay_is_open()) {
            /* redraw at about 60 Hz while the settings are open */
            if (SDL_WaitEventTimeout(&e, 16)) {
                if (handle(&e)) return 1;
                while (SDL_PollEvent(&e)) if (handle(&e)) return 1;
            }
            if (overlay_quit_requested()) { dump_bmp(); return 1; }
            redraw();
            update_stopped();      /* the Resume button closes them while drawing */
            continue;
        }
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
