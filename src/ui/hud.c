/*
 * hud.c -- In-game HUD via the legacy .gui dialog system.
 *
 * Mirrors the legacy engine: the in-game UI is described entirely by
 * `data/guis/<faction>ingame.gui` — a parsed GUIDialog whose widgets
 * reference GAFs/entries/frames + fonts at authored positions. The
 * generic GUIRuntime renderer (already used by every menu screen)
 * walks that tree and composes the HUD pixel-for-pixel like the
 * original. We don't hand-roll panels, recesses, or button positions.
 *
 * On-top of the rendered dialog we overlay only the dynamic content
 * the .gui can't express: the selected unit's portrait JPG, the live
 * "Mana N/M" + rate strings, the unit's name + status text, the
 * health/mana bars, and the live action-button command-mode halo.
 */

#include "tak_hud.h"
#include "tak_ui.h"
#include "tak_gui.h"
#include "tak_gui_render.h"
#include "tak_gaf.h"
#include "tak_palette.h"
#include "tak_gpu.h"
#include "tak_memory.h"
#include "tak_world.h"
#include "tak_battle_config.h"
#include "tak_fog.h"
#include "tak_unit.h"
#include "tak_keybinds.h"
#include "tak_command_emit.h"
#include "tak_game_sound.h"
#include "tak_font.h"
#include "tak_hud_text.h"
#include "tak_hpi.h"
#include "tak_tdf.h"
#include "tak_jpg.h"
#include "tak_util.h"
#include "tak_sides.h"
#include "tak_translate.h"
#include "tak_hud_layout.h"
#include "tak_hud_info.h"
#include "tak_features.h"
#include <SDL.h>
#include <stdio.h>
#include <string.h>

/* ── State ──────────────────────────────────────────────────────────── */

static GUIDialog   g_dialog;
static GUIRuntime *g_rt          = NULL;
static int         g_dialog_loaded = 0;
static char        g_dialog_path[64] = "";
static int         g_assets_loaded = 0;
static Font       *g_font        = NULL;
static HUDText    *g_text        = NULL;

/* Sidebar strings from english/translate/messages.tdf. A miss keeps the
 * key, as the original's lookup does (legacy:267931). */
static char g_msg_carrying[48] = "TRANSPORT_CARRYING_HELPTEXT";
static char g_msg_mana[48]     = "CRYSTALBALL_MOGRIUM_MESSAGE";
static char g_msg_cost[48]     = "UNIT_COST_HELPTEXT";

/* Command-mode (legacy click-button-then-click-world flow). */
static int g_cmd_mode = HUD_CMD_NONE;

/* When in HUD_CMD_PLACE_BUILD: which buildable the player picked. */
static int g_build_def_idx = -1;
static int g_build_facing = 0;
static int g_build_turn_allowed = 1;
/* Ctrl was held on a walking builder's button for a unit: the click
 * summons it without end (legacy:150077-150084). */
static int g_build_repeat = 0;

/* Build menu state: list of buildables for the currently selected
 * builder, refreshed when the selection's def changes. */
static int g_build_list[24];
static int g_build_list_n = 0;
static int g_build_list_for_def = -1;  /* def_idx the list was built for */

/* Build slot rects, recomputed each frame in HUD_Draw and consumed by
 * HUD_HandleSidebarClick. `dlg` is dialog (canvas) space, `rect` the
 * same rect mapped to window pixels. `badge` is the queue-count text
 * box in dialog space (w == 0 when the slot has no queue). */
typedef struct {
    SDL_Rect dlg;
    SDL_Rect rect;
    SDL_Rect badge;
    int      def_idx;
} HUDBuildSlot;
static HUDBuildSlot g_build_slots_live[24];
static int          g_build_slots_count = 0;

/* Orders, gates and the build menu belong to the local player's own
 * units. A unit inspected from another side only shows its panel. */
extern int g_units_get_player(int handle);
static int hud_selection_is_own(void) {
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    if (!sel || n <= 0) return 0;
    for (int i = 0; i < n; i++)
        if (g_units_get_player(sel[i]) != Units_LocalPlayer()) return 0;
    return 1;
}

/* Whether the selection shows a button for an order. The sidebar and
 * the order keys both ask, so a key gives only what a button would. */
static int hud_mode_shown(int mode) {
    const UnitDef *d = Units_GetSelectedDef();
    int own = hud_selection_is_own();
    uint32_t caps = (d && own) ? d->cap_flags : 0;
    int n_weapons = (d && own) ? d->num_weapons : 0;
    switch (mode) {
        case HUD_CMD_MOVE:    return (caps & UNIT_CAP_MOVE) != 0;
        case HUD_CMD_ATTACK:  return own && Units_DefTakesAttack(d);
        case HUD_CMD_GUARD:   return (caps & UNIT_CAP_GUARD) != 0;
        case HUD_CMD_PATROL:  return (caps & UNIT_CAP_PATROL) != 0;
        case HUD_CMD_STOP:    return (caps & UNIT_CAP_STOP) != 0;
        case HUD_CMD_HEAL:    return (caps & UNIT_CAP_REPAIR) != 0;
        case HUD_CMD_LOAD:    return (caps & (UNIT_CAP_LOAD | UNIT_CAP_TRANSPORT)) != 0;
        case HUD_CMD_UNLOAD:  return (caps & UNIT_CAP_TRANSPORT) != 0;
        case HUD_CMD_CLEAR:   return (caps & UNIT_CAP_RECLAIM) != 0;
        case HUD_CMD_RESURRECT:
            return (caps & (UNIT_CAP_RESURRECT | UNIT_CAP_ANIMATE)) != 0;
        case HUD_CMD_ACTIVATE:
        case HUD_CMD_DEACTIVATE:
            /* The onoffable pair (legacy:150430-150436, 150930-150950). */
            return own && Units_SelectedOnOffState() >= 0;
        case HUD_CMD_W_PRIMARY:   return (caps & UNIT_CAP_W_SWITCH) && n_weapons >= 1;
        case HUD_CMD_W_SECONDARY: return (caps & UNIT_CAP_W_SWITCH) && n_weapons >= 2;
        case HUD_CMD_W_SET_SPEC:  return (caps & UNIT_CAP_W_SWITCH) && n_weapons >= 3;
        default: return 0;
    }
}

/* Play-area and minimap slot in dialog (640x480 canvas) space, read
 * from the dialog at init. Legacy bounds the play area the same way:
 * left of UnitMenu.x and above BottomBar.y (legacy:150187-150214). */
static SDL_Rect g_viewport_dlg = {   0,   0, 512, 432 };
/* The bottom strip's top row, which the view's last row lies under. */
static int      g_strip_top    = 431;
static SDL_Rect g_minimap_dlg  = { 512,   0, 128, 128 };

/* araingame.gui carries TWO unit-info panels sharing widget names:
 * UnitInfo1 describes what HUD_PickInfo picks and UnitInfo2 the target
 * (legacy:152113-152143 refreshes each through the same routine). We
 * resolve the child indices once so each panel can be driven alone. */
/* is_bar: a gauge or its backing, kept up. The original hides backings by
 * the names HealthBack and ManaBack (legacy:152277-152296), which no side's
 * .gui uses (they are Static0), and an empty gauge draws nothing. */
typedef struct { int index; int is_xp; int is_bar; int is_kills; } HUDPanelWidget;
#define HUD_MAX_PANEL_WIDGETS 16
static HUDPanelWidget g_panel1[HUD_MAX_PANEL_WIDGETS];
static int            g_panel1_n = 0;
static HUDPanelWidget g_panel2[HUD_MAX_PANEL_WIDGETS];
static int            g_panel2_n = 0;
static int g_target_health_bar = -1, g_target_mana_bar = -1, g_target_text = -1;
static int g_target_kills = -1;
/* The unit and feature under the pointer, set each frame by ingame.c. */
static int g_ptr_unit = -1, g_ptr_feature = -1;

/* Decoded RGBA art, wrapped in a surface only while it is blitted: SDL 3,
 * under the SDL 2 that Arch ships, invalidates every surface at SDL_Quit. */
typedef struct HudPixels {
    uint32_t *rgba;
    int       w, h;
} HudPixels;

/* Portrait cache by def_idx, blitted into the UI canvas so the GUI's
 * empty UnitPic frame does not draw over it. */
static HudPixels g_portrait_px[64];
static int       g_portraits_def[64];
/* Defs with no portrait, so a hovered one is not looked up every frame. */
static int       g_portrait_missing[32];
static int       g_portrait_missing_n;

/* Per-weapon icon cache, keyed by JPEG basename (e.g. "LightningSB").
 * Loaded lazily from `data/anims/weaponpic/<basename>.jpg`. Mirrors
 * legacy `legacy:250088` which reads each weapon TDF's
 * `buttonimage*` fields and resolves them under
 * `Path_BuildFullPath(..., str_anims_WeaponPic, ...)`. */
typedef struct WeaponIconEntry {
    char      key[40];
    HudPixels px;
} WeaponIconEntry;
#define HUD_MAX_WEAPON_ICONS 64
static WeaponIconEntry g_weapon_icons[HUD_MAX_WEAPON_ICONS];
static int             g_weapon_icon_count = 0;

/* Action-button live rects, rebuilt every frame from the parsed dialog
 * so HUD_HandleSidebarClick can hit-test correctly. */
typedef struct {
    SDL_Rect    rect;
    int         mode;
    const char *widget_name;   /* the .gui widget behind the slot */
} HUDActionSlot;
static HUDActionSlot g_action_slots[32];
static int           g_action_slot_count = 0;

static uint32_t g_cursor_gen; /* renderer owning the cursor textures */

/* An animated cursor keeps every frame, each with its own hotspot and
 * delay. The original moves to the next frame when a countdown loaded
 * from the frame's delay drops below zero (legacy:333628-333658). */
#define HUD_CURSOR_MAX_FRAMES 32
typedef struct HUDCursorAnim {
    int          count;
    GPU_Texture *tex[HUD_CURSOR_MAX_FRAMES];
    int          w[HUD_CURSOR_MAX_FRAMES];
    int          h[HUD_CURSOR_MAX_FRAMES];
    int          off_x[HUD_CURSOR_MAX_FRAMES];
    int          off_y[HUD_CURSOR_MAX_FRAMES];
    int          delay[HUD_CURSOR_MAX_FRAMES];
} HUDCursorAnim;
/* Indexed by targeting command or context cursor id. */
static HUDCursorAnim g_cursors[128];

/* Mapping from .gui widget name to HUD_CMD_* code. The legacy
 * araingame.gui authors these widget names; we use them as the
 * canonical button registry. Order doesn't matter — lookups are
 * by name. */
typedef struct {
    const char *widget_name;
    int         mode;
    int         cursor_entry;  /* index into cursors.gaf, or -1 if none */
} HUDButtonBinding;

static const HUDButtonBinding g_button_bindings[] = {
    /* Movement / targeting (cursor swap + world-click executes). */
    { "MOVE",            HUD_CMD_MOVE,         6 /* CursorMove   */ },
    { "ATTACK",          HUD_CMD_ATTACK,       0 /* CursorAttack */ },
    { "GUARD",           HUD_CMD_GUARD,        1 /* CursorDefend */ },
    { "PATROL",          HUD_CMD_PATROL,       8 /* CursorPatrol */ },
    { "LOAD",            HUD_CMD_LOAD,         5 /* Cursorload   */ },
    { "UNLOAD",          HUD_CMD_UNLOAD,      16 /* CursorUnload */ },
    { "HEAL",            HUD_CMD_HEAL,        15 /* cursorrepair */ },
    { "CLEAR",           HUD_CMD_CLEAR,       22 /* Cursorreclamate */ },
    /* Immediate (no cursor swap; click executes order on selection). */
    { "STOP",            HUD_CMD_STOP,        -1 },
    { "Offensive",       HUD_CMD_AGGRO_OFF,   -1 },
    { "Defensive",       HUD_CMD_AGGRO_DEF,   -1 },
    { "Passive",         HUD_CMD_AGGRO_PAS,   -1 },
    { "PrimaryWeapon",   HUD_CMD_W_PRIMARY,   -1 },
    { "SecondaryWeapon", HUD_CMD_W_SECONDARY, -1 },
    /* Three radio buttons, one per slot, and a click on any of them
     * is the whole order (legacy:151481-151530, legacy:153147-153180). */
    { "SpecialWeapon",   HUD_CMD_W_SET_SPEC,  -1 },
    /* The cloak's radio pair (legacy:151473-151590). */
    { "Cloaked",         HUD_CMD_CLOAK_ON,    -1 },
    { "Uncloaked",       HUD_CMD_CLOAK_OFF,   -1 },
    { "Active",          HUD_CMD_ACTIVATE,    -1 },
    { "Inactive",        HUD_CMD_DEACTIVATE,  -1 },
};
#define HUD_NUM_BUTTON_BINDINGS \
    (sizeof(g_button_bindings) / sizeof(g_button_bindings[0]))

/* Magic-button widgets, indexed by weapon slot. */
static const char *const g_weapon_widgets[] = {
    "PrimaryWeapon", "SecondaryWeapon", "SpecialWeapon"
};
#define HUD_NUM_WEAPON_WIDGETS \
    ((int)(sizeof(g_weapon_widgets) / sizeof(g_weapon_widgets[0])))

/* Mana / Health / Portrait rects — pulled from the dialog by widget name
 * once at HUD_Init. Used by the per-frame overlay. */
