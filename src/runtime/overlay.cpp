/* In-game settings overlay (Dear ImGui). F1, or Start + Select on a gamepad,
 * opens it; the game is paused while it is open. Every change is written to
 * acrecomp.ini at once (comments are kept) and takes effect immediately. */
#include "glr.h"
#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_opengl3.h>
#include <initializer_list>
#include <stdio.h>
#include <string.h>

extern "C" {
int hplus_level(void);
void hplus_set_level(int level);
int game_has_language_menu(void);
const char *game_title(void);
int game_can_import(void);
void memcard_slot2(int which);
int memcard_slot2_now(void);
int game_has_logo_copy(void);
int game_screen_lines(void);
extern int g_render_scale, g_linear_filter, g_widescreen, g_fullscreen, g_hide_logo_shadow, g_pause_unfocused, g_gpu_renderer, g_antialias, g_skip_intros, g_interp;
void host_reshow(void);
void gpu_set_scale(int scale);
int gpu_scale(void);
void host_toggle_fullscreen(void);
const char *input_button_name(int i);
int input_button_count(void);
const char *input_ini_path(void);
void input_reload(void);
int input_ini_set(const char *section, const char *key, const char *value);
const char *input_ini_get(const char *section, const char *key, const char *def);
int input_ini_keys_for(const char *section, const char *button, char (*keys_out)[48], int max);
}


static SDL_Window *ov_win;
static int select_tab = -1;   /* tests: open on this tab */
static bool ov_ready, ov_open, ov_quit;

/* Waiting for a key / gamepad control to bind to a PS1 button. */
static enum { LISTEN_NONE, LISTEN_KEY, LISTEN_PAD } listen_kind;
static int listen_btn;
static bool listen_menu;   /* the key goes to [menu_keys] */

/* Buttons in a friendlier order than the pad's bit order, with what they do in this game. */
static const struct { const char *name, *label; } BUTTONS[] = {
    {"up", "Up (forward)"}, {"down", "Down (back)"}, {"left", "Left (turn left)"}, {"right", "Right (turn right)"},
    {"l1", "L1 (strafe left)"}, {"r1", "R1 (strafe right)"}, {"l2", "L2 (look up)"}, {"r2", "R2 (look down)"},
    {"cross", "Cross (boost)"}, {"square", "Square (right weapon)"}, {"triangle", "Triangle (left weapon)"},
    {"circle", "Circle (switch weapon)"}, {"start", "Start"}, {"select", "Select"},
};
static const int NB = sizeof BUTTONS / sizeof BUTTONS[0];

extern "C" void overlay_init(SDL_Window *win, void *gl_context) {
    if (ov_ready) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::StyleColorsDark();
    ov_win = win;
    ImGui_ImplSDL3_InitForOpenGL(win, gl_context);
    ImGui_ImplOpenGL3_Init("#version 330 core");
    ov_ready = true;
}

extern "C" int overlay_is_open(void) { return ov_open; }
extern "C" void overlay_select_tab(int tab) { select_tab = tab; }
extern "C" int overlay_quit_requested(void) { return ov_quit; }
extern "C" void overlay_set_open(int on) { ov_open = on != 0; listen_kind = LISTEN_NONE; }

static void set_and_reload(const char *section, const char *key, const char *value) {
    input_ini_set(section, key, value);
    input_reload();
}

/* ---- CRT presets ---- */
static const char *const CRT_MASKS[] = {"none", "grille", "slot", "shadow"};
struct CrtLook { int mask; float scanlines, strength, glow, curve, soft; };
static const struct { const char *name, *help; CrtLook v; } CRT_PRESETS[] = {
    {"CRT-Royale style", "The default, close to RetroArch's crt-royale.", {2, 1.0f, 0.7f, 0.2f, 0.0f, 0.8f}},
    {"Trinitron", "A good flat TV: fine vertical stripes, clear lines.", {1, 0.85f, 0.7f, 0.15f, 0.0f, 0.7f}},
    {"Living room TV", "An older TV: curved glass, soft, more glow.", {2, 0.8f, 0.8f, 0.45f, 0.5f, 1.0f}},
    {"PC monitor", "Sharp, almost no lines, a fine dot pattern.", {3, 0.25f, 0.8f, 0.1f, 0.15f, 0.2f}},
    {"Light touch", "Visible lines, but little pattern and glow.", {2, 0.7f, 0.25f, 0.1f, 0.0f, 0.6f}},
    {"Beaver's CRT Preset", "Sharp, with soft lines and a faint stripe pattern.", {1, 0.6f, 0.2f, 0.1f, 0.0f, 0.2f}},
};
enum { CRT_OFF = -1, CRT_BEAVER = 5 };
static const int N_CRT = (int)(sizeof CRT_PRESETS / sizeof CRT_PRESETS[0]);

