/* Direct aim: mouse movement and the right stick turn the AC and tilt the view
 * by writing the game's own heading and look angle, from hooks on the player
 * update and look routines (config/hooks.txt). They only run in missions, so
 * outside them the mouse and stick do nothing (the stick falls back to buttons).
 *
 * Units: heading is 4096 per full turn (+ = left); look angle is -300h (up)
 * to +300h (down). The game updates every 2-3 video frames; movement collected
 * in between is applied at the next update. */
#include "hw.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "hooks.h"

static float pend_yaw, pend_pitch;   /* collected, not yet applied (game units) */
static int idle_frames = 1000;       /* video frames since a hook last ran */
static int ac_idle = 1000;           /* video frames since any AC's update ran */

float g_mouse_sens = 1.0f;           /* game units per mouse count, times 0.5 */
int g_mouse_invert;

/* Is the player in control (the game's turn routine ran recently)? */
int aim_active(void) { return idle_frames < 10; }

/* Is a mission running (some AC's update ran recently)? Unlike aim_active this
 * stays true during a blade attack, when only the enemies' updates run. */
int aim_in_mission(void) { return ac_idle < 10; }

/* Human Plus: going 50,000 C into debt and losing a mission has the pilot operated on, which
 * counts up a byte in the pilot's data (saved with it; 205 8009B804). Each AC's setup copies it
 * when a mission starts (205 8009BA44, the player's at 8004185F), and the mission code reads
 * that copy: level 1 from 1 operation, 2 from 4 (206 8007F4B8), 3 from 6 (206 8007F1A8).
 * The Debug tab sets the count to the level's, as if operated on that often. */
#define HPLUS_COUNT (GI->hplus_count)
#define HPLUS_PLAYER (GI->hplus_player)
static const uint8_t hplus_counts[4] = {0, 1, 4, 6};
int hplus_level(void) {
    if (!HPLUS_COUNT) return 0;
    int n = mem_r8(HPLUS_COUNT);
    return n >= 6 ? 3 : n >= 4 ? 2 : n >= 1;
}
void hplus_set_level(int level) {
    if (!HPLUS_COUNT || level < 0 || level > 3 || level == hplus_level()) return;
    mem_w8(HPLUS_COUNT, hplus_counts[level]);
    if (aim_in_mission()) mem_w8(HPLUS_PLAYER, hplus_counts[level]);
}
int g_map;

void aim_mouse(float dx, float dy) {
    if (!aim_active()) return;
    pend_yaw -= dx * 0.5f * g_mouse_sens;
    pend_pitch += (g_mouse_invert ? -dy : dy) * 0.5f * g_mouse_sens;
}

/* Rates in game units per video frame (right stick). */
void aim_rate(float yaw, float pitch) {
    if (!aim_active()) return;
    pend_yaw += yaw;
    pend_pitch += pitch;
}

static int vblanks;
void aim_vblank(void) {
    vblanks++;
    if (idle_frames < 1000) idle_frames++;
    if (ac_idle < 1000) ac_idle++;
    {   /* AC_HPLUS=LEVEL:FRAME (tests): the Debug tab's Human Plus slider, moved at that frame */
        static int hp_level = -2, hp_at;
        if (hp_level == -2) { const char *e = getenv("AC_HPLUS"); hp_level = e ? atoi(e) : -1; hp_at = e && strchr(e, ':') ? atoi(strchr(e, ':') + 1) : 0; }
        if (hp_level >= 0 && (int)vblanks == hp_at) hplus_set_level(hp_level);
    }
    if (!aim_active()) { pend_yaw = pend_pitch = 0; return; }
    /* don't let a long hitch store up a huge turn */
    if (pend_yaw > 2048) pend_yaw = 2048;
    if (pend_yaw < -2048) pend_yaw = -2048;
    if (pend_pitch > 1536) pend_pitch = 1536;
    if (pend_pitch < -1536) pend_pitch = -1536;
}

/* language: the answer given to the boot's language menu (see config/hooks.txt) */
static int lang_armed;               /* the menu is about to run (or running) and gets an answer */

