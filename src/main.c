/* acrecomp entry point.
 *
 *   acrecomp                               play: finds the disc in game/ by itself
 *   acrecomp --smoke                       init SDL and the runtime, then exit
 *   acrecomp --boot EXE --cue CUE [opts]   run the recompiled game with these files
 *
 * "Armored Core.exe" ("Armored Core" on Linux) is the same program without a console
 * window (ACRECOMP_PLAYER); it writes its messages to acrecomp.log.
 *
 *     --headless       no window
 *     --frames N       exit after N video frames
 *     --dump FILE.bmp  save the last frame when exiting
 *     --shots N        with --dump, also save FILE-NNNNN.bmp every N frames
 *     --saves DIR      memory card folder (default: the disc's, game.txt: saves, saves-us, saves-phantasma)
 *     --import-saves DIR  the earlier game's folder (default: the disc's; none with --saves)
 *     --slot2 F:N      from frame F slot 2 holds the earlier game's card N (1, 2; 0: its own)
 *     --disc ID        with several discs in game/, play this one (ac1-eu, ac1-us; default: the first)
 *     --trace-from N   start tracing at frame N
 *     --turbo          don't pace to 50 (60) fps (hold Tab for the same in a window)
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
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#include "game.h"
static unsigned char probe[0x200000];


int cdrom_open(const char *cue_path);
unsigned cdrom_load_file(const char *name, unsigned char *buf, unsigned max);
void host_error(const char *text);
void runtime_init(void);
int runtime_function_count(void);
int runtime_boot(const char *exe_path, const char *cue_path);
void memcard_init(const char *dir, const char *import_dir);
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
int host_add_slot2(const char *spec);
int host_add_aim(const char *spec);

#ifdef ACRECOMP_PLAYER
static int has_terminal(void) {
#ifdef _WIN32
    return 0;
#else
    return isatty(2);
#endif
}
#endif

/* Make dir (UTF-8) the working folder, so saves/ and acrecomp.ini are found there. */
static int enter_folder(const char *dir) {
#ifdef _WIN32
    wchar_t *w = (wchar_t *)SDL_iconv_string("UTF-16LE", "UTF-8", dir, SDL_strlen(dir) + 1);
    int ok = w && _wchdir(w) == 0;
    SDL_free(w);
    return ok;
#else
    return chdir(dir) == 0;
#endif
}

/* The built-in disc whose program is on the disc image now open, or NULL. */
static const GameInfo *probe_disc(void) {
    for (unsigned g = 0; g < recomp_game_count; g++)
        if (cdrom_load_file(recomp_games[g]->exe, probe, sizeof probe)) return recomp_games[g];
    return NULL;
}

#ifdef ACRECOMP_DISC
static const char *const only_disc = ACRECOMP_DISC;   /* a program for one game: never plays another */
#else
static const char *const only_disc = NULL;
#endif

/* "Armored Core (Europe, SCES-00842)", for every disc built in */
static void list_discs(char *out, size_t size) {
    out[0] = 0;
    for (unsigned g = 0; g < recomp_game_count; g++) {
        size_t n = strlen(out);
        if (only_disc && SDL_strcasecmp(only_disc, recomp_games[g]->id)) continue;
        snprintf(out + n, size - n, "%s%s (%s, %s)", n ? (g + 1 == recomp_game_count ? " or " : ", ") : "",
                 recomp_games[g]->title, recomp_games[g]->region, recomp_games[g]->volume);
    }
}

/* Started without files (double-click): look for game/ next to the program or in a folder
 * above it and take the first disc image with the game on it. The folder with game/ in it
 * becomes the working folder. Returns 1 if found, 0 without a game/ disc, -1 wrong disc. */
/* With several supported discs in game/: the one named by --disc, else the lowest rank
 * (game.txt: the US release first, as its saves carry over to Project Phantasma). */
static const char *want_disc;
static int disc_rank(const GameInfo *g) {
    if (want_disc && !SDL_strcasecmp(want_disc, g->id)) return -1;
    return (int)g->rank;
}