static SDL_Rect g_rect_unit_image;
static SDL_Rect g_rect_health_bar;
static int      g_idx_health_bar = -1;   /* the selection panel's gauges */
static int      g_idx_mana_bar   = -1;
static int      g_idx_unit_text  = -1;   /* the selection panel's name */
static float    g_gauge_health   = 1.0f;
static float    g_gauge_mana     = 1.0f;
static float    g_gauge_pool     = 1.0f;
static SDL_Rect g_rect_mana_bar;
static SDL_Rect g_rect_unit_text;
static SDL_Rect g_rect_mana_text;     /* heuristic: mana box area */
static int      g_rect_have_unit_image = 0;
static int      g_rect_have_health_bar = 0;
static int      g_rect_have_mana_bar   = 0;
static int      g_rect_have_unit_text  = 0;

/* Build-button label font. Legacy creates each build button with
 * "times new roman (100b)" and writes the queued count into it
 * (legacy:150251, legacy:149903-149945). */
static Font *g_font_badge = NULL;

/* ── Helpers ───────────────────────────────────────────────────────── */

static int rect_contains(SDL_Rect outer, SDL_Rect inner) {
    return inner.x >= outer.x && inner.y >= outer.y &&
           inner.x + inner.w <= outer.x + outer.w &&
           inner.y + inner.h <= outer.y + outer.h;
}

/* Blits cached art into the UI canvas. */
static void hud_blit_pixels(const HudPixels *p, SDL_Surface *dst, SDL_Rect *dst_rect) {
    if (!p || !p->rgba || !dst) return;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom(p->rgba, p->w, p->h, 32,
                                                        p->w * 4, SDL_PIXELFORMAT_RGBA32);
    if (!s) return;
    SDL_BlitScaled(s, NULL, dst, dst_rect);
    SDL_FreeSurface(s);
}

static const HudPixels *portrait_missing(int def_idx) {
    g_portrait_missing[g_portrait_missing_n++ % 32] = def_idx;
    return NULL;
}

/* Dims a card the seat may not build, as a locked option greys. */
static void hud_grey_rect(SDL_Surface *dst, SDL_Rect r) {
    SDL_Surface *veil = SDL_CreateRGBSurfaceWithFormat(0, 1, 1, 32,
                                                       SDL_PIXELFORMAT_RGBA32);
    if (!veil) return;
    SDL_FillRect(veil, NULL, SDL_MapRGBA(veil->format, 30, 24, 16, 176));
    SDL_SetSurfaceBlendMode(veil, SDL_BLENDMODE_BLEND);
    SDL_BlitScaled(veil, NULL, dst, &r);
    SDL_FreeSurface(veil);
}

/* Decode + cache the buildpic JPG for a unit def. A full cache gives up
 * its oldest portrait. */
static const HudPixels *portrait_pixels_for_def(int def_idx) {
    static int next_slot;
    if (def_idx < 0) return NULL;
    for (int i = 0; i < 64; i++) {
        if (g_portraits_def[i] == def_idx) return &g_portrait_px[i];
    }
    for (int i = 0; i < g_portrait_missing_n && i < 32; i++)
        if (g_portrait_missing[i] == def_idx) return NULL;
    const UnitDef *d = Units_GetDef(def_idx);
    if (!d || !d->unitname[0]) return portrait_missing(def_idx);

    char path[128], lower[40];
    int n = 0;
    while (d->unitname[n] && n < (int)sizeof(lower) - 1) {
        char c = d->unitname[n];
        lower[n] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
        n++;
    }
    lower[n] = '\0';
    snprintf(path, sizeof(path), "data/anims/buildpic/%s.jpg", lower);

    void *jpg_bytes = NULL;
    uint32_t jpg_size = 0;
    if (VFS_ReadFile(path, &jpg_bytes, &jpg_size) != 0 || !jpg_bytes)
        return portrait_missing(def_idx);
    uint32_t *rgba = NULL;
    int w = 0, h = 0;
    int ok = (JPG_DecodeRGBA((const uint8_t *)jpg_bytes, jpg_size,
                              &rgba, &w, &h) == 0) && rgba;
    VFS_FreeBuffer(jpg_bytes);
    if (!ok) return portrait_missing(def_idx);

    int slot = -1;
    for (int i = 0; i < 64 && slot < 0; i++) {
        if (g_portraits_def[i] < 0) slot = i;
    }
    if (slot < 0) {
        slot = next_slot;
        next_slot = (next_slot + 1) % 64;
        tak_free(g_portrait_px[slot].rgba);
    }
    g_portrait_px[slot].rgba = rgba;
    g_portrait_px[slot].w = w;
    g_portrait_px[slot].h = h;
    g_portraits_def[slot] = def_idx;
    fprintf(stderr, "HUD: portrait cached %s (%dx%d)\n", path, w, h);
    return &g_portrait_px[slot];
}

/* Load (or fetch from cache) a weaponpic JPEG by basename. The legacy
 * engine resolves each weapon's `buttonimage*` field under
 * `data/anims/weaponpic/<name>.jpg`; we mirror that path. NULL on
 * miss. The pixels belong to the cache. */
static const HudPixels *weapon_icon_load(const char *basename) {
    if (!basename || !basename[0]) return NULL;
    /* Cache hit (case-insensitive). */
    for (int i = 0; i < g_weapon_icon_count; i++) {
        int eq = 1;
        for (int k = 0; ; k++) {
            char a = g_weapon_icons[i].key[k];
            char b = basename[k];
            char la = (a >= 'A' && a <= 'Z') ? (char)(a + 32) : a;
            char lb = (b >= 'A' && b <= 'Z') ? (char)(b + 32) : b;
            if (la != lb) { eq = 0; break; }
            if (!a) break;
        }
        if (eq) return &g_weapon_icons[i].px;
    }
    if (g_weapon_icon_count >= HUD_MAX_WEAPON_ICONS) return NULL;

    /* Lower-case the basename so the on-disk filename (which is also
     * lower-case) matches. */
    char lower[40];
    int n = 0;
    while (basename[n] && n < (int)sizeof(lower) - 1) {
        char c = basename[n];
        lower[n] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
        n++;
    }
    lower[n] = '\0';

    char path[160];
    snprintf(path, sizeof(path), "data/anims/weaponpic/%s.jpg", lower);
    void *jpg_bytes = NULL;
    uint32_t jpg_size = 0;
    if (VFS_ReadFile(path, &jpg_bytes, &jpg_size) != 0 || !jpg_bytes) {
        fprintf(stderr, "HUD: weapon icon miss: %s\n", path);
        return NULL;
    }
    uint32_t *rgba = NULL;
    int w = 0, h = 0;
    int ok = (JPG_DecodeRGBA((const uint8_t *)jpg_bytes, jpg_size,
                              &rgba, &w, &h) == 0) && rgba;
    VFS_FreeBuffer(jpg_bytes);
    if (!ok) return NULL;

    WeaponIconEntry *e = &g_weapon_icons[g_weapon_icon_count++];
    snprintf(e->key, sizeof(e->key), "%s", basename);
    e->px.rgba = rgba;
    e->px.w = w;
    e->px.h = h;
    fprintf(stderr, "HUD: weapon icon cached %s (%dx%d)\n", path, w, h);
    return &e->px;
}

/* The sidebar is <nameprefix>ingame.gui for the local player's side
 * (legacy:243412-243460), so Creon gets creingame.gui. */
static void local_player_gui_path(const GameWorld *w, char *out, size_t cap) {
    const TakSideInfo *side =
        w ? Sides_Get(Units_PlayerSide(Units_LocalPlayer())) : NULL;
    const char *prefix = (side && side->prefix[0]) ? side->prefix : "ara";
    snprintf(out, cap, "data/guis/%singame.gui", prefix);
    for (char *c = out; *c; c++)
        if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
}

/* Cache widget rects by name from the parsed dialog. The names match
 * what araingame.gui declares (see legacy file): UnitImage, HealthBar,
 * ManaBar, UnitText, plus the action buttons (MOVE/ATTACK/GUARD/PATROL/STOP). */
static int find_widget_rect(SDL_Rect *out, const char *name) {
    if (!g_rt || !out || !name) return 0;
    const GUIWidget *w = GUIRuntime_WidgetByName(g_rt, name);
    if (!w) return 0;
    *out = w->rect;
    return 1;
}

/* First child index carrying `name` whose rect sits inside `bounds`.
 * Used to tell the two same-named unit-info panels apart. */
static int widget_index_in(const char *name, SDL_Rect bounds) {
    if (!g_rt || !name) return -1;
    int n = GUIRuntime_NumWidgets(g_rt);
    for (int i = 0; i < n; i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(g_rt, i);
        if (!w || tak_stricmp(w->name, name) != 0) continue;
        if (rect_contains(bounds, w->rect)) return i;
    }
    return -1;
}

/* Collect every copy of the per-unit info widgets that lives inside
 * `bounds` into `out`: the name label, both bars with their backings,
 * the rank pip and the kill tally (legacy:152277-152296,
 * legacy:152496-152506). */
static int collect_panel_widgets(SDL_Rect bounds,
                                 HUDPanelWidget *out, int cap) {
    static const struct { const char *name; int is_xp; int is_bar; int is_kills; } kNames[] = {
        { "UnitText",   0, 0, 0 },
        { "HealthBar",  0, 1, 0 },
        { "ManaBar",    0, 1, 0 },
        { "Static0",    0, 1, 0 },   /* araingame.gui's HealthBack/ManaBack */
        { "KillCount",  0, 0, 1 },
        { "Experience", 1, 0, 0 },
    };
    int n = 0;
    if (!g_rt) return 0;
    int total = GUIRuntime_NumWidgets(g_rt);
    for (int i = 0; i < total && n < cap; i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(g_rt, i);
        if (!w || !rect_contains(bounds, w->rect)) continue;
        for (size_t k = 0; k < sizeof(kNames)/sizeof(kNames[0]); k++) {
            if (tak_stricmp(w->name, kNames[k].name) != 0) continue;
            out[n].index = i;
            out[n].is_xp = kNames[k].is_xp;
            out[n].is_bar = kNames[k].is_bar;
            out[n].is_kills = kNames[k].is_kills;
            n++;
            break;
        }
    }
    return n;
}

/* Read the play area + minimap slot out of the dialog. Legacy derives
 * the same bounds from the sidebar's x and the bottom strip's y
 * (legacy:150187-150214). The minimap fills the sidebar column above
 * the panel art. */
/* The dialog's rects as the .gui authors them, one per child, and the
 * canvas size the placed copies in g_dialog were laid out for. */
static SDL_Rect *g_authored_rects;
static int       g_authored_n;
static int       g_layout_w, g_layout_h;

static void hud_keep_authored_rects(void) {
    tak_free(g_authored_rects);
    g_authored_rects = NULL;
    g_authored_n = 0;
    g_layout_w = g_layout_h = 0;
    int n = g_dialog.num_children;
    if (n <= 0) return;
    g_authored_rects = (SDL_Rect *)tak_malloc((size_t)n * sizeof(SDL_Rect));
    if (!g_authored_rects) return;
    for (int i = 0; i < n; i++) g_authored_rects[i] = g_dialog.children[i].rect;
    g_authored_n = n;
}

static HUD_Rect hud_rect(SDL_Rect r) {
    HUD_Rect o = { r.x, r.y, r.w, r.h };
    return o;
}

static void hud_cache_dialog_rects(void);

/* Place the dialog for a canvas of cw x ch, the way the original moves
 * it at a larger screen (see tak_hud_layout.h). The play area is left
 * of the sidebar and above the bottom strip, and the minimap fills the
 * sidebar column above the panel art (legacy:150187-150214). */
static void hud_apply_layout(int cw, int ch) {
    if (!g_rt || !g_authored_rects || g_authored_n != g_dialog.num_children)
        return;
    if (cw == g_layout_w && ch == g_layout_h) return;
    HUD_LayoutSource src;
    HUD_LayoutSourceDefault(&src);
    src.has_info_group = 0;
    for (int i = 0; i < g_authored_n; i++) {
        const char *name = g_dialog.children[i].name;
        if (tak_stricmp(name, "UnitMenu") == 0)
            src.unit_menu = hud_rect(g_authored_rects[i]);
        else if (tak_stricmp(name, "BottomBar") == 0)
            src.bottom_bar = hud_rect(g_authored_rects[i]);
        else if (tak_stricmp(name, "UnitInfoGroup") == 0) {
            src.info_group = hud_rect(g_authored_rects[i]);
            src.has_info_group = 1;
        }
    }
    HUD_Layout lay;
    HUD_LayoutCompute(&src, cw, ch, &lay);
    for (int i = 0; i < g_authored_n; i++) {
        HUD_Rect r = HUD_LayoutPlace(&src, &lay, hud_rect(g_authored_rects[i]));
        SDL_Rect *dst = &g_dialog.children[i].rect;
        dst->x = r.x; dst->y = r.y; dst->w = r.w; dst->h = r.h;
        if (tak_stricmp(g_dialog.children[i].name, "BottomBar") == 0)
            GUIRuntime_SetTiledAt(g_rt, i, 1);
    }
    g_viewport_dlg.x = lay.play.x;    g_viewport_dlg.y = lay.play.y;
    g_viewport_dlg.w = lay.play.w;    g_viewport_dlg.h = lay.play.h;
    g_strip_top = lay.bottom.y;
    g_minimap_dlg.x  = lay.minimap.x; g_minimap_dlg.y  = lay.minimap.y;
    g_minimap_dlg.w  = lay.minimap.w; g_minimap_dlg.h  = lay.minimap.h;
    g_layout_w = cw;
    g_layout_h = ch;
    hud_cache_dialog_rects();
}