static int take(float *p) {
    int d = (int)*p;          /* whole units; the fraction carries over */
    *p -= (float)d;
    return d;
}

/* Replays (Project Phantasma's Arena): the game keeps the buttons of every update and plays
 * the fight again from them. Movement that goes straight into the heading and the look angle
 * is not among the buttons, so it is kept here, update by update, and given back in the
 * replay, where the mouse and stick themselves do nothing.
 * Hooks: "replay" when a fight or its replay is set up (GLOBAL: 0 = a fight), "reptick" for
 * every update's buttons kept or read. While READY is up none are, and the pad is ignored. */
static struct {
    int mode;                        /* 0: not in a fight that is recorded, 1: recording, 2: playing */
    int at, n, cap;                  /* the update now, how many are kept */
    int due;                         /* this update's turn (1) and tilt (2) are still to come */
    int16_t (*log)[2];
} rep;

static void replay_start(int playing) {
    rep.mode = playing ? 2 : 1;
    rep.at = -1;
    rep.due = 0;
    if (!playing) rep.n = 0;
}

static void replay_tick(void) {
    if (!rep.mode) return;
    rep.at++;
    rep.due = 3;
    if (rep.mode == 2) return;
    if (rep.at >= rep.cap) {
        int cap = rep.cap ? rep.cap * 2 : 8192;
        void *p = realloc(rep.log, (size_t)cap * sizeof *rep.log);
        if (!p) { rep.mode = 0; return; }
        rep.log = p; rep.cap = cap;
    }
    rep.log[rep.at][0] = rep.log[rep.at][1] = 0;
    rep.n = rep.at + 1;
}

/* Whole units to turn (axis 0) or tilt (1) by in this update. */
static int movement(int axis) {
    float *p = axis ? &pend_pitch : &pend_yaw;
    if (!rep.mode) return take(p);
    if (!(rep.due & (1 << axis))) {
        if (!axis) pend_yaw = pend_pitch = 0;   /* the machine's update, with no buttons kept: READY */
        return 0;                               /* (the look routine also runs for the opponent) */
    }
    rep.due &= ~(1 << axis);
    if (rep.mode == 2) { *p = 0; return rep.at < rep.n ? rep.log[rep.at][axis] : 0; }
    return rep.log[rep.at][axis] = (int16_t)take(p);
}

static int in_ram(uint32_t a, uint32_t len) { a &= 0x1FFFFFFFu; return a >= 0x10000u && a + len <= PSX_RAM_SIZE; }

/* tilebox: the box of the piece of scenery being tested, while it is corrected */
static uint32_t box_rec;             /* its record (0: not changed) */
static uint32_t box_top, box_bottom;

/* pieces: the pieces of scenery that may be seen from the player's are drawn one after the
 * other, except that one with flag 1000h (at +30) is left out beyond its own distance (+34).
 * What stands on it (machines, crates) goes with it. While they are drawn, none has the flag.
 * Those on screen are first noted in two lists on the stack, with room for 128 near and 192
 * distant ones and no check: with more drawn they could overflow. So the lists go into the
 * extra memory, behind the first packet buffer (see packets_move), with room for all. "piece":
 * one is noted (a2, a3: where the ends of the lists are kept); "piecelist": one is read (a0). */
