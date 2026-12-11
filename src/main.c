/* Placeholder entry point: opens SDL3 and lists gamepads. The recompiled game
 * and runtime will replace this. `acrecomp --smoke` exits right after init. */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <string.h>

int main(int argc, char **argv) {
    int smoke = argc > 1 && strcmp(argv[1], "--smoke") == 0;

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    int v = SDL_GetVersion();
    SDL_Log("SDL %d.%d.%d ready", SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v));

    int count = 0;
    SDL_JoystickID *pads = SDL_GetGamepads(&count);
    SDL_Log("%d gamepad(s) connected", count);
    for (int i = 0; i < count; i++)
        SDL_Log("  %s", SDL_GetGamepadNameForID(pads[i]));
    SDL_free(pads);

    if (!smoke) {
        SDL_Window *win = SDL_CreateWindow("armored-core-recomp", 1280, 960, SDL_WINDOW_RESIZABLE);
        for (int running = 1; running;) {
            SDL_Event e;
            while (SDL_PollEvent(&e))
                if (e.type == SDL_EVENT_QUIT) running = 0;
            SDL_Delay(16);
        }
        SDL_DestroyWindow(win);
    }
    SDL_Quit();
    return 0;
}
