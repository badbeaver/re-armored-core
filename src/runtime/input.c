/* Input: keyboard and gamepads (SDL3) to the PS1 digital pad, with bindings
 * from acrecomp.ini (written with defaults on first run).
 *
 * Armored Core's own controls (pad type A): Up/Down move, Left/Right turn,
 * L1/R1 strafe, L2/R2 look up/down, Cross boost, Square right weapon,
 * Triangle left weapon, Circle switch weapon (new games on the American discs have the
 * last two the other way round: aim_pad_swapped()).
 *
 * The game only reads a digital pad, so sticks become d-pad/shoulder presses
 * past the dead zone. Exceptions:
 * - stick_aim = direct (default): stick directions bound to turn (left/right)
 *   or look (l2/r2) aim directly through aim.c whenever the player is in
 *   control, at a speed proportional to the deflection.
 * - Axes listed in "proportional" are otherwise pulsed in proportion to the
 *   deflection (also the fallback for direct aim outside player control).
 * The mouse (once captured by a click in the window) aims through aim.c;
 * its buttons and wheel are bound in [mouse].
 *
 * Outside missions (menus, garage, briefings, the pause screen: no AC is being
 * updated) the keyboard uses [menu_keys] instead of [keyboard], and the mouse
 * buttons work without capturing (menu_left, menu_right, menu_middle; the wheel
 * presses up/down). A key can press several buttons: "Return = cross+start". */
#include "game.h"
#include "hw.h"
#include "glr.h"

#include <SDL3/SDL.h>
#include <ctype.h>
#include <string.h>

enum { B_SELECT, B_L3, B_R3, B_START, B_UP, B_RIGHT, B_DOWN, B_LEFT,
       B_L2, B_R2, B_L1, B_R1, B_TRIANGLE, B_CIRCLE, B_CROSS, B_SQUARE, NBTN };
static const char *btn_names[NBTN] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                      "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};

#define MAXB 64
static struct { SDL_Scancode key; uint32_t btns; } keys[MAXB], mkeys[MAXB];
static int nkeys, nmkeys;
static struct { SDL_GamepadButton b; int btn; } pbtn[MAXB];
static int npbtn;
/* axis bindings: axis, direction (-1/+1), button */
static struct { SDL_GamepadAxis axis; int dir; int btn; int proportional; float acc; } paxis[MAXB];
static int npaxis;

static float deadzone = 0.25f;
static int invert_look;
static int stick_direct = 1;
static float stick_turn_speed = 20.0f, stick_look_speed = 16.0f; /* game units per video frame */
/* mouse: left, middle, right, x1, x2, wheel */
static int mouse_btn[6] = {B_SQUARE, B_CIRCLE, B_TRIANGLE, -1, -1, B_CIRCLE};
/* in menus: left, middle, right, x1, x2 */
static int menu_mouse_btn[5] = {B_CROSS, -1, B_TRIANGLE, -1, -1};
static int menu_wheel = 1;           /* the wheel presses up/down in menus */
static uint32_t mouse_held;          /* SDL button mask (captured, or in menus) */
static int wheel_frames;             /* wheel press still being held */
static int wheel_dir;                /* +1 up, -1 down */
int aim_in_mission(void);
int input_menu_mode(void) { return !aim_in_mission(); }
extern float g_mouse_sens;
extern int g_mouse_invert;
int aim_active(void);
void aim_rate(float yaw, float pitch);
int g_pause_unfocused = 1;
int g_hide_logo_shadow = 0;
int g_discord = 1;              /* discord.c */
int g_invincible, g_freeze_enemies;   /* debug settings (aim.c) */
int g_volume[N_VOLUMES] = {100, 100, 100, 100};   /* Sound tab (spu.c) */
int g_render_scale = 3;      /* internal resolution (1 = original 320x256) */
int g_linear_filter = 1;     /* smooth scaling to the window */
int g_widescreen = 0;        /* 16:9 hack (GTE projection narrowed) */
int g_fullscreen = 0;
int g_ws_now = 0;
int g_full_detail = 1;
int g_subpixel = 1;
int g_perspective = 1;      /* textures with correct perspective */
int g_interp = 1;           /* smooth motion (interp.c) */
int g_gpu_renderer = 1;      /* hi-res picture drawn by the graphics card (else by the CPU) */
int g_antialias = 4;         /* MSAA samples (graphics card renderer), 0 = off */
int g_double_sided = 1;
int g_model_depth = 1;
int g_skip_intros = 1;
int g_smooth_textures = 0, g_smooth_menus = 0, g_smooth_text = 0;
/* the CRT look (glr.c) */
int g_crt = 0;
int g_crt_mask = 2;             /* 0 none, 1 aperture grille, 2 slot mask, 3 shadow mask */
float g_crt_scanlines = 1.0f, g_crt_mask_strength = 0.7f, g_crt_glow = 0.2f, g_crt_curve = 0.0f, g_crt_soft = 0.8f;