static void hud_read_message(TDFFile *tdf, const char *key,
                             char *out, size_t cap) {
    if (TDF_PushSection(tdf, key) != 0) return;
    const char *text = TDF_ReadString(tdf, "English", "");
    if (text && *text) snprintf(out, cap, "%s", text);
    TDF_PopSection(tdf);
}

/* Once: HUD_Init runs every tick, and a read is an archive lookup and
 * a decompression. */
static int g_messages_loaded;

/* The status line's words: english/translate/unitmissions.tdf, keyed by
 * mission. */
static TranslateTable g_missions;

static void hud_load_messages(void) {
    if (g_messages_loaded) return;
    g_messages_loaded = 1;
    Translate_Load(&g_missions, "english/translate/unitmissions.tdf");
    TDFFile *tdf = TDF_Open("english/translate/messages.tdf");
    if (!tdf) return;
    if (TDF_Load(tdf) == 0) {
        hud_read_message(tdf, "TRANSPORT_CARRYING_HELPTEXT",
                         g_msg_carrying, sizeof(g_msg_carrying));
        hud_read_message(tdf, "CRYSTALBALL_MOGRIUM_MESSAGE",
                         g_msg_mana, sizeof(g_msg_mana));
        hud_read_message(tdf, "UNIT_COST_HELPTEXT",
                         g_msg_cost, sizeof(g_msg_cost));
    }
    TDF_Close(tdf);
}

const char *HUD_MissionWords(const char *key) {
    hud_load_messages();
    const char *words = key ? Translate_Find(&g_missions, key) : NULL;
    return words ? words : key;
}

/* ── Public API ────────────────────────────────────────────────────── */

/* The cursor sheet is loaded once per renderer generation. */
static int g_cursors_loaded_gen = -1;

static void hud_forget_cursors_of_other_renderers(const TAK_Platform *plat) {
    if (!plat || g_cursor_gen == plat->renderer_gen) return;
    for (int i = 0; i < 128; i++)
        for (int k = 0; k < g_cursors[i].count; k++)
            GPU_AbandonTexture(g_cursors[i].tex[k]);
    memset(g_cursors, 0, sizeof g_cursors);
    g_cursor_gen = plat->renderer_gen;
    g_cursors_loaded_gen = -1;
}

static void hud_load_cursor(TAK_Platform *plat, GAFFile *gaf,
                            const uint32_t *table, uint32_t entry_off, int id) {
    if (id < 0 || id >= 128 || g_cursors[id].count) return;
    if ((uint64_t)entry_off + 40u > gaf->data_size) return;
    HUDCursorAnim *anim = &g_cursors[id];
    int nf = *(const uint16_t *)(gaf->data + entry_off);
    if (nf > HUD_CURSOR_MAX_FRAMES) nf = HUD_CURSOR_MAX_FRAMES;
    for (int f = 0; f < nf; f++) {
        /* Each frame record contains its header offset and delay. */
        uint64_t rec = (uint64_t)entry_off + 40u + 8u * (uint32_t)f;
        if (rec + 8u > gaf->data_size) break;
        FrameHeader *fh = NULL;
        if (GAF_GetFrameInfo(gaf, entry_off, f, &fh) != 0 || !fh) break;
        uint32_t *pix = GAF_DecodeFrameRGBA(gaf, fh, table);
        if (!pix) break;
        GPU_Texture *t = GPU_UploadRGBA(plat, pix, fh->width, fh->height);
        tak_free(pix);
        if (!t) break;
        GPU_SetTextureFilter(t, 0);
        GPU_SetTextureBlend(t, GPU_BLEND_ALPHA);
        uint32_t delay = *(const uint32_t *)(gaf->data + rec + 4);
        int k = anim->count++;
        anim->tex[k] = t;
        anim->w[k] = fh->width;
        anim->h[k] = fh->height;
        anim->off_x[k] = fh->offset_x;
        anim->off_y[k] = fh->offset_y;
        anim->delay[k] = (int)(delay > 1000u ? 1000u : delay);
    }
}

static void hud_load_cursors(TAK_Platform *plat) {
    hud_forget_cursors_of_other_renderers(plat);
    if (!plat || g_cursors_loaded_gen == (int)plat->renderer_gen) return;
    Palette pal;
    int pal_ok = (Palette_LoadPCX(&pal, "data/anims/cursors.pcx") == 0);
    SDL_PixelFormat *cf = SDL_AllocFormat(SDL_PIXELFORMAT_RGBA32);
    uint32_t cur_table[256];
    if (pal_ok && cf) Palette_BuildRGBATable(&pal, cf, cur_table, 9);
    else pal_ok = 0;
    SDL_FreeFormat(cf);
    GAFFile *cgaf = NULL;
    int gaf_ok = pal_ok && (GAF_Open(&cgaf, "data/anims/cursors.gaf") == 0) && cgaf;
    for (size_t b = 0; b < HUD_NUM_BUTTON_BINDINGS && gaf_ok; b++) {
        int e = g_button_bindings[b].cursor_entry;
        if (e < 0 || (uint32_t)e >= cgaf->num_entries) continue;
        uint32_t rec = 12u + (uint32_t)e * 4u;
        if (rec + 4u > cgaf->data_size) continue;
        uint32_t entry_off = *(const uint32_t *)(cgaf->data + rec);
        hud_load_cursor(plat, cgaf, cur_table, entry_off, g_button_bindings[b].mode);
    }
    if (gaf_ok) {
        static const struct { int id; const char *names[3]; } ctx[] = {
            { HUD_CUR_SELECT, { "cursorselect", "select",  NULL } },
            { HUD_CUR_NORMAL, { "cursornormal", "normal",  NULL } },
            { HUD_CUR_RED,    { "cursorred",    "red",     NULL } },
            { HUD_CUR_TOOFAR, { "cursortoofar", "toofar",  NULL } },
            { HUD_CUR_REVIVE, { "cursorrevive", NULL,      NULL } },
            { HUD_CMD_RESURRECT, { "cursorrevive", NULL,   NULL } },
        };
        for (size_t c = 0; c < sizeof ctx / sizeof ctx[0]; c++) {
            int e = -1;
            for (int nn = 0; nn < 3 && e < 0 && ctx[c].names[nn]; nn++)
                e = GAF_FindSequence(cgaf, ctx[c].names[nn]);
            /* FindSequence returns a file offset, not an entry index. */
            if (e >= 0) hud_load_cursor(plat, cgaf, cur_table, (uint32_t)e, ctx[c].id);
        }
    }
    if (cgaf) GAF_Close(cgaf);
    /* Missing art is also cached, so HUD_Init does not retry every tick. */
    g_cursors_loaded_gen = (int)plat->renderer_gen;
}

uint32_t HUD_DebugCursorGen(void) { return g_cursor_gen; }

void HUD_LoadCursors(TAK_Platform *plat) {
    hud_load_cursors(plat);
}
/* Rects and panel widgets read off the sidebar dialog, again whenever
 * a game loads another side's sidebar. */
static void hud_cache_dialog_rects(void) {
    g_rect_have_unit_image = g_rect_have_health_bar = 0;
    g_rect_have_mana_bar = g_rect_have_unit_text = 0;
    g_idx_health_bar = g_idx_mana_bar = g_idx_unit_text = -1;
    /* The per-unit gauges come from the SELECTED-unit panel
     * (UnitInfo1). A plain name lookup returns the target panel's copy,
     * which is drawn elsewhere. */
    SDL_Rect r_info1, r_info2;
    int have_info1 = find_widget_rect(&r_info1, "UnitInfo1");
    int have_info2 = find_widget_rect(&r_info2, "UnitInfo2");
    g_rect_have_unit_image = find_widget_rect(&g_rect_unit_image, "UnitImage");

    int idx_hp  = have_info1 ? widget_index_in("HealthBar", r_info1) : -1;
    int idx_mp  = have_info1 ? widget_index_in("ManaBar",   r_info1) : -1;
    int idx_txt = have_info1 ? widget_index_in("UnitText",  r_info1) : -1;
    const GUIWidget *w_hp  = GUIRuntime_WidgetAt(g_rt, idx_hp);
    const GUIWidget *w_mp  = GUIRuntime_WidgetAt(g_rt, idx_mp);
    const GUIWidget *w_txt = GUIRuntime_WidgetAt(g_rt, idx_txt);
    if (w_hp)  { g_rect_health_bar = w_hp->rect;  g_rect_have_health_bar = 1; g_idx_health_bar = idx_hp; }
    if (w_mp)  { g_rect_mana_bar   = w_mp->rect;  g_rect_have_mana_bar   = 1; g_idx_mana_bar   = idx_mp; }
    if (w_txt) { g_rect_unit_text  = w_txt->rect; g_rect_have_unit_text  = 1; g_idx_unit_text = idx_txt; }
    if (!g_rect_have_health_bar)
        g_rect_have_health_bar = find_widget_rect(&g_rect_health_bar, "HealthBar");
    if (!g_rect_have_mana_bar)
        g_rect_have_mana_bar = find_widget_rect(&g_rect_mana_bar, "ManaBar");
    if (!g_rect_have_unit_text)
        g_rect_have_unit_text = find_widget_rect(&g_rect_unit_text, "UnitText");

    g_target_health_bar = have_info2 ? widget_index_in("HealthBar", r_info2) : -1;
    g_target_mana_bar = have_info2 ? widget_index_in("ManaBar", r_info2) : -1;
    g_target_text = have_info2 ? widget_index_in("UnitText", r_info2) : -1;
    g_target_kills = have_info2 ? widget_index_in("KillCount", r_info2) : -1;

    g_panel1_n = have_info1 ? collect_panel_widgets(r_info1, g_panel1,
                                   HUD_MAX_PANEL_WIDGETS) : 0;
    g_panel2_n = have_info2 ? collect_panel_widgets(r_info2, g_panel2,
                                   HUD_MAX_PANEL_WIDGETS) : 0;
    fprintf(stderr,
        "HUD: rects: img=%d hp=%d mp=%d txt=%d panel1=%d panel2=%d\n",
        g_rect_have_unit_image, g_rect_have_health_bar,
        g_rect_have_mana_bar,   g_rect_have_unit_text,
        g_panel1_n, g_panel2_n);
}

const char *HUD_DialogPath(void) {
    return g_dialog_path;
}

void HUD_Init(TAK_Platform *plat, GameWorld *world) {
    if (!plat || !world) return;
    hud_load_messages();
    HUD_SetPointerInfo(-1, -1);
    /* A battle's build lists are its own: another mission bars other types. */
    g_build_list_for_def = -1;
    g_build_list_n = 0;

    /* The legacy araingame.gui was authored for 640x480. Under the Fit
     * scale the canvas stays that size and the platform stretches it
     * over the window. Under Original the canvas is the window and
     * hud_apply_layout moves the dialog to fit it. */
    world->viewport_w = plat->window_w;
    world->viewport_h = plat->window_h;

    /* Each game loads its own side's sidebar, so a game on another side
     * replaces the one the last game held. */
    char want[64];
    local_player_gui_path(world, want, sizeof(want));
    if (g_dialog_loaded && tak_stricmp(want, g_dialog_path) != 0) {
        if (g_rt) GUIRuntime_Destroy(g_rt);
        g_rt = NULL;
        GUIDialog_Free(&g_dialog);
        g_dialog_loaded = 0;
        tak_free(g_authored_rects);
        g_authored_rects = NULL;
        g_authored_n = 0;
        g_dialog_path[0] = 0;
    }

    if (!g_dialog_loaded) {
        /* A side whose sidebar the mounted data does not carry still
         * needs a screen it can play on, so Aramon's stands in. Name
         * both files, or a missing sidebar reads as a working game. */
        static const char *const kFallbackDialog = "data/guis/araingame.gui";
        const char *path = want;
        if (VFS_FileExists(path) != 0) {
            fprintf(stderr, "HUD: %s is not in the mounted data, "
                            "falling back to %s\n", want, kFallbackDialog);
            path = kFallbackDialog;
        }
        if (GUIDialog_Load(&g_dialog, path) == 0) {
            g_rt = GUIRuntime_Create(&g_dialog);
            g_dialog_loaded = 1;
            snprintf(g_dialog_path, sizeof(g_dialog_path), "%s", path);
            fprintf(stderr, "HUD: loaded %s (root %dx%d, %d widgets)\n",
                    path,
                    g_dialog.root.rect.w, g_dialog.root.rect.h,
                    g_dialog.num_children);
            /* Suppress the root background — it's a 256x256 gui.gaf
             * DefaultPanel that would otherwise paint over the top-
             * left of the world view. Only the per-widget art (sidebar
             * + bottom strip) should render. */
            if (g_rt) GUIRuntime_HideRoot(g_rt);

            /* Clear placeholder labels authored into the .gui — they
             * render as literal "UnitText"/"ActionText"/etc. strings
             * until the engine binds them. The legacy engine refreshes
             * these labels every frame from the selected unit's data;
             * we do the same in HUD_Draw, but for unbound labels
             * (HelpText, etc.) start them empty. */
            /* Confirmed widget names from data/guis/araingame.gui:
             *   UnitText / UnitInfo1 / UnitInfo2  — selected unit text
             *   ActionText                         — current order
             *   HelpText                           — tooltip
             *   KillCount                          — kills tally
             *   PositiveM                          — "+NNNN" mana income
             *   NegativeM                          — "-NNNN" mana spend
             * All ship with literal placeholder text in the .gui. We
             * clear them here; HUD_Draw refills the ones we have live
             * data for each frame. */
            if (g_rt) {
                static const char *kPlaceholders[] = {
                    "UnitText", "UnitInfo1", "UnitInfo2",
                    "ActionText", "HelpText", "KillCount",
                    "PositiveM", "NegativeM",
                    NULL
                };
                for (int k = 0; kPlaceholders[k]; k++) {
                    GUIRuntime_SetWidgetText(g_rt, kPlaceholders[k], "");
                }
                hud_keep_authored_rects();
                hud_cache_dialog_rects();
            }
        } else {
            fprintf(stderr, "HUD: failed to load %s\n", path);
        }
    }

    /* The play area is whatever the dialog leaves free: left of the
     * sidebar, above the bottom strip. The world renders straight to
     * the renderer, so express it in window pixels through the same
     * canvas transform the HUD art is composited with. */
    if (g_rt) {
        SDL_Surface *canvas = UI_Offscreen();
        hud_apply_layout(canvas ? canvas->w : HUD_AUTHORED_W,
                         canvas ? canvas->h : HUD_AUTHORED_H);
        SDL_Rect vp = TAK_Platform_CanvasRectToWindow(plat, g_viewport_dlg);
        world->viewport_w = vp.w;
        world->viewport_h = vp.h;
    }

    if (!g_assets_loaded) {
        SDL_PixelFormat *fmt = SDL_AllocFormat(SDL_PIXELFORMAT_RGBA32);
        g_font = Font_Load("data/anims/font12", fmt);
        SDL_FreeFormat(fmt);
        if (g_font) g_text = HUDText_Load(plat, g_font);
        for (int i = 0; i < 64; i++) {
            g_portrait_px[i] = (HudPixels){ NULL, 0, 0 };
            g_portraits_def[i] = -1;
        }
        g_portrait_missing_n = 0;
        g_assets_loaded = 1;


        if (!g_font_badge)
            g_font_badge = Font_Load("data/fonts/b_times new roman (100b)",
                                     UI_RGBAFormat());

    }
    hud_load_cursors(plat);
}