#define PIECES 512                   /* a piece's number has 9 bits; 64 bytes each */
static uint32_t pieces_at;
static uint8_t piece_far[PIECES];
#define PIECE_LIST(i) (0x80000000u + PSX_RAM_EXTRA + 0xF0000u + (i) * 0x8000u)   /* 24 bytes a piece */
static uint32_t list_old[2];         /* the lists on the stack (0: not moved) */
static int list_due;
static void pieces_begin(uint32_t table) {
    pieces_at = 0;
    if (!g_full_detail || !in_ram(table, PIECES * 64)) return;
    pieces_at = table;
    list_due = 1;
    for (uint32_t i = 0; i < PIECES; i++) {
        uint32_t a = table + i * 64 + 0x30, flags = mem_r32(a);
        piece_far[i] = (flags & 0x1000) != 0;
        if (piece_far[i]) mem_w32(a, flags & ~0x1000u);
    }
}
static void pieces_end(void) {
    for (uint32_t i = 0; pieces_at && i < PIECES; i++)
        if (piece_far[i]) { uint32_t a = pieces_at + i * 64 + 0x30; mem_w32(a, mem_r32(a) | 0x1000); }
    pieces_at = 0;
    list_due = 0;
    list_old[0] = list_old[1] = 0;
}
static void piece_lists_move(Cpu *c) {
    if (!list_due) return;
    list_due = 0;
    for (int i = 0; i < 2; i++) {
        list_old[i] = mem_r32(c->r[6 + i]);
        mem_w32(c->r[6 + i], PIECE_LIST(i));
    }
}
static void piece_list_read(Cpu *c) {
    for (int i = 0; i < 2; i++)
        if (list_old[i] && c->r[4] == list_old[i]) {
            c->r[4] = PIECE_LIST(i);
            return;
        }
}

static uint32_t pkt_cur;             /* packets: see packets_move */

/* Widen the box's y range to the model's (y is down; models are in quarter units).
 * Model: table entry -> file; file + its word 8 = the mesh: its number of versions at
 * +8, then 28 bytes each from +0xC (vertices, their number). */
static void box_fix(uint32_t rec, uint32_t table) {
    int model = (int16_t)mem_r16(rec + 0x1E);
    if (model < 0) return;
    uint32_t file = mem_r32(table + 4 * (uint32_t)(model + 0x104));
    if (!in_ram(file, 12)) return;
    uint32_t mesh = file + mem_r32(file + 8);
    if (!in_ram(mesh, 12 + 28 * 3)) return;
    uint32_t versions = mem_r32(mesh + 8);
    int lo = 32767, hi = -32768;
    for (uint32_t v = 0; v < versions && v < 3; v++) {
        uint32_t verts = mem_r32(mesh + 0xC + 28 * v), n = mem_r16(mesh + 0x10 + 28 * v);
        if (n > 2048 || !in_ram(verts, n * 8)) return;
        for (uint32_t i = 0; i < n; i++) {
            int y = (int16_t)mem_r16(verts + 8 * i + 2);
            if (y < lo) lo = y;
            if (y > hi) hi = y;
        }
    }
    if (lo > hi) return;
    int pos = (int16_t)mem_r16(rec + 0x12);
    int top = pos + (lo >> 2), bottom = pos + ((hi + 3) >> 2);
    box_top = mem_r16(rec + 0x1A); box_bottom = mem_r16(rec + 0x22);
    if (top >= (int16_t)box_top && bottom <= (int16_t)box_bottom) return;
    box_rec = rec;
    if (top < (int16_t)box_top) mem_w16(rec + 0x1A, (uint32_t)(top < -32768 ? -32768 : top));
    if (bottom > (int16_t)box_bottom) mem_w16(rec + 0x22, (uint32_t)(bottom > 32767 ? 32767 : bottom));
}

/* The weapon panel: the game keeps the number of the weapon in use and of the one chosen.
 * It takes up the chosen one only when the last shot's reload is over (a missile salvo:
 * all away, then the reload), but the panel names the chosen one at once, so for that time
 * it shows a weapon that does not fire yet. Show the one in use: it stands in for the
 * chosen one while the panel is drawn. Engine 206 has the two at fixed addresses, 207 in
 * the player's data (the engines are told apart by the hook's GLOBAL). */
static uint32_t wpn_addr;
static uint8_t wpn_chosen;

static void weapon_begin(uint32_t global) {
    /* one engine has the player's data at a fixed address, the others go through a pointer */
    uint32_t a = GI->weapon_fixed;
    if (GI->weapon_ptr && global != GI->weapon_fixed_hud) { a = mem_r32(GI->weapon_ptr); if (!in_ram(a, 0x1A)) return; a += 0x18; }
    if (!a) return;
    wpn_addr = a;
    wpn_chosen = (uint8_t)mem_r8(a + 1);
    mem_w8(a + 1, mem_r8(a));
}

static void weapon_end(void) {
    if (wpn_addr) mem_w8(wpn_addr + 1, wpn_chosen);
    wpn_addr = 0;
}

