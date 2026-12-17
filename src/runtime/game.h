/* What the runtime needs to know about a disc: made from the disc's config/<disc>/game.txt
 * by tools/recompile.py (generated game_info.c). The program holds every disc it was built
 * for and picks one at start (main.c). Addresses that
 * are 0 mean the disc has no such thing (for example the language menu outside Europe). */
#ifndef GAME_H
#define GAME_H
#include <stdint.h>

struct RecompModule;

typedef struct GameInfo {
    const char *id, *title, *region, *volume, *exe;
    const char *saves;   /* the memory card folder (next to the program), unless --saves */
    int pal;
    uint32_t engine_lo, engine_hi, scene_lo, scene_hi;
    uint32_t hplus_count, hplus_player;
    uint32_t weapon_206, weapon_207, weapon_207_ptr;
    uint32_t lang_mask_ra, lang_beep_ra, lang_pad_ra;
    uint32_t music_deadline, music_now;
    uint32_t voice_seq;
    uint32_t rank;    /* several discs in game/: the lowest rank plays (unless --disc) */
    const struct RecompModule *modules;   /* the disc's recompiled code (recomp_modules.c) */
    const unsigned *module_count;
} GameInfo;

/* Every disc built into this program (the build lists them, games.c), and the one running. */
extern const GameInfo *const recomp_games[];
extern const unsigned recomp_game_count;
extern const GameInfo *g_game;
#define GI g_game
void runtime_select_game(const GameInfo *game);   /* runtime.c */

#endif