int HUD_HitTest(int win_x, int win_y, TAK_Platform *plat) {
    if (!plat) return 0;
    if (!g_dialog_loaded) return 0;
    /* One mapping for everything: window -> canvas through the platform,
     * then compare against the dialog-space play area. */
    int dx = 0, dy = 0;
    if (!TAK_Platform_MapMouseToCanvas(plat, win_x, win_y, &dx, &dy)) return 0;
    if (dx >= g_viewport_dlg.x + g_viewport_dlg.w) return 1;
    if (dy >= g_strip_top) return 1;
    /* Build buttons float above the bottom bar when a builder is
     * selected, so clicks there count as HUD clicks and
     * HUD_HandleSidebarClick can consume them. */
    for (int i = 0; i < g_build_slots_count; i++) {
        const SDL_Rect *r = &g_build_slots_live[i].dlg;
        if (dx >= r->x && dx < r->x + r->w &&
            dy >= r->y && dy < r->y + r->h)
            return 1;
    }
    return 0;
}

int HUD_GetViewportRect(const TAK_Platform *plat, SDL_Rect *out) {
    if (!plat || !out || !g_rt) return 0;   /* no dialog, no layout */
    *out = TAK_Platform_CanvasRectToWindow(plat, g_viewport_dlg);
    return 1;
}

/* The message line. The original keeps a thirty entry ring of them over
 * the play area, each stamped with the tick it arrived on and aged out
 * against the TextScrollTime option (legacy:205785-205828,
 * legacy:131695). We have one line so far, the game speed change, and it
 * draws where the ring does: top left of the play area, no chime, since
 * a system message passes the not-a-player id and the arrival sound is
 * suppressed for it (legacy:205814). */
void HUD_DrawMessageLine(TAK_Platform *plat, const char *text) {
    HUD_DrawMessageRow(plat, 0, text);
}

void HUD_DrawMessageRow(TAK_Platform *plat, int row, const char *text) {
    if (!plat || !g_text || !text || !text[0]) return;
    SDL_Rect vp;
    if (!HUD_GetViewportRect(plat, &vp)) return;
    SDL_Color white = { 255, 255, 255, 255 };
    HUDText_DrawString(plat, g_text, vp.x + 8, vp.y + 8 + row * 18, text, white);
}

Font *HUD_Font(void) { return g_font; }

int HUD_GetViewportCanvasRect(SDL_Rect *out) {
    if (!out || !g_rt) return 0;
    *out = g_viewport_dlg;
    return 1;
}

void HUD_DialogArea(SDL_Rect *out) {
    if (!out) return;
    /* The sidebar dialog outlives the battle that loaded it: HUD_Init
     * only drops it for a side that needs another one. The play area
     * therefore stands while a world does, and the screen is the area
     * once a battle has ended. */
    if (World_Get() && HUD_GetViewportCanvasRect(out)) return;
    SDL_Surface *screen = UI_Offscreen();
    out->x = out->y = 0;
    out->w = screen ? screen->w : 640;
    out->h = screen ? screen->h : 480;
}

int HUD_GetMinimapRect(const TAK_Platform *plat, SDL_Rect *out) {
    if (!plat || !out || !g_rt) return 0;
    if (g_minimap_dlg.w <= 0 || g_minimap_dlg.h <= 0) return 0;
    *out = TAK_Platform_CanvasRectToWindow(plat, g_minimap_dlg);
    return 1;
}

/* ── Per-frame: render the dialog + dynamic overlays ───────────────── */

/* Translate a dialog (640×480) rect to window pixels for SDL_Renderer
 * blits. The dialog itself renders into UI_Offscreen at 640×480, but
 * our text/health-bar overlays go directly to the renderer in window
 * pixels — they need to land in the same on-screen position the
 * widget art occupies. */
static SDL_Rect dialog_to_window(TAK_Platform *plat, SDL_Rect r) {
    return TAK_Platform_CanvasRectToWindow(plat, r);
}

/* A magic button as the original draws it: gone when the unit has no
 * such weapon, disabled when its mana is short of that weapon's cost,
 * down when the slot is the current weapon, up otherwise
 * (legacy:151820-151900). */
static int hud_weapon_button_state(int slot) {
    if (slot < 0 || slot >= HUD_NUM_WEAPON_WIDGETS) return -1;
    const UnitDef *def = hud_selection_is_own() ? Units_GetSelectedDef() : NULL;
    if (!def || slot >= def->num_weapons) return -1;
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    if (!sel || n <= 0) return -1;
    float mana = 0.0f, mana_max = 0.0f;
    Units_GetMana(sel[0], &mana, &mana_max);
    if (mana < Units_ShotManaCost(sel[0], slot)) return 0;
    return Units_GetSelectedWeaponSlot() == slot ? 1 : 2;
}

int HUD_WeaponButtonState(int slot) {
    return hud_weapon_button_state(slot);
}

int HUD_SelectionCommands(HUDCommandInfo *out, int cap) {
    const UnitDef *d = Units_GetSelectedDef();
    /* A unit inspected from another side offers no orders. */
    int own = hud_selection_is_own();
    uint32_t caps = (d && own) ? d->cap_flags : 0;
    int n_weapons = (d && own) ? d->num_weapons : 0;
    /* Active/Inactive are the onoffable pair, up when any selected unit
     * has the switch (legacy:150430-150436, 150930-150950). */
    int gate = Units_SelectedOnOffState();
    int onoff = own && gate >= 0;
    int aggro = Units_GetSelectedAggroMode();
    int wswitch = (caps & UNIT_CAP_W_SWITCH) != 0;
    int attack = own && Units_DefTakesAttack(d);
    int stances = own && Units_DefHasStances(d);
    int cloak = Units_SelectedCloakState();
    /* Hotkeys are keys.tdf's UnitCommand letters. */
    const HUDCommandInfo t[] = {
        { HUD_CMD_MOVE,   "MOVE",   HUD_CMDKIND_TARGET, 0, (caps & UNIT_CAP_MOVE) != 0, 1, 0, 0, 0, 'M', -1 },
        { HUD_CMD_ATTACK, "ATTACK", HUD_CMDKIND_TARGET, 0, attack, 1, 0, 0, 0, 'A', -1 },
        { HUD_CMD_GUARD,  "GUARD",  HUD_CMDKIND_TARGET, 0, (caps & UNIT_CAP_GUARD) != 0, 1, 0, 0, 0, 'G', -1 },
        { HUD_CMD_PATROL, "PATROL", HUD_CMDKIND_TARGET, 0, (caps & UNIT_CAP_PATROL) != 0, 1, 0, 0, 0, 'P', -1 },
        { HUD_CMD_STOP,   "STOP",   HUD_CMDKIND_INSTANT, 0, (caps & UNIT_CAP_STOP) != 0, 1, 0, 0, 0, 'S', -1 },
        { HUD_CMD_HEAL,   "HEAL",   HUD_CMDKIND_TARGET, 0, (caps & UNIT_CAP_REPAIR) != 0, 1, 0, 0, 0, 'H', -1 },
        { HUD_CMD_LOAD,   "LOAD",   HUD_CMDKIND_TARGET, 0,
          ((caps & UNIT_CAP_LOAD) || (caps & UNIT_CAP_TRANSPORT)) != 0, 1, 0, 0, 0, 'L', -1 },
        { HUD_CMD_UNLOAD, "UNLOAD", HUD_CMDKIND_TARGET, 0, (caps & UNIT_CAP_TRANSPORT) != 0, 1, 0, 0, 0, 'U', -1 },
        { HUD_CMD_CLEAR,  "CLEAR",  HUD_CMDKIND_TARGET, 0, (caps & UNIT_CAP_RECLAIM) != 0, 1, 0, 0, 0, 'C', -1 },
        /* The cloak order the selection holds is the lit one
         * (legacy:150974-151000). */
        { HUD_CMD_CLOAK_ON,  "Cloaked",   HUD_CMDKIND_CHOICE, HUD_GROUP_CLOAK,
          (caps & UNIT_CAP_CLOAK) != 0, 1, cloak == 1, 0, 0, 'K', -1 },
        { HUD_CMD_CLOAK_OFF, "Uncloaked", HUD_CMDKIND_CHOICE, HUD_GROUP_CLOAK,
          (caps & UNIT_CAP_CLOAK) != 0, 1, cloak == 0, 0, 0, 'K', -1 },
        { HUD_CMD_ACTIVATE,   "Active",   HUD_CMDKIND_CHOICE, HUD_GROUP_GATE, onoff, 1, gate == 1, 0, 0, 'O', -1 },
        { HUD_CMD_DEACTIVATE, "Inactive", HUD_CMDKIND_CHOICE, HUD_GROUP_GATE, onoff, 1, gate == 0, 0, 0, 'O', -1 },
        { HUD_CMD_AGGRO_OFF, "Offensive", HUD_CMDKIND_CHOICE, HUD_GROUP_STANCE,
          stances, 1, aggro == UNIT_AGGRO_OFFENSIVE, 0, 0, 0, -1 },
        { HUD_CMD_AGGRO_DEF, "Defensive", HUD_CMDKIND_CHOICE, HUD_GROUP_STANCE,
          stances, 1, aggro == UNIT_AGGRO_DEFENSIVE, 0, 0, 0, -1 },
        { HUD_CMD_AGGRO_PAS, "Passive", HUD_CMDKIND_CHOICE, HUD_GROUP_STANCE,
          stances, 1, aggro == UNIT_AGGRO_PASSIVE, 0, 0, 0, -1 },
        { HUD_CMD_W_PRIMARY,   "PrimaryWeapon",   HUD_CMDKIND_CHOICE, HUD_GROUP_WEAPON,
          wswitch && n_weapons >= 1, 1, 0, 0, 0, 0, 0 },
        { HUD_CMD_W_SECONDARY, "SecondaryWeapon", HUD_CMDKIND_CHOICE, HUD_GROUP_WEAPON,
          wswitch && n_weapons >= 2, 1, 0, 0, 0, 0, 1 },
        { HUD_CMD_W_SET_SPEC,  "SpecialWeapon",   HUD_CMDKIND_CHOICE, HUD_GROUP_WEAPON,
          wswitch && n_weapons >= 3, 1, 0, 0, 0, 0, 2 },
    };
    int n = (int)(sizeof(t) / sizeof(t[0]));
    for (int i = 0; i < n && out && i < cap; i++) {
        out[i] = t[i];
        if (out[i].kind == HUD_CMDKIND_TARGET) out[i].active = g_cmd_mode == out[i].mode;
        if (out[i].weapon_slot >= 0 && out[i].shown) {
            /* The magic button's own rule: off when short of mana. */
            int st = hud_weapon_button_state(out[i].weapon_slot);
            out[i].mana_cost = d->weapons[out[i].weapon_slot].mana_per_shot;
            out[i].enabled = st != 0;
            out[i].active = st == 1;
            out[i].why = st == 0 ? HUD_WHY_MANA : HUD_WHY_OK;
        }
    }
    return n;
}

static void fill_rect_canvas(SDL_Rect rc, SDL_Color c) {
    SDL_Surface *off = UI_Offscreen();
    if (!off) return;
    SDL_FillRect(off, &rc, SDL_MapRGBA(off->format, c.r, c.g, c.b, c.a));
}

