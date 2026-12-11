/* Checks input.c's gamepad mapping against an SDL virtual gamepad.
 * Run: build\clang-cl\Release\input_test.exe (exit code 0 = pass). */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdio.h>

void input_init(const char *ini_path);
uint16_t input_buttons(void);
void input_gamepad_added(uint32_t id);

/* aim.c stand-ins: record what direct stick aim sends */
float g_mouse_sens = 1.0f;
int g_mouse_invert;
static int in_control;
static float got_yaw, got_pitch;
int aim_active(void) { return in_control; }
void aim_rate(float yaw, float pitch) { got_yaw += yaw; got_pitch += pitch; }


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

    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    SDL_Quit();
    return fails ? 1 : 0;
}
