/* acrecomp entry point.
 *
 *   acrecomp --smoke                       init SDL and the runtime, then exit
 *   acrecomp --boot EXE --cue CUE [opts]   run the recompiled game
 *     --headless       no window
 *     --frames N       exit after N video frames
 *     --dump FILE.bmp  save the last frame when exiting
 *     --shots N        with --dump, also save FILE-NNNNN.bmp every N frames
 *     --saves DIR      memory card folder (default: saves)
 *     --trace-from N   start tracing at frame N
 *     --turbo          don't pace to 50 fps (hold Tab for the same in a window)
 *     --press F:BTN    hold pad button BTN (start, cross, up, ...) for 6 frames from frame F
 *     --wav FILE       also write the audio to FILE (works with --headless)
 *     --mute           no audio output
 *     --stall N        headless: stop (exit 4) if the picture is unchanged for N frames
 *                      after the last --press (default 500; 0 = never)
 *     --config FILE    controls file (default acrecomp.ini, written on first run)
 *     --aim F:DX:DY:N  move the mouse by DX,DY counts each frame for N frames (tests)
 *     --ramdump F:FILE save main RAM to FILE at frame F (for finding game variables)
 *     --scale N        internal resolution scale 1-8 (headless default 1)
 *     --widescreen     16:9 hack
 *     --full-detail 0|1 detailed models at any distance (default 1)
 *     --subpixel 0|1    sub-pixel vertex positions above 1x (default 1)
 *     --perspective 0|1 textures with correct perspective above 1x (default 1)
 *     --double-sided 0|1 models drawn two-sided (default 1)
 *     --trace          log hardware and BIOS activity
 */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

void runtime_init(void);
int runtime_function_count(void);
int runtime_boot(const char *exe_path, const char *cue_path);
void memcard_init(const char *dir);
void host_audio_close(void);

extern int g_headless, g_frame_limit, g_trace;
extern int g_language;
int language_from_name(const char *name);
extern int g_render_scale, g_widescreen, g_full_detail, g_subpixel, g_perspective, g_double_sided, g_gpu_renderer, g_antialias, g_skip_intros, g_interp;
void host_video_init(void);
void gpu_set_scale(int scale);
extern const char *g_dump_path;
extern int g_shot_every, g_turbo, g_trace_from, g_mute;
extern const char *g_wav_path;
extern int g_stall_frames;
void diag_start_watchdog(void);
void input_init(const char *ini_path);
void input_set_graphics(const char *kv);
int host_add_press(const char *spec);
int host_add_ramdump(const char *spec);
int host_add_aim(const char *spec);

