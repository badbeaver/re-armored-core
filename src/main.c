/* acrecomp entry point.
 *
 *   acrecomp --smoke                       init SDL and the runtime, then exit
 *   acrecomp --boot EXE --cue CUE [opts]   run the recompiled game
 *     --headless       no window
 *     --frames N       exit after N video frames
 *     --dump FILE.bmp  save the last frame when exiting
 *     --trace          log hardware and BIOS activity
 */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <stdlib.h>
#include <string.h>

void runtime_init(void);
int runtime_function_count(void);
int runtime_boot(const char *exe_path, const char *cue_path);

extern int g_headless, g_frame_limit, g_trace;
extern const char *g_dump_path;

int main(int argc, char **argv) {
    const char *exe = NULL, *cue = NULL;
    int smoke = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--smoke")) smoke = 1;
        else if (!strcmp(argv[i], "--boot") && i + 1 < argc) exe = argv[++i];
        else if (!strcmp(argv[i], "--cue") && i + 1 < argc) cue = argv[++i];
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) g_frame_limit = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) g_dump_path = argv[++i];
        else if (!strcmp(argv[i], "--trace")) g_trace = 1;
    }

    if (!SDL_Init((g_headless ? 0 : SDL_INIT_VIDEO) | SDL_INIT_GAMEPAD)) {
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
    if (exe) rc = runtime_boot(exe, cue);
    else if (!smoke) SDL_Log("nothing to do: pass --boot EXE --cue CUE (see README)");
    SDL_Quit();
    return rc;
}