/* Whose machine is it? Flags at +0x36: 1 = player, 2 = enemy, others come and go (10h for
 * a moment after a hit). */
enum { PLAYER = 1, ENEMY = 2 };
static uint32_t side(uint32_t obj) { return mem_r16(obj + 0x36) & 3; }
/* The player's own machine. Others are on the player's side too (allies, the Guard Freight
 * Train cars, which run the same update): the side flag alone would hand them the player's
 * aim, so they turned with the mouse and left the track. Its record is the first of the
 * mission's machines, elsewhere in each engine: the player hook's GLOBAL. */
static uint32_t player_rec;
static int is_player(uint32_t obj) {
    return side(obj) == PLAYER && (!player_rec || obj == player_rec);
}

/* Debug settings. A machine's record: flags at +0x36 (see side), +0x40 = FF
 * while it is in working order (else the step of its destruction), armour at +0x160. */
static struct { uint32_t obj, move, fire; } frozen;   /* the enemy whose update is running */
static struct { uint32_t obj, armour; } hits[8];      /* hits being dealt (an explosion can cause others) */
static int nhits;

/* A frozen enemy keeps taking hits (they come from outside its update), and once it is
 * being destroyed its own routines run again, so it blows up and the mission counts it. */
static void freeze_begin(uint32_t obj) {
    frozen.obj = 0;
    if (!g_freeze_enemies || side(obj) != ENEMY || mem_r8(obj + 0x40) != 0xFF) return;
    frozen.obj = obj;
    frozen.move = mem_r32(obj + 0x4C);
    frozen.fire = mem_r32(obj + 0x58);
    mem_w32(obj + 0x4C, 0);   /* the update skips routines that are 0 */
    mem_w32(obj + 0x58, 0);
}

static void freeze_end(void) {
    if (!frozen.obj) return;
    mem_w32(frozen.obj + 0x4C, frozen.move);
    mem_w32(frozen.obj + 0x58, frozen.fire);
    frozen.obj = 0;
}

static void hit_begin(uint32_t obj) {
    int n = nhits++;
    if (n >= 8) return;
    hits[n].obj = 0;
    uint32_t armour = mem_r16(obj + 0x160);
    if (!g_invincible || !is_player(obj) || !armour) return;
    hits[n].obj = obj;
    hits[n].armour = armour;
    mem_w16(obj + 0x160, 0xFFFF);   /* more than any hit takes: never 0 in between */
}

static void hit_end(void) {
    int n = --nhits;
    if (n < 8 && hits[n].obj) mem_w16(hits[n].obj + 0x160, hits[n].armour);
}