static CrtLook crt_now(void) { return {g_crt_mask, g_crt_scanlines, g_crt_mask_strength, g_crt_glow, g_crt_curve, g_crt_soft}; }

static int crt_preset_of(const CrtLook &a) {   /* -1: the player's own values */
    auto eq = [](float x, float y) { return x - y < 0.004f && y - x < 0.004f; };
    for (int i = 0; i < N_CRT; i++) {
        const CrtLook &b = CRT_PRESETS[i].v;
        if (a.mask == b.mask && eq(a.scanlines, b.scanlines) && eq(a.strength, b.strength) && eq(a.glow, b.glow) &&
            eq(a.curve, b.curve) && eq(a.soft, b.soft)) return i;
    }
    return -1;
}

static void crt_apply(const CrtLook &v) {
    const struct { const char *key; float x; } f[] = {{"crt_scanlines", v.scanlines}, {"crt_mask_strength", v.strength},
        {"crt_glow", v.glow}, {"crt_curve", v.curve}, {"crt_softness", v.soft}};
    input_ini_set("graphics", "crt_mask", CRT_MASKS[v.mask]);
    for (const auto &e : f) {
        char s[32];
        snprintf(s, sizeof s, "%.2f", e.x);
        input_ini_set("graphics", e.key, s);
    }
    input_ini_set("graphics", "crt_detail", NULL);
    input_reload();
}

static void crt_keep_own(const CrtLook &v) {
    char s[96];
    snprintf(s, sizeof s, "%d %.2f %.2f %.2f %.2f %.2f", v.mask, v.scanlines, v.strength, v.glow, v.curve, v.soft);
    input_ini_set("graphics", "crt_own", s);
    input_ini_set("graphics", "crt_custom", NULL);
}

/* The list of presets. The player's own values are kept (crt_own) when a preset
 * replaces them, and can be picked again (crt_custom: the older form, with "detail", the
 * reverse of softness, last). */
static void crt_presets(void) {
    CrtLook now = crt_now(), own = {};
    int cur = crt_preset_of(now);
    const char *kept = input_ini_get("graphics", "crt_own", "");
    bool older = !*kept;
    if (older) kept = input_ini_get("graphics", "crt_custom", "");
    bool have_own = sscanf(kept, "%d %f %f %f %f %f", &own.mask, &own.scanlines,
                           &own.strength, &own.glow, &own.curve, &own.soft) == 6 && own.mask >= 0 && own.mask <= 3;
    if (older) own.soft = 1 - own.soft;
    if (!ImGui::BeginCombo("Preset", cur < 0 ? "My own" : CRT_PRESETS[cur].name)) return;
    for (int i = 0; i < N_CRT; i++) {
        if (ImGui::Selectable(CRT_PRESETS[i].name, i == cur) && i != cur) {
            if (cur < 0) crt_keep_own(now);
            crt_apply(CRT_PRESETS[i].v);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", CRT_PRESETS[i].help);
    }
    if (cur < 0) ImGui::Selectable("My own", true);
    else if (have_own) {
        if (ImGui::Selectable("My own", false)) crt_apply(own);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Your last own settings.");
    }
    ImGui::EndCombo();
}

/* Events while open. Returns 1 when the overlay used the event. */
extern "C" int overlay_event(const SDL_Event *e) {
    if (!ov_ready || !ov_open) return 0;
    if (listen_kind == LISTEN_KEY && e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {
        if (e->key.scancode != SDL_SCANCODE_ESCAPE) {
            const char *name = SDL_GetScancodeName(e->key.scancode);
            if (name && *name) set_and_reload(listen_menu ? "menu_keys" : "keyboard", name, BUTTONS[listen_btn].name);
        }
        listen_kind = LISTEN_NONE;
        return 1;
    }
    if (listen_kind == LISTEN_PAD) {
        const char *ctl = nullptr;
        char axis[48];
        if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)
            ctl = SDL_GetGamepadStringForButton((SDL_GamepadButton)e->gbutton.button);
        else if (e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && (e->gaxis.value > 24000 || e->gaxis.value < -24000)) {
            SDL_GamepadAxis ax = (SDL_GamepadAxis)e->gaxis.axis;
            const char *an = SDL_GetGamepadStringForAxis(ax);
            if (ax == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || ax == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) ctl = an;
            else if (an) { snprintf(axis, sizeof axis, "%s%c", an, e->gaxis.value < 0 ? '-' : '+'); ctl = axis; }
        } else if (e->type == SDL_EVENT_KEY_DOWN && e->key.scancode == SDL_SCANCODE_ESCAPE) {
            listen_kind = LISTEN_NONE;
            return 1;
        }
        if (ctl) {
            set_and_reload("gamepad", ctl, BUTTONS[listen_btn].name);
            listen_kind = LISTEN_NONE;
            return 1;
        }
        if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e->type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
            e->type == SDL_EVENT_GAMEPAD_AXIS_MOTION) return 1;
    }
    ImGui_ImplSDL3_ProcessEvent(e);
    return 1;
}