/* The second info panel describes what one selected unit of ours is
 * working on (legacy:152124-152143): a conjurer's product, an attack
 * target, a guard charge or a repair patient. The original fills it for
 * the local player's own unit only, so another player's never shows. */
static const Unit *hud_selection_target(const int *sel, int count, int *handle) {
    *handle = -1;
    if (!sel || count != 1) return NULL;
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    if (sel[0] < 0 || sel[0] >= n) return NULL;
    const Unit *u = &units[sel[0]];
    if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != Units_LocalPlayer()) return NULL;
    /* A conjurer's product uses build_target. */
    if (u->cmd_kind == UNIT_CMD_BUILD && u->build_target >= 0 &&
        u->build_target < n) {
        const Unit *t = &units[u->build_target];
        if (t->alive == UNIT_ALIVE_ACTIVE && t->under_construction &&
            t->player_id == Units_LocalPlayer()) {
            *handle = u->build_target;
            return t;
        }
    }
    /* Every other command that names a unit: attack, guard, repair,
     * reclaim, load. The target field holds the handle. */
    int h = u->target;
    if (h < 0 || h >= n) return NULL;
    const Unit *t = &units[h];
    /* A target found by return fire may be one the player cannot see. */
    if (t->alive != UNIT_ALIVE_ACTIVE || !Units_IsVisibleToLocalPlayer(t)) return NULL;
    *handle = h;
    return t;
}

void HUD_SetPointerInfo(int unit, int feature) {
    g_ptr_unit = unit;
    g_ptr_feature = feature;
}

/* The FBI `name` is a character's own, such as a monarch's, then the
 * description, then the unit name. */
static const char *hud_unit_name(const UnitDef *d) {
    if (!d) return "";
    return d->display_name[0] ? d->display_name :
           d->description[0]  ? d->description  : d->unitname;
}

/* What the selected-unit panel shows: a name or none, the bar fills (0
 * draws an empty bar), the rank shield frame or -1, the kill tally and
 * the def whose portrait it may carry, -1 for none. */
typedef struct HUDInfoShown {
    const char *name;
    float       hp, mana;
    int         rank, kills, def_idx;
} HUDInfoShown;

static HUDInfoShown hud_info_shown(const GameWorld *world, HUDInfoPick pick) {
    HUDInfoShown o = { NULL, 0.0f, 0.0f, -1, 0, -1 };
    if (pick.kind == HUD_INFO_UNIT) {
        int n = 0;
        const Unit *units = Units_GetActive(&n);
        if (pick.index >= n || units[pick.index].alive != UNIT_ALIVE_ACTIVE) return o;
        const Unit *u = &units[pick.index];
        o.name = hud_unit_name(Units_GetDef(u->def_idx));
        o.def_idx = u->def_idx;
        if (u->max_health > 0) o.hp = (float)u->health / (float)u->max_health;
        /* Another side's unit shows no mana or kills (reported from play). */
        if (u->player_id == Units_LocalPlayer()) {
            float cur = 0.0f, max = 0.0f;
            if (Units_GetMana(pick.index, &cur, &max) && max > 0.0f) o.mana = cur / max;
            o.kills = u->kills;
        }
        o.rank = HUD_RankShieldFrame(Units_GetVeteranLevel(pick.index));
    } else if (pick.kind == HUD_INFO_FEATURE) {
        if (!world || pick.index >= world->feature_count) return o;
        const FeatureDef *fd = Features_GetByIndex(world->features[pick.index].global_idx);
        if (!fd) return o;
        o.name = fd->description[0] ? fd->description : fd->name;
        int hp = 0, max = 0;
        if (Features_InstanceHealth(world, pick.index, &hp, &max)) o.hp = (float)hp / (float)max;
    }
    return o;
}

/* The build button under the pointer, by the rects the last frame laid
 * out, or -1. */
static int hud_build_def_under_pointer(const TAK_Platform *plat) {
    if (!plat || !plat->has_focus) return -1;
    int mx = 0, my = 0;
    SDL_GetMouseState(&mx, &my);
    for (int i = 0; i < g_build_slots_count; i++) {
        const SDL_Rect *r = &g_build_slots_live[i].rect;
        if (mx >= r->x && mx < r->x + r->w && my >= r->y && my < r->y + r->h)
            return g_build_slots_live[i].def_idx;
    }
    return -1;
}

