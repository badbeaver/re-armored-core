/* Checks input.c's gamepad mapping against an SDL virtual gamepad.
 * Run: build\clang-cl\Release\input_test.exe (exit code 0 = pass). */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdio.h>
#include <string.h>

void input_init(const char *ini_path);
uint16_t input_buttons(void);
void input_gamepad_added(uint32_t id);
void input_reload(void);
int input_ini_set(const char *section, const char *key, const char *value);
const char *input_ini_get(const char *section, const char *key, const char *def);
int input_ini_keys_for(const char *section, const char *button, char (*keys_out)[48], int max);

/* aim.c stand-ins: record what direct stick aim sends */
float g_mouse_sens = 1.0f;
int g_mouse_invert;
static int in_control;
static float got_yaw, got_pitch;
int aim_active(void) { return in_control; }
void aim_rate(float yaw, float pitch) { got_yaw += yaw; got_pitch += pitch; }
static int in_mission = 1;
int aim_in_mission(void) { return in_mission; }
static int pad_swapped;
int aim_pad_swapped(void) { return pad_swapped; }
/* runtime.c stand-in: a disc with the European menu buttons */
#include "game.h"
static const GameInfo test_game;
const GameInfo *g_game = &test_game;
void input_mouse_buttons(uint32_t sdl_mask);
void input_mouse_wheel(int dir);


enum { B_UP = 4, B_RIGHT = 5, B_DOWN = 6, B_LEFT = 7, B_L2 = 8, B_R2 = 9, B_L1 = 10, B_R1 = 11,
       B_TRIANGLE = 12, B_CIRCLE = 13, B_CROSS = 14, B_SQUARE = 15 };

static int fails;
static void check(const char *what, int got, int want) {
    if (got != want) { printf("FAIL %s: got %d, want %d\n", what, got, want); fails++; }
    else printf("ok   %s\n", what);
}

