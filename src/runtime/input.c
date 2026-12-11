/* Input: keyboard and gamepads (SDL3) to the PS1 digital pad, with bindings
 * from acrecomp.ini (written with defaults on first run).
 *
 * Armored Core's own controls (pad type A): Up/Down move, Left/Right turn,
 * L1/R1 strafe, L2/R2 look up/down, Cross boost, Square right weapon,
 * Triangle left weapon, Circle switch weapon.
 *
 * The game only reads a digital pad, so sticks become d-pad/shoulder presses
 * past the dead zone. Exceptions:
 * - stick_aim = direct (default): stick directions bound to turn (left/right)
 *   or look (l2/r2) aim directly through aim.c whenever the player is in
 *   control, at a speed proportional to the deflection.
 * - Axes listed in "proportional" are otherwise pulsed in proportion to the
 *   deflection (also the fallback for direct aim outside player control).
 * The mouse (once captured by a click in the window) aims through aim.c;
 * its buttons and wheel are bound in [mouse]. */
#include "hw.h"

#include <SDL3/SDL.h>
#include <ctype.h>
#include <string.h>

enum { B_SELECT, B_L3, B_R3, B_START, B_UP, B_RIGHT, B_DOWN, B_LEFT,
       B_L2, B_R2, B_L1, B_R1, B_TRIANGLE, B_CIRCLE, B_CROSS, B_SQUARE, NBTN };
static const char *btn_names[NBTN] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                      "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};

#define MAXB 64
static struct { SDL_Scancode key; int btn; } keys[MAXB];
static int nkeys;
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
static uint32_t mouse_held;          /* SDL button mask while captured */
static int wheel_frames;             /* wheel press still being held */
extern float g_mouse_sens;
extern int g_mouse_invert;
int aim_active(void);
void aim_rate(float yaw, float pitch);
int g_pause_unfocused = 1;
int g_hide_logo_shadow = 0;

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
"# enhancement: hide the offset copy drawn behind the Raven's Nest logo (the original shows it)\n"
"hide_logo_shadow = false\n"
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
"x2 = none\n";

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

static int truthy(const char *v) { return !SDL_strcasecmp(v, "true") || !strcmp(v, "1") || !SDL_strcasecmp(v, "yes"); }