void HUD_Draw(TAK_Platform *plat, const GameWorld *world) {
    if (!plat || !plat->renderer) return;

    int sel_count = 0;
    const int *sel = Units_GetSelection(&sel_count);
    int have_sel = (sel && sel_count > 0);
    int tgt_handle = -1;
    const Unit *tgt = hud_selection_target(sel, sel_count, &tgt_handle);
    /* The selected-unit panel describes the pick, the rest the selection. */
    HUDInfoShown info = hud_info_shown(world, HUD_PickInfo(g_ptr_unit, g_ptr_feature,
                                                          sel, sel_count));
    /* No portrait of its own leaves the panel without one, never an
     * empty frame (reported from play). */
    const HudPixels *portrait = info.def_idx >= 0 ? portrait_pixels_for_def(info.def_idx)
                                                  : NULL;

    /* Forward mouse state to the runtime so hover frames update and
     * widget hit-testing works. The actual click dispatch happens in
     * HUD_HandleSidebarClick (called from ingame.c). Buttons in the
     * legacy dialog also light up on hover via this update call. */
    if (g_rt) {
        int mx = 0, my = 0;
        Uint32 b = (plat->has_focus ? SDL_GetMouseState(&mx, &my) : 0);
        int dx = 0, dy = 0;
        TAK_Platform_MapMouseToCanvas(plat, mx, my, &dx, &dy);
        char clicked[32] = {0};
        GUIRuntime_Update(g_rt, dx, dy,
                           (b & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0,
                           clicked, sizeof(clicked));
    }

    /* Frames that stay up no matter what is selected: the sidebar panel,
     * the bottom strip, the crystal ball and the mana readouts. Legacy's
     * idle pass hides every sidebar child EXCEPT CrystalBall/HelpText/
     * PositiveM/NegativeM and leaves the panel art itself alone
     * (legacy:151133-151166). The strip art is likewise never touched
     * by the null-unit refresh (legacy:152277-152296). */
    if (g_rt) {
        static const char *kAlwaysVisible[] = {
            "UnitMenu", "BottomBar", "BottomEnd", "UnitInfoGroup",
            "UnitInfo1", "UnitInfo2", "CrystalBall",
            "HelpText", "PositiveM", "NegativeM", NULL
        };
        for (int i = 0; kAlwaysVisible[i]; i++)
            GUIRuntime_SetWidgetVisible(g_rt, kAlwaysVisible[i], 1);
        GUIRuntime_SetWidgetVisible(g_rt, "UnitImage", portrait != NULL);
    }

    /* Per-unit button visibility — hide widgets the selected unit
     * doesn't have caps for. Mirrors legacy
     * legacy:150627+ where each cap bit toggles the
     * corresponding dialog widget's visibility flag. */
    if (g_rt) {
        const UnitDef *seldef_cap = Units_GetSelectedDef();
        /* A unit inspected from another side offers no orders. */
        int own = hud_selection_is_own();
        uint32_t caps = (seldef_cap && own) ? seldef_cap->cap_flags : 0;
        /* The order buttons, as HUD_SelectionCommands lists them for a host too. */
        HUDCommandInfo cmds[HUD_COMMANDS_MAX];
        int n_cmds = HUD_SelectionCommands(cmds, HUD_COMMANDS_MAX);
        for (int i = 0; i < n_cmds; i++)
            GUIRuntime_SetWidgetVisible(g_rt, cmds[i].widget, cmds[i].shown);
        GUIRuntime_SetWidgetVisible(g_rt, "BuildMenu", (caps & UNIT_CAP_BUILDER) != 0);

        /* Unit-info panels. With nothing to describe the name, the rank
         * pip and the kill tally go (legacy:152277-152296, 152496-152506).
         * The second describes the selection's TARGET (legacy:152140-152143). */
        int show_xp = info.rank >= 0;
        int tgt_rank = (tgt && tgt_handle >= 0)
                     ? HUD_RankShieldFrame(Units_GetVeteranLevel(tgt_handle)) : -1;
        if (g_panel1_n > 0) {
            for (int i = 0; i < g_panel1_n; i++) {
                int show = info.name != NULL;
                if (g_panel1[i].is_bar)   show = 1;
                if (g_panel1[i].is_xp)    show = show_xp;
                /* The kill tally shows at one kill and up (legacy:152496-152506). */
                if (g_panel1[i].is_kills) show = info.kills > 0;
                GUIRuntime_SetWidgetVisibleAt(g_rt, g_panel1[i].index, show);
            }
            /* The same routine refreshes both panels
             * (legacy:152113-152143). Panel 2 shows the target's
             * rank and kills the same way panel 1 does for the
             * selected unit. */
            int tgt_own = tgt && tgt->player_id == Units_LocalPlayer();
            int tgt_kills = tgt ? tgt->kills : 0;
            for (int i = 0; i < g_panel2_n; i++) {
                int show = tgt != NULL;
                if (g_panel2[i].is_bar)           show = 1;
                if (show && g_panel2[i].is_xp)    show = tgt_rank >= 0;
                if (show && g_panel2[i].is_kills) show = tgt_own && tgt_kills > 0;
                GUIRuntime_SetWidgetVisibleAt(g_rt, g_panel2[i].index, show);
            }
        } else {
            /* No panel groups in this dialog, drive the set by name. */
            GUIRuntime_SetWidgetVisible(g_rt, "UnitText", info.name != NULL);
            GUIRuntime_SetWidgetVisible(g_rt, "HealthBar", 1);
            GUIRuntime_SetWidgetVisible(g_rt, "ManaBar", 1);
            GUIRuntime_SetWidgetVisible(g_rt, "KillCount", info.kills > 0);
            GUIRuntime_SetWidgetVisible(g_rt, "Experience", show_xp);
        }
        if (show_xp)
            GUIRuntime_SetFrameOverride(g_rt, "Experience", info.rank);
        /* The target's shield after, since the override above names both. */
        for (int i = 0; tgt_rank >= 0 && i < g_panel2_n; i++)
            if (g_panel2[i].is_xp)
                GUIRuntime_SetFrameOverrideAt(g_rt, g_panel2[i].index, tgt_rank);
    }

    /* Per-frame: keep the aggression + active-weapon buttons visually
     * synced with the selected unit's state. Mirror legacy
     * the legacy reference ~150870: active button → frame 1 ("pressed"),
     * inactive → frame 2 ("rest"). For weapon buttons the active slot
     * gets frame 1 too. We use SetFrameOverride so the selected
     * posture stays highlighted regardless of hover. */
    if (g_rt) {
        int aggro = Units_GetSelectedAggroMode();
        /* Aggression buttons (type GUI_WT_BUTTON 4, 3-frame) — pressed
         * frame is index 1 (legacy convention for BUTTONs). For
         * weapon-mode buttons we DON'T override the frame: pick_frame
         * already returns the rest icon (frame 2 for WINDOW) and
         * forcing frame 1 just shows the empty highlight overlay.
         * Active state for weapons is communicated via a halo border
         * drawn separately below. */
        /* The stance and gate pairs are stage buttons. The original
         * sets their frame outright every update: 1 for the state the
         * unit is in, 2 for the others (legacy:150868, legacy:150925).
         * Frame 0 is the disabled slot. Leaving the others with no
         * override showed that dark slot until the mouse arrived. */
        int gate_state = Units_SelectedOnOffState();
        int cloak_state = Units_SelectedCloakState();
        struct { const char *name; int active; } toggles[] = {
            { "Offensive",       aggro == UNIT_AGGRO_OFFENSIVE },
            { "Defensive",       aggro == UNIT_AGGRO_DEFENSIVE },
            { "Passive",         aggro == UNIT_AGGRO_PASSIVE   },
            /* The switch's state is the lit one (legacy:150430). */
            { "Active",          gate_state == 1 },
            { "Inactive",        gate_state == 0 },
            /* And the cloak order the selection holds (legacy:150974-151000). */
            { "Cloaked",         cloak_state == 1 },
            { "Uncloaked",       cloak_state == 0 },
        };
        for (size_t i = 0; i < sizeof(toggles)/sizeof(toggles[0]); i++) {
            const GUIWidget *w = GUIRuntime_WidgetByName(g_rt, toggles[i].name);
            if (!w) continue;
            int frame = -1;
            if (w->num_frames >= 3)      frame = toggles[i].active ? 1 : 2;
            else if (w->num_frames == 2) frame = toggles[i].active ? 1 : 0;
            GUIRuntime_SetFrameOverride(g_rt, toggles[i].name, frame);
        }
        /* Weapon buttons keep their rest icon. The active slot is
         * marked with a halo once the dialog has rendered. */
        for (int i = 0; i < HUD_NUM_WEAPON_WIDGETS; i++)
            GUIRuntime_SetFrameOverride(g_rt, g_weapon_widgets[i], 0);

        /* Push live unit + economy strings into the authored label
         * widgets so they render in the dialog's bottom strip at the
         * exact authored positions, with the legacy fonts. This
         * matches what the legacy engine does. The .gui doesn't know
         * the unit, the engine refreshes label text every
         * frame from selection state (legacy:152219+). With no unit the
         * labels go empty so the authored placeholder never shows. */
        const char *unit_status = NULL;
        if (have_sel) {
            const char *key = Units_GetSelectedMission();
            unit_status = key ? Translate_Find(&g_missions, key) : NULL;
            if (!unit_status) unit_status = Units_GetSelectedStatus();
        }
        GUIRuntime_SetWidgetText(g_rt, "UnitText", info.name ? info.name : "");
        if (g_target_text >= 0)
            GUIRuntime_SetWidgetTextAt(g_rt, g_target_text,
                                       tgt ? hud_unit_name(Units_GetDef(tgt->def_idx)) : "");
        /* A building that can turn says how while it is armed. */
        if (HUD_BuildHint()) unit_status = HUD_BuildHint();
        GUIRuntime_SetWidgetText(g_rt, "ActionText",
                                  unit_status ? unit_status : "");
        {
            /* The unit's own kills, for your units only and hidden at
             * zero (legacy:152496-152506). */
            char kbuf[8] = "";
            if (info.kills > 0) snprintf(kbuf, sizeof(kbuf), "%d", info.kills);
            GUIRuntime_SetWidgetText(g_rt, "KillCount", kbuf);
        }
        if (g_target_kills >= 0) {
            char tbuf[8] = "";
            if (tgt && tgt->player_id == Units_LocalPlayer() && tgt->kills > 0)
                snprintf(tbuf, sizeof(tbuf), "%d", tgt->kills);
            GUIRuntime_SetWidgetTextAt(g_rt, g_target_kills, tbuf);
        }

        /* HelpText shows the help of the widget under the cursor
         * (legacy:148835-148893): a build button's name and price, else
         * "Carrying N" for a loaded transport (legacy:152081-152089),
         * else "Mana" over "cur/max", cur clamped (legacy:152100-152110). */
        {
            char help[96] = "";
            const UnitDef *sd = Units_GetSelectedDef();
            int cargo = (sd && (sd->cap_flags & UNIT_CAP_TRANSPORT))
                      ? Units_GetSelectedCargoCount() : 0;
            int hover_def = hud_build_def_under_pointer(plat);
            if (hover_def >= 0) {
                (void)HUD_BuildButtonHelp(hover_def, help, sizeof(help));
            } else if (cargo > 0) {
                snprintf(help, sizeof(help), "%s %d", g_msg_carrying, cargo);
            } else if (world) {
                int me = Units_LocalPlayer();
                int32_t pool     = Economy_GetMana(&world->economy, me);
                int32_t pool_max = Economy_GetMaxMana(&world->economy, me);
                if (pool > pool_max) pool = pool_max;
                snprintf(help, sizeof(help), "%s\n%d/%d",
                         g_msg_mana, pool, pool_max);
            }
            GUIRuntime_SetWidgetText(g_rt, "HelpText", help);
        }

        if (world) {
            char buf[24];
            int me = Units_LocalPlayer();
            int32_t income = Economy_GetRegenRate(&world->economy, me);
            int32_t spend  = Economy_GetSpend    (&world->economy, me);
            snprintf(buf, sizeof(buf), "+%d", income);
            GUIRuntime_SetWidgetText(g_rt, "PositiveM", buf);
            snprintf(buf, sizeof(buf), "-%d", spend);
            GUIRuntime_SetWidgetText(g_rt, "NegativeM", buf);
        }
    }

    /* Compose the dialog now that every widget's visibility, frame and
     * text is current for THIS frame. Rendering first would paint the
     * previous frame's state and leave placeholders up for a frame. */
    /* The gauges are progress bars: the strip clipped to the value
     * (legacy:152266, the ManaBar and HealthBar are AnimProgressBars).
     * Health from the unit, mana from the unit's own reserve. */
    {
        float hp_frac = info.hp, mana_frac = info.mana;
        g_gauge_health = hp_frac;
        g_gauge_mana   = mana_frac;
        /* The crystal ball is the player's pool: its frame is the pool
         * fraction scaled to the sheet's last frame (legacy:152158). */
        if (g_rt && world) {
            int me = Units_LocalPlayer();
            int32_t pool = Economy_GetMana(&world->economy, me);
            int32_t pool_max = Economy_GetMaxMana(&world->economy, me);
            float pf = (pool_max > 0) ? (float)pool / (float)pool_max : 0.0f;
            if (pf < 0.0f) pf = 0.0f;
            if (pf > 1.0f) pf = 1.0f;
            g_gauge_pool = pf;
            const GUIWidget *ball = GUIRuntime_WidgetByName(g_rt, "CrystalBall");
            if (ball && ball->num_frames > 1) {
                int frame = (int)(pf * (float)(ball->num_frames - 1) + 0.5f);
                GUIRuntime_SetFrameOverride(g_rt, "CrystalBall", frame);
            }
        }
        if (g_rt && g_idx_health_bar >= 0)
            GUIRuntime_SetFillFractionAt(g_rt, g_idx_health_bar, hp_frac);
        if (g_rt && g_idx_mana_bar >= 0)
            GUIRuntime_SetFillFractionAt(g_rt, g_idx_mana_bar, mana_frac);
    }
    {
        float hp = 0.0f, mana = 0.0f, cur = 0.0f, max = 0.0f;
        if (tgt) {
            if (tgt->max_health > 0)
                hp = (float)tgt->health / (float)tgt->max_health;
            if (tgt->player_id == Units_LocalPlayer() &&
                Units_GetMana(tgt_handle, &cur, &max) && max > 0.0f)
                mana = cur / max;
        }
        if (g_rt) {
            GUIRuntime_SetFillFractionAt(g_rt, g_target_health_bar, hp);
            GUIRuntime_SetFillFractionAt(g_rt, g_target_mana_bar, mana);
        }
    }
    if (g_rt) GUIRuntime_Render(g_rt);

    /* Per-weapon button icons. Each magic-button widget gets the
     * SELECTED unit's per-weapon icon JPEG blitted on top of the
     * dialog's render at the widget's authored rect. Mirrors
     * `legacy:250088+` (weapon TDF reads `buttonimageup`/`down`/
     * `selected`/`disabled` and resolves to
     * `data/anims/weaponpic/<name>.jpg`). The active weapon uses
     * `icon_selected`, others use `icon_up`. We blit straight into
     * UI_Offscreen so the icon lands in the same compositing layer as
     * the dialog widgets. */
    if (g_rt) {
        /* A foreign unit's weapons are not shown. */
        const UnitDef *seldef = hud_selection_is_own() ? Units_GetSelectedDef()
                                                       : NULL;
        SDL_Surface *off      = UI_Offscreen();
        for (int i = 0; i < HUD_NUM_WEAPON_WIDGETS; i++) {
            const char *wname = g_weapon_widgets[i];
            int state = hud_weapon_button_state(i);
            if (state < 0 || !seldef) continue;
            int active = (state == 1);

            const UnitWeapon *wp = &seldef->weapons[i];
            const char *icon_name = state == 0 ? wp->icon_disabled
                                  : active     ? wp->icon_selected
                                               : wp->icon_up;
            if (!icon_name || !icon_name[0]) icon_name = wp->icon_up;
            if (!icon_name || !icon_name[0]) continue;

            const HudPixels *icon = weapon_icon_load(icon_name);
            if (!icon || !off) continue;

            SDL_Rect dlg_r;
            if (!find_widget_rect(&dlg_r, wname)) continue;
            hud_blit_pixels(icon, off, &dlg_r);

            if (active) {
                SDL_Rect win = dialog_to_window(plat, dlg_r);
                SDL_Rect halo = { win.x - 2, win.y - 2,
                                   win.w + 4, win.h + 4 };
                SDL_SetRenderDrawColor(plat->renderer, 240, 220, 90, 255);
                SDL_RenderDrawRect(plat->renderer, &halo);
            }
        }
    }

    /* Rebuild the live action-button hit-rect list from the dialog
     * each frame using the central widget→mode binding table. The
     * legacy araingame.gui authors widget names (MOVE/ATTACK/GUARD/
     * PATROL/STOP/Offensive/Defensive/Passive/PrimaryWeapon/etc.); we
     * walk every binding and capture whichever ones the loaded dialog
     * actually has. Yellow halo on the rect of the *targeting* mode
     * currently active. */
    g_action_slot_count = 0;
    if (g_rt) {
        for (size_t i = 0;
             i < HUD_NUM_BUTTON_BINDINGS &&
             g_action_slot_count < (int)(sizeof(g_action_slots)/sizeof(g_action_slots[0]));
             i++) {
            SDL_Rect r;
            if (!find_widget_rect(&r, g_button_bindings[i].widget_name)) continue;
            /* Paired buttons share a rect (LOAD/CLEAR, UNLOAD/HEAL);
             * without this the hidden one wins the hit test and the
             * broom armed UNLOAD. */
            if (GUIRuntime_WidgetHidden(g_rt, g_button_bindings[i].widget_name))
                continue;
            SDL_Rect win = dialog_to_window(plat, r);
            g_action_slots[g_action_slot_count].rect = win;
            g_action_slots[g_action_slot_count].mode = g_button_bindings[i].mode;
            g_action_slots[g_action_slot_count].widget_name =
                g_button_bindings[i].widget_name;
            g_action_slot_count++;

            if (g_cmd_mode == g_button_bindings[i].mode &&
                HUD_IsTargetingMode(g_cmd_mode))
            {
                SDL_Rect halo = { win.x - 2, win.y - 2,
                                   win.w + 4, win.h + 4 };
                SDL_SetRenderDrawColor(plat->renderer, 240, 220, 90, 255);
                SDL_RenderDrawRect(plat->renderer, &halo);
            }
        }
    }

    /* The described unit's portrait JPG. The name and status strings
     * ride the authored label widgets above, so nothing is drawn twice. */
    if (portrait) {
        /* Portrait into the UnitImage widget rect. We blit into the
         * UI canvas (UI_Offscreen) rather than direct-to-renderer so
         * the portrait sits in the SAME compositing layer as the
         * dialog widgets — otherwise the empty UnitPic frame from the
         * .gui draws on top of any renderer-side blit. The widget rect
         * is in dialog 640×480 space; we blit at that exact rect, then
         * the platform-present scales the entire canvas to the window. */
        if (g_rect_have_unit_image) {
            SDL_Surface *off = UI_Offscreen();
            if (off) {
                SDL_Rect dst = g_rect_unit_image;
                hud_blit_pixels(portrait, off, &dst);
            }
        }

        /* The portrait frame is authored after the unit name and its art
         * reaches into the name's cell, so the name goes back on top. */
        if (g_rt && g_idx_unit_text >= 0) GUIRuntime_DrawTextAt(g_rt, g_idx_unit_text);
        /* The rank shield is authored after the portrait and sits on its
         * corner, so it goes back on top too. */
        for (int i = 0; g_rt && g_rect_have_unit_image && i < GUIRuntime_NumWidgets(g_rt); i++) {
            const GUIWidget *w = GUIRuntime_WidgetAt(g_rt, i);
            if (w && tak_stricmp(w->name, "Experience") == 0 &&
                SDL_HasIntersection(&w->rect, &g_rect_unit_image))
                GUIRuntime_DrawWidgetAt(g_rt, i);
        }
    }

    /* ── Build menu (visible when a builder is selected) ──────────
     *
     * Per-builder canbuild list comes from Units_GetBuildables. Each
     * buildable's portrait JPG goes into a button. Legacy sizes the
     * button from the BuildMenu widget's rect (64x48 default,
     * legacy:150127-150145), takes the column count from the play
     * area's width and the baseline from the bottom strip's top
     * (legacy:150187-150214), then fills left to right and stacks
     * upward from that baseline (legacy:150288-150310). */
    g_build_slots_count = 0;
    {
        int sel_count2 = 0;
        const int *sel2 = Units_GetSelection(&sel_count2);
        if (sel2 && sel_count2 > 0) {
            int handle = sel2[0];
            extern int g_units_get_def_idx(int handle);
            int sel_def = g_units_get_def_idx(handle);
            const UnitDef *sd = Units_GetDef(sel_def);
            /* One-time print when the selection's def changes so we
             * can see in stderr whether cap_flags is recognised as a
             * builder for the current unit. */
            static int last_logged_def = -2;
            if (sd && sel_def != last_logged_def) {
                fprintf(stderr,
                    "HUD: selected def=%d (%s) cap_flags=0x%x builder=%d\n",
                    sel_def, sd->unitname, sd->cap_flags,
                    (sd->cap_flags & UNIT_CAP_BUILDER) ? 1 : 0);
                last_logged_def = sel_def;
            }
            if (sd && (sd->cap_flags & UNIT_CAP_BUILDER) &&
                hud_selection_is_own()) {
                /* (Re)build the cached buildables list when selection
                 * changes its def. */
                if (sel_def != g_build_list_for_def) {
                    g_build_list_n = Units_GetBuildables(
                        sel_def, g_build_list,
                        (int)(sizeof(g_build_list)/sizeof(g_build_list[0])));
                    g_build_list_for_def = sel_def;
                    fprintf(stderr, "HUD: build list for def=%d -> %d entries\n",
                            sel_def, g_build_list_n);
                }
                SDL_Rect cell;
                if (!find_widget_rect(&cell, "BuildMenu") ||
                    cell.w <= 0 || cell.h <= 0) {
                    cell.w = 64;   /* legacy:150140-150143 fallback */
                    cell.h = 48;
                }
                int cols = (cell.w > 0) ? g_viewport_dlg.w / cell.w : 1;
                if (cols < 1) cols = 1;
                const int baseline = g_strip_top;
                SDL_Surface *off = UI_Offscreen();
                for (int b = 0; b < g_build_list_n; b++) {
                    SDL_Rect dlg_rect = {
                        (b % cols) * cell.w,
                        baseline - (b / cols + 1) * cell.h,
                        cell.w, cell.h
                    };
                    /* Dark recess in canvas. */
                    if (off) {
                        SDL_Rect fill = dlg_rect;
                        SDL_FillRect(off, &fill,
                            SDL_MapRGBA(off->format, 30, 24, 16, 255));
                        const HudPixels *port = portrait_pixels_for_def(g_build_list[b]);
                        if (port) {
                            SDL_Rect dst = dlg_rect;
                            hud_blit_pixels(port, off, &dst);
                        }
                        if (Units_TypeCapReached(Units_LocalPlayer(), g_build_list[b]))
                            hud_grey_rect(off, dlg_rect);
                    }
                    HUDBuildSlot *bs = &g_build_slots_live[g_build_slots_count++];
                    bs->dlg     = dlg_rect;
                    bs->rect    = dialog_to_window(plat, dlg_rect);
                    bs->def_idx = g_build_list[b];
                    bs->badge.x = bs->badge.y = 0;
                    bs->badge.w = bs->badge.h = 0;

                    /* Queued count, drawn inside the button. Legacy sets
                     * it as the build button's own label text
                     * (legacy:149903-149945) using the button font it
                     * creates the widget with (legacy:150251). */
                    char badge[12];
                    if (HUD_QueueBadgeText(handle, bs->def_idx, badge,
                                           sizeof(badge)) &&
                        off && g_font_badge) {
                        SDL_Rect br;
                        br.x = dlg_rect.x + 3;
                        br.y = dlg_rect.y + 2;
                        br.w = Font_MeasureString(g_font_badge, badge);
                        br.h = Font_LineHeight(g_font_badge);
                        if (br.w > dlg_rect.w - 4) br.w = dlg_rect.w - 4;
                        if (br.h > dlg_rect.h - 4) br.h = dlg_rect.h - 4;
                        Font_DrawString(g_font_badge, off, br.x, br.y, badge);
                        bs->badge = br;
                    }

                    if (g_cmd_mode == HUD_CMD_PLACE_BUILD &&
                        g_build_def_idx == g_build_list[b])
                    {
                        SDL_Rect halo = { bs->rect.x - 2, bs->rect.y - 2,
                                           bs->rect.w + 4, bs->rect.h + 4 };
                        SDL_SetRenderDrawColor(plat->renderer, 240, 220, 90, 255);
                        SDL_RenderDrawRect(plat->renderer, &halo);
                    }
                    if (g_build_slots_count >=
                        (int)(sizeof(g_build_slots_live)/sizeof(g_build_slots_live[0])))
                        break;
                }
            } else {
                /* Selection lost builder cap — clear the cached list so
                 * a future builder selection rebuilds it. */
                g_build_list_for_def = -1;
                g_build_list_n = 0;
            }
        } else {
            g_build_list_for_def = -1;
            g_build_list_n = 0;
        }
    }
}

/* ── Command-mode interaction ──────────────────────────────────────── */

int HUD_GetCommandMode(void) { return g_cmd_mode; }
void HUD_ClearCommandMode(void) {
    g_cmd_mode = HUD_CMD_NONE;
    g_build_def_idx = -1;
    g_build_repeat = 0;
}
void HUD_SetCommandMode(int mode) {
    g_cmd_mode = mode;
    if (mode != HUD_CMD_PLACE_BUILD) {
        g_build_def_idx = -1;
        g_build_repeat = 0;
    }
}

int  HUD_GetBuildPlacementDefIdx(void) {
    return (g_cmd_mode == HUD_CMD_PLACE_BUILD) ? g_build_def_idx : -1;
}
void HUD_BeginBuildPlacement(int def_idx) {
    HUD_BeginBuildPlacementRepeat(def_idx, 0);
}

void HUD_BeginBuildPlacementRepeat(int def_idx, int repeat) {
    g_build_def_idx = def_idx;
    g_build_facing = 0;
    g_build_repeat = repeat && Units_DefCanRepeat(def_idx);
    g_cmd_mode = HUD_CMD_PLACE_BUILD;
}

int HUD_BuildPlacementRepeats(void) {
    return g_cmd_mode == HUD_CMD_PLACE_BUILD && g_build_repeat;
}

/* The keys of a turn action as the hint names them, "R or ]". */
static void hud_turn_keys(KeyAction a, char *out, size_t cap) {
    out[0] = '\0';
    for (int s = 0; s < KEYBIND_SLOTS; s++) {
        KeyChord c = Keybinds_Get(a, s);
        char text[32];
        if (!c.key) continue;
        Keybinds_ChordText(c, 0, text, (int)sizeof(text));
        size_t n = strlen(out);
        snprintf(out + n, cap - n, "%s%s", n ? " or " : "", text);
    }
}

const char *HUD_BuildHint(void) {
    if (!g_build_turn_allowed || HUD_GetBuildPlacementDefIdx() < 0 ||
        !Units_DefCanTurn(HUD_GetBuildPlacementDefIdx()))
        return NULL;
    static char hint[96];
    char cw[40], ccw[40];
    hud_turn_keys(KA_TURN_BUILDING_CW, cw, sizeof(cw));
    hud_turn_keys(KA_TURN_BUILDING_CCW, ccw, sizeof(ccw));
    if (!cw[0] && !ccw[0]) return NULL;
    snprintf(hint, sizeof(hint), "%s turns it, %s turns it back",
             cw[0] ? cw : "No key", ccw[0] ? ccw : "no key");
    return hint;
}

void HUD_SetBuildTurning(int allowed) {
    g_build_turn_allowed = allowed ? 1 : 0;
    if (!g_build_turn_allowed) g_build_facing = 0;
}

int HUD_GetBuildFacing(void) {
    if (g_cmd_mode != HUD_CMD_PLACE_BUILD || !g_build_turn_allowed) return 0;
    return Units_DefFacing(g_build_def_idx, g_build_facing);
}

void HUD_SetBuildFacing(int facing) {
    g_build_facing = g_build_turn_allowed ? (facing & 3) : 0;
}

int HUD_TurnBuild(int step) {
    if (g_cmd_mode != HUD_CMD_PLACE_BUILD || !g_build_turn_allowed ||
        !Units_DefCanTurn(g_build_def_idx))
        return 0;
    g_build_facing = (g_build_facing + (step < 0 ? 3 : 1)) & 3;
    return 1;
}

int HUD_IsTargetingMode(int mode) {
    /* Targeting modes hold the cursor and wait for a world-click.
     * Immediate modes execute on the button-click and clear. The
     * legacy distinction is whether the engine sets a "pending order"
     * cursor (the legacy reference ~151328 Console_RegisterHotkeys
     * branch) or fires the order directly. */
    switch (mode) {
        case HUD_CMD_MOVE:
        case HUD_CMD_ATTACK:
        case HUD_CMD_GUARD:
        case HUD_CMD_PATROL:
        case HUD_CMD_LOAD:
        case HUD_CMD_UNLOAD:
        case HUD_CMD_HEAL:
        case HUD_CMD_CLEAR:
        case HUD_CMD_RESURRECT:
        case HUD_CMD_PLACE_BUILD:
            return 1;
        default:
            return 0;
    }
}

/* ── Introspection (layout + widget state, for tests) ──────────────── */

int HUD_WidgetHidden(const char *name) {
    return g_rt ? GUIRuntime_WidgetHidden(g_rt, name) : 0;
}

GUIRuntime *HUD_DebugRuntime(void) { return g_rt; }

int HUD_WidgetFrame(const char *name) {
    return g_rt ? GUIRuntime_DrawnFrame(g_rt, name) : -1;
}

int HUD_WidgetText(const char *name, char *out, size_t cap) {
    if (!g_rt || !out || !cap) return 0;
    const GUIWidget *w = GUIRuntime_WidgetByName(g_rt, name);
    if (!w) return 0;
    snprintf(out, cap, "%s", w->display_text);
    return 1;
}

void HUD_GetGaugeFractions(float *out_health, float *out_mana, float *out_pool) {
    if (out_health) *out_health = g_gauge_health;
    if (out_mana)   *out_mana   = g_gauge_mana;
    if (out_pool)   *out_pool   = g_gauge_pool;
}

int HUD_GetUnitInfoRects(SDL_Rect *out_text, SDL_Rect *out_image) {
    if (!g_rect_have_unit_text || !g_rect_have_unit_image) return 0;
    if (out_text)  *out_text  = g_rect_unit_text;
    if (out_image) *out_image = g_rect_unit_image;
    return 1;
}

int HUD_BuildSlotCount(void) { return g_build_slots_count; }

int HUD_WidgetVisible(const char *name) {
    return g_rt && name && GUIRuntime_WidgetByName(g_rt, name) &&
           !GUIRuntime_WidgetHidden(g_rt, name);
}

int HUD_GetActionButtonRect(int mode, SDL_Rect *out) {
    for (int i = 0; i < g_action_slot_count; i++) {
        if (g_action_slots[i].mode != mode) continue;
        if (out) *out = g_action_slots[i].rect;
        return 1;
    }
    return 0;
}

int HUD_GetBuildSlotDialogRect(int slot, SDL_Rect *out, int *out_def_idx) {
    if (slot < 0 || slot >= g_build_slots_count || !out) return 0;
    *out = g_build_slots_live[slot].dlg;
    if (out_def_idx) *out_def_idx = g_build_slots_live[slot].def_idx;
    return 1;
}

int HUD_GetQueueBadgeDialogRect(int slot, SDL_Rect *out) {
    if (slot < 0 || slot >= g_build_slots_count || !out) return 0;
    if (g_build_slots_live[slot].badge.w <= 0) return 0;
    *out = g_build_slots_live[slot].badge;
    return 1;
}

int HUD_HeldKeys(const uint8_t *keys) {
    if (!keys) return 0;
    int held = 0;
    if (keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT]) held |= HUD_HELD_SHIFT;
    if (keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL])   held |= HUD_HELD_CTRL;
    return held;
}