void rc_hook(Cpu *c, int id, uint32_t arg, uint32_t ind) {
    uint32_t addr = ind == 0xFFFFFFFFu ? arg : mem_r32(arg) + ind;
    switch (id) {
    case HOOK_PLAYER: {
        /* The same update runs for every AC; the player's has flag 1 at +0x36
         * (enemy ACs have flag 2 and their target, the player, at +0x48). */
        uint32_t obj = c->r[4];
        ac_idle = 0;
        player_rec = addr;
        freeze_begin(obj);
        /* Test aid (AC_AUTOAIM=1): keep the player facing the last enemy AC, so
         * scripted runs can win fights and reach the garage. A number above 1 is the
         * frame it stops at. */
        static int autoaim = -1;
        static int16_t ex, ez;
        static int have;
        if (autoaim < 0) { const char *e = getenv("AC_AUTOAIM"); autoaim = e ? atoi(e) : 0; }
        if (autoaim > 1 && vblanks >= autoaim) autoaim = 0;
        if (autoaim && side(obj) == ENEMY) {
            ex = (int16_t)mem_r16(obj + 8); ez = (int16_t)mem_r16(obj + 12); have = 1;
        }
        if (autoaim && have && is_player(obj)) {
            double dx = ex - (int16_t)mem_r16(obj + 8), dz = ez - (int16_t)mem_r16(obj + 12);
            pend_yaw = (float)(((int)(atan2(-dx, dz) * 4096.0 / 6.283185307) - (int)mem_r16(obj + 0x12)) << 20 >> 20);   /* (as the mouse would) */
        }
        if (!is_player(obj)) break;
        idle_frames = 0;
        int d = movement(0);
        if (d) {
            mem_w16(obj + 0x12, mem_r16(obj + 0x12) + (uint32_t)d);
        }
        break;
    }
    case HOOK_PACKETS: pkt_cur = addr; rep.mode = 0; break;   /* (a mission or fight is set up) */
    case HOOK_REPLAY: replay_start(mem_r8(addr) != 0); break;
    case HOOK_REPTICK: replay_tick(); break;
    case HOOK_DAMAGE: hit_begin(c->r[4]); break;
    case HOOK_LOD:
        /* full_detail: always the detailed models (base 0), never the distant set */
        /* the game's own choice says whether the object is far: two-sided only then */
        gte_far_object(mem_r32(c->r[29] + addr) != 0);
        if (g_full_detail) mem_w32(c->r[29] + addr, 0);
        break;
    case HOOK_DRAWDIST:   /* a0: the mission's draw distance for objects (see hooks.txt) */
        /* Scenery is being drawn, so this is still the mission, whether or not any machine is
         * updated: after an Arena fight only the camera moves for a few seconds. */
        if (!g_map) ac_idle = 0;
        if (g_full_detail) c->r[4] = 0x7FFFFFFF;
        break;
    case HOOK_PIECES: pieces_begin(addr); break;
    case HOOK_PIECE: piece_lists_move(c); break;
    case HOOK_PIECELIST: piece_list_read(c); break;
    case HOOK_TILEBOX:
        box_rec = 0;
        if (g_full_detail && c->r[5] == c->r[4] + 8) box_fix(c->r[4] - 0x18, addr);
        break;
    case HOOK_HUD: weapon_begin(addr); wshud_begin(addr); break;
    case HOOK_HUDMSG: wshud_begin(addr); break;
    case HOOK_HUDMID: wshud_begin(addr); wshud_centre(); break;
    case HOOK_DRAWPRIM: wshud_prim(c->r[4]); break;
    case HOOK_MAP: g_map = 1; break;
    case HOOK_MAPDRAW: if (g_map == 1) { g_map = 2; ac_idle = 1000; ws_update(); } break;
    /* (the allocator's pointer follows the word the packets hook names) */
    case HOOK_MARKER: marker_begin(c, c->r[4], c->r[4] + 0x10, 1, pkt_cur ? pkt_cur + 4 : 0); break;
    case HOOK_MARKDOT: marker_begin(c, addr, addr, 0, pkt_cur ? pkt_cur + 4 : 0); break;
    case HOOK_FLARE: marker_begin(c, c->r[4], c->r[4], 0, pkt_cur ? pkt_cur + 4 : 0); break;
    case HOOK_INTRO: {
        /* skip_intros: the first title sequence after boot starts at the title screen */
        static int seen;
        if (!seen++ && g_skip_intros && c->r[4] == 0) c->r[4] = 1;
        break;
    }
    case HOOK_LANGMENU: {
        static int seen;
        if (!seen++ && g_language >= 0) lang_armed = 1;
        break;
    }
    case HOOK_LANGMASK:   /* keep the screen off while the menu is answered */
        if (lang_armed && c->r[31] == GI->lang_mask_ra) c->r[4] = 0;
        break;
    case HOOK_LANGBEEP:   /* its confirm sound: volume 0 */
        if (lang_armed && c->r[31] == GI->lang_beep_ra) {
            mem_w32(c->r[29] + 0x14, 0); mem_w32(c->r[29] + 0x18, 0);
            lang_armed = 0;
        }
        break;
    case HOOK_MUSIC: {
        /* PAL fix for the music restart deadline (see config/hooks.txt) */
        static uint32_t seen;
        if (!GI->pal || !GI->music_deadline) break;   /* 60 Hz discs are right as they are */
        uint32_t deadline = mem_r32(GI->music_deadline), now = mem_r32(GI->music_now);
        if (deadline != seen) {
            int32_t left = (int32_t)(deadline - now);
            if (left > 0) { deadline = now + (uint32_t)(left * 5 / 6); mem_w32(GI->music_deadline, deadline); }
            seen = deadline;
        }
        break;
    }
    case HOOK_NOCULL:
        gte_machine_next();
        if (g_double_sided) gte_nocull_next();
        break;
    case HOOK_LOOK: {
        int d = movement(1);
        if (d) {
            int p = (int16_t)mem_r16(addr) + d;
            if (p > 0x300) p = 0x300;
            if (p < -0x300) p = -0x300;
            mem_w16(addr, (uint32_t)p);
        }
        break;
    }
    }
}