static int pressed(uint16_t b, int bit) { return !(b & (1u << bit)); }

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    if (!SDL_Init(SDL_INIT_GAMEPAD)) { printf("SDL_Init: %s\n", SDL_GetError()); return 2; }
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    d.naxes = SDL_GAMEPAD_AXIS_COUNT;
    d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    d.name = "virtual test pad";
    SDL_JoystickID id = SDL_AttachVirtualJoystick(&d);
    if (!id) { printf("virtual pad: %s\n", SDL_GetError()); return 2; }
    SDL_Joystick *j = SDL_OpenJoystick(id);

    remove("build/input_test.ini");
    input_init("build/input_test.ini"); /* writes and reads the defaults */
    input_gamepad_added(id);
    SDL_UpdateJoysticks();

    check("idle: nothing pressed", input_buttons(), 0xFFFF);

    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 32767);
    SDL_UpdateJoysticks();
    uint16_t b = input_buttons();
    check("A -> cross (boost)", pressed(b, B_CROSS), 1);
    check("right trigger -> square (fire)", pressed(b, B_SQUARE), 1);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, false);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, -32768);

    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTY, -32768);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 32767);
    SDL_UpdateJoysticks();
    b = input_buttons();
    check("left stick up -> up (forward)", pressed(b, B_UP), 1);
    check("left stick right -> r1 (strafe right)", pressed(b, B_R1), 1);
    check("left stick: no turn", pressed(b, B_RIGHT), 0);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTY, 0);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 0);

    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 6000); /* inside the dead zone */
    SDL_UpdateJoysticks();
    check("small push stays in dead zone", input_buttons(), 0xFFFF);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFTX, 0);

    /* right stick half way left: proportional turn, about 40% of frames */
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTX, -16384);
    SDL_UpdateJoysticks();
    int on = 0;
    for (int f = 0; f < 100; f++) on += pressed(input_buttons(), B_LEFT);
    printf("     half right stick: turn on %d of 100 frames\n", on);
    check("half right stick turns part time", on > 25 && on < 55, 1);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTX, -32768);
    SDL_UpdateJoysticks();
    on = 0;
    for (int f = 0; f < 100; f++) on += pressed(input_buttons(), B_LEFT);
    check("full right stick turns every frame", on, 100);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTX, 0);

    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, 32767);
    SDL_UpdateJoysticks();
    check("right stick down -> r2 (look down)", pressed(input_buttons(), B_R2), 1);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, 0);

    /* in control: the right stick aims directly instead of pressing buttons */
    in_control = 1;
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTX, -32768);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, 32767);
    SDL_UpdateJoysticks();
    b = input_buttons();
    check("direct aim: no turn button", pressed(b, B_LEFT), 0);
    check("direct aim: full left turns left at full speed", (int)got_yaw, 20);
    check("direct aim: full down looks down at full speed", (int)got_pitch, 16);
    got_yaw = got_pitch = 0;
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTX, -16384);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTY, 0);
    SDL_UpdateJoysticks();
    input_buttons();
    printf("     half left stick: turn rate %.2f of 20\n", got_yaw);
    check("direct aim: half push turns slower (curve)", got_yaw > 2 && got_yaw < 8, 1);

    /* settings editing, as the overlay does it */
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_RIGHTX, 0);
    in_control = 0;
    char keys[16][48];
    check("ini: two keys bound to up", input_ini_keys_for("keyboard", "up", keys, 16), 2);
    input_ini_set("gamepad", "a", "square");      /* rebind A */
    input_reload();
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_UpdateJoysticks();
    b = input_buttons();
    check("ini: rebound A -> square", pressed(b, B_SQUARE), 1);
    check("ini: rebound A no longer cross", pressed(b, B_CROSS), 0);
    input_ini_set("gamepad", "a", NULL);          /* remove A */
    input_reload();
    check("ini: removed A does nothing", input_buttons(), 0xFFFF);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_SOUTH, false);
    input_ini_set("keyboard", "Left Shift", "cross");
    check("ini: key with a space added", input_ini_keys_for("keyboard", "cross", keys, 16), 2);
    check("ini: comments kept", strstr(input_ini_get("graphics", "filter", "?"), "linear") != NULL, 1);
    input_ini_set("graphics", "widescreen", "true");
    check("ini: value replaced", !strcmp(input_ini_get("graphics", "widescreen", "?"), "true"), 1);
    input_ini_set("newsection", "thing", "7");
    check("ini: missing section added", !strcmp(input_ini_get("newsection", "thing", "?"), "7"), 1);
    {
        FILE *f = fopen("build/input_test.ini", "rb");
        char text[8192] = {0};
        size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
        if (f) fclose(f);
        (void)n;
        check("ini: comment lines still there", strstr(text, "# internal resolution") != NULL, 1);
        check("ini: one widescreen line", strstr(text, "widescreen = true") != NULL && !strstr(text, "widescreen = false"), 1);
    }

    /* menus: their own keys (several buttons per key), mouse without capture, wheel */
    check("menu keys: Return presses cross", input_ini_keys_for("menu_keys", "cross", keys, 16), 2);
    check("menu keys: Return also presses start", input_ini_keys_for("menu_keys", "start", keys, 16), 1);
    check("menu keys: A moves left", input_ini_keys_for("menu_keys", "left", keys, 16), 2);
    input_mouse_buttons(SDL_BUTTON_LMASK);
    check("mouse left in a mission: square", pressed(input_buttons(), B_SQUARE), 1);
    in_mission = 0;
    b = input_buttons();
    check("mouse left in menus: cross", pressed(b, B_CROSS) && !pressed(b, B_SQUARE), 1);
    input_mouse_buttons(SDL_BUTTON_RMASK);
    check("mouse right in menus: triangle", pressed(input_buttons(), B_TRIANGLE), 1);
    input_mouse_buttons(0);
    input_mouse_wheel(1);
    check("wheel up in menus: up", pressed(input_buttons(), B_UP), 1);
    input_mouse_wheel(-1);
    check("wheel down in menus: down", pressed(input_buttons(), B_DOWN), 1);
    in_mission = 1;
    for (int i = 0; i < 6; i++) b = input_buttons();
    input_mouse_wheel(-1);
    check("wheel in a mission: circle", pressed(input_buttons(), B_CIRCLE), 1);
    for (int i = 0; i < 6; i++) input_buttons();

    /* the American layout: left weapon and switch weapon change places, except on the
     * gamepad's face buttons */
    pad_swapped = 1;
    input_mouse_buttons(SDL_BUTTON_RMASK);
    b = input_buttons();
    check("US layout: mouse right -> circle (left weapon)", pressed(b, B_CIRCLE) && !pressed(b, B_TRIANGLE), 1);
    input_mouse_buttons(0);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767);
    SDL_UpdateJoysticks();
    b = input_buttons();
    check("US layout: left trigger -> circle", pressed(b, B_CIRCLE) && !pressed(b, B_TRIANGLE), 1);
    SDL_SetJoystickVirtualAxis(j, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, -32768);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
    SDL_UpdateJoysticks();
    b = input_buttons();
    check("US layout: right shoulder -> triangle", pressed(b, B_TRIANGLE) && !pressed(b, B_CIRCLE), 1);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_NORTH, true);
    SDL_UpdateJoysticks();
    check("US layout: Y stays triangle", pressed(input_buttons(), B_TRIANGLE), 1);
    SDL_SetJoystickVirtualButton(j, SDL_GAMEPAD_BUTTON_NORTH, false);
    SDL_UpdateJoysticks();
    in_mission = 0;
    input_mouse_buttons(SDL_BUTTON_RMASK);
    check("US layout: menus follow the disc, not the layout", pressed(input_buttons(), B_TRIANGLE), 1);
    input_mouse_buttons(0);
    in_mission = 1;
    pad_swapped = 0;
    {   /* a settings file from before menu keys gets the defaults added */
        FILE *f = fopen("build/input_test_old.ini", "wb");
        if (f) { fputs("[keyboard]\nW = up\n", f); fclose(f); }
        input_init("build/input_test_old.ini");
        check("old ini: menu keys added", input_ini_keys_for("menu_keys", "cross", keys, 16), 2);
        input_reload();
        check("old ini: added only once", input_ini_keys_for("menu_keys", "triangle", keys, 16), 1);
        remove("build/input_test_old.ini");
    }

    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    SDL_Quit();
    return fails ? 1 : 0;
}
