/* Placeholder entry point: opens SDL3 and lists gamepads. The recompiled game
 * and runtime will replace this. `acrecomp --smoke` exits right after init. */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <string.h>

#include <stdio.h>
#include "recomp.h"

void runtime_init(void);
int runtime_function_count(void);

/* Test boot: load the PS-X EXE into RAM and run its entry point until the
 * runtime hits something it does not implement yet. */
static int boot_exe(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { SDL_Log("cannot open %s", path); return 1; }
    static uint8_t hdr[0x800];
    if (fread(hdr, 1, sizeof hdr, f) != sizeof hdr || memcmp(hdr, "PS-X EXE", 8) != 0) {
        SDL_Log("%s is not a PS-X EXE", path); fclose(f); return 1;
    }
    uint32_t pc, taddr, tsize, sp;
    memcpy(&pc, hdr + 0x10, 4); memcpy(&taddr, hdr + 0x18, 4); memcpy(&tsize, hdr + 0x1C, 4);
    memcpy(&sp, hdr + 0x30, 4);
    size_t got = fread(mem_ptr(taddr), 1, tsize, f);
    fclose(f);
    SDL_Log("loaded %zu bytes at %08X, entry %08X", got, taddr, pc);
    static Cpu cpu;
    cpu.r[29] = sp ? sp : 0x801FFFF0u;
    recomp_call(&cpu, pc);
    SDL_Log("entry point returned");
    return 0;
}

int main(int argc, char **argv) {
    int smoke = argc > 1 && strcmp(argv[1], "--smoke") == 0;

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        SDL_Log("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    runtime_init();
    SDL_Log("%d recompiled functions linked", runtime_function_count());
    if (argc > 2 && strcmp(argv[1], "--boot") == 0) {
        int rc = boot_exe(argv[2]);
        SDL_Quit();
        return rc;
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
