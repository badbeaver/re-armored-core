/* Runtime hooks: every name a disc's config/<disc>/hooks.txt may use, numbered the same for
 * every disc (tools/recomp/recomp.py reads this file). rc_hook() in aim.c handles them. Add
 * new names at the end; a disc that lacks a routine simply has no line for it. */
#pragma once
#define HOOK_PLAYER 0
#define HOOK_DAMAGE 1
#define HOOK_LOOK 2
#define HOOK_LOD 3
#define HOOK_NOCULL 4
#define HOOK_TILEBOX 5
#define HOOK_MUSIC 6
#define HOOK_INTRO 7
#define HOOK_LANGMENU 8
#define HOOK_LANGPAD 9
#define HOOK_LANGMASK 10
#define HOOK_LANGBEEP 11
#define HOOK_HUD 12
#define HOOK_HUDMSG 13
#define HOOK_PACKETS 14
#define HOOK_MARKER 15
#define HOOK_MARKDOT 16
#define HOOK_MAP 17
#define HOOK_MAPDRAW 18
#define HOOK_FLARE 19
#define HOOK_DRAWDIST 20
#define HOOK_HUDMID 21
#define HOOK_DRAWPRIM 22
#define HOOK_REPLAY 23
#define HOOK_REPTICK 24
#define HOOK_PIECES 25
#define HOOK_PIECE 26
#define HOOK_PIECELIST 27
