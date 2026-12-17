/* What the runtime needs to know about the disc it was built for: made from the disc's
 * config/<disc>/game.txt by tools/recompile.py (generated game_info.c). Addresses that
 * are 0 mean the disc has no such thing (for example the language menu outside Europe). */
#ifndef GAME_H
#define GAME_H
#include <stdint.h>

typedef struct GameInfo {
    const char *id, *title, *region, *volume, *exe;
    int pal;
    uint32_t engine_lo, engine_hi, scene_lo, scene_hi;
    uint32_t hplus_count, hplus_player;
    uint32_t weapon_206, weapon_207, weapon_207_ptr;
    uint32_t lang_mask_ra, lang_beep_ra, lang_pad_ra;
    uint32_t music_deadline, music_now;
    uint32_t voice_seq;
} GameInfo;

extern const GameInfo recomp_game;
#define GI (&recomp_game)

#endif
