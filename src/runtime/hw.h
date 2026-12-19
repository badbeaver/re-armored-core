/* Internal interfaces between the runtime's hardware modules. */
#pragma once
#include "recomp.h"
#include <stdio.h>
#include <stdlib.h>

/* Timing. c->cycles counts executed instructions; hardware runs on the
 * 33.8688 MHz system clock, approximated as CPI system cycles per instruction. */
#define CPI 2
#define SYSCLK 33868800u
/* The video standard of the disc's console (game.h `pal`), set by runtime_select_game:
 * PAL 50 frames of 314 lines, NTSC 60 of 263 (rounded, as the runtime always has). */
extern uint32_t g_video_fps, g_video_lines;
#define CYCLES_PER_FRAME (SYSCLK / g_video_fps)           /* system clock */
#define CYCLES_PER_LINE (CYCLES_PER_FRAME / g_video_lines)

extern Cpu *g_cpu;
uint64_t sys_now(void);                 /* current time in system clock cycles */

/* Scheduler: one pending time per event source. */
enum { EV_VBLANK, EV_TIMER0, EV_TIMER1, EV_TIMER2, EV_CDROM, EV_DMA, EV_SIO, EV_COUNT };
void sched_set(int ev, uint64_t when_sys);   /* absolute time, system clock */
void sched_clear(int ev);
void sched_update(void);                     /* recompute g_cpu->next_event */

/* Interrupt controller. */
enum {
    IRQ_VBLANK = 0, IRQ_GPU = 1, IRQ_CDROM = 2, IRQ_DMA = 3,
    IRQ_TIMER0 = 4, IRQ_TIMER1 = 5, IRQ_TIMER2 = 6, IRQ_PAD = 7, IRQ_SPU = 9,
};
void irq_raise(int bit);

/* Controller port (sio.c). */
uint32_t sio_read(uint32_t addr);
void sio_write(uint32_t addr, uint32_t v);
void sio_event(void);
uint32_t irq_read(uint32_t addr);
void irq_write(uint32_t addr, uint32_t v);
int irq_pending(void);

/* Timers (root counters). */
uint32_t timer_read(uint32_t addr);
void timer_write(uint32_t addr, uint32_t v);
void timer_event(int n);
void timers_vblank(void);

/* BIOS (high-level emulation). */
void bios_init(void);
void bios_call(Cpu *c, uint32_t table);
void bios_syscall(Cpu *c);
void bios_take_irq(Cpu *c);
void bios_vblank(void);
void bios_post_event(uint32_t cls, uint32_t spec, int delay_frames);
/* memory cards (memcard.c) */
void memcard_init(const char *dir, const char *import_dir);
void memcard_slot2(int which);   /* 0: the game's own card, 1, 2: the earlier game's */
int memcard_slot2_now(void);
void memcard_info(uint32_t port);
int memcard_sector(uint32_t port, uint32_t sector, uint32_t buf, int write);
int32_t memcard_open(const char *path, uint32_t mode);
int32_t memcard_rw(uint32_t fd, uint32_t buf, uint32_t len, int write);
int32_t memcard_lseek(uint32_t fd, int32_t off, uint32_t whence);
int32_t memcard_close(uint32_t fd);
uint32_t memcard_firstfile(const char *path, uint32_t dirent);
uint32_t memcard_nextfile(uint32_t dirent);
int memcard_erase(const char *path);
int memcard_rename(const char *from, const char *to);
int memcard_format(const char *path);
void mdec_data_in(uint32_t w);
uint32_t mdec_data_out(void);
uint32_t mdec_out_available(void);
int mdec_busy(void);
uint32_t mdec_read(uint32_t addr);
void mdec_write(uint32_t addr, uint32_t v);
void dma_mdec_output_ready(void);
int bios_fake_call(Cpu *c, uint32_t addr);

/* DMA. */
uint32_t dma_read(uint32_t addr);
void dma_write(uint32_t addr, uint32_t v);
void dma_event(void);

