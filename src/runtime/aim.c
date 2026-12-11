/* Direct aim: mouse movement and the right stick turn the AC and tilt the view
 * by writing the game's own heading and look angle, from hooks on the player
 * update and look routines (config/hooks.txt). They only run in missions, so
 * outside them the mouse and stick do nothing (the stick falls back to buttons).
 *
 * Units: heading is 4096 per full turn (+ = left); look angle is -300h (up)
 * to +300h (down). The game updates every 2-3 video frames; movement collected
 * in between is applied at the next update. */
#include "hw.h"
#include "recomp_hooks.h"

static float pend_yaw, pend_pitch;   /* collected, not yet applied (game units) */
static int idle_frames = 1000;       /* video frames since a hook last ran */

float g_mouse_sens = 1.0f;           /* game units per mouse count, times 0.5 */
int g_mouse_invert;

/* Is the player in control (the game's turn routine ran recently)? */
int aim_active(void) { return idle_frames < 10; }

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
    if (!aim_active()) { pend_yaw = pend_pitch = 0; return; }
    /* don't let a long hitch store up a huge turn */
    if (pend_yaw > 2048) pend_yaw = 2048;
    if (pend_yaw < -2048) pend_yaw = -2048;
    if (pend_pitch > 1536) pend_pitch = 1536;
    if (pend_pitch < -1536) pend_pitch = -1536;
}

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
        if (mem_r16(obj + 0x36) != 1) break;
        idle_frames = 0;
        int d = take(&pend_yaw);
        if (d) {
            mem_w16(obj + 0x12, mem_r16(obj + 0x12) + (uint32_t)d);
        }
        break;
    }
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