static bool ini_bool(const char *sec, const char *key, bool def) {
    const char *v = input_ini_get(sec, key, def ? "true" : "false");
    return !SDL_strcasecmp(v, "true") || !strcmp(v, "1") || !SDL_strcasecmp(v, "yes");
}

static void checkbox(const char *label, const char *sec, const char *key, bool def, const char *help) {
    bool v = ini_bool(sec, key, def);
    if (ImGui::Checkbox(label, &v)) set_and_reload(sec, key, v ? "true" : "false");
    if (help && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", help);
}

/* A setting for something only some discs have: greyed out, with why, on the others. */
static void only_on(bool has, const char *why_not, void (*draw)(const char *help), const char *help) {
    ImGui::BeginDisabled(!has);
    draw(has ? help : why_not);
    ImGui::EndDisabled();
}

static void slider(const char *label, const char *sec, const char *key, float def, float lo, float hi, const char *fmt) {
    char d[32];
    snprintf(d, sizeof d, "%g", def);
    float v = (float)SDL_atof(input_ini_get(sec, key, d));
    if (ImGui::SliderFloat(label, &v, lo, hi, fmt)) {
        char out[32];
        snprintf(out, sizeof out, "%.2f", v);
        set_and_reload(sec, key, out);
    }
}

/* At 1x and with the software renderer nothing of the graphics card's copy is shown: put the
 * last plain picture behind the menu. */
static void change_scale(int scale) {
    gpu_set_scale(scale);
    if (!g_gpu_renderer || gpu_scale() <= 1) host_reshow();
}

/* ---- graphics presets ---- */
/* The settings a preset sets, with their defaults. Not who draws the picture or fullscreen:
 * those depend on the PC. The CRT shader is kept apart (crt). */
static const struct { const char *sec, *key, *def; } GFX_KEYS[] = {
    {"graphics", "resolution_scale", "3"}, {"graphics", "antialias", "4x"}, {"graphics", "filter", "linear"},
    {"graphics", "widescreen", "false"}, {"graphics", "full_detail", "true"}, {"graphics", "subpixel", "true"},
    {"graphics", "perspective", "true"}, {"graphics", "smooth_motion", "true"}, {"graphics", "double_sided", "true"},
    {"graphics", "model_depth", "true"}, {"graphics", "smooth_textures", "false"}, {"graphics", "smooth_menus", "false"},
    {"graphics", "smooth_text", "false"}, {"options", "hide_logo_shadow", "false"},
};
static const int N_GFX_KEYS = (int)(sizeof GFX_KEYS / sizeof GFX_KEYS[0]);

/* The values in GFX_KEYS' order, and the CRT preset used (CRT_OFF: no shader). */
static const struct { const char *name, *help, *v[N_GFX_KEYS]; int crt; } GFX_PRESETS[] = {
    {"Original PS1", "The picture as the PlayStation drew it: 320 pixels wide, 4:3,\nwithout any of the improvements.",
     {"1", "off", "nearest", "false", "false", "false", "false", "false", "false", "false", "false", "false", "false", "false"}, CRT_OFF},
    {"Standard", "What the game starts with the first time.",
     {"3", "4x", "linear", "false", "true", "true", "true", "true", "true", "true", "false", "false", "false", "false"}, CRT_OFF},
    {"Beaver's preset", "8x resolution, widescreen, smooth motion and\nthe CRT shader with Beaver's CRT Preset.",
     {"8", "off", "nearest", "true", "true", "true", "true", "true", "true", "true", "false", "false", "false", "true"}, CRT_BEAVER},
};
static const int N_GFX = (int)(sizeof GFX_PRESETS / sizeof GFX_PRESETS[0]);

static const char *gfx_value(int k) {   /* as it is now; yes/no settings always "true" or "false" */
    const char *d = GFX_KEYS[k].def;
    if (!strcmp(d, "true") || !strcmp(d, "false")) return ini_bool(GFX_KEYS[k].sec, GFX_KEYS[k].key, d[0] == 't') ? "true" : "false";
    return input_ini_get(GFX_KEYS[k].sec, GFX_KEYS[k].key, d);
}

static int gfx_preset_now(void) {       /* -1: the player's own mix */
    int crt = g_crt ? crt_preset_of(crt_now()) : CRT_OFF;
    for (int i = 0; i < N_GFX; i++) {
        if ((g_crt != 0) != (GFX_PRESETS[i].crt != CRT_OFF) || crt != GFX_PRESETS[i].crt) continue;
        int k = 0;
        while (k < N_GFX_KEYS && !SDL_strcasecmp(gfx_value(k), GFX_PRESETS[i].v[k])) k++;
        if (k == N_GFX_KEYS) return i;
    }
    return -1;
}

static void gfx_apply(const char *const *v, const CrtLook *crt) {
    for (int k = 0; k < N_GFX_KEYS; k++) input_ini_set(GFX_KEYS[k].sec, GFX_KEYS[k].key, v[k]);
    input_ini_set("graphics", "crt", crt ? "true" : "false");
    if (crt) {                          /* else its sliders stay as they are */
        CrtLook now = crt_now();
        if (crt_preset_of(now) < 0) crt_keep_own(now);
        crt_apply(*crt);
    }
    input_reload();
    change_scale(g_render_scale);
}

/* As with the CRT shader's presets, the player's own mix is kept when a preset replaces it
 * (graphics_own: the values of GFX_KEYS, then the CRT shader on/off and its look). */
static void gfx_keep_own(void) {
    char s[256] = "";
    for (int k = 0; k < N_GFX_KEYS; k++) { SDL_strlcat(s, gfx_value(k), sizeof s); SDL_strlcat(s, " ", sizeof s); }
    CrtLook c = crt_now();
    size_t n = strlen(s);
    snprintf(s + n, sizeof s - n, "%d %d %.2f %.2f %.2f %.2f %.2f", g_crt != 0, c.mask, c.scanlines, c.strength, c.glow, c.curve, c.soft);
    input_ini_set("graphics", "graphics_own", s);
}

static bool gfx_own(bool apply) {       /* false: none kept */
    char s[256], *rest = nullptr;
    const char *v[N_GFX_KEYS];
    CrtLook c = {};
    int on = 0;
    SDL_strlcpy(s, input_ini_get("graphics", "graphics_own", ""), sizeof s);
    for (int k = 0; k < N_GFX_KEYS; k++)
        if (!(v[k] = SDL_strtok_r(k ? nullptr : s, " ", &rest))) return false;
    if (!rest || sscanf(rest, "%d %d %f %f %f %f %f", &on, &c.mask, &c.scanlines, &c.strength, &c.glow, &c.curve, &c.soft) != 7 ||
        c.mask < 0 || c.mask > 3) return false;
    if (apply) gfx_apply(v, on ? &c : nullptr);
    return true;
}

static void gfx_pick(int i) {
    if (gfx_preset_now() < 0) gfx_keep_own();
    gfx_apply(GFX_PRESETS[i].v, GFX_PRESETS[i].crt == CRT_OFF ? nullptr : &CRT_PRESETS[GFX_PRESETS[i].crt].v);
}

static void gfx_presets(void) {
    int cur = gfx_preset_now();
    bool open = ImGui::BeginCombo("Preset", cur < 0 ? "My own" : GFX_PRESETS[cur].name);
    if (!open) {
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Changes the settings below and the CRT tab at once.\nYour own settings are kept and can be picked again.");
        return;
    }
    for (int i = 0; i < N_GFX; i++) {
        if (ImGui::Selectable(GFX_PRESETS[i].name, i == cur) && i != cur) gfx_pick(i);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", GFX_PRESETS[i].help);
    }
    if (cur < 0) ImGui::Selectable("My own", true);
    else if (gfx_own(false)) {
        if (ImGui::Selectable("My own", false)) gfx_own(true);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Your last own settings.");
    }
    ImGui::EndCombo();
}

static void tab_graphics(void) {
    gfx_presets();
    ImGui::Separator();
    int scale = gpu_scale();
    ImGui::TextWrapped("Internal resolution: the 3D is drawn at this multiple of 320x%d. Higher is sharper%s.",
                       game_screen_lines(), g_gpu_renderer ? "" : " and uses more CPU");
    if (ImGui::SliderInt("Resolution scale", &scale, 1, 8, "%dx")) {
        char v[8];
        snprintf(v, sizeof v, "%d", scale);
        set_and_reload("graphics", "resolution_scale", v);
        change_scale(scale);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(%dx%d)", 320 * scale, game_screen_lines() * scale);
    int renderer = g_gpu_renderer ? 0 : 1;
    const char *renderers[] = {"Graphics card (OpenGL)", "Software (CPU)"};
    if (ImGui::Combo("Renderer", &renderer, renderers, 2)) {
        set_and_reload("graphics", "renderer", renderer ? "software" : "gpu");
        change_scale(g_render_scale);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Who draws the sharper picture. Both give the same result;\nthe graphics card is much faster at high scales.");
    if (g_gpu_renderer) {
        static const int aa_values[] = {0, 2, 4, 8};
        const char *aa_names[] = {"Off", "2x MSAA", "4x MSAA", "8x MSAA"};
        int aa = 0;
        for (int i = 0; i < 4; i++) if (g_antialias >= aa_values[i]) aa = i;
        if (ImGui::Combo("Anti-aliasing", &aa, aa_names, 4)) {
            const char *v[] = {"off", "2x", "4x", "8x"};
            set_and_reload("graphics", "antialias", v[aa]);
            gpu_set_scale(g_render_scale);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Smooths the jagged edges of 3D polygons.\nAt high resolution scales the graphics card may\nuse fewer samples (memory).");
    }
    int filter = g_linear_filter ? 0 : 1;
    const char *filters[] = {"Smooth (linear)", "Sharp (nearest)"};
    if (ImGui::Combo("Scaling filter", &filter, filters, 2)) set_and_reload("graphics", "filter", filter ? "nearest" : "linear");
    checkbox("Widescreen (16:9 hack)", "graphics", "widescreen", false,
             "Missions show more of the scene at the sides. Above 1x the\nHUD keeps its proportions (at 1x it is stretched). The garage\nand menus get a wider background (GPU renderer, above 1x).");
    checkbox("Detailed models at any distance", "graphics", "full_detail", true,
             "The original swaps distant objects (such as enemy ACs)\nfor cut-down models and leaves out objects past each\nmission's draw distance (trees, crates, buildings);\nthis keeps them all, detailed.");
    checkbox("Sub-pixel precision", "graphics", "subpixel", true,
             "Above 1x, polygons use the exact positions the game\ncomputed instead of whole pixels: less wobble, and\nfar-away models no longer lose tiny triangles.");
    checkbox("Perspective-correct textures", "graphics", "perspective", true,
             "Above 1x, lines on floors and walls stay straight\ninstead of bending as on the PS1.\nNeeds sub-pixel precision.");
    if (g_gpu_renderer)
        checkbox("Smooth motion", "graphics", "smooth_motion", true,
                 "The game draws a new picture every 2-3 video frames.\nIn between, the 3D is shown part of the way to where\nit moves next, so motion looks smoother (missions,\nabove 1x). The picture is up to one game frame later.\nLock markers also stay right on their target instead of\ntrailing behind it.");
    checkbox("Two-sided models", "graphics", "double_sided", true,
             "Draws the back of thin one-sided parts of distant\nmodels too, so far-away ACs don't show flickering\nholes as they turn.");
    if (g_gpu_renderer) {
        checkbox("Smooth textures in missions", "graphics", "smooth_textures", false,
                 "Above 1x, blends the textures' pixels instead of\nshowing them as squares. Softer than the PS1.");
        checkbox("Smooth menu pictures", "graphics", "smooth_menus", false,
                 "Above 1x, enlarges the title picture, menu backgrounds,\nicons and the garage smoothly.");
        checkbox("Smooth text and cockpit display", "graphics", "smooth_text", false,
                 "Above 1x, letters, numbers and the radar get smooth,\nstill sharp outlines instead of square steps.");
    }
    if (g_gpu_renderer)
        checkbox("Keep machine parts in order", "graphics", "model_depth", true,
                 "Above 1x. The original sorts parts only roughly, so\nsome (like the boosters on your AC's back) blinked out\nbehind others at certain angles.");
    bool fs = g_fullscreen != 0;
    if (ImGui::Checkbox("Fullscreen (F11, Alt+Enter)", &fs)) {
        host_toggle_fullscreen();
        input_ini_set("graphics", "fullscreen", g_fullscreen ? "true" : "false");
    }
    only_on(game_has_logo_copy(), "Only the European disc draws this copy;\nthis disc shows the logo once.",
            [](const char *help) { checkbox("Hide the Raven's Nest logo's offset copy", "options", "hide_logo_shadow", false, help); },
            "The original game draws an offset copy behind the logo\nshown when entering the garage.");
}

static void tab_crt(void) {
    checkbox("CRT Shader", "graphics", "crt", false,
             "Makes the picture look like an old TV's: scanlines,\ncoloured phosphor stripes and glow.\nBest in fullscreen. Replaces the scaling filter.");
    ImGui::BeginDisabled(!g_crt);
    crt_presets();
    slider("Scanlines", "graphics", "crt_scanlines", 1.0f, 0, 1, "%.2f");
    const char *mask_names[] = {"None", "Aperture grille (Trinitron)", "Slot mask (most TVs)", "Shadow mask (monitors)"};
    int mask = g_crt_mask;
    if (ImGui::Combo("Phosphor mask", &mask, mask_names, 4)) set_and_reload("graphics", "crt_mask", CRT_MASKS[mask]);
    if (g_crt_mask) slider("Mask strength", "graphics", "crt_mask_strength", 0.7f, 0, 1, "%.2f");
    slider("Glow", "graphics", "crt_glow", 0.2f, 0, 1, "%.2f");
    slider("Curved glass", "graphics", "crt_curve", 0, 0, 1, "%.2f");
    slider("Softness", "graphics", "crt_softness", g_crt_soft, 0, 1, "%.2f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("0: as sharp as without the CRT shader.\n1: as soft as a TV, which only has the PS1's own lines.\nWith everything at 0 the picture is unchanged.");
    ImGui::EndDisabled();
}

static void volume_slider(const char *label, const char *key, const char *help) {
    int v = SDL_atoi(input_ini_get("sound", key, "100"));
    if (ImGui::SliderInt(label, &v, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
        char s[8];
        snprintf(s, sizeof s, "%d", v);
        set_and_reload("sound", key, s);
    }
    if (help && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", help);
}

static void tab_sound(void) {
    ImGui::TextWrapped("These come on top of the game's own sound options. You will hear the change when you resume.");
    volume_slider("Overall volume", "volume", "Everything, movies included.");
    volume_slider("Music", "music", nullptr);
    volume_slider("Voices", "voices", "Radio messages, briefings and other speech.");
    volume_slider("Sound effects", "effects", nullptr);
    if (ImGui::Button("All to 100%")) {
        for (const char *key : {"volume", "music", "voices", "effects"}) input_ini_set("sound", key, "100");
        input_reload();
    }
}

static void tab_controls(void) {
    ImGui::TextWrapped("Click + and press a key or gamepad control to add it; click a binding to remove it. Esc cancels. "
                       "Outside missions (menus, garage, pause screen) the keyboard uses the \"Keys in menus\" column.");
    if (listen_kind != LISTEN_NONE)
        ImGui::TextColored(ImVec4(1, 0.8f, 0.2f, 1), "Press a %s for %s...", listen_kind == LISTEN_KEY ? "key" : "gamepad button or stick direction",
                           BUTTONS[listen_btn].label);
    if (!ImGui::BeginTable("binds", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp))
        return;
    ImGui::TableSetupColumn("PS1 button", ImGuiTableColumnFlags_WidthStretch, 1.2f);
    ImGui::TableSetupColumn("Keys in missions", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableSetupColumn("Keys in menus", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableSetupColumn("Gamepad", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableHeadersRow();
    for (int b = 0; b < NB; b++) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(BUTTONS[b].label);
        for (int col = 0; col < 3; col++) {
            ImGui::TableNextColumn();
            const char *sec = col == 0 ? "keyboard" : col == 1 ? "menu_keys" : "gamepad";
            char keys[16][48];
            int n = input_ini_keys_for(sec, BUTTONS[b].name, keys, 16);
            ImGui::PushID(b * 3 + col);
            for (int i = 0; i < n; i++) {
                ImGui::PushID(i);
                if (ImGui::SmallButton(keys[i])) set_and_reload(sec, keys[i], nullptr);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove %s", keys[i]);
                ImGui::PopID();
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("+")) { listen_kind = col < 2 ? LISTEN_KEY : LISTEN_PAD; listen_btn = b; listen_menu = col == 1; }
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
}

static void button_combo(const char *label, const char *key, const char *def) {
    const char *cur = input_ini_get("mouse", key, def);
    if (ImGui::BeginCombo(label, cur)) {
        if (ImGui::Selectable("none", !SDL_strcasecmp(cur, "none"))) set_and_reload("mouse", key, "none");
        for (int b = 0; b < NB; b++)
            if (ImGui::Selectable(BUTTONS[b].label, !SDL_strcasecmp(cur, BUTTONS[b].name))) set_and_reload("mouse", key, BUTTONS[b].name);
        ImGui::EndCombo();
    }
}

static void tab_mouse(void) {
    ImGui::TextWrapped("Click in the game window to capture the mouse; Esc releases it. Moving it turns and looks.");
    slider("Sensitivity", "mouse", "sensitivity", 1.0f, 0.1f, 5.0f, "%.2f");
    checkbox("Invert Y", "mouse", "invert_y", false, nullptr);
    ImGui::SeparatorText("Buttons");
    button_combo("Left button", "left", "square");
    button_combo("Right button", "right", "triangle");
    button_combo("Middle button", "middle", "circle");
    button_combo("Wheel", "wheel", "circle");
    button_combo("Back (X1)", "x1", "none");
    button_combo("Forward (X2)", "x2", "none");
    ImGui::SeparatorText("In menus (no need to capture the mouse)");
    button_combo("Left button##menu", "menu_left", "cross");
    button_combo("Right button##menu", "menu_right", "triangle");
    button_combo("Middle button##menu", "menu_middle", "none");
    checkbox("Wheel moves up and down", "mouse", "menu_wheel", true, nullptr);
}

static void tab_gamepad(void) {
    slider("Dead zone", "options", "deadzone", 0.25f, 0.05f, 0.6f, "%.2f");
    bool direct = SDL_strcasecmp(input_ini_get("options", "stick_aim", "direct"), "direct") == 0;
    if (ImGui::Checkbox("Right stick aims directly (smooth, like the mouse)", &direct))
        set_and_reload("options", "stick_aim", direct ? "direct" : "buttons");
    slider("Turn speed", "options", "stick_turn_speed", 20, 4, 60, "%.0f");
    slider("Look speed", "options", "stick_look_speed", 16, 4, 60, "%.0f");
    checkbox("Invert look", "options", "invert_look", false, nullptr);
    ImGui::TextDisabled("Stick and button bindings are on the Controls tab.");
}

static void tab_general(void) {
    checkbox("Pause when the window is in the background", "options", "pause_unfocused", true, nullptr);
    char playing[96];
    snprintf(playing, sizeof playing, "Show \"Playing %s\" in Discord", game_title());
    checkbox(playing, "options", "discord", true,
             "Tells the Discord app on this computer that you are playing,\nand whether you are in a mission. Nothing is sent anywhere else.");
    static const char *const lang_names[] = {"Ask at every start", "English", "Fran\xC3\xA7" "ais", "Deutsch", "Italiano", "Espa\xC3\xB1ol"};
    static const char *const lang_keys[] = {"ask", "english", "french", "german", "italian", "spanish"};
    const char *lang_now = input_ini_get("options", "language", "ask");
    int lang = 0;
    for (int i = 1; i < 6; i++) if (!SDL_strcasecmp(lang_now, lang_keys[i])) lang = i;
    static int lang_sel;
    lang_sel = lang;
    only_on(game_has_language_menu(), "Only the European disc has a language menu;\nthis disc is in English.",
            [](const char *help) {
                if (ImGui::Combo("Game language", &lang_sel, lang_names, 6)) set_and_reload("options", "language", lang_keys[lang_sel]);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", help);
            },
            "With a language chosen, the language menu at the start is skipped.\nTakes effect at the next start.");
    only_on(game_can_import(), "Project Phantasma can take a pilot over from Armored Core's cards this way.",
            [](const char *help) {
                static const char *const cards[] = {"This game's own card", "Armored Core (USA), card 1", "Armored Core (USA), card 2"};
                int now = memcard_slot2_now();
                if (ImGui::Combo("Card in slot 2", &now, cards, 3)) memcard_slot2(now);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", help);
            },
            "To take a pilot over from Armored Core: choose its card here, load the pilot\n"
            "from slot 2 in the game, then save to slot 1. Armored Core's cards can only\n"
            "be read. The game's own card is back in slot 2 at the next start.");
    checkbox("Skip intros", "options", "skip_intros", true,
             "Go straight to the title screen (no Sony and From Software logos, no opening\nmovie; on the European disc, after the piracy notice and the language menu).\nTakes effect at the next start.");
    ImGui::Spacing();
    ImGui::TextDisabled("Settings file: %s", input_ini_path());
    ImGui::TextDisabled("Delete it to get the defaults back.");
}

static void tab_debug(void) {
    ImGui::TextWrapped("For testing. These change how the game plays.");
    checkbox("Player can't be destroyed", "debug", "invincible", false,
             "Hits no longer lower your armour.\nYou can still fail a mission in other ways, such as\nrunning out of time or leaving the area.");
    checkbox("Enemies frozen", "debug", "freeze_enemies", false,
             "Enemies stand still and don't shoot. They can still be\ndestroyed. Shots already in the air keep going.");
    int hp = hplus_level();
    static const char *const hp_names[] = {"Off", "Level 1", "Level 2", "Level 3"};
    if (ImGui::SliderInt("Human Plus", &hp, 0, 3, hp_names[SDL_clamp(hp, 0, 3)], ImGuiSliderFlags_NoInput)) hplus_set_level(hp);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The pilot's upgrades from going 50,000 C into debt and losing a mission,\n"
                          "without that: as if operated on 1, 4 or 6 times. Part of the pilot's\n"
                          "data, so it is saved with the game. Takes effect from the next mission.");
}

/* Draw the overlay on top of what is already rendered (call before present). */
extern "C" void overlay_draw(void) {
    if (!ov_ready || !ov_open) return;
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    ImGuiIO &io = ImGui::GetIO();
    /* the display's scale factor, or larger in a big window (1x per 720 lines) */
    static float cur_scale = 1;
    float want = io.DisplaySize.y / 720.0f, dpi = SDL_GetWindowDisplayScale(ov_win);
    if (want < dpi) want = dpi;
    if (want < 1) want = 1;
    if (want != cur_scale) {
        ImGui::GetStyle() = ImGuiStyle();
        ImGui::StyleColorsDark();
        ImGui::GetStyle().ScaleAllSizes(want);
        cur_scale = want;
    }
    io.FontGlobalScale = want;
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 110));
    ImVec2 size(io.DisplaySize.x * 0.8f, io.DisplaySize.y * 0.85f);
    if (size.x > 900 * io.FontGlobalScale) size.x = 900 * io.FontGlobalScale;
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2, io.DisplaySize.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::Begin("Settings (game paused)", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                 ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    ImGui::BeginChild("tabs", ImVec2(0, -footer));
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Graphics", nullptr, select_tab == 0 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_graphics(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("CRT", nullptr, select_tab == 5 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_crt(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Sound", nullptr, select_tab == 7 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_sound(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Controls", nullptr, select_tab == 1 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_controls(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Mouse", nullptr, select_tab == 2 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_mouse(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Gamepad", nullptr, select_tab == 3 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_gamepad(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("General", nullptr, select_tab == 4 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_general(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Debug", nullptr, select_tab == 6 ? ImGuiTabItemFlags_SetSelected : 0)) { tab_debug(); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    select_tab = -1;
    ImGui::PopItemWidth();
    ImGui::EndChild();
    ImGui::Separator();
    if (ImGui::Button("Resume (F1)")) overlay_set_open(0);
    ImGui::SameLine();
    if (ImGui::Button("Quit game")) ov_quit = true;
    ImGui::SameLine();
    ImGui::TextDisabled("Changes are saved immediately.");
    ImGui::End();
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
}