/* GPU. */
void gpu_init(void);
uint32_t gpu_read(uint32_t addr);
void gpu_write(uint32_t addr, uint32_t v);
extern uint32_t g_gp0_tag;      /* tag of the word given to gpu_gp0 next (dma.c) */
void gpu_gp0(uint32_t v);
uint32_t gpu_gpuread(void);
void gpu_vblank(void);              /* present a frame */
int gpu_field(void);

/* CD-ROM drive. */
int cdrom_open(const char *cue_path);
#include "game.h"
#define GAME_EXE (GI->exe)                 /* the program on the disc (game.h) */
uint32_t cdrom_load_file(const char *name, uint8_t *buf, uint32_t max);
uint32_t cdrom_read(uint32_t addr);
void cdrom_write(uint32_t addr, uint32_t v);
void cdrom_event(void);
uint32_t cdrom_dma_word(void);

/* SPU. */
uint16_t spu_read16(uint32_t addr);
void spu_write16(uint32_t addr, uint16_t v);
void spu_dma_write(uint32_t w);
uint32_t spu_dma_read(void);
void spu_catch_up(void);
void spu_flush(void);
/* The player's volumes (Sound tab), 0-100 each. Movies follow VOL_ALL only. */
enum { VOL_ALL, VOL_MUSIC, VOL_VOICES, VOL_EFFECTS, N_VOLUMES };
extern int g_volume[N_VOLUMES];
void spu_xa_push(const int16_t *lr, int frames, int rate, int kind);   /* kind: which volume */
void spu_xa_reset(void);
void host_audio_push(const int16_t *stereo, int frames);
void host_audio_close(void);

/* GTE. */
void gte_reset(Cpu *c);

/* Overlays. */
void overlay_ram_written(uint32_t addr, uint32_t len);

/* Diagnostics (diag.c). */
extern int g_headless, g_stall_frames;
void diag_bios(uint32_t table, uint32_t n, uint32_t ra);
void diag_call(uint32_t addr, uint32_t ra);
void diag_report(const char *reason, int frame);
void diag_frame(const uint32_t *rgba, int n_pixels, int frame, int quiet_from);
void diag_tick(int frame);
void diag_pause(int paused);
void diag_start_watchdog(void);
void host_save_shot_now(void);

/* Input (input.c). */
void input_init(const char *ini_path);
void input_set_graphics(const char *kv);
uint16_t input_buttons(void);
void input_gamepad_added(uint32_t id);
void input_gamepad_removed(uint32_t id);
extern int g_pause_unfocused;
extern int g_hide_logo_shadow;
extern int g_discord;          /* show "Playing Armored Core" in Discord (discord.c) */
void discord_vblank(void);
extern int g_invincible, g_freeze_enemies;   /* debug settings (aim.c) */
extern int g_render_scale, g_linear_filter, g_widescreen, g_fullscreen;
extern int g_map;                /* the area map is open (aim.c); 2: and being drawn */
void ws_update(void);            /* host.c: which widescreen applies now */
extern unsigned g_gpu_cmds;      /* gpu.c: GP0 commands that draw, so far */
extern int g_ws_now;
extern int g_gpu_renderer;     /* 1: draw the hi-res picture on the graphics card (glr.c) */
extern int g_language;         /* language menu answer: 0-4 (english french german italian spanish), -1: ask */
int language_from_name(const char *name);   /* -1: ask */
extern int g_skip_intros;      /* boot straight to the title screen (after the language menu) */
extern int g_antialias;        /* MSAA samples for the graphics card's picture (0: off) */
extern int g_gl_frame;         /* set by gpu_vblank: this frame is in the graphics card's copy */
void host_video_init(void);    /* open the window (hidden when headless) and OpenGL */
void host_error(const char *text);  /* tell the player why the program stops */
extern int g_full_detail;     /* detailed models at any distance */
extern int g_subpixel;
extern int g_perspective;       /* option: textures with correct perspective (needs the exact positions) */
extern int g_double_sided;    /* distant models drawn two-sided */
void gte_machine_next(void);  /* the next NCLIP is for a polygon of an AC, MT or prop */
void gte_nocull_next(void);   /* the next NCLIP reports front-facing unless degenerate (distant models) */
void gte_far_object(int far); /* the model being drawn is a distant one */
/* sub-pixel vertex positions for the hi-res renderer */
/* Exact (16.16) screen position the GTE computed for a screen-coordinate word and its tag (recomp.h),
 * 0 if not known. */