int main(int argc, char **argv) {
    const char *exe = NULL, *cue = NULL, *saves_dir = "saves", *config = "acrecomp.ini";
    int smoke = 0, cli_scale = 0, cli_widescreen = -1, cli_detail = -1, cli_subpixel = -1, cli_persp = -1, cli_double = -1, cli_renderer = -1, cli_aa = -1, cli_skip = -1, cli_lang = -2, cli_smooth = -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--smoke")) smoke = 1;
        else if (!strcmp(argv[i], "--boot") && i + 1 < argc) exe = argv[++i];
        else if (!strcmp(argv[i], "--cue") && i + 1 < argc) cue = argv[++i];
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) g_frame_limit = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) g_dump_path = argv[++i];
        else if (!strcmp(argv[i], "--shots") && i + 1 < argc) g_shot_every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--turbo")) g_turbo = 1;
        else if (!strcmp(argv[i], "--trace-from") && i + 1 < argc) g_trace_from = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--saves") && i + 1 < argc) saves_dir = argv[++i];
        else if (!strcmp(argv[i], "--press") && i + 1 < argc) {
            if (!host_add_press(argv[++i])) { fprintf(stderr, "bad --press %s\n", argv[i]); return 2; }
        }
        else if (!strcmp(argv[i], "--trace")) g_trace = 1;
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) g_wav_path = argv[++i];
        else if (!strcmp(argv[i], "--mute")) g_mute = 1;
        else if (!strcmp(argv[i], "--config") && i + 1 < argc) config = argv[++i];
        else if (!strcmp(argv[i], "--aim") && i + 1 < argc) {
            if (!host_add_aim(argv[++i])) { fprintf(stderr, "bad --aim %s\n", argv[i]); return 2; }
        }
        else if (!strcmp(argv[i], "--ramdump") && i + 1 < argc) {
            if (!host_add_ramdump(argv[++i])) { fprintf(stderr, "bad --ramdump %s\n", argv[i]); return 2; }
        }
        else if (!strcmp(argv[i], "--stall") && i + 1 < argc) g_stall_frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) cli_scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--widescreen")) cli_widescreen = 1;
        else if (!strcmp(argv[i], "--full-detail") && i + 1 < argc) cli_detail = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--perspective") && i + 1 < argc) cli_persp = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--subpixel") && i + 1 < argc) cli_subpixel = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--double-sided") && i + 1 < argc) cli_double = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--skip-intros") && i + 1 < argc) cli_skip = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--language") && i + 1 < argc) cli_lang = language_from_name(argv[++i]);
        else if (!strcmp(argv[i], "--antialias") && i + 1 < argc) cli_aa = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--set") && i + 1 < argc) input_set_graphics(argv[++i]);
        else if (!strcmp(argv[i], "--smooth-motion") && i + 1 < argc) cli_smooth = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--renderer") && i + 1 < argc) { i++; cli_renderer = !strcmp(argv[i], "gpu"); }
    }

    /* gamepads keep working while the window is in the background (with
     * pause_unfocused = false; otherwise the game is paused anyway) */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (!SDL_Init((g_headless ? 0 : SDL_INIT_VIDEO | SDL_INIT_AUDIO) | SDL_INIT_GAMEPAD)) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    runtime_init();
    SDL_Log("%d recompiled functions linked", runtime_function_count());

    int count = 0;
    SDL_JoystickID *pads = SDL_GetGamepads(&count);
    SDL_Log("%d gamepad(s) connected", count);
    SDL_free(pads);

    int rc = 0;
    if (exe) {
        memcard_init(saves_dir);
        if (!g_headless) input_init(config);
        else g_render_scale = 1;           /* tests compare pictures at the original size */
        if (cli_scale) g_render_scale = cli_scale;
        if (cli_widescreen >= 0) g_widescreen = cli_widescreen;
        if (cli_detail >= 0) g_full_detail = cli_detail;
        if (cli_subpixel >= 0) g_subpixel = cli_subpixel;
        if (cli_persp >= 0) g_perspective = cli_persp;
        if (cli_double >= 0) g_double_sided = cli_double;
        if (cli_renderer >= 0) g_gpu_renderer = cli_renderer;
        if (cli_aa >= 0) g_antialias = cli_aa;
        if (cli_smooth >= 0) g_interp = cli_smooth;
        else if (g_headless) g_interp = 0;        /* tests compare the game's own pictures */
        if (cli_lang > -2) g_language = cli_lang;
        if (cli_skip >= 0) g_skip_intros = cli_skip;
        else if (g_headless) g_skip_intros = 0;   /* test scripts are timed for the full intro */
        /* the window (and OpenGL); headless runs only need it to draw above 1x on the graphics card */
        if (!g_headless || (g_gpu_renderer && g_render_scale > 1)) {
            if (g_headless && !SDL_InitSubSystem(SDL_INIT_VIDEO)) { SDL_Log("no video: %s", SDL_GetError()); return 1; }
            host_video_init();
        }
        gpu_set_scale(g_render_scale);
        diag_start_watchdog();
        rc = runtime_boot(exe, cue);
    }
    else if (!smoke) SDL_Log("nothing to do: pass --boot EXE --cue CUE (see README)");
    host_audio_close();
    SDL_Quit();
    return rc;
}