/* packets: give each picture's drawing commands more room (see config/hooks.txt). The two
 * buffers are described by two records {start, end}: the second 10h before cur, the word
 * holding the start of the one in use, and the first somewhere before that. */
#define PKT_ROOM 0xF0000u
static void packets_move(void) {
    uint32_t start = mem_r32(pkt_cur), first = pkt_cur - 0x14, second = pkt_cur - 0x10;
    uint32_t size = mem_r32(second + 4) - mem_r32(second);
    while (first > pkt_cur - 0x200 && (mem_r32(first) != start || mem_r32(first + 4) != start + size)) first -= 4;
    if (mem_r32(first) != start || mem_r32(first + 4) != start + size || size > PKT_ROOM) {
        fprintf(stderr, "[hook] packet buffers not as expected: left alone\n");
        return;
    }
    uint32_t at = 0x80000000u + PSX_RAM_EXTRA;
    mem_w32(pkt_cur, at);
    mem_w32(first, at); mem_w32(first + 4, at + PKT_ROOM);
    at += PSX_RAM_SIZE / 2;
    mem_w32(second, at); mem_w32(second + 4, at + PKT_ROOM);
    /* Phantasma still has its makers' warning for a nearly full buffer, which goes by the old
     * size: 16:9 sets it off at once. An empty text shows nothing. */
    static const char warning[] = "!!! WARNING PRIM OVER !!!";
    const uint8_t *engine = mem_ptr(GI->engine_lo);
    for (uint32_t i = 0; i < 0x1000; i += 4)
        if (!memcmp(engine + i, warning, sizeof warning)) { mem_w8(GI->engine_lo + i, 0); break; }
}

void rc_hook_exit(Cpu *c, int id) {
    if (id == HOOK_PACKETS) packets_move();
    if (id == HOOK_LANGPAD && lang_armed && c->r[31] == GI->lang_pad_ra) {
        c->r[19] = (uint32_t)g_language;   /* the line chosen */
        c->r[2] = 0x40;                    /* cross */
    }
    if (id == HOOK_PLAYER) freeze_end();
    if (id == HOOK_DAMAGE) hit_end();
    if (id == HOOK_PIECES) pieces_end();
    if (id == HOOK_HUD) weapon_end();
    if (id == HOOK_MAP) { g_map = 0; ac_idle = 0; ws_update(); }   /* back in the mission */
    if (id == HOOK_HUD || id == HOOK_HUDMSG || id == HOOK_HUDMID) wshud_end();
    if (id == HOOK_DRAWPRIM) wshud_prim(0);
    if (id == HOOK_MARKER || id == HOOK_MARKDOT || id == HOOK_FLARE) marker_end(c, pkt_cur ? pkt_cur + 4 : 0);
    if (id == HOOK_TILEBOX && box_rec) {
        mem_w16(box_rec + 0x1A, box_top); mem_w16(box_rec + 0x22, box_bottom);
        box_rec = 0;
    }
}

/* The button layout set in the game (kept in the save): eight pad masks, for switch weapon,
 * boost, right weapon, left weapon, then strafe and look. The American discs start with
 * triangle and circle the other way round than the European one, whose layout the settings
 * file's keys are written for; a converted European save keeps its own. Any other layout is
 * the player's own choice and is left alone. */
int aim_pad_swapped(void) {
    uint32_t a = GI->pad_layout;
    return a && mem_r16(a) == 0x10 && mem_r16(a + 6) == 0x20;
}
