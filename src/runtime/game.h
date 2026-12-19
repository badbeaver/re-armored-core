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
    const char *import_saves;   /* the earlier game's folder, whose cards slot 2 can hold (or NULL) */
    const char *discord;        /* the id of Discord's entry for the game (or NULL: no status) */
    int pal;
    uint32_t engine_lo, engine_hi, scene_lo, scene_hi;
    uint32_t small_lo, small_hi;        /* Project Phantasma: small modules after the engine */
    uint32_t hplus_count, hplus_player;
    uint32_t weapon_fixed, weapon_fixed_hud, weapon_ptr;
    uint32_t lang_mask_ra, lang_beep_ra, lang_pad_ra;
    uint32_t music_deadline, music_now;
    uint32_t voice_seq, voice_size;     /* the sound library's voice table: each voice's sequence, bytes per voice */
    uint32_t rank;               /* several discs in game/: the lowest rank plays (unless --disc) */
    uint32_t logo_shadow;        /* the garage's Raven's Nest logo has an offset copy (option hide_logo_shadow) */
    uint32_t menu_back_circle;   /* menus: circle goes back, triangle shows more (the US disc; Europe: the other way) */
    uint32_t pad_layout;         /* the player's button layout, if the disc's own differs from Europe's: see aim_pad_swapped() */
    const struct RecompModule *modules;   /* the disc's recompiled code (recomp_modules.c) */
    const unsigned *module_count;
} GameInfo;

/* Every disc built into this program (the build lists them, games.c), and the one running. */
extern const GameInfo *const recomp_games[];
extern const unsigned recomp_game_count;
extern const GameInfo *g_game;
#define GI g_game
void runtime_select_game(const GameInfo *game);   /* runtime.c */
/* for the settings overlay (C++): what the disc running has */
int game_has_language_menu(void);
const char *game_title(void);
int game_can_import(void);     /* slot 2 can hold the earlier game's cards */
int game_has_logo_copy(void);
int game_screen_lines(void);   /* 256 (PAL) or 240 (NTSC) */

#endif