uint16_t HUD_BuildCountFor(int held) {
    if (held & HUD_HELD_CTRL) return (uint16_t)TAK_FACTORY_ALL;
    if (held & HUD_HELD_SHIFT) return 5;
    return 1;
}

int HUD_BuildButtonHelp(int def_idx, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = 0;
    const UnitDef *d = Units_GetDef(def_idx);
    if (!d) return 0;
    hud_load_messages();
    const char *name = d->display_name[0] ? d->display_name
                     : d->description[0] ? d->description : d->unitname;
    snprintf(out, cap, "%s\n%s %d", name, g_msg_cost, d->build_cost);
    return 1;
}

int HUD_RankShieldFrame(int level) {
    /* Level over the cap of 10, times the three shields, truncated
     * (legacy:152441-152450). Rank 0 shows none. */
    int rank = level * 3 / 10;
    if (rank > 3) rank = 3;
    return rank > 0 ? rank - 1 : -1;
}

uint16_t HUD_BuildCountArg(void) {
    return HUD_BuildCountFor(HUD_HeldKeys(SDL_GetKeyboardState(NULL)));
}

int HUD_QueueBadgeText(int factory, int def_idx, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    out[0] = 0;
    /* A factory's run without end, or a builder's summons
     * (legacy:149922-149929). */
    if (Units_FactoryRepeatOf(factory) == def_idx) {
        snprintf(out, cap, "+++");
        return 1;
    }
    int qn = Units_FactoryQueuedCountForDef(factory, def_idx);
    if (qn <= 0) return 0;
    snprintf(out, cap, "%d", qn);
    return 1;
}

/* The kind a right click on a walking builder's button drops. */
static int g_drop_def = -1;

static int hud_holds_build_of(int handle, int target_handle) {
    (void)target_handle;
    return Units_BuildOrderCountForDef(handle, g_drop_def) > 0;
}

int HUD_BuildButtonRightClick(int def_idx) {
    int n_sel = 0;
    const int *sel = Units_GetSelection(&n_sel);
    if (!sel || n_sel <= 0 || !hud_selection_is_own()) return 0;
    const UnitDef *sd = Units_GetSelectedDef();
    /* A builder that walks drops every build order of the kind, the one
     * in hand too (legacy:150067-150093), and each selected one does, as
     * one click sends them all. A factory drops as many as the keys say. */
    int walks = sd && sd->max_velocity > 0.0f;
    int queued = 0;
    if (walks)
        for (int s = 0; s < n_sel; s++) queued += Units_BuildOrderCountForDef(sel[s], def_idx);
    else
        queued = Units_FactoryQueuedCountForDef(sel[0], def_idx);
    uint16_t count = walks ? (uint16_t)TAK_FACTORY_ALL : HUD_BuildCountArg();
    g_drop_def = def_idx;
    /* The click is heard now and the queue changes on the tick. */
    int sent = queued <= 0 ? -1
             : walks ? TAK_Cmd_EmitSelectionWhere(TAK_CMD_FACTORY_DEQUEUE, 0, 0, -1,
                                                  (uint16_t)def_idx, count,
                                                  hud_holds_build_of)
                     : TAK_Cmd_EmitUnit(TAK_CMD_FACTORY_DEQUEUE, sel[0], 0, 0, -1,
                                        (uint16_t)def_idx, count);
    if (sent != 0) return 0;
    GameSound_PlayUI("subbuild");   /* queue shrank (legacy:39328) */
    return 1;
}