static void bind(const char *section, char *k, char *v) {
    if (!strcmp(section, "mouse")) {
        static const char *names[6] = {"left", "middle", "right", "x1", "x2", "wheel"};
        if (!strcmp(k, "sensitivity")) { g_mouse_sens = (float)SDL_atof(v); return; }
        if (!strcmp(k, "invert_y")) { g_mouse_invert = truthy(v); return; }
        for (int i = 0; i < 6; i++)
            if (!strcmp(k, names[i])) {
                mouse_btn[i] = !SDL_strcasecmp(v, "none") ? -1 : find_btn(v);
                if (mouse_btn[i] < 0 && SDL_strcasecmp(v, "none")) fprintf(stderr, "[input] unknown button '%s'\n", v);
                return;
            }
        fprintf(stderr, "[input] unknown mouse setting '%s'\n", k);
        return;
    }
    if (!strcmp(section, "options")) {
        if (!strcmp(k, "stick_aim")) { stick_direct = !SDL_strcasecmp(v, "direct"); return; }
        if (!strcmp(k, "stick_turn_speed")) { stick_turn_speed = (float)SDL_atof(v); return; }
        if (!strcmp(k, "stick_look_speed")) { stick_look_speed = (float)SDL_atof(v); return; }
        if (!strcmp(k, "deadzone")) deadzone = (float)SDL_atof(v);
        else if (!strcmp(k, "proportional")) SDL_strlcpy(proportional_axes, v, sizeof proportional_axes);
        else if (!strcmp(k, "invert_look")) invert_look = !SDL_strcasecmp(v, "true") || !strcmp(v, "1");
        else if (!strcmp(k, "pause_unfocused")) g_pause_unfocused = !SDL_strcasecmp(v, "true") || !strcmp(v, "1");
        else if (!strcmp(k, "hide_logo_shadow")) g_hide_logo_shadow = !SDL_strcasecmp(v, "true") || !strcmp(v, "1");
        return;
    }
    int b = find_btn(v);
    if (b < 0) { fprintf(stderr, "[input] unknown button '%s' for '%s'\n", v, k); return; }
    if (!strcmp(section, "keyboard")) {
        SDL_Scancode sc = SDL_GetScancodeFromName(k);
        if (sc == SDL_SCANCODE_UNKNOWN) { fprintf(stderr, "[input] unknown key '%s'\n", k); return; }
        if (nkeys < MAXB) { keys[nkeys].key = sc; keys[nkeys].btn = b; nkeys++; }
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

void input_init(const char *ini_path) {
    FILE *f = fopen(ini_path, "rb");
    if (!f) {
        FILE *w = fopen(ini_path, "wb");
        if (w) { fputs(DEFAULT_INI, w); fclose(w); fprintf(stderr, "[input] wrote default controls to %s\n", ini_path); }
        f = fopen(ini_path, "rb");
    }
    char line[256], section[32] = "";
    if (f) {
        while (fgets(line, sizeof line, f)) {
            char *s = trim(line);
            if (!*s || *s == '#' || *s == ';') continue;
            if (*s == '[') { char *e = strchr(s, ']'); if (e) { *e = 0; SDL_strlcpy(section, s + 1, sizeof section); } continue; }
            char *eq = strchr(s, '=');
            if (!eq) continue;
            *eq = 0;
            char *k = trim(s), *v = trim(eq + 1);
            char *hash = strchr(v, '#'); if (hash) { *hash = 0; v = trim(v); }
            bind(section, k, v);
        }
        fclose(f);
    }
    if (!nkeys && !npbtn && !npaxis) { /* unreadable file: fall back to the defaults */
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
void input_mouse_wheel(void) { wheel_frames = 6; }

static int is_aim_btn(int b) { return b == B_LEFT || b == B_RIGHT || b == B_L2 || b == B_R2; }

/* Active-low PS1 button bits from keyboard, mouse and all connected gamepads
 * (all drive pad 1). Called once per video frame. */
uint16_t input_buttons(void) {
    uint32_t down = 0;
    for (int i = 0; i < 5; i++)
        if ((mouse_held & SDL_BUTTON_MASK(i + 1)) && mouse_btn[i] >= 0) down |= 1u << mouse_btn[i];
    if (wheel_frames > 0) { wheel_frames--; if (mouse_btn[5] >= 0) down |= 1u << mouse_btn[5]; }
    int direct = stick_direct && aim_active();
    float yaw = 0, pitch = 0;
    const bool *k = SDL_GetKeyboardState(NULL);
    for (int i = 0; i < nkeys; i++) if (k[keys[i].key]) down |= 1u << keys[i].btn;
    for (int p = 0; p < MAXPADS; p++) {
        if (!pads[p]) continue;
        for (int i = 0; i < npbtn; i++) if (SDL_GetGamepadButton(pads[p], pbtn[i].b)) down |= 1u << pbtn[i].btn;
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
        if (!paxis[i].proportional || best >= 0.9f) { down |= 1u << paxis[i].btn; continue; }
        /* pulse: on for a share of frames equal to the deflection past the dead zone */
        paxis[i].acc += (best - deadzone) / (0.9f - deadzone);
        if (paxis[i].acc >= 1.0f) { paxis[i].acc -= 1.0f; down |= 1u << paxis[i].btn; }
    }
    if (yaw || pitch) aim_rate(yaw, pitch);
    /* opposite directions together confuse the game: drop both */
    if ((down & (1u << B_UP)) && (down & (1u << B_DOWN))) down &= ~((1u << B_UP) | (1u << B_DOWN));
    if ((down & (1u << B_LEFT)) && (down & (1u << B_RIGHT))) down &= ~((1u << B_LEFT) | (1u << B_RIGHT));
    return (uint16_t)~down;
}
