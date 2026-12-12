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
#include "recomp_hooks.h"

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

void aim_vblank(void) {
    if (idle_frames < 1000) idle_frames++;
    if (ac_idle < 1000) ac_idle++;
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

void rc_hook(Cpu *c, int id, uint32_t arg, uint32_t ind) {
    uint32_t addr = ind == 0xFFFFFFFFu ? arg : mem_r32(arg) + ind;
    switch (id) {
    case HOOK_PLAYER: {
        /* The same update runs for every AC; the player's has type 1 at +0x36
         * (enemy ACs have 2 and their target, the player, at +0x48). */
        uint32_t obj = c->r[4];
        ac_idle = 0;
        /* Test aid (AC_AUTOAIM=1): keep the player facing the last enemy AC, so
         * scripted runs can win fights and reach the garage. */
        static int autoaim = -1;
        static int16_t ex, ez;
        static int have;
        if (autoaim < 0) autoaim = getenv("AC_AUTOAIM") != NULL;
        if (autoaim && mem_r16(obj + 0x36) == 2) {
            ex = (int16_t)mem_r16(obj + 8); ez = (int16_t)mem_r16(obj + 12); have = 1;
        }
        if (autoaim && have && mem_r16(obj + 0x36) == 1) {
            double dx = ex - (int16_t)mem_r16(obj + 8), dz = ez - (int16_t)mem_r16(obj + 12);
            mem_w16(obj + 0x12, (uint32_t)(int)(atan2(-dx, dz) * 4096.0 / 6.283185307));
        }
        if (mem_r16(obj + 0x36) != 1) break;
        idle_frames = 0;
        int d = take(&pend_yaw);
        if (d) {
            mem_w16(obj + 0x12, mem_r16(obj + 0x12) + (uint32_t)d);
        }
        break;
    }
    case HOOK_LOD:
        /* full_detail: always the detailed models (base 0), never the distant set */
        /* the game's own choice says whether the object is far: two-sided only then */
        gte_far_object(mem_r32(c->r[29] + addr) != 0);
        if (g_full_detail) mem_w32(c->r[29] + addr, 0);
        break;
    case HOOK_HUD: case HOOK_HUDMSG: wshud_begin(addr); break;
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
        if (lang_armed && c->r[31] == 0x80099C24u) c->r[4] = 0;
        break;
    case HOOK_LANGBEEP:   /* its confirm sound: volume 0 */
        if (lang_armed && c->r[31] == 0x80099E08u) {
            mem_w32(c->r[29] + 0x14, 0); mem_w32(c->r[29] + 0x18, 0);
            lang_armed = 0;
        }
        break;
    case HOOK_MUSIC: {
        /* PAL fix for the music restart deadline (see config/hooks.txt) */
        static uint32_t seen;
        uint32_t deadline = mem_r32(0x80042234u), now = mem_r32(0x8004A60Cu);
        if (deadline != seen) {
            int32_t left = (int32_t)(deadline - now);
            if (left > 0) { deadline = now + (uint32_t)(left * 5 / 6); mem_w32(0x80042234u, deadline); }
            seen = deadline;
        }
        break;
    }
    case HOOK_NOCULL:
        if (g_double_sided) gte_nocull_next();
        break;
    case HOOK_LOOK: {
        int d = take(&pend_pitch);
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

void rc_hook_exit(Cpu *c, int id) {
    if (id == HOOK_LANGPAD && lang_armed && c->r[31] == 0x80099D1Cu) {
        c->r[19] = (uint32_t)g_language;   /* the line chosen */
        c->r[2] = 0x40;                    /* cross */
    }
    if (id == HOOK_HUD || id == HOOK_HUDMSG) wshud_end();
}