int HUD_HandleSidebarRightClick(int win_x, int win_y, TAK_Platform *plat) {
    (void)plat;
    for (int i = 0; i < g_build_slots_count; i++) {
        const HUDBuildSlot *bs = &g_build_slots_live[i];
        if (win_x < bs->rect.x || win_x >= bs->rect.x + bs->rect.w) continue;
        if (win_y < bs->rect.y || win_y >= bs->rect.y + bs->rect.h) continue;
        (void)HUD_BuildButtonRightClick(bs->def_idx);
        return 1;
    }
    return 0;
}

/* A widget click plays the wav the .gui names for it, at 0x55 and
 * priority 4 (legacy:332867). Silent widgets stay silent. */
static void hud_play_widget_sound(const char *widget_name) {
    if (!g_rt || !widget_name) return;
    const GUIWidget *w = GUIRuntime_WidgetByName(g_rt, widget_name);
    if (!w || !w->sound[0]) return;
    GameSound_Play2D(w->sound, 0x55, 4);
}

const char *HUD_WidgetSound(const char *widget_name) {
    if (!g_rt || !widget_name) return NULL;
    const GUIWidget *w = GUIRuntime_WidgetByName(g_rt, widget_name);
    return (w && w->sound[0]) ? w->sound : NULL;
}

int HUD_ActionSlotCenter(int mode, int *out_x, int *out_y) {
    for (int i = 0; i < g_action_slot_count; i++) {
        const HUDActionSlot *s = &g_action_slots[i];
        if (s->mode != mode) continue;
        if (out_x) *out_x = s->rect.x + s->rect.w / 2;
        if (out_y) *out_y = s->rect.y + s->rect.h / 2;
        return 1;
    }
    return 0;
}

/* One press of an action button, from a click or from its key. A
 * disabled button takes no input (legacy:329637-329640). */
static void hud_press_button(int mode, const char *widget_name) {
    if ((mode == HUD_CMD_W_PRIMARY || mode == HUD_CMD_W_SECONDARY ||
         mode == HUD_CMD_W_SET_SPEC) &&
        hud_weapon_button_state(mode - HUD_CMD_W_PRIMARY) == 0)
        return;

    hud_play_widget_sound(widget_name);

    /* Targeting modes set g_cmd_mode and wait for a world click.
     * Pressing the same button again toggles off. */
    if (HUD_IsTargetingMode(mode)) {
        g_cmd_mode = (g_cmd_mode == mode) ? HUD_CMD_NONE : mode;
        return;
    }

    /* A standing fire order also confirms itself (legacy:151700). */
    if (mode == HUD_CMD_AGGRO_OFF || mode == HUD_CMD_AGGRO_DEF ||
        mode == HUD_CMD_AGGRO_PAS) {
        GameSound_PlayUI("setfireorders");
    }

    /* Immediate-action modes dispatch through the unit selection
     * commands directly. Mirrors legacy NetPacket_Method03 which
     * fires the order without a pending-cursor state. */
    HUD_TriggerCommand(mode);
}

int HUD_OrderShown(int mode) { return hud_mode_shown(mode); }

int HUD_PressOrder(int mode) {
    if (!hud_mode_shown(mode)) return 0;
    /* No button to press: the key arms it and a second press disarms. */
    if (mode == HUD_CMD_RESURRECT) {
        g_cmd_mode = (g_cmd_mode == mode) ? HUD_CMD_NONE : mode;
        return 1;
    }
    for (size_t i = 0; i < HUD_NUM_BUTTON_BINDINGS; i++) {
        if (g_button_bindings[i].mode != mode) continue;
        hud_press_button(mode, g_button_bindings[i].widget_name);
        return 1;
    }
    return 0;
}

int HUD_HandleSidebarClick(int win_x, int win_y, TAK_Platform *plat) {
    return HUD_HandleSidebarClickHeld(win_x, win_y, plat,
                                      HUD_HeldKeys(SDL_GetKeyboardState(NULL)));
}

int HUD_HandleSidebarClickHeld(int win_x, int win_y, TAK_Platform *plat,
                               int held) {
    (void)plat;
    /* Build-menu icons take precedence — they sit in the lower
     * sidebar region and would otherwise miss the action-slot table. */
    for (int i = 0; i < g_build_slots_count; i++) {
        const HUDBuildSlot *bs = &g_build_slots_live[i];
        if (win_x < bs->rect.x || win_x >= bs->rect.x + bs->rect.w) continue;
        if (win_y < bs->rect.y || win_y >= bs->rect.y + bs->rect.h) continue;
        /* A greyed card takes no press. */
        if (Units_TypeCapReached(Units_LocalPlayer(), bs->def_idx)) return 1;
        /* Factory (immobile builder) producing a mobile unit: enqueue
         * in-yard, no placement ghost — legacy queue counts. */
        {
            int n_sel = 0;
            const int *sel = Units_GetSelection(&n_sel);
            const UnitDef *bd = Units_GetDef(bs->def_idx);
            const UnitDef *sd = Units_GetSelectedDef();
            if (n_sel > 0 && bd && sd && hud_selection_is_own() &&
                sd->max_velocity <= 0.0f && bd->max_velocity > 0.0f) {
                TAK_Cmd_EmitUnit(TAK_CMD_FACTORY_ENQUEUE, sel[0], 0, 0, -1,
                                 (uint16_t)bs->def_idx, HUD_BuildCountFor(held));
                GameSound_PlayUI("addbuild");
                return 1;
            }
        }
        /* Ctrl on a unit summons it without end (legacy:150077-150084). */
        HUD_BeginBuildPlacementRepeat(bs->def_idx, (held & HUD_HELD_CTRL) != 0);
        GameSound_PlayUI("addbuild");   /* legacy queue-add cue (:150087) */
        return 1;
    }
    for (int i = 0; i < g_action_slot_count; i++) {
        const HUDActionSlot *s = &g_action_slots[i];
        if (win_x < s->rect.x || win_x >= s->rect.x + s->rect.w) continue;
        if (win_y < s->rect.y || win_y >= s->rect.y + s->rect.h) continue;
        hud_press_button(s->mode, s->widget_name);
        return 1;
    }
    return 0;
}

/* ACTIVATE/DEACTIVATE reach every selected unit (legacy:151449-151470).
 * The executor skips the units without the switch. */
static void hud_set_selected_gates(int open) {
    TAK_Cmd_EmitSelection(TAK_CMD_GATE, 0, 0, -1, 0, open ? 1u : 0u);
}

int HUD_TriggerCommand(int mode) {
    switch (mode) {
        case HUD_CMD_STOP:
            TAK_Cmd_EmitSelection(TAK_CMD_STOP, 0, 0, -1, 0, 0);
            g_cmd_mode = HUD_CMD_NONE;
            return 1;
        case HUD_CMD_AGGRO_OFF:
            TAK_Cmd_EmitSelection(TAK_CMD_SET_AGGRO, 0, 0, -1, 0,
                                  UNIT_AGGRO_OFFENSIVE);
            return 1;
        case HUD_CMD_AGGRO_DEF:
            TAK_Cmd_EmitSelection(TAK_CMD_SET_AGGRO, 0, 0, -1, 0,
                                  UNIT_AGGRO_DEFENSIVE);
            return 1;
        case HUD_CMD_AGGRO_PAS:
            TAK_Cmd_EmitSelection(TAK_CMD_SET_AGGRO, 0, 0, -1, 0,
                                  UNIT_AGGRO_PASSIVE);
            return 1;
        case HUD_CMD_W_PRIMARY:
            TAK_Cmd_EmitSelection(TAK_CMD_SET_WEAPON, 0, 0, -1, 0, 0);
            return 1;
        case HUD_CMD_W_SECONDARY:
            TAK_Cmd_EmitSelection(TAK_CMD_SET_WEAPON, 0, 0, -1, 0, 1);
            return 1;
        case HUD_CMD_W_SET_SPEC:
            TAK_Cmd_EmitSelection(TAK_CMD_SET_WEAPON, 0, 0, -1, 0, 2);
            return 1;
        case HUD_CMD_ACTIVATE:
            hud_set_selected_gates(1);
            return 1;
        case HUD_CMD_DEACTIVATE:
            hud_set_selected_gates(0);
            return 1;
        case HUD_CMD_CLOAK_ON:
        case HUD_CMD_CLOAK_OFF:
            TAK_Cmd_EmitSelection(TAK_CMD_CLOAK, 0, 0, -1, 0,
                                  mode == HUD_CMD_CLOAK_ON ? 1u : 0u);
            return 1;
        default:
            return 0;
    }
}

/* Where the ghost was last judged, and its verdict, for the tests. */
static int32_t g_ghost_x, g_ghost_y;
static int     g_ghost_valid = -1;
int HUD_DebugGhost(int32_t *x, int32_t *y) {
    if (x) *x = g_ghost_x;
    if (y) *y = g_ghost_y;
    return g_ghost_valid;
}

static HUD_BuildGhostFn g_ghost_hook;

void HUD_SetBuildGhostHook(HUD_BuildGhostFn fn) { g_ghost_hook = fn; }
HUD_BuildGhostFn HUD_GetBuildGhostHook(void) { return g_ghost_hook; }

void HUD_DrawCommandCursor(TAK_Platform *plat, int win_x, int win_y,
                           int32_t world_x, int32_t world_y) {
    if (!plat || !plat->renderer) return;
    if (g_cmd_mode <= 0) return;

    /* Building placement cursor: render the actual building mesh at
     * the cursor position, semi-transparent and tinted green/red
     * to indicate placement validity. Falls back to a simple footprint
     * outline only when no world is loaded. */
    if (g_cmd_mode == HUD_CMD_PLACE_BUILD && g_build_def_idx >= 0) {
        const GameWorld *wd = World_Get();
        if (wd) {
            /* The view already mapped the pointer to the world, in
             * whichever projection it draws. The ghost follows it freely
             * and is judged at the snapped site the click takes. */
            Units_GroundUnderPoint(world_x, world_y, &world_x, &world_y);
            int facing = HUD_GetBuildFacing();
            /* Judged by what the player sees, as the original's cursor
             * is (legacy:39263-39305). */
            int valid = Units_IsBuildSiteClearSeen(g_build_def_idx, world_x,
                                                   world_y, facing, Fog_Viewer());
            g_ghost_x = world_x;
            g_ghost_y = world_y;
            g_ghost_valid = valid;
            /* Match the player's current team colour so the ghost reads
             * as theirs. Pull from the first selected unit (the builder)
             * if any; default 0 otherwise. */
            int color_idx = 0;
            int n_sel = 0;
            const int *sel = Units_GetSelection(&n_sel);
            if (sel && n_sel > 0) {
                const Unit *active = Units_GetActive(NULL);
                if (active) color_idx = active[sel[0]].team_color_idx;
            }
            if (g_ghost_hook) {
                g_ghost_hook(g_build_def_idx, color_idx, world_x, world_y, valid,
                             facing);
            } else {
                Units_RenderBuildGhostFree(plat, wd, g_build_def_idx, color_idx,
                                           world_x, world_y,
                                           /*alpha255=*/140, valid, facing);
            }
        }
        return;
    }

    if (g_cmd_mode >= 128) return;
    if (HUD_DrawCursorById(plat, g_cmd_mode, win_x, win_y)) return;
    /* Fallback — should not normally hit. */
    SDL_SetRenderDrawColor(plat->renderer, 240, 220, 90, 255);
    SDL_RenderDrawLine(plat->renderer, win_x - 8, win_y, win_x + 8, win_y);
    SDL_RenderDrawLine(plat->renderer, win_x, win_y - 8, win_x, win_y + 8);
}

/* A frame shows for its delay plus one step, since the countdown moves
 * on only once it drops below zero (legacy:333645-333656). A step is
 * taken as one 30 Hz frame of the original, the unit our other legacy
 * delays use. */
#define HUD_CURSOR_STEP_MS 33u

int HUD_CursorFrameCount(int cursor_id) {
    if (cursor_id < 0 || cursor_id >= 128) return 0;
    return g_cursors[cursor_id].count;
}

int HUD_CursorFrameAt(int cursor_id, uint32_t ms) {
    if (HUD_CursorFrameCount(cursor_id) <= 1) return 0;
    const HUDCursorAnim *anim = &g_cursors[cursor_id];
    uint32_t loop = 0;
    for (int k = 0; k < anim->count; k++)
        loop += (uint32_t)anim->delay[k] + 1u;
    uint32_t step = (ms / HUD_CURSOR_STEP_MS) % loop;
    for (int k = 0; k < anim->count; k++) {
        uint32_t span = (uint32_t)anim->delay[k] + 1u;
        if (step < span) return k;
        step -= span;
    }
    return 0;
}

int HUD_DrawCursorById(TAK_Platform *plat, int cursor_id,
                       int win_x, int win_y) {
    if (!plat || !plat->renderer || HUD_CursorFrameCount(cursor_id) <= 0) return 0;
    const HUDCursorAnim *anim = &g_cursors[cursor_id];
    int k = HUD_CursorFrameAt(cursor_id, SDL_GetTicks());
    SDL_Rect dst = { win_x - anim->off_x[k], win_y - anim->off_y[k],
                     anim->w[k], anim->h[k] };
    GPU_DrawToWindow(plat, anim->tex[k], NULL, &dst);
    return 1;
}