static int find_game(char *cue, size_t size) {
    char dir[1024];
    int rc = 0;
    SDL_strlcpy(dir, SDL_GetBasePath() ? SDL_GetBasePath() : "./", sizeof dir);
    for (char *end = dir + strlen(dir); end > dir; ) {
        char path[1100];
        int n = 0;
        snprintf(path, sizeof path, "%sgame", dir);
        char **names = SDL_GlobDirectory(path, "*.cue", SDL_GLOB_CASEINSENSITIVE, &n);
        if (n > 0 && enter_folder(dir)) {
            const GameInfo *best = NULL;
            char best_cue[1100] = "";
            for (int i = 0; i < n; i++) {
                snprintf(path, sizeof path, "game/%s", names[i]);
                const GameInfo *g = cdrom_open(path) ? probe_disc() : NULL;
                if (!g || (only_disc && SDL_strcasecmp(only_disc, g->id))) { if (!rc) rc = -1; continue; }
                if (!best || disc_rank(g) < disc_rank(best)) { best = g; SDL_strlcpy(best_cue, path, sizeof best_cue); }
            }
            if (best) {
                rc = 1;
                SDL_strlcpy(cue, best_cue, size);
                cdrom_open(cue);
                runtime_select_game(best);
            }
        }
        SDL_free(names);
        if (rc) break;
        /* the folder above */
        do *end-- = 0; while (end > dir && end[-1] != '/' && end[-1] != '\\');
        if (end > dir) *end = 0;
    }
    return rc;
}

int main(int argc, char **argv) {
    const char *exe = NULL, *cue = NULL, *saves_dir = NULL, *import_dir = NULL, *config = "acrecomp.ini";
    int smoke = 0, cli_scale = 0, cli_widescreen = -1, cli_detail = -1, cli_subpixel = -1, cli_persp = -1, cli_double = -1, cli_renderer = -1, cli_aa = -1, cli_skip = -1, cli_lang = -2, cli_smooth = -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--smoke")) smoke = 1;
        else if (!strcmp(argv[i], "--boot") && i + 1 < argc) exe = argv[++i];
        else if (!strcmp(argv[i], "--cue") && i + 1 < argc) cue = argv[++i];
        else if (!strcmp(argv[i], "--disc") && i + 1 < argc) want_disc = argv[++i];
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) g_frame_limit = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) g_dump_path = argv[++i];
        else if (!strcmp(argv[i], "--shots") && i + 1 < argc) g_shot_every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--turbo")) g_turbo = 1;
        else if (!strcmp(argv[i], "--trace-from") && i + 1 < argc) g_trace_from = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--saves") && i + 1 < argc) saves_dir = argv[++i];
        else if (!strcmp(argv[i], "--import-saves") && i + 1 < argc) import_dir = argv[++i];
        else if (!strcmp(argv[i], "--slot2") && i + 1 < argc) {
            if (!host_add_slot2(argv[++i])) { fprintf(stderr, "bad --slot2 %s\n", argv[i]); return 2; }
        }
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
    char found[1100];
    if (!exe && !cue && !smoke) {
        int got = find_game(found, sizeof found);
#ifdef ACRECOMP_PLAYER
        /* no console: keep the messages of this run in a file */
        if (!has_terminal() && freopen("acrecomp.log", "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
#endif
        if (got != 1) {
            char msg[700], discs[400];
            list_discs(discs, sizeof discs);
            if (got) snprintf(msg, sizeof msg, "The disc image in the \"game\" folder could not be read, or it is not "
                              "a disc this program was built for: %s.", discs);
            else snprintf(msg, sizeof msg, "No disc image found. Put the .cue and .bin files of your disc in a folder "
                          "named \"game\" next to this program. It was built for %s.", discs);
            host_error(msg);
            SDL_Quit();
            return 1;
        }
        cue = found;
    } else if (exe || cue) {
        /* tests: --boot build/<disc>/disc/PROGRAM picks the disc by its program, --cue by its contents */
        const GameInfo *g = NULL;
        const char *base = exe ? SDL_max(strrchr(exe, '/'), strrchr(exe, '\\')) : NULL;
        base = base ? base + 1 : exe;
        for (unsigned i = 0; exe && i < recomp_game_count && !g; i++)
            if (!SDL_strcasecmp(base, recomp_games[i]->exe)) g = recomp_games[i];
        if (!g && cue && cdrom_open(cue)) g = probe_disc();
        if (g) runtime_select_game(g);
        else fprintf(stderr, "[boot] disc not recognised; running %s\n", GI->id);
    }
    if (exe || cue) {
        memcard_init(saves_dir ? saves_dir : GI->saves, import_dir ? import_dir : saves_dir ? NULL : GI->import_saves);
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
    host_audio_close();
    SDL_Quit();
    return rc;
}