int gte_precise_xy(uint32_t word, uint32_t tag, int32_t *x, int32_t *y);
int gpu_display_width(void);
extern uint32_t g_pkt_addr;          /* dma.c: the GPU linked-list packet being sent */
/* wshud.c: the cockpit HUD keeps its proportions in widescreen */
void wshud_begin(uint32_t alloc_ptr);
void wshud_end(void);
void wshud_centre(void);
void wshud_prim(uint32_t pkt);
void wshud_vblank(void);
int wshud_recent(void);
int wshud_anchor(uint32_t pkt, int *anchor);   /* pkt 0: not from a list */
/* marker.c: lock markers stay on their target */
void marker_begin(Cpu *c, uint32_t key, uint32_t vec, int smoothed, uint32_t alloc);
void marker_end(Cpu *c, uint32_t alloc);
void marker_vblank(void);
int marker_at(uint32_t pkt, int *mx, int *my, float *x, float *y, float *dx, float *dy, int *narrow);
void gte_precise_frame(void);
/* Frame interpolation (interp.c): the identity of the projected vertex behind a
 * screen-coordinate word (0: unknown), and the start of a drawing list. */

extern int g_interp;            /* option: smooth motion (interp.c) */
extern int g_interp_on;         /* in effect this video frame */
extern int g_track;             /* objects' matrices are followed (smooth motion, or borders on scenery) */
void interp_draw_area(int y);
/* a new instance (see gte.c): its matrix (16 bits: 4096 = 1), translation, the projection,
 * and its first vertex: where it came from and its coordinates */
void interp_instance(uint32_t inst, const int r[9], const int32_t t[3], int h, int32_t ofx, int32_t ofy, float xscale,
                     uint32_t src, const int32_t v[3]);
float interp_depth(uint32_t tag, int32_t x, int32_t y);   /* fixed scenery: depth in world units; 0: not known to be */
void join_draw_area(int y);     /* the drawing area moved: maybe a new picture */
int interp_position(uint32_t word, uint32_t tag, int big, int32_t *x, int32_t *y);   /* exact (16.16), joined with neighbours */
uint32_t interp_projected(uint32_t word, uint32_t key, uint32_t inst, int32_t x, int32_t y, int32_t unit);   /* from the GTE, 16.16; returns its tag */
void interp_mark_machine(uint32_t tag);   /* this vertex belongs to an AC, MT or prop, not to terrain */
int interp_machine(uint32_t tag);
int32_t interp_unit(uint32_t tag);   /* size of one model unit there: proportional to 1 / depth; 0: unknown */
int interp_exact(uint32_t word, uint32_t tag, int32_t *x, int32_t *y);   /* 1: this word is that projection */
int interp_vertex(uint32_t word, uint32_t tag, int scale, float *dx, float *dy);   /* 1: matched */
int interp_known(int32_t x, int32_t y, float *dx, float *dy);   /* offset already given to this position */
void interp_known_set(int32_t x, int32_t y, float dx, float dy);
void interp_vblank(int usable, int shown_y);
void gpu_set_scale(int scale);
int gpu_scale(void);
void host_toggle_fullscreen(void);
void input_mouse_buttons(uint32_t sdl_mask);
void input_mouse_wheel(int dir);       /* +1 up, -1 down */
int input_menu_mode(void);             /* outside missions: menu keys and mouse */

/* Direct aim (aim.c). */
int aim_active(void);
int aim_in_mission(void);
int aim_pad_swapped(void);   /* triangle and circle trade places in the game's button layout */
int hplus_level(void);            /* Human Plus 0..3 (aim.c) */
void hplus_set_level(int level);
void aim_mouse(float dx, float dy);
void aim_vblank(void);

/* Host. */
int host_poll(void);                /* returns nonzero when the user closed the window */

extern int g_trace;                 /* --trace: log hardware access */
#define TRACE(...) do { if (g_trace) fprintf(stderr, __VA_ARGS__); } while (0)