int g_language = -1;         /* 0-4, -1: ask (aim.c answers the language menu) */
int language_from_name(const char *name) {
    static const char *const names[] = {"english", "french", "german", "italian", "spanish"};
    for (int i = 0; i < 5; i++) if (!SDL_strcasecmp(name, names[i])) return i;
    if (SDL_strcasecmp(name, "ask")) fprintf(stderr, "[input] unknown language '%s'\n", name);
    return -1;
}

/* [menu_keys] defaults; also appended to an older settings file without them */
#define MENU_KEYS_INI \
    "[menu_keys]\n" \
    "# keys outside missions (menus, garage, briefings, pause screen); same format,\n" \
    "# and one key may press several buttons (cross+start). In menus cross confirms,\n" \
    "# triangle goes back; the title screen wants start.\n" \
    "Up = up\nDown = down\nLeft = left\nRight = right\n" \
    "W = up\nS = down\nA = left\nD = right\n" \
    "Return = cross+start\nSpace = cross\nEscape = triangle\nBackspace = select\n" \
    "Q = l1\nE = r1\n"

static const char *DEFAULT_INI =
"# armored-core-recomp controls. Delete this file to get the defaults back.\n"
"#\n"
"# PS1 buttons: up down left right cross circle square triangle l1 r1 l2 r2 start select\n"
"# In this game: up/down move, left/right turn, l1/r1 strafe, l2/r2 look up/down,\n"
"# cross boost, square right weapon, triangle left weapon, circle switch weapon.\n"
"\n"
"[keyboard]\n"
"# key = button. Key names as SDL writes them: Up, Return, Space, Left Shift, A, 1 ...\n"
"Up = up\nDown = down\nLeft = left\nRight = right\n"
"W = up\nS = down\nA = l1\nD = r1\n"
"Q = left\nE = right\nR = l2\nF = r2\n"
"Space = cross\nJ = square\nK = triangle\nL = circle\n"
"Return = start\nBackspace = select\n"
"\n"
MENU_KEYS_INI
"\n"
"[gamepad]\n"
"# control = button. Controls: a b x y (Xbox names; a = bottom face button),\n"
"# leftshoulder rightshoulder lefttrigger righttrigger back start dpup dpdown dpleft dpright\n"
"# leftstick rightstick, and stick directions leftx- leftx+ lefty- lefty+ rightx- rightx+ righty- righty+\n"
"a = cross\nb = circle\nx = square\ny = triangle\n"
"righttrigger = square\nlefttrigger = triangle\nrightshoulder = circle\nleftshoulder = cross\n"
"start = start\nback = select\n"
"dpup = up\ndpdown = down\ndpleft = left\ndpright = right\n"
"lefty- = up\nlefty+ = down\nleftx- = l1\nleftx+ = r1\n"
"rightx- = left\nrightx+ = right\nrighty- = l2\nrighty+ = r2\n"
"\n"
"[options]\n"
"deadzone = 0.25\n"
"# axes pulsed in proportion to how far the stick is pushed\n"
"proportional = rightx righty\n"
"invert_look = false\n"
"# direct: the right stick aims like the mouse (smooth, proportional); buttons: d-pad style\n"
"stick_aim = direct\n"
"stick_turn_speed = 20\n"
"stick_look_speed = 16\n"
"# pause the game while its window is minimised or in the background\n"
"pause_unfocused = true\n"
"# Show \"Playing Armored Core\" in Discord (talks only to the Discord app on this computer)\n"
"discord = true\n"
"# game language: english, french, german, italian or spanish (no language menu), or\n"
"# ask for the menu at every start\n"
"language = ask\n"
"# go from the language menu straight to the title screen (no logos or opening movie)\n"
"skip_intros = true\n"
"# enhancement: hide the offset copy drawn behind the Raven's Nest logo (the original shows it)\n"
"hide_logo_shadow = false\n"
"\n"
"[graphics]\n"
"# internal resolution: 1 = original (320x256), 2-8 = sharper 3D\n"
"resolution_scale = 3\n"
"# who draws the sharper picture: gpu (graphics card, fast at any scale) or software (CPU)\n"
"renderer = gpu\n"
"# smooth polygon edges with the gpu renderer: off, 2x, 4x or 8x (multisampling)\n"
"antialias = 4x\n"
"# scaling to the window: linear (smooth) or nearest (sharp pixels)\n"
"filter = linear\n"
"# 16:9 in missions (more of the scene is visible) and, with renderer gpu above 1x, in the\n"
"# garage and menus (the background goes on to the sides)\n"
"widescreen = false\n"
"# detailed models for distant objects too (the original swaps in cut-down ones)\n"
"full_detail = true\n"
"# sub-pixel vertex positions above 1x: steadier geometry, and tiny distant triangles\n"
"# are no longer dropped as if they faced away\n"
"subpixel = true\n"
"# textures with correct perspective above 1x (needs subpixel): straight lines on floors and\n"
"# walls stay straight instead of bending (the PS1 look)\n"
"perspective = true\n"
"# smooth motion (gpu renderer above 1x, in missions): the game draws a new picture every\n"
"# 2-3 video frames; in between, 3D is shown part of the way to its next position (shows the\n"
"# game up to one picture later)\n"
"smooth_motion = true\n"
"# models drawn two-sided, so thin one-sided plates don't open holes when seen from behind\n"
"double_sided = true\n"
"# parts of machines hide each other by depth, so none blink out as the view turns\n"
"model_depth = true\n"
"# (above 1x, graphics card only) soft textures in missions; smoothly enlarged pictures and\n"
"# icons in menus; rounded instead of blocky letters and cockpit display\n"
"smooth_textures = false\n"
"smooth_menus = false\n"
"smooth_text = false\n"
"# CRT shader: scanlines, phosphor mask (none, grille, slot or shadow), glow, curved glass. The\n"
"# amounts go from 0 to 1; all 0 is the plain picture; crt_softness 1 is as soft as a TV\n"
"crt = false\n"
"crt_mask = slot\n"
"crt_scanlines = 1\n"
"crt_mask_strength = 0.7\n"
"crt_glow = 0.2\n"
"crt_curve = 0\n"
"crt_softness = 0.8\n"
"# F11 or Alt+Enter toggles\n"
"fullscreen = false\n"
"\n"
"[sound]\n"
"# 0 to 100, on top of the game's own sound options. Movies follow volume only.\n"
"volume = 100\n"
"music = 100\n"
"voices = 100\n"
"effects = 100\n"
"\n"
"[debug]\n"
"# for testing: hits don't lower the player's armour; enemies stand still and don't shoot\n"
"invincible = false\n"
"freeze_enemies = false\n"
"\n"
"[mouse]\n"
"# Click in the window to capture the mouse; Esc releases it. Moving it turns and looks.\n"
"sensitivity = 1.0\n"
"invert_y = false\n"
"left = square\n"
"right = triangle\n"
"middle = circle\n"
"wheel = circle\n"
"x1 = none\n"
"x2 = none\n"
"# outside missions the buttons work without capturing the mouse:\n"
"menu_left = cross\n"
"menu_right = triangle\n"
"menu_middle = none\n"
"# the wheel moves up and down in menus\n"
"menu_wheel = true\n";

static int find_btn(const char *s) {
    for (int i = 0; i < NBTN; i++) if (!SDL_strcasecmp(s, btn_names[i])) return i;
    return -1;
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static char proportional_axes[128] = "rightx righty";

static float unit(const char *v) { float f = (float)SDL_atof(v); return f < 0 ? 0 : f > 1 ? 1 : f; }
static int truthy(const char *v) { return !SDL_strcasecmp(v, "true") || !strcmp(v, "1") || !SDL_strcasecmp(v, "yes"); }

static void bind(const char *section, char *k, char *v) {
    if (!strcmp(section, "mouse")) {
        static const char *names[6] = {"left", "middle", "right", "x1", "x2", "wheel"};
        if (!strcmp(k, "sensitivity")) { g_mouse_sens = (float)SDL_atof(v); return; }
        if (!strcmp(k, "invert_y")) { g_mouse_invert = truthy(v); return; }
        if (!strcmp(k, "menu_wheel")) { menu_wheel = truthy(v); return; }
        static const char *menu_names[5] = {"menu_left", "menu_middle", "menu_right", "menu_x1", "menu_x2"};
        for (int i = 0; i < 5; i++)
            if (!strcmp(k, menu_names[i])) {
                menu_mouse_btn[i] = !SDL_strcasecmp(v, "none") ? -1 : find_btn(v);
                if (menu_mouse_btn[i] < 0 && SDL_strcasecmp(v, "none")) fprintf(stderr, "[input] unknown button '%s'\n", v);
                return;
            }
        for (int i = 0; i < 6; i++)
            if (!strcmp(k, names[i])) {
                mouse_btn[i] = !SDL_strcasecmp(v, "none") ? -1 : find_btn(v);
                if (mouse_btn[i] < 0 && SDL_strcasecmp(v, "none")) fprintf(stderr, "[input] unknown button '%s'\n", v);
                return;
            }
        fprintf(stderr, "[input] unknown mouse setting '%s'\n", k);
        return;
    }
    if (!strcmp(section, "graphics")) {
        int on = !SDL_strcasecmp(v, "true") || !strcmp(v, "1");
        if (!strcmp(k, "resolution_scale")) g_render_scale = SDL_atoi(v);
        else if (!strcmp(k, "filter")) g_linear_filter = SDL_strcasecmp(v, "nearest") != 0;
        else if (!strcmp(k, "widescreen")) g_widescreen = on;
        else if (!strcmp(k, "fullscreen")) g_fullscreen = on;
        else if (!strcmp(k, "full_detail")) g_full_detail = on;
        else if (!strcmp(k, "subpixel")) g_subpixel = on;
        else if (!strcmp(k, "perspective")) g_perspective = on;
        else if (!strcmp(k, "renderer")) g_gpu_renderer = SDL_strcasecmp(v, "software") != 0;
        else if (!strcmp(k, "antialias")) g_antialias = SDL_strcasecmp(v, "off") == 0 ? 0 : SDL_atoi(v);
        else if (!strcmp(k, "double_sided")) g_double_sided = on;
        else if (!strcmp(k, "smooth_motion")) g_interp = on;
        else if (!strcmp(k, "smooth_textures")) g_smooth_textures = on;
        else if (!strcmp(k, "smooth_menus")) g_smooth_menus = on;
        else if (!strcmp(k, "smooth_text")) g_smooth_text = on;
        else if (!strcmp(k, "crt")) g_crt = on;
        else if (!strcmp(k, "crt_mask")) g_crt_mask = !SDL_strcasecmp(v, "none") ? 0 : !SDL_strcasecmp(v, "grille") ? 1 : !SDL_strcasecmp(v, "shadow") ? 3 : 2;
        else if (!strcmp(k, "crt_scanlines")) g_crt_scanlines = unit(v);
        else if (!strcmp(k, "crt_mask_strength")) g_crt_mask_strength = unit(v);
        else if (!strcmp(k, "crt_glow")) g_crt_glow = unit(v);
        else if (!strcmp(k, "crt_curve")) g_crt_curve = unit(v);
        else if (!strcmp(k, "model_depth")) g_model_depth = on;
        else if (!strcmp(k, "crt_softness")) g_crt_soft = unit(v);
        else if (!strcmp(k, "crt_custom") || !strcmp(k, "crt_own") || !strcmp(k, "graphics_own")) {}   /* overlay.cpp: the player's own values, kept while a preset is used */
        else if (!strcmp(k, "crt_detail")) g_crt_soft = 1 - unit(v);   /* old name: the reverse */
        else fprintf(stderr, "[input] unknown graphics setting '%s'\n", k);
        return;
    }
    if (!strcmp(section, "sound")) {
        static const char *const names[N_VOLUMES] = {"volume", "music", "voices", "effects"};
        int x = SDL_atoi(v);
        for (int i = 0; i < N_VOLUMES; i++)
            if (!strcmp(k, names[i])) { g_volume[i] = x < 0 ? 0 : x > 100 ? 100 : x; return; }
        fprintf(stderr, "[input] unknown sound setting '%s'\n", k);
        return;
    }
    if (!strcmp(section, "debug")) {
        if (!strcmp(k, "invincible")) g_invincible = truthy(v);
        else if (!strcmp(k, "freeze_enemies")) g_freeze_enemies = truthy(v);
        else fprintf(stderr, "[input] unknown debug setting '%s'\n", k);
        return;
    }
    if (!strcmp(section, "options")) {
        if (!strcmp(k, "stick_aim")) { stick_direct = !SDL_strcasecmp(v, "direct"); return; }
        if (!strcmp(k, "stick_turn_speed")) { stick_turn_speed = (float)SDL_atof(v); return; }
        if (!strcmp(k, "stick_look_speed")) { stick_look_speed = (float)SDL_atof(v); return; }
        if (!strcmp(k, "deadzone")) deadzone = (float)SDL_atof(v);
        else if (!strcmp(k, "proportional")) SDL_strlcpy(proportional_axes, v, sizeof proportional_axes);
        else if (!strcmp(k, "invert_look")) invert_look = !SDL_strcasecmp(v, "true") || !strcmp(v, "1");
        else if (!strcmp(k, "discord")) g_discord = !SDL_strcasecmp(v, "true") || !strcmp(v, "1");
        else if (!strcmp(k, "pause_unfocused")) g_pause_unfocused = !SDL_strcasecmp(v, "true") || !strcmp(v, "1");
        else if (!strcmp(k, "language")) g_language = language_from_name(v);
        else if (!strcmp(k, "skip_intros")) g_skip_intros = truthy(v);
        else if (!strcmp(k, "hide_logo_shadow")) g_hide_logo_shadow = !SDL_strcasecmp(v, "true") || !strcmp(v, "1");
        return;
    }
    if (!strcmp(section, "keyboard") || !strcmp(section, "menu_keys")) {
        uint32_t btns = 0;
        char tmp[128];
        SDL_strlcpy(tmp, v, sizeof tmp);
        for (char *save = NULL, *t = SDL_strtok_r(tmp, "+ ", &save); t; t = SDL_strtok_r(NULL, "+ ", &save)) {
            int b = find_btn(t);
            if (b < 0) { fprintf(stderr, "[input] unknown button '%s' for '%s'\n", t, k); return; }
            btns |= 1u << b;
        }
        SDL_Scancode sc = SDL_GetScancodeFromName(k);
        if (sc == SDL_SCANCODE_UNKNOWN) { fprintf(stderr, "[input] unknown key '%s'\n", k); return; }
        int menu = section[0] == 'm';
        if (menu && nmkeys < MAXB) { mkeys[nmkeys].key = sc; mkeys[nmkeys].btns = btns; nmkeys++; }
        if (!menu && nkeys < MAXB) { keys[nkeys].key = sc; keys[nkeys].btns = btns; nkeys++; }
        return;
    }
    int b = find_btn(v);
    if (b < 0) { fprintf(stderr, "[input] unknown button '%s' for '%s'\n", v, k); return; }
    if (0) {
    } else if (!strcmp(section, "gamepad")) {
        size_t n = strlen(k);
        if (n > 1 && (k[n - 1] == '-' || k[n - 1] == '+')) {
            int dir = k[n - 1] == '-' ? -1 : 1;
            k[n - 1] = 0;
            SDL_GamepadAxis ax = SDL_GetGamepadAxisFromString(k);
            if (ax == SDL_GAMEPAD_AXIS_INVALID) { fprintf(stderr, "[input] unknown axis '%s'\n", k); return; }
            if (npaxis < MAXB) { paxis[npaxis].axis = ax; paxis[npaxis].dir = dir; paxis[npaxis].btn = b; npaxis++; }
            return;
        }
        SDL_GamepadAxis ax = SDL_GetGamepadAxisFromString(k); /* triggers */
        if (ax == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || ax == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) {
            if (npaxis < MAXB) { paxis[npaxis].axis = ax; paxis[npaxis].dir = 1; paxis[npaxis].btn = b; npaxis++; }
            return;
        }
        SDL_GamepadButton gb = SDL_GetGamepadButtonFromString(k);
        if (gb == SDL_GAMEPAD_BUTTON_INVALID) { fprintf(stderr, "[input] unknown gamepad control '%s'\n", k); return; }
        if (npbtn < MAXB) { pbtn[npbtn].b = gb; pbtn[npbtn].btn = b; npbtn++; }
    }
}

static char ini_file[512];
static int ini_cache_ok;

void input_init(const char *ini_path) {
    SDL_strlcpy(ini_file, ini_path, sizeof ini_file);
    ini_cache_ok = 0;
    FILE *f = fopen(ini_path, "rb");
    if (!f) {
        FILE *w = fopen(ini_path, "wb");
        if (w) { fputs(DEFAULT_INI, w); fclose(w); fprintf(stderr, "[input] wrote default controls to %s\n", ini_path); }
        f = fopen(ini_path, "rb");
    }
    char line[256], section[32] = "";
    int menu_seen = 0;
    if (f) {
        while (fgets(line, sizeof line, f)) {
            char *s = trim(line);
            if (!*s || *s == '#' || *s == ';') continue;
            if (*s == '[') {
                char *e = strchr(s, ']');
                if (e) { *e = 0; SDL_strlcpy(section, s + 1, sizeof section); if (!strcmp(section, "menu_keys")) menu_seen = 1; }
                continue;
            }
            char *eq = strchr(s, '=');
            if (!eq) continue;
            *eq = 0;
            char *k = trim(s), *v = trim(eq + 1);
            char *hash = strchr(v, '#'); if (hash) { *hash = 0; v = trim(v); }
            bind(section, k, v);
        }
        fclose(f);
        if (!menu_seen) {   /* settings from before menu keys existed: add the defaults */
            FILE *a = fopen(ini_path, "ab");
            if (a) { fputs("\n" MENU_KEYS_INI, a); fclose(a); fprintf(stderr, "[input] added default menu keys to %s\n", ini_path); }
            char *copy = SDL_strdup(MENU_KEYS_INI), *save = NULL;
            for (char *l = SDL_strtok_r(copy, "\n", &save); l; l = SDL_strtok_r(NULL, "\n", &save)) {
                char *s = trim(l), *eq = strchr(s, '=');
                if (!*s || *s == '#' || *s == '[' || !eq) continue;
                *eq = 0; bind("menu_keys", trim(s), trim(eq + 1));
            }
            SDL_free(copy);
        }
    }
    if (!nkeys && !npbtn && !npaxis) { /* unreadable file: fall back to the defaults */
        nmkeys = 0;
        char *copy = SDL_strdup(DEFAULT_INI), *save = NULL;
        SDL_strlcpy(section, "", sizeof section);
        for (char *l = SDL_strtok_r(copy, "\n", &save); l; l = SDL_strtok_r(NULL, "\n", &save)) {
            char *s = trim(l);
            if (!*s || *s == '#') continue;
            if (*s == '[') { char *e = strchr(s, ']'); if (e) { *e = 0; SDL_strlcpy(section, s + 1, sizeof section); } continue; }
            char *eq = strchr(s, '='); if (!eq) continue;
            *eq = 0; bind(section, trim(s), trim(eq + 1));
        }
        SDL_free(copy);
    }
    for (int i = 0; i < npaxis; i++) {
        const char *name = SDL_GetGamepadStringForAxis(paxis[i].axis);
        paxis[i].proportional = name && strstr(proportional_axes, name) != NULL;
        if (invert_look && (paxis[i].btn == B_L2 || paxis[i].btn == B_R2) &&
            (paxis[i].axis == SDL_GAMEPAD_AXIS_LEFTY || paxis[i].axis == SDL_GAMEPAD_AXIS_RIGHTY))
            paxis[i].dir = -paxis[i].dir;
    }
}

/* ---- gamepads ------------------------------------------------------------------ */

#define MAXPADS 4
static SDL_Gamepad *pads[MAXPADS];

void input_gamepad_added(uint32_t id) {
    for (int i = 0; i < MAXPADS; i++) if (!pads[i]) {
        pads[i] = SDL_OpenGamepad(id);
        if (pads[i]) fprintf(stderr, "[input] gamepad connected: %s\n", SDL_GetGamepadName(pads[i]));
        return;
    }
}

void input_gamepad_removed(uint32_t id) {
    for (int i = 0; i < MAXPADS; i++)
        if (pads[i] && SDL_GetGamepadID(pads[i]) == id) {
            fprintf(stderr, "[input] gamepad disconnected\n");
            SDL_CloseGamepad(pads[i]); pads[i] = NULL;
        }
}

/* Mouse buttons and wheel (only while the mouse is captured; host.c). */
void input_mouse_buttons(uint32_t sdl_mask) { mouse_held = sdl_mask; }
void input_mouse_wheel(int dir) { wheel_frames = 6; wheel_dir = dir; }

static int is_aim_btn(int b) { return b == B_LEFT || b == B_RIGHT || b == B_L2 || b == B_R2; }

static int swapped(int b) { return b == B_TRIANGLE ? B_CIRCLE : b == B_CIRCLE ? B_TRIANGLE : b; }

/* Active-low PS1 button bits from keyboard, mouse and all connected gamepads
 * (all drive pad 1). Called once per video frame. */
uint16_t input_buttons(void) {
    uint32_t down = 0;
    int menu = input_menu_mode();
    /* keyboard and mouse first: their menu keys mean back and more info (European
     * layout: triangle, circle), swapped on discs where circle goes back. Gamepads
     * stay as on the console. */
    for (int i = 0; i < 5; i++) {
        int b = menu ? menu_mouse_btn[i] : mouse_btn[i];
        if ((mouse_held & SDL_BUTTON_MASK(i + 1)) && b >= 0) down |= 1u << b;
    }
    if (wheel_frames > 0) {
        wheel_frames--;
        if (menu) { if (menu_wheel) down |= 1u << (wheel_dir > 0 ? B_UP : B_DOWN); }
        else if (mouse_btn[5] >= 0) down |= 1u << mouse_btn[5];
    }
    int direct = stick_direct && aim_active();
    float yaw = 0, pitch = 0;
    const bool *k = SDL_GetKeyboardState(NULL);
    if (menu) { for (int i = 0; i < nmkeys; i++) if (k[mkeys[i].key]) down |= mkeys[i].btns; }
    else for (int i = 0; i < nkeys; i++) if (k[keys[i].key]) down |= keys[i].btns;
    /* in missions they mean left weapon and switch weapon: swapped if the game's layout is.
     * So are the gamepad's triggers and shoulders, which the console's pad has no match for. */
    int swap = menu ? GI->menu_back_circle != 0 : aim_pad_swapped();
    if (swap) {
        uint32_t t = (down >> B_TRIANGLE) & 1, c = (down >> B_CIRCLE) & 1;
        down = (down & ~((1u << B_TRIANGLE) | (1u << B_CIRCLE))) | (c << B_TRIANGLE) | (t << B_CIRCLE);
    }
    swap = swap && !menu;
    for (int p = 0; p < MAXPADS; p++) {
        if (!pads[p]) continue;
        for (int i = 0; i < npbtn; i++) if (SDL_GetGamepadButton(pads[p], pbtn[i].b))
            down |= 1u << (swap && pbtn[i].b > SDL_GAMEPAD_BUTTON_NORTH ? swapped(pbtn[i].btn) : pbtn[i].btn);
    }
    for (int i = 0; i < npaxis; i++) {
        float best = 0;
        for (int p = 0; p < MAXPADS; p++) {
            if (!pads[p]) continue;
            float v = SDL_GetGamepadAxis(pads[p], paxis[i].axis) / 32767.0f * (float)paxis[i].dir;
            if (v > best) best = v;
        }
        if (best <= deadzone) { paxis[i].acc = 0; continue; }
        if (direct && is_aim_btn(paxis[i].btn)) {
            /* smooth response: (deflection past the dead zone)^2 */
            float t = (best - deadzone) / (1.0f - deadzone);
            if (t > 1) t = 1;
            t *= t;
            int b = paxis[i].btn;
            if (b == B_LEFT) yaw += t * stick_turn_speed;
            else if (b == B_RIGHT) yaw -= t * stick_turn_speed;
            else if (b == B_L2) pitch -= t * stick_look_speed;
            else pitch += t * stick_look_speed;
            continue;
        }
        if (!paxis[i].proportional || best >= 0.9f) { down |= 1u << (swap ? swapped(paxis[i].btn) : paxis[i].btn); continue; }
        /* pulse: on for a share of frames equal to the deflection past the dead zone */
        paxis[i].acc += (best - deadzone) / (0.9f - deadzone);
        if (paxis[i].acc >= 1.0f) { paxis[i].acc -= 1.0f; down |= 1u << (swap ? swapped(paxis[i].btn) : paxis[i].btn); }
    }
    if (yaw || pitch) aim_rate(yaw, pitch);
    /* opposite directions together confuse the game: drop both */
    if ((down & (1u << B_UP)) && (down & (1u << B_DOWN))) down &= ~((1u << B_UP) | (1u << B_DOWN));
    if ((down & (1u << B_LEFT)) && (down & (1u << B_RIGHT))) down &= ~((1u << B_LEFT) | (1u << B_RIGHT));
    return (uint16_t)~down;
}

/* ---- settings editing (the in-game overlay) --------------------------------------- */

const char *input_button_name(int i) { return i >= 0 && i < NBTN ? btn_names[i] : NULL; }
int input_button_count(void) { return NBTN; }
const char *input_ini_path(void) { return ini_file; }

/* Forget every binding and option, then read the ini again. Graphics values
 * keep their current value unless the file sets them. */
void input_reload(void) {
    nkeys = nmkeys = npbtn = npaxis = 0;
    deadzone = 0.25f; invert_look = 0; stick_direct = 1;
    stick_turn_speed = 20.0f; stick_look_speed = 16.0f;
    static const int mouse_default[6] = {B_SQUARE, B_CIRCLE, B_TRIANGLE, -1, -1, B_CIRCLE};
    memcpy(mouse_btn, mouse_default, sizeof mouse_btn);
    static const int menu_mouse_default[5] = {B_CROSS, -1, B_TRIANGLE, -1, -1};
    memcpy(menu_mouse_btn, menu_mouse_default, sizeof menu_mouse_btn);
    menu_wheel = 1;
    SDL_strlcpy(proportional_axes, "rightx righty", sizeof proportional_axes);
    g_mouse_sens = 1.0f; g_mouse_invert = 0; g_pause_unfocused = 1; g_discord = 1; g_hide_logo_shadow = 0; g_skip_intros = 1; g_language = -1;
    g_invincible = g_freeze_enemies = 0;
    for (int i = 0; i < N_VOLUMES; i++) g_volume[i] = 100;
    if (ini_file[0]) input_init(ini_file);
}

#define INI_MAXLINES 1024
typedef struct { char *line[INI_MAXLINES]; int n; } IniText;

static void ini_load(IniText *t) {
    t->n = 0;
    FILE *f = fopen(ini_file, "rb");
    if (!f) return;
    char buf[512];
    while (t->n < INI_MAXLINES && fgets(buf, sizeof buf, f)) {
        size_t n = strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
        t->line[t->n++] = SDL_strdup(buf);
    }
    fclose(f);
}

static void ini_free(IniText *t) { for (int i = 0; i < t->n; i++) SDL_free(t->line[i]); t->n = 0; }

/* Parsed copy for the overlay's many reads per frame; dropped on every write. */
static IniText ini_cache;
static const IniText *ini_cached(void) {
    if (!ini_cache_ok) { ini_free(&ini_cache); ini_load(&ini_cache); ini_cache_ok = 1; }
    return &ini_cache;
}

/* Splits a copy of a line into section / key / value; returns 1 for "[section]", 2 for "key = value". */
static int ini_parse(const char *line, char *sec, size_t secn, char *key, size_t keyn, char *val, size_t valn) {
    char tmp[512];
    SDL_strlcpy(tmp, line, sizeof tmp);
    char *s = trim(tmp);
    if (!*s || *s == '#' || *s == ';') return 0;
    if (*s == '[') { char *e = strchr(s, ']'); if (!e) return 0; *e = 0; SDL_strlcpy(sec, s + 1, secn); return 1; }
    char *eq = strchr(s, '=');
    if (!eq) return 0;
    *eq = 0;
    char *v = trim(eq + 1), *hash = strchr(v, '#');
    if (hash) { *hash = 0; v = trim(v); }
    SDL_strlcpy(key, trim(s), keyn);
    SDL_strlcpy(val, v, valn);
    return 2;
}

/* Set "key = value" in [section] (value NULL: remove the key). Comments and the
 * order of everything else are kept; a missing key goes after the section's last
 * setting and a missing section is added at the end. */
int input_ini_set(const char *section, const char *key, const char *value) {
    IniText t;
    ini_load(&t);
    char sec[64] = "", k[128], v[256];
    int found = 0, last_in_sec = -1, sec_seen = 0;
    for (int i = 0; i < t.n; i++) {
        int kind = ini_parse(t.line[i], sec, sizeof sec, k, sizeof k, v, sizeof v);
        if (kind == 1 && !SDL_strcasecmp(sec, section)) { sec_seen = 1; last_in_sec = i; }
        if (kind != 2 || SDL_strcasecmp(sec, section) || SDL_strcasecmp(k, key)) {
            if (kind == 2 && !SDL_strcasecmp(sec, section)) last_in_sec = i;
            continue;
        }
        if (value && !found) {
            char out[512];
            SDL_snprintf(out, sizeof out, "%s = %s", key, value);
            SDL_free(t.line[i]); t.line[i] = SDL_strdup(out);
            last_in_sec = i;
        } else { /* removed, or a duplicate of the key just set */
            SDL_free(t.line[i]);
            memmove(&t.line[i], &t.line[i + 1], sizeof(char *) * (size_t)(t.n - i - 1));
            t.n--; i--;
        }
        found = 1;
    }
    if (value && !found && t.n + 3 < INI_MAXLINES) {
        char out[512];
        SDL_snprintf(out, sizeof out, "%s = %s", key, value);
        if (!sec_seen) {
            if (t.n && t.line[t.n - 1][0]) t.line[t.n++] = SDL_strdup("");
            char head[80];
            SDL_snprintf(head, sizeof head, "[%s]", section);
            t.line[t.n++] = SDL_strdup(head);
            t.line[t.n++] = SDL_strdup(out);
        } else {
            memmove(&t.line[last_in_sec + 2], &t.line[last_in_sec + 1], sizeof(char *) * (size_t)(t.n - last_in_sec - 1));
            t.line[last_in_sec + 1] = SDL_strdup(out);
            t.n++;
        }
    }
    FILE *f = fopen(ini_file, "wb");
    int ok = f != NULL;
    ini_cache_ok = 0;
    if (f) { for (int i = 0; i < t.n; i++) fprintf(f, "%s\n", t.line[i]); fclose(f); }
    ini_free(&t);
    return ok;
}

/* The value of key in [section], or def. */
const char *input_ini_get(const char *section, const char *key, const char *def) {
    static char result[256];
    const IniText *t = ini_cached();
    char sec[64] = "", k[128], v[256];
    const char *r = def;
    for (int i = 0; i < t->n; i++)
        if (ini_parse(t->line[i], sec, sizeof sec, k, sizeof k, v, sizeof v) == 2 &&
            !SDL_strcasecmp(sec, section) && !SDL_strcasecmp(k, key)) { SDL_strlcpy(result, v, sizeof result); r = result; }
    return r;
}

/* Whether value (one button or several joined by '+') presses button. */
static int value_has(const char *value, const char *button) {
    char tmp[256];
    SDL_strlcpy(tmp, value, sizeof tmp);
    for (char *save = NULL, *t = SDL_strtok_r(tmp, "+ ", &save); t; t = SDL_strtok_r(NULL, "+ ", &save))
        if (!SDL_strcasecmp(t, button)) return 1;
    return 0;
}

/* The keys in [section] bound to a PS1 button; returns how many (at most max). */
int input_ini_keys_for(const char *section, const char *button, char (*keys_out)[48], int max) {
    const IniText *t = ini_cached();
    char sec[64] = "", k[128], v[256];
    int n = 0;
    for (int i = 0; i < t->n && n < max; i++)
        if (ini_parse(t->line[i], sec, sizeof sec, k, sizeof k, v, sizeof v) == 2 &&
            !SDL_strcasecmp(sec, section) && value_has(v, button)) SDL_strlcpy(keys_out[n++], k, 48);
    return n;
}

/* --set KEY=VALUE (tests): a [graphics] setting, or debug.KEY=VALUE or sound.KEY=VALUE; headless runs don't read the ini */
void input_set_graphics(const char *kv) {
    char k[64], v[64];
    if (sscanf(kv, "%63[^=]=%63s", k, v) == 2) {
        if (!strncmp(k, "debug.", 6)) bind("debug", k + 6, v);
        else if (!strncmp(k, "sound.", 6)) bind("sound", k + 6, v);
        else bind("graphics", k, v);
    }
}
