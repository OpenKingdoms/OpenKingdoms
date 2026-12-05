/*
 * battle_setup.c -- Skirmish lobby screen (GAMESTATE_BATTLE_SETUP).
 *
 * Data-driven through battlemenusingle.gui + the generic GUI runtime.
 * This file layers the screen-specific game behavior on top:
 *
 *   - Bottom buttons (Previous / Load / Options / Play)
 *   - Right-panel checkboxes (Line of Sight, Map Revealed, etc.)
 *     flip their backing BattleConfig field on click.
 *   - Per-row player slots cycle through Open → Player → AI → Computer
 *     (click "PlayerName"). Side steps through the sides sidedata offers
 *     (click "PlayerSide"). Team cycles 1..4 (click "PlayerTeam").
 *   - "Units / side" slider increments on click / decrements on right-click
 *     between TAK_UNITS_PER_SIDE_MIN and ..._MAX in ..._STEP increments.
 *   - Map list holds every map the maps folder and the map packs
 *     carry (see tak_maps.h) and lets the user pick one. The row
 *     text is the map's authored name, the .ota description goes under
 *     "Map Description" (legacy:167638, legacy:136102).
 *
 * A future .gui-parser extension could drive the slot rects from the
 * dialog directly; for now the per-row rendering uses widget lookup
 * by name + the row's row_y to pick overlays.
 */

#include "tak_options.h"
#include "tak_battle_setup.h"
#include "tak_gameloop.h"
#include "tak_gui.h"
#include "tak_gui_render.h"
#include "tak_font.h"
#include "tak_blit.h"
#include "tak_ui.h"
#include "tak_battle_config.h"
#include "tak_memory.h"
#include "tak_sides.h"
#include "tak_util.h"
#include "tak_hpi.h"
#include "tak_maps.h"
#include "tak_tnt.h"
#include "tak_tdf.h"
#include "tak_translate.h"
#include "tak_gaf.h"
#include "tak_palette.h"
#include "tak_world.h"
#include "tak_save_browser.h"
#include "tak_savegame.h"
#include "tak_loading.h"
#include "tak_net_protocol.h"
#include "tak_map_browser.h"
#include "tak_web_stats.h"
#include "tak_settings.h"
#include "tak_rules.h"
#include "tak_rules_dialog.h"
#include <SDL.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <dirent.h>
#endif

#ifndef TAK_DATA_DIR
#define TAK_DATA_DIR "data/extracted"
#endif

/* MapNameEntryTemplate in battlemenusingle.gui is 22 px tall, so the
 * 112 px list shows five rows. */
#define BS_MAP_ROW_HEIGHT  22

/* The heading line over the map list holds the search and the three
 * choosers, where the original wrote the list's heading. */
static const TAK_MapStrip bs_strip = {
    { 200, 244, 124, 18 }, { 330, 244, 76, 18 },
    { 410, 244, 62, 18 },  { 476, 244, 108, 18 }
};
/* The map's picture, SelectedMapView's place in battlemenusingle.gui. */
static const SDL_Rect bs_preview = { 67, 276, 110, 110 };

/* Legacy default when an .ota has no missiondescription (legacy:168923). */
#define BS_NO_DESCRIPTION  "No description available"

/* AI player names. Start with a personal roster (family first), then
 * the legacy pool from data/gamedata/ainames.tdf so modders can see the
 * original flavor when cycling slots. */
static const char *bs_ai_names[] = {
    "Zach", "Cory", "Eric",
    /* Names below come from ainames.tdf in the original. Included as a
     * tribute / fallback pool — Al Shane / Kirenna / etc. are monarchs
     * and intentionally not used as AI identities. */
    "Clayton", "Brian",  "Kevin",  "Paul",    "Steve",  "Matt",
    "Frank",   "Corey",  "Brad",   "Ingrid",  "Gronk",  "John",
    "Ron",     "Joe",    "Garrett","Dan",     "Rebbeca","Ruffus",
    "Bryan",   "Tim",    "Pat",    "Bruce",   "Rick",   "Jay",
    "Mark",    "Dane",   "Stephen","TJ",      "Andrew", "Ludwin",
    "Culin",   "Phil",
};
#define BS_NUM_AI_NAMES (int)(sizeof(bs_ai_names) / sizeof(bs_ai_names[0]))

typedef struct {
    int          initialized;
    GUIDialog    dialog;
    GUIRuntime  *rt;
    Font        *font_small;
    Font        *font_header;
    BattleConfig cfg;
    int          pending_nextstate;
    int          browser_open;   /* the load dialog, over the lobby */
    int          options_open;   /* the options dialog, over the lobby */
    int          rules_open;     /* the Enhancements dialog, over the lobby */
    int          prev_esc;       /* Escape leaves on the frame it goes down */
    TAK_Platform *plat;          /* the one Init was given */

    /* Team-logo badges. sidedata.tdf names the GAF and the per-side entry
     * (logogaf / logoart, legacy:164796). Each entry ships one frame per
     * player colour and the badge is that frame, untinted. */
    GAFFile     *teamlogo_gaf;
    uint32_t     teamlogo_rgba[256];
    uint32_t    *teamlogo_frames[TAK_SIDES_MAX][TAK_PLAYER_COLOR_COUNT];
    int          teamlogo_w[TAK_SIDES_MAX][TAK_PLAYER_COLOR_COUNT];
    int          teamlogo_h[TAK_SIDES_MAX][TAK_PLAYER_COLOR_COUNT];

    /* Map list state. The rows hold every map in name order, and the
     * list shows the ones the query keeps. */
    TAK_MapBrowser browser;
    int   selected_map;     /* index into browser.rows, or -1 */
    int   map_scroll;       /* top visible row of the shown list */
    TAK_MapSummary map_summary;
    int   start_drag;       /* 1 + the start a press began on, else 0 */
    int   prev_start_mouse;
    int   prev_right;
    int   prev_back;
    /* Where the last frame drew the map's picture, and the map's size
     * in cells, for placing and hitting its starts. */
    SDL_Rect preview_content;
    int   preview_map_w, preview_map_h;

    /* Per-selected-map metadata parsed from its .ota. */
    int   map_size_x;       /* map width in 512 px blocks */
    int   map_size_y;
    int   map_player_counts[8];  /* the lineups numplayers lists */
    int   map_num_player_counts;
    int   map_max_players;
    char  map_kingdom[32];  /* lowercased faction name from OTA kingdom= */
    char  map_description[128];

    /* Terrain palette LUT, built once at init from data/palettes/palette.pal.
    * Used by TNT_Load to decode the minimap's 8-bit indices into RGBA. */
    uint32_t terrain_rgba[256];

    // Loaded TNT file for the currently selectred map. Minimap pixels live
    // inside tnt.minimap_rgba once it has been populated
    TNTFile tnt;

    /* Slider drag state. When mouse is pressed on the MaxUnits track or
     * thumb, we start dragging and update the value every frame until
     * mouseup — not just on click. */
    int   dragging_slider;

    /* Cached widget indices so the per-frame "move the right sbutton"
     * logic can't misidentify them after its own moves have shifted
     * their rects out of the identification bands. Indices into
     * bs.dialog.children. -1 = not found. */
    int   idx_units_thumb;         /* MaxUnits (UnitBattleThumb) */
    int   idx_units_inc, idx_units_dec;
    int   idx_units_track;         /* MaxUnits bar (UnitBattleBar art) */
    int   idx_maplist_thumb;       /* map list ScrollThumb */
    int   idx_maplist_inc, idx_maplist_dec;
    int   idx_maplist_track;       /* map list slider (BattleBar art) */

    /* Map-list thumb drag: 1 while held, plus the grab offset inside it. */
    int   dragging_maplist;
    int   maplist_grab_dy;
} BSState;

static BSState bs;

/* ── Option → BattleConfig field bindings ────────────────────────────── */

typedef struct {
    const char *widget_name;
    size_t      cfg_offset;
} OptionBinding;
static const OptionBinding bs_option_bindings[] = {
    { "LineOfSight",    offsetof(BattleConfig, line_of_sight) },
    { "Mapping",        offsetof(BattleConfig, map_revealed) },
    { "MonarchDeath",   offsetof(BattleConfig, monarch_expendable) },
    { "StartLocations", offsetof(BattleConfig, random_start_locations) },
    { "CheatCodes",     offsetof(BattleConfig, power_codes) },
    { "SlowGame",       offsetof(BattleConfig, slow_game) },
    /* Iron Plague replaced the hidden Slow Game row with this one
     * (legacy:139236 binds both on the skirmish screen). */
    { "CrusadesBalance", offsetof(BattleConfig, crusades_balance) },
    /* Ours, a row the screen adds under the original's (D-036). */
    { "Remastered",     offsetof(BattleConfig, remastered) },
};
#define BS_NUM_OPTIONS (int)(sizeof(bs_option_bindings) / sizeof(bs_option_bindings[0]))

static int *bs_cfg_field_by_widget(const char *name) {
    for (int i = 0; i < BS_NUM_OPTIONS; i++) {
        if (tak_stricmp(bs_option_bindings[i].widget_name, name) == 0)
            return (int *)((char *)&bs.cfg + bs_option_bindings[i].cfg_offset);
    }
    return NULL;
}

/* ── Player slot plumbing ────────────────────────────────────────────── */

/* Row Y positions from battlemenusingle.gui (one per player slot). */
static const int bs_slot_row_y[TAK_MAX_PLAYERS] = {
    61, 83, 105, 127, 149, 171, 193, 215
};

/* Given a clicked widget's rect, figure out which slot row it's in. */
static int bs_slot_index_from_rect(const SDL_Rect *r) {
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        int dy = r->y - bs_slot_row_y[i];
        if (dy >= -2 && dy <= 4) return i;     /* tolerant match */
    }
    return -1;
}

/* Cycle: Open → Player(human) → AI → Closed → Open. Slot 0 stays human
 * (it's always the local player). When toggling to AI, assign the next
 * canonical name so the lobby looks populated instead of showing eight
 * "Computer"s. */
static void cycle_slot_kind(PlayerSlot *ps, int slot_idx) {
    if (slot_idx == 0) return;
    switch (ps->kind) {
    case TAK_SLOT_CLOSED:
        ps->kind = TAK_SLOT_AI;
        strncpy(ps->name, bs_ai_names[slot_idx % BS_NUM_AI_NAMES],
                sizeof(ps->name) - 1);
        ps->name[sizeof(ps->name) - 1] = '\0';
        break;
    case TAK_SLOT_AI:
        ps->kind = TAK_SLOT_CLOSED;
        ps->name[0] = '\0';
        break;
    case TAK_SLOT_HUMAN:
        ps->kind = TAK_SLOT_CLOSED;
        ps->name[0] = '\0';
        break;
    }
}

/* The side button, on any open row, human or computer (legacy:136219).
 * Iron Plague's data reaches Creon after Zhon, and the setter turns it
 * back to Aramon without the expansion (legacy:134946-134990). */
static void cycle_side(PlayerSlot *ps) {
    ps->side = Sides_Cycle(ps->side, TAK_SIDES_SKIRMISH, 0);
}

static void cycle_team(PlayerSlot *ps) {
    if (ps->team < 1) ps->team = 1;
    else if (ps->team >= 4) ps->team = 0;     /* 0 = FFA */
    else ps->team++;
}

/* Every occupied slot on one team, with team 0 standing for free for
 * all. The room's rule (TAK_Room_CanStart) and the original lobby's
 * (legacy:135138). */
static int lineup_on_one_team(void) {
    int teamed = 0, first = 0;
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        const PlayerSlot *ps = &bs.cfg.players[i];
        if (ps->kind == TAK_SLOT_CLOSED) continue;
        if (ps->team == 0) return 0;
        if (!teamed) { first = ps->team; teamed = 1; }
        else if (ps->team != first) return 0;
    }
    return teamed;
}

static const char *slot_name_string(const PlayerSlot *ps, int idx) {
    if (ps->kind == TAK_SLOT_CLOSED) return "Empty";
    if (ps->name[0]) return ps->name;
    if (ps->kind == TAK_SLOT_HUMAN) return idx == 0 ? "Player" : "Human";
    return "Computer";
}

/* Draws the per-slot player emblem: the side's team-logo frame for this
 * colour, blitted as authored with no tint and no blend (legacy:136383).
 * Falls back to the shared table's swatch when the art is missing. */
static void draw_color_badge(SDL_Surface *off, int cx, int cy,
                             int color_idx, int side) {
    if (color_idx < 0) color_idx = 0;
    color_idx %= TAK_PLAYER_COLOR_COUNT;
    if (side < 0 || side >= TAK_SIDES_MAX) side = 0;
    uint32_t *pixels = bs.teamlogo_frames[side][color_idx];
    int w = bs.teamlogo_w[side][color_idx];
    int h = bs.teamlogo_h[side][color_idx];
    if (!pixels || w <= 0 || h <= 0) {
        const TakPlayerColor *pc = BattleConfig_PlayerColor(color_idx);
        uint32_t col = SDL_MapRGBA(off->format, pc->r, pc->g, pc->b, 255);
        SDL_Rect r = { cx - 6, cy - 6, 12, 12 };
        SDL_FillRect(off, &r, col);
        return;
    }
    Blit_RGBA(off, cx - w / 2, cy - h / 2, pixels, w, h);
}

/* The side column shows sidedata's name (legacy:136342-136361). */
static void side_name_string(const PlayerSlot *ps, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (ps->kind == TAK_SLOT_CLOSED) return;
    Sides_DisplayName(ps->side, out, cap);
}

/* ── Map list scanning ───────────────────────────────────────────────── */


/* Displayed strings go through the translate tables (legacy:267931). */
static TranslateTable bs_tt;

/* "10 x 10" in the .ota means ten 512 px blocks each way. The original
 * reads this key, not the SizeX and SizeY of TA, which no Kingdoms map
 * carries. */
static int parse_size_text(const char *text, int *out_x, int *out_y) {
    int x = 0, y = 0;
    if (!text) return -1;
    if (sscanf(text, " %d %*1[xX] %d", &x, &y) != 2) return -1;
    if (x <= 0 || y <= 0) return -1;
    *out_x = x;
    *out_y = y;
    return 0;
}

/* numplayers lists every lineup a map supports, such as "2, 4, 6". The
 * original reads the whole string (legacy:168888), so taking one number
 * off the front loses the rest. Returns how many it found. */
static int parse_player_counts(const char *text, int *out, int max_counts) {
    int n = 0;
    if (!text) return 0;
    for (const char *p = text; *p && n < max_counts; ) {
        while (*p && (*p < '0' || *p > '9')) p++;
        if (!*p) break;
        int v = 0;
        while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
        if (v > 0) out[n++] = v;
    }
    return n;
}

static void load_selected_map_metadata(void) {
    memset(&bs.map_summary, 0, sizeof(bs.map_summary));
    bs.map_size_x = bs.map_size_y = bs.map_max_players = 0;
    bs.map_num_player_counts = 0;
    bs.map_kingdom[0] = '\0';
    /* The placeholder holds until a parsed description replaces it, so
     * an unreadable file still shows what the original shows. */
    strncpy(bs.map_description, Translate_Lookup(&bs_tt, BS_NO_DESCRIPTION),
            sizeof(bs.map_description) - 1);
    bs.map_description[sizeof(bs.map_description) - 1] = '\0';
    if (bs.selected_map < 0 || bs.selected_map >= bs.browser.count) return;

    char path[512];
    TAK_Maps_FindFile(bs.browser.rows[bs.selected_map].key, "ota", path, sizeof(path));
    TDFFile *tdf = TDF_Open(path);
    if (tdf && TDF_Load(tdf) == 0 && TDF_PushSection(tdf, "GlobalHeader") == 0) {
        parse_size_text(TDF_ReadString(tdf, "size", ""),
                        &bs.map_size_x, &bs.map_size_y);
        bs.map_num_player_counts = parse_player_counts(
            TDF_ReadString(tdf, "numplayers", ""), bs.map_player_counts,
            (int)(sizeof(bs.map_player_counts) / sizeof(bs.map_player_counts[0])));
        for (int i = 0; i < bs.map_num_player_counts; i++) {
            if (bs.map_player_counts[i] > bs.map_max_players)
                bs.map_max_players = bs.map_player_counts[i];
        }

        /* "Map Description" shows the missiondescription run through the
         * translate table, defaulting to the legacy placeholder when the
         * key is absent (legacy:168923). */
        const char *raw = TDF_ReadString(tdf, "missiondescription", "");
        if (!raw || !raw[0]) raw = BS_NO_DESCRIPTION;
        strncpy(bs.map_description, Translate_Lookup(&bs_tt, raw),
                sizeof(bs.map_description) - 1);
        bs.map_description[sizeof(bs.map_description) - 1] = '\0';

        /* kingdom picks the per-faction palette for the minimap. The
         * original loads data/palettes/<kingdom>.pcx from the minimap
         * paint handler (legacy:86568). */
        const char *kingdom = TDF_ReadString(tdf, "kingdom", "");
        int k = 0;
        for (; kingdom && kingdom[k] && k < (int)sizeof(bs.map_kingdom) - 1; k++) {
            char c = kingdom[k];
            bs.map_kingdom[k] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        }
        bs.map_kingdom[k] = '\0';
    }
    if (tdf) TDF_Close(tdf);
    /* Rebuild the terrain RGBA table from the map's faction palette.
     * Fall back to the init-time gameart palette if the kingdom lookup fails. */
    if (bs.map_kingdom[0]) {
        char pcx_path[128];
        snprintf(pcx_path, sizeof(pcx_path),
                 "data/palettes/%s.pcx", bs.map_kingdom);
        Palette faction_pal;
        if (Palette_LoadPCX(&faction_pal, pcx_path) == 0) {
            Palette_BuildRGBATable(&faction_pal, UI_RGBAFormat(),
                                    bs.terrain_rgba, 0);
        }
    }

    if (TAK_MapSummary_Read(bs.browser.rows[bs.selected_map].key, &bs.map_summary) != 0)
        memset(&bs.map_summary, 0, sizeof(bs.map_summary));
    StartClaims_Tidy(&bs.cfg, bs.map_summary.start_count);

    // Close the old tnt if one exists
    TNT_Close(&bs.tnt);

    char tnt_path[512];
    TAK_Maps_FindFile(bs.browser.rows[bs.selected_map].key, "tnt",
                      tnt_path, sizeof(tnt_path));
    TNT_Load(&bs.tnt, tnt_path, bs.terrain_rgba);
}

void BattleSetup_SelectMap(int index) {
    if (index < 0 || index >= bs.browser.count) return;
    bs.selected_map = index;
    strncpy(bs.cfg.map_name, bs.browser.rows[index].key, sizeof(bs.cfg.map_name) - 1);
    bs.cfg.map_name[sizeof(bs.cfg.map_name) - 1] = '\0';
    load_selected_map_metadata();
}

int BattleSetup_MapCount(void) { return bs.browser.count; }

const char *BattleSetup_MapDisplayName(int index) {
    if (index < 0 || index >= bs.browser.count) return "";
    return bs.browser.rows[index].display;
}

const char *BattleSetup_MapKey(int index) {
    if (index < 0 || index >= bs.browser.count) return "";
    return bs.browser.rows[index].key;
}

const char *BattleSetup_MapDescription(void) { return bs.map_description; }

int BattleSetup_MapSize(int *out_x, int *out_y) {
    if (out_x) *out_x = bs.map_size_x;
    if (out_y) *out_y = bs.map_size_y;
    return (bs.map_size_x > 0 && bs.map_size_y > 0) ? 0 : -1;
}

int BattleSetup_MapPlayerCounts(int *out_counts, int max_counts) {
    if (!out_counts || max_counts <= 0) return 0;
    int n = bs.map_num_player_counts;
    if (n > max_counts) n = max_counts;
    for (int i = 0; i < n; i++) out_counts[i] = bs.map_player_counts[i];
    return n;
}

int BattleSetup_MapMaxPlayers(void) { return bs.map_max_players; }

const BattleConfig *BattleSetup_Config(void) { return &bs.cfg; }

GUIRuntime *BattleSetup_Runtime(void) { return bs.initialized ? bs.rt : NULL; }

void BattleSetup_CyclePlayerColor(int slot) {
    if (slot < 0 || slot >= TAK_MAX_PLAYERS) return;
    PlayerSlot *ps = &bs.cfg.players[slot];
    if (ps->kind == TAK_SLOT_CLOSED) return;
    ps->color = BattleConfig_NextFreeColor(
        &bs.cfg, slot, (ps->color + 1) % TAK_PLAYER_COLOR_COUNT);
}

void BattleSetup_CyclePlayerSide(int slot) {
    if (slot < 0 || slot >= TAK_MAX_PLAYERS) return;
    PlayerSlot *ps = &bs.cfg.players[slot];
    if (ps->kind != TAK_SLOT_CLOSED) cycle_side(ps);
}

void BattleSetup_CyclePlayerTeam(int slot) {
    if (slot < 0 || slot >= TAK_MAX_PLAYERS) return;
    PlayerSlot *ps = &bs.cfg.players[slot];
    if (ps->kind != TAK_SLOT_CLOSED) cycle_team(ps);
}

void BattleSetup_SideLabel(int slot, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (slot < 0 || slot >= TAK_MAX_PLAYERS) return;
    side_name_string(&bs.cfg.players[slot], out, cap);
}

int BattleSetup_SideHasBadge(int side) {
    if (side < 0 || side >= TAK_SIDES_MAX) return 0;
    return bs.teamlogo_frames[side][0] != NULL;
}


static void scan_maps(void) {
    bs.selected_map = -1;
    /* Row text is the translate-table entry for the file name, or the
     * file name with each word capitalised (legacy:167724), and the
     * original keys its list by that name (legacy:167740). */
    MapBrowser_Load(&bs.browser, &bs_tt);
    fprintf(stderr, "BattleSetup: found %d maps\n", bs.browser.count);
    if (bs.browser.count > 0) BattleSetup_SelectMap(0);
}

/* ── Init / Shutdown ─────────────────────────────────────────────────── */

/* Walk the dialog children once and cache which child index is the
 * MaxUnits slider thumb / inc / dec vs the map list's. Multiple widgets
 * share the name "sbutton"/"incbutton"/"decbutton"/"slider", so we
 * discriminate by rect.y band (done at init, before any of our code has
 * moved them). */
static void cache_scroll_indices(void) {
    bs.idx_units_thumb = bs.idx_units_inc = bs.idx_units_dec = -1;
    bs.idx_maplist_thumb = bs.idx_maplist_inc = bs.idx_maplist_dec = -1;
    bs.idx_maplist_track = bs.idx_units_track = -1;
    for (int i = 0; i < bs.dialog.num_children; i++) {
        const GUIWidget *w = &bs.dialog.children[i];
        if (tak_stricmp(w->name, "MaxUnits") == 0) { bs.idx_units_track = i; continue; }
        int is_thumb = tak_stricmp(w->name, "sbutton") == 0;
        int is_inc   = tak_stricmp(w->name, "incbutton") == 0;
        int is_dec   = tak_stricmp(w->name, "decbutton") == 0;
        int is_track = tak_stricmp(w->name, "slider") == 0;
        if (!(is_thumb || is_inc || is_dec || is_track)) continue;

        /* MaxUnits row y ≈ 218; map list row y ≈ 275-387. */
        int is_units = (w->rect.y >= 200 && w->rect.y <= 240);
        if (is_thumb && is_units) bs.idx_units_thumb = i;
        if (is_inc   && is_units) bs.idx_units_inc   = i;
        if (is_dec   && is_units) bs.idx_units_dec   = i;
        if (is_thumb && !is_units) bs.idx_maplist_thumb = i;
        if (is_inc   && !is_units) bs.idx_maplist_inc   = i;
        if (is_dec   && !is_units) bs.idx_maplist_dec   = i;
        if (is_track && !is_units) bs.idx_maplist_track = i;
    }
}

/* The sheet the game reads for anims/<stem>.<ext>: the merged archives'
 * newest copy when one holds it, else the loose dev tree's, so a loose
 * base sheet never hides Iron Plague's Creon badge. */
static void bs_art_path(const char *stem, const char *ext,
                        char *out, size_t cap) {
    snprintf(out, cap, "anims/%s.%s", stem, ext);
    if (VFS_FileExists(out) != 0)
        snprintf(out, cap, "data/anims/%s.%s", stem, ext);
}

/* sidedata.tdf names the badge art per side: logogaf is the GAF stem and
 * logoart the entry inside it (legacy:164796). Decode one frame per
 * player colour for each side a player can take. */
static void load_team_logos(void) {
    int count = Sides_Count();
    if (count > TAK_SIDES_MAX) count = TAK_SIDES_MAX;
    char gaf_stem[64] = "colorlogos2";
    for (int s = 0; s < count; s++) {
        const TakSideInfo *si = Sides_Get(s);
        if (si && si->logogaf[0])
            snprintf(gaf_stem, sizeof(gaf_stem), "%s", si->logogaf);
    }

    char gaf_path[128], pcx_path[128];
    bs_art_path(gaf_stem, "gaf", gaf_path, sizeof(gaf_path));
    bs_art_path(gaf_stem, "pcx", pcx_path, sizeof(pcx_path));
    if (UI_LoadGAFWithPalette(gaf_path, pcx_path, &bs.teamlogo_gaf,
                              bs.teamlogo_rgba) != 0) {
        fprintf(stderr, "BattleSetup: no team logo art (%s)\n", gaf_path);
        return;
    }

    for (int s = 0; s < count; s++) {
        const TakSideInfo *si = Sides_Get(s);
        if (!si || !si->commander[0]) continue;   /* never offered */
        /* The entry order is not the side order once Iron Plague adds
         * Creon, so resolve by the name sidedata gave us. */
        int entry_off = si->logoart[0]
                        ? GAF_FindSequence(bs.teamlogo_gaf, si->logoart) : -1;
        if (entry_off < 0 && s < (int)bs.teamlogo_gaf->num_entries &&
            12u + (uint32_t)(s + 1) * 4u <= bs.teamlogo_gaf->data_size) {
            entry_off = (int)*(uint32_t *)(bs.teamlogo_gaf->data + 12 + s * 4);
        }
        /* A truncated sheet must not walk us off the buffer. */
        if (entry_off < 0 ||
            (uint32_t)entry_off + sizeof(EntryHeader) > bs.teamlogo_gaf->data_size)
            continue;
        EntryHeader *eh = (EntryHeader *)(bs.teamlogo_gaf->data + entry_off);
        int nframes = (int)eh->num_frames;
        /* The 12-frame sheets lead with two greyed states, so the colour
         * index starts at frame 2 there (legacy:136390). */
        int base = (nframes >= TAK_PLAYER_COLOR_COUNT + 2) ? 2 : 0;
        for (int c = 0; c < TAK_PLAYER_COLOR_COUNT; c++) {
            if (base + c >= nframes) break;
            bs.teamlogo_frames[s][c] = UI_DecodeFrame(
                bs.teamlogo_gaf, entry_off, base + c, bs.teamlogo_rgba,
                &bs.teamlogo_w[s][c], &bs.teamlogo_h[s][c]);
        }
    }
}

int BattleSetup_Init(TAK_Platform *platform) {
    MapBrowser_Free(&bs.browser);       /* an Init without a Shutdown */
    memset(&bs, 0, sizeof(bs));
    bs.pending_nextstate = -1;
    bs.plat = platform;
    BattleConfig_SetDefaults(&bs.cfg);
    BattleSetup_LoadGameOptions(&bs.cfg, TAK_GAMEOPTS_SKIRMISH, 1);

    Palette terrain_palette;
    if (Palette_Load(&terrain_palette, "data/palettes/gameart.pal") == 0) {
        Palette_BuildRGBATable(&terrain_palette, UI_RGBAFormat(), bs.terrain_rgba, 0);
    } else {
        fprintf(stderr, "BattleSetup: failed to load terrain palette\n");
    }

    if (GUIDialog_Load(&bs.dialog, "data/guis/battlemenusingle.gui") != 0) {
        fprintf(stderr, "BattleSetup: failed to parse battlemenusingle.gui\n");
        return -1;
    }
    {
        const char *rows[BS_NUM_OPTIONS];
        for (int i = 0; i < BS_NUM_OPTIONS; i++) rows[i] = bs_option_bindings[i].widget_name;
        GUIDialog_AddOptionRow(&bs.dialog, rows, BS_NUM_OPTIONS, "Remastered",
                               TAK_REMASTERED_CAPTION, TAK_REMASTERED_TOOLTIP);
        /* Ours, under it: the enhancements, which open their dialog. */
        char caption[64];
        RulesDialog_RowCaption(bs.cfg.enhancements, caption, (int)sizeof caption);
        GUIDialog_AddOptionRow(&bs.dialog, rows, BS_NUM_OPTIONS, "Enhancements",
                               caption, TAK_RULES_ROW_TOOLTIP);
    }
    bs.rt = GUIRuntime_Create(&bs.dialog);
    if (!bs.rt) { GUIDialog_Free(&bs.dialog); return -1; }

    bs.font_small  = Font_Load("data/fonts/b_times new roman (100)",
                                UI_RGBAFormat());
    bs.font_header = Font_Load("data/fonts/b_times new roman (100b)",
                                UI_RGBAFormat());

    load_team_logos();

    /* Displayed strings come from the translate tables, same as legacy
     * (legacy:267931). maps.tdf carries the map names and descriptions,
     * gui_text.tdf the dialog's own label placeholders. */
    Translate_Load(&bs_tt, "english/translate/maps.tdf");
    Translate_Load(&bs_tt, "english/translate/gui_text.tdf");

    cache_scroll_indices();
    /* The column-header placeholders (_SPName_, _SPSide_, _SPColor_,
     * _SPTeam_) resolve to their titles, the rest keep their text. */
    Translate_Dialog(&bs_tt, &bs.dialog);

    /* The help strip starts empty (legacy:148800). */
    GUIRuntime_SetWidgetText(bs.rt, "HelpText", "");
    scan_maps();
    /* The map search takes what is typed. */
    SDL_StartTextInput();

    bs.initialized = 1;
    return 0;
}

void BattleSetup_Shutdown(void) {
    if (bs.browser_open) { SaveBrowser_Close(); bs.browser_open = 0; }
    if (bs.options_open) { Options_Shutdown(); bs.options_open = 0; }
    if (bs.rules_open) { RulesDialog_Close(); bs.rules_open = 0; }
    if (!bs.initialized) return;
    /* The options are kept as the screen is left (legacy:136553-136560). */
    BattleSetup_SaveGameOptions(&bs.cfg, TAK_GAMEOPTS_SKIRMISH, 1);
    for (int s = 0; s < TAK_SIDES_MAX; s++) {
        for (int c = 0; c < TAK_PLAYER_COLOR_COUNT; c++) {
            if (bs.teamlogo_frames[s][c]) tak_free(bs.teamlogo_frames[s][c]);
        }
    }
    if (bs.teamlogo_gaf) GAF_Close(bs.teamlogo_gaf);
    Translate_Free(&bs_tt);
    if (bs.rt)          GUIRuntime_Destroy(bs.rt);
    if (bs.font_small)  Font_Free(bs.font_small);
    if (bs.font_header) Font_Free(bs.font_header);
    TNT_Close(&bs.tnt);
    GUIDialog_Free(&bs.dialog);
    MapBrowser_Free(&bs.browser);
    SDL_StopTextInput();
    memset(&bs, 0, sizeof(bs));
}

/* ── Tick ────────────────────────────────────────────────────────────── */

static void sync_checkbox_visuals(void) {
    for (int i = 0; i < BS_NUM_OPTIONS; i++) {
        int *v = bs_cfg_field_by_widget(bs_option_bindings[i].widget_name);
        if (!v) continue;
        /* 3 = unchecked, 4 = checked on the 5-frame sheet
         * (legacy:139330). */
        GUIRuntime_SetFrameOverride(bs.rt,
                                     bs_option_bindings[i].widget_name,
                                     (*v) ? 4 : 3);
    }
    char caption[64];
    RulesDialog_RowCaption(bs.cfg.enhancements, caption, (int)sizeof caption);
    GUIRuntime_SetWidgetText(bs.rt, "EnhancementsText", caption);
    GUIRuntime_SetFrameOverride(bs.rt, "Enhancements", bs.cfg.enhancements ? 4 : 3);
}

/* Click dispatch for a widget inside the player-slot table. Returns 1 if
 * handled so the generic path skips it. */
static int handle_slot_click(const char *name, int widget_index) {
    if (widget_index < 0 || widget_index >= bs.dialog.num_children) return 0;
    const GUIWidget *w = &bs.dialog.children[widget_index];
    int row = bs_slot_index_from_rect(&w->rect);
    if (row < 0) return 0;
    PlayerSlot *ps = &bs.cfg.players[row];

    if (tak_stricmp(name, "PlayerName") == 0) {
        cycle_slot_kind(ps, row);
        StartClaims_Tidy(&bs.cfg, bs.map_summary.start_count);
        return 1;
    }
    if (tak_stricmp(name, "PlayerSide") == 0) {
        if (ps->kind != TAK_SLOT_CLOSED) cycle_side(ps);
        return 1;
    }
    if (tak_stricmp(name, "PlayerTeam") == 0) {
        if (ps->kind != TAK_SLOT_CLOSED) cycle_team(ps);
        return 1;
    }
    if (tak_stricmp(name, "PlayerColor") == 0) {
        BattleSetup_CyclePlayerColor(row);
        return 1;
    }
    return 0;
}

static int clamp_units(int v) {
    if (v < TAK_UNITS_PER_SIDE_MIN) return TAK_UNITS_PER_SIDE_MIN;
    if (v > TAK_UNITS_PER_SIDE_MAX) return TAK_UNITS_PER_SIDE_MAX;
    return v;
}

/* "<section>.<name>", the original's key in its section. */
static const char *gameopt_key(char *buf, size_t cap, const char *section,
                               const char *name) {
    snprintf(buf, cap, "%s.%s", section, name);
    return buf;
}

/* A saved side, or the lineup's own when it names none the skirmish
 * plays. */
static int gameopt_side(const char *key, int side) {
    int saved = Settings_GetInt(key, -1);
    if (saved < 0 || saved >= Sides_Count() || !Sides_IsPlayable(saved)) return side;
    return Sides_Set(saved, TAK_SIDES_SKIRMISH, 0);
}

/* MonarchDeath and MappingOn hold the opposite of their boxes, Monarch
 * Expendable and Map Revealed (legacy:139327, legacy:139333). */
void BattleSetup_LoadGameOptions(BattleConfig *cfg, const char *section, int sides) {
    if (!cfg || !section) return;
    char k[96];
    cfg->line_of_sight = Settings_GetInt(gameopt_key(k, sizeof k, section, "LosOn"),
                                         cfg->line_of_sight) != 0;
    cfg->map_revealed = Settings_GetInt(gameopt_key(k, sizeof k, section, "MappingOn"),
                                        !cfg->map_revealed) == 0;
    cfg->monarch_expendable = Settings_GetInt(gameopt_key(k, sizeof k, section, "MonarchDeath"),
                                              !cfg->monarch_expendable) == 0;
    cfg->random_start_locations =
        Settings_GetInt(gameopt_key(k, sizeof k, section, "RandomStartLocations"),
                        cfg->random_start_locations) != 0;
    cfg->power_codes = Settings_GetInt(gameopt_key(k, sizeof k, section, "AllowCheating"),
                                       cfg->power_codes) != 0;
    cfg->crusades_balance = Settings_GetInt(gameopt_key(k, sizeof k, section, "CrusadesBalance"),
                                            cfg->crusades_balance) != 0;
    cfg->units_per_side = clamp_units(
        Settings_GetInt(gameopt_key(k, sizeof k, section, "FavoriteUnitsPerPlayer"),
                        cfg->units_per_side));
    /* Kept as a spec, so a kept Enhanced takes in what a later build adds. */
    cfg->enhancements = TAK_Rules_LobbyStart(
        Settings_GetStr(gameopt_key(k, sizeof k, section, "Enhancements"), ""));
    if (!sides) return;
    cfg->players[0].side = gameopt_side(gameopt_key(k, sizeof k, section, "Side"),
                                        cfg->players[0].side);
    cfg->players[1].side = gameopt_side(gameopt_key(k, sizeof k, section, "EnemySide"),
                                        cfg->players[1].side);
}

void BattleSetup_SaveGameOptions(const BattleConfig *cfg, const char *section, int sides) {
    if (!cfg || !section) return;
    char k[96];
    Settings_SetInt(gameopt_key(k, sizeof k, section, "LosOn"), cfg->line_of_sight != 0);
    Settings_SetInt(gameopt_key(k, sizeof k, section, "MappingOn"), cfg->map_revealed == 0);
    Settings_SetInt(gameopt_key(k, sizeof k, section, "MonarchDeath"), cfg->monarch_expendable == 0);
    Settings_SetInt(gameopt_key(k, sizeof k, section, "RandomStartLocations"),
                    cfg->random_start_locations != 0);
    Settings_SetInt(gameopt_key(k, sizeof k, section, "AllowCheating"), cfg->power_codes != 0);
    Settings_SetInt(gameopt_key(k, sizeof k, section, "CrusadesBalance"), cfg->crusades_balance != 0);
    Settings_SetInt(gameopt_key(k, sizeof k, section, "FavoriteUnitsPerPlayer"), cfg->units_per_side);
    /* A host game's fixed rules are its own, not the player's choice. */
    if (!TAK_Rules_HostLocked()) {
        char spec[128];
        TAK_Rules_Format(cfg->enhancements, spec, sizeof spec);
        Settings_SetStr(gameopt_key(k, sizeof k, section, "Enhancements"), spec);
    }
    if (sides) {
        Settings_SetInt(gameopt_key(k, sizeof k, section, "Side"), cfg->players[0].side);
        /* The second seat's side, when it is open (legacy:137305-137307). */
        if (cfg->players[1].kind != TAK_SLOT_CLOSED)
            Settings_SetInt(gameopt_key(k, sizeof k, section, "EnemySide"), cfg->players[1].side);
    }
    Settings_Save();
}

/* Where a widget's art actually lands. Both scroll bars are authored with
 * a hotspot that shifts them inside their nubs (legacy:45228), so the
 * .gui rect alone puts the thumb in the wrong place. */
static void bs_draw_rect(int widget_index, SDL_Rect *out) {
    out->x = out->y = 0;
    out->w = out->h = 1;
    if (widget_index < 0 || widget_index >= bs.dialog.num_children) return;
    if (GUIRuntime_WidgetDrawRect(bs.rt, widget_index, out) != 0) {
        *out = bs.dialog.children[widget_index].rect;
    }
}

/* Mouse X along the bar to a units value snapped to STEP. Defined below
 * next to the map list's equivalent. */
static int units_from_mouse_x(int mx);

/* Click anywhere on the MaxUnits bar sets the value there. */
static int handle_slider_click(const char *name, int click_x) {
    if (tak_stricmp(name, "MaxUnits") == 0) {
        bs.cfg.units_per_side = units_from_mouse_x(click_x);
        return 1;
    }
    return 0;
}

/* Move the `sbutton` widget (UnitBattleThumb sprite) to the X position
 * corresponding to the current units_per_side. */
static void sync_slider_thumb_position(void) {
    if (bs.idx_units_thumb < 0 || bs.idx_units_track < 0) return;
    SDL_Rect bar, thumb;
    bs_draw_rect(bs.idx_units_track, &bar);
    bs_draw_rect(bs.idx_units_thumb, &thumb);
    int travel = bar.w - thumb.w;
    if (travel < 1) travel = 1;
    int range = TAK_UNITS_PER_SIDE_MAX - TAK_UNITS_PER_SIDE_MIN;
    if (range < 1) range = 1;
    int rel = travel * (bs.cfg.units_per_side - TAK_UNITS_PER_SIDE_MIN) / range;
    GUIWidget *w = &bs.dialog.children[bs.idx_units_thumb];
    /* Rect, not draw position: the renderer re-applies the hotspot. */
    w->rect.x = bar.x + rel + (w->rect.x - thumb.x);
}

/* The "Map Description" Static holds the selected .ota's description,
 * not a heading (legacy:136122). */
static void sync_map_description(void) {
    GUIWidget *w = GUIDialog_FindByName(&bs.dialog, "MapDescription");
    if (!w) return;
    strncpy(w->display_text, bs.map_description, sizeof(w->display_text) - 1);
    w->display_text[sizeof(w->display_text) - 1] = '\0';
}

/* Refresh the NumberOfUnits label's display_text so the renderer draws
 * the live value instead of the .gui template ("500"). */
static void sync_units_label_text(void) {
    GUIWidget *w = GUIDialog_FindByName(&bs.dialog, "NumberOfUnits");
    if (!w) return;
    snprintf(w->display_text, sizeof(w->display_text), "%d",
             bs.cfg.units_per_side);
}

/* The map list itself: the ListBox rect trimmed at the scrollbar so the
 * BattleBar art stays visible next to the rows. */
static SDL_Rect maplist_rect(void) {
    SDL_Rect r = { 210, 275, 348, 112 };
    const GUIWidget *lb = GUIDialog_FindByName(&bs.dialog, "MapList");
    const GUIWidget *sl = (bs.idx_maplist_track >= 0)
                          ? &bs.dialog.children[bs.idx_maplist_track] : NULL;
    if (lb) r = lb->rect;
    if (sl && sl->rect.x > r.x) r.w = sl->rect.x - r.x;
    return r;
}

static int maplist_rows_visible(void) {
    int rows = maplist_rect().h / BS_MAP_ROW_HEIGHT;
    return rows > 0 ? rows : 1;
}

static int maplist_max_scroll(void) {
    int max = bs.browser.shown_count - maplist_rows_visible();
    return max > 0 ? max : 0;
}

/* Travel band for the ScrollThumb: the BattleBar art, which the hotspot
 * places between the two nubs. */
static void maplist_thumb_travel(SDL_Rect *track, int *thumb_h) {
    SDL_Rect thumb;
    bs_draw_rect(bs.idx_maplist_track, track);
    bs_draw_rect(bs.idx_maplist_thumb, &thumb);
    *thumb_h = thumb.h > 0 ? thumb.h : 1;
}

/* Move the map list's scrollbar thumb (ScrollThumb sprite) to reflect
 * the current map_scroll position. */
static void sync_maplist_thumb(void) {
    if (bs.idx_maplist_thumb < 0 || bs.idx_maplist_track < 0) return;
    if (bs.dragging_maplist) return;      /* the drag owns the position */
    SDL_Rect track, thumb;
    int thumb_h = 1;
    maplist_thumb_travel(&track, &thumb_h);
    bs_draw_rect(bs.idx_maplist_thumb, &thumb);
    int travel = track.h - thumb_h;
    if (travel < 0) travel = 0;
    int max_scroll = maplist_max_scroll();
    GUIWidget *w = &bs.dialog.children[bs.idx_maplist_thumb];
    int rel = max_scroll > 0 ? (travel * bs.map_scroll) / max_scroll : 0;
    /* Rect, not draw position: the renderer re-applies the hotspot. */
    w->rect.y = track.y + rel + (w->rect.y - thumb.y);
}

/* Convert mouse X to a units value, snapped to step. */
static int units_from_mouse_x(int mx) {
    SDL_Rect bar, thumb;
    bs_draw_rect(bs.idx_units_track, &bar);
    bs_draw_rect(bs.idx_units_thumb, &thumb);
    int travel = bar.w - thumb.w;
    if (travel < 1) travel = 1;
    int rel = mx - (bar.x + thumb.w / 2);
    if (rel < 0) rel = 0;
    if (rel > travel) rel = travel;
    int range = TAK_UNITS_PER_SIDE_MAX - TAK_UNITS_PER_SIDE_MIN;
    int raw   = TAK_UNITS_PER_SIDE_MIN + (range * rel) / travel;
    int step  = TAK_UNITS_PER_SIDE_STEP;
    int snap  = ((raw + step / 2) / step) * step;
    return clamp_units(snap);
}

static void clamp_map_scroll(void) {
    int max = maplist_max_scroll();
    if (bs.map_scroll > max) bs.map_scroll = max;
    if (bs.map_scroll < 0)   bs.map_scroll = 0;
}

void BattleSetup_ScrollMapList(int delta_rows) {
    bs.map_scroll += delta_rows;
    clamp_map_scroll();
}

int BattleSetup_MapScroll(void) { return bs.map_scroll; }

int BattleSetup_MapRowsVisible(void) { return maplist_rows_visible(); }

/* --skirmish: press Play on the first tick with the default lineup. Kept
 * outside bs so Init's reset can't clear it. */
static int s_autostart = 0;
static char s_autostart_map[96];
static int s_autostart_has_seed = 0;
static uint32_t s_autostart_seed = 0;
static int s_autostart_los = -1;
static int s_autostart_failed = 0;

void BattleSetup_RequestAutoStart(void) { s_autostart = 1; }

int BattleSetup_AutoStartFailed(void) { return s_autostart_failed; }

int BattleSetup_SetAutoStart(const char *map, int has_seed, uint32_t seed, int los) {
    s_autostart_failed = 0;
    snprintf(s_autostart_map, sizeof s_autostart_map, "%s", map ? map : "");
    s_autostart_has_seed = has_seed;
    s_autostart_seed = seed;
    s_autostart_los = los;
    return 0;
}

int BattleSetup_MatchMapName(const char *const *keys, const char *const *shown,
                             int n, const char *name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < n; i++)
        if (keys && keys[i] && tak_stricmp(keys[i], name) == 0) return i;
    for (int i = 0; i < n; i++)
        if (shown && shown[i] && tak_stricmp(shown[i], name) == 0) return i;
    return -1;
}

/* The autostart's map, by key before shown name, or -1. */
static int bs_autostart_map_index(void) {
    if (!s_autostart_map[0]) return bs.selected_map;
    if (bs.browser.count <= 0) return -1;
    const char **names = (const char **)tak_malloc((size_t)bs.browser.count * 2 * sizeof(char *));
    if (!names) return -1;
    for (int i = 0; i < bs.browser.count; i++) {
        names[i] = bs.browser.rows[i].key;
        names[bs.browser.count + i] = bs.browser.rows[i].display;
    }
    int at = BattleSetup_MatchMapName(names, names + bs.browser.count, bs.browser.count,
                                      s_autostart_map);
    tak_free((void *)names);
    return at;
}

/* The list starts from its top again and brings the chosen map into
 * view when the query keeps it. */
static void bs_query_changed(void) {
    bs.map_scroll = 0;
    int at = MapBrowser_ShownAt(&bs.browser, bs.selected_map);
    int rows = maplist_rows_visible();
    if (at >= rows) bs.map_scroll = at - rows + 1;
    clamp_map_scroll();
}

/* A press and release over the map's picture: on one start it takes it
 * for the player, or gives it back, and from one start to another it
 * moves whoever stands on the first. */
static void bs_start_pointer(int mx, int my, int down) {
    int n = bs.map_summary.start_count;
    TAK_StartMarks marks;
    StartMarks_FromConfig(&marks, &bs.map_summary, &bs.cfg);
    int hit = n > 0 ? StartMap_Hit(bs.preview_content, bs.preview_map_w,
                                   bs.preview_map_h, &marks, mx, my) : -1;
    if (down && !bs.prev_start_mouse) bs.start_drag = hit >= 0 ? hit + 1 : 0;
    if (!down && bs.prev_start_mouse && bs.start_drag) {
        int from = bs.start_drag - 1;
        if (hit == from) StartClaims_Take(&bs.cfg, 0, from, n);
        else if (hit >= 0) StartClaims_Move(&bs.cfg, from, hit, n);
        bs.start_drag = 0;
    }
    bs.prev_start_mouse = down;
}

int BattleSetup_StartCount(void) { return bs.map_summary.start_count; }

int BattleSetup_StartPoint(int start, int *x, int *y) {
    if (start < 0 || start >= bs.map_summary.start_count) return -1;
    TAK_StartMarks marks;
    StartMarks_FromConfig(&marks, &bs.map_summary, &bs.cfg);
    StartMap_Point(bs.preview_content, bs.preview_map_w, bs.preview_map_h,
                   &marks, start, x, y);
    return 0;
}

void BattleSetup_StartPointer(int x, int y, int down) {
    if (bs.initialized) bs_start_pointer(x, y, down);
}

int BattleSetup_ShownCount(void) { return bs.browser.shown_count; }

int BattleSetup_ShownRow(int i) {
    return i >= 0 && i < bs.browser.shown_count ? bs.browser.shown[i] : -1;
}

void BattleSetup_SetQuery(const char *text, int players, int size, int sort) {
    snprintf(bs.browser.q.text, sizeof(bs.browser.q.text), "%s", text ? text : "");
    bs.browser.q.players = players;
    bs.browser.q.size = size;
    bs.browser.q.sort = sort;
    MapBrowser_Refresh(&bs.browser);
    bs_query_changed();
}

int BattleSetup_StripPress(int x, int y, int by) {
    if (!MapBrowser_StripPress(&bs.browser, &bs_strip, x, y, by)) return 0;
    bs_query_changed();
    return 1;
}

/* What a click on a named widget does. Pulled out of the frame so a
 * test can press a button by name the way the F1 menu lets one.
 * `clicked_idx` discriminates the widgets that share a name, and is
 * -1 when the caller only has a name. */
static void bs_on_click(const char *clicked, int clicked_idx, int mx,
                        TAK_Platform *platform) {
    if      (tak_stricmp(clicked, "Previous") == 0) bs.pending_nextstate = GAMESTATE_MENU;
    else if (tak_stricmp(clicked, "Play")     == 0) {
        if (bs.selected_map < 0 || bs.browser.count == 0) {

        } else if (lineup_on_one_team()) {
            /* The same refusal, in the same words, as the room. */
            GUIRuntime_SetWidgetText(bs.rt, "HelpText",
                                     TAK_Net_RejectText(TAK_REJECT_ONE_TEAM));
        } else {
            /* The one draw of the match. Everything after reads it
             * from the config, so every machine starts the same. A
             * battle coming out of a file takes the seed the file
             * carries instead, which is why this draw is here and
             * not on the load path. */
            bs.cfg.seed = (uint32_t)SDL_GetPerformanceCounter();
            if (World_BeginLoad(platform, &bs.cfg, bs.browser.rows[bs.selected_map].key,
                                bs.map_kingdom) == 0) {
                WebStats_Starting("skirmish", NULL);
                bs.pending_nextstate = GAMESTATE_GAME_LOADING;
            } else {
                fprintf(stderr, "BattleSetup: Unable to begin world loading\n");
            }
        }
    } else if (tak_stricmp(clicked, "Options")  == 0) {
        /* Options opens over the lobby and closes back onto it, the
         * lobby as it was (legacy:137340-137347). */
        Options_SetReturnState(GAMESTATE_BATTLE_SETUP);
        if (Options_Init(platform) == 0) bs.options_open = 1;
    }
    else if (tak_stricmp(clicked, "Enhancements") == 0 ||
             tak_stricmp(clicked, "EnhancementsText") == 0) {
        if (RulesDialog_Open(bs.cfg.enhancements, !TAK_Rules_HostLocked(),
                             "This game sets its own rules.") == 0)
            bs.rules_open = 1;
    }
    else if (tak_stricmp(clicked, "LoadSkirmish") == 0) {
        /* The button is only drawn in skirmish (legacy:136655-136657)
         * and opens the load dialog (legacy:137474-137477). */
        if (SaveBrowser_Open(SAVEBROWSER_LOAD) == 0) bs.browser_open = 1;
    }
    else if (handle_slot_click(clicked, clicked_idx)) { /* done */ }
    else if (handle_slider_click(clicked, mx)) { /* done */ }
    else if (clicked_idx >= 0 && clicked_idx == bs.idx_units_inc) {
        bs.cfg.units_per_side = clamp_units(
            bs.cfg.units_per_side + TAK_UNITS_PER_SIDE_STEP);
    }
    else if (clicked_idx >= 0 && clicked_idx == bs.idx_units_dec) {
        bs.cfg.units_per_side = clamp_units(
            bs.cfg.units_per_side - TAK_UNITS_PER_SIDE_STEP);
    }
    else if (clicked_idx >= 0 && clicked_idx == bs.idx_maplist_inc) {
        /* Top nub scrolls the list up one row. */
        bs.map_scroll--;
        clamp_map_scroll();
    }
    else if (clicked_idx >= 0 && clicked_idx == bs.idx_maplist_dec) {
        bs.map_scroll++;
        clamp_map_scroll();
    }
    else {
        /* Checkbox option */
        int *v = bs_cfg_field_by_widget(clicked);
        if (v) *v = !*v;
    }
}

/* What the load dialog just did, over the lobby. A chosen save takes
 * the same two lines the Play button takes: bring up the battle the
 * save names, then go to the loading screen, which applies the save
 * on top of the world it builds. -1 means the dialog is still up. */
static int bs_take_browser_result(SaveBrowserResult r, TAK_Platform *platform) {
    if (r == SAVEBROWSER_OPEN) return -1;
    if (r == SAVEBROWSER_LOAD_READY) {
        TAK_SaveGame *sg = SaveBrowser_TakeLoad();
        const TAK_SaveInfo *info = sg ? Save_Info(sg) : NULL;
        if (info && World_BeginLoad(platform, &info->cfg, info->map_name,
                                    info->map_kingdom) == 0) {
            /* After BeginLoad, never before: the file carries the army,
             * the pools and the fog that the final loading phase would
             * otherwise create. BeginLoad puts the flag down, so a load
             * abandoned from here cannot leak it into the next battle. */
            World_SetRestoring(1);
            Loading_SetPendingSave(sg);
            WebStats_Starting("load", "skirmish");
            SaveBrowser_Close();
            bs.browser_open = 0;
            bs.prev_esc = 1;
            return GAMESTATE_GAME_LOADING;
        }
        if (sg) Save_ReadClose(sg);
        fprintf(stderr, "BattleSetup: could not begin the saved battle\n");
    }
    SaveBrowser_Close();
    bs.browser_open = 0;
    bs.prev_esc = 1;
    return -1;
}

/* The lobby as it stands, into the offscreen canvas. */
static void bs_draw(void) {
    /* ── Render ──────────────────────────────────────────────────── */
    GUIRuntime_Render(bs.rt);
    SDL_Surface *off = UI_Offscreen();

    /* Slow Game shares row y=193 with Units and the .gui authors it
     * invisible, so the loader's visibility flag is what keeps the two
     * labels from overprinting (legacy:312621). Nothing to do here. */

    /* Overlay per-slot text on top of the rendered widgets. The .gui
     * gave each row widget a template string ("Player", "Side", …); we
     * override with live BattleConfig values. */
    if (bs.font_small) {
        for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
            int y = bs_slot_row_y[i];
            PlayerSlot *ps = &bs.cfg.players[i];

            /* Opaque strip to cover the template text. */
            SDL_Rect clear = { 66, y, 310, 20 };
            SDL_FillRect(off, &clear, SDL_MapRGBA(off->format, 28, 20, 12, 255));

            Font_DrawString(bs.font_small, off, 70, y, slot_name_string(ps, i));
            char side_text[32];
            side_name_string(ps, side_text, sizeof(side_text));
            Font_DrawString(bs.font_small, off, 196, y, side_text);
            if (ps->kind != TAK_SLOT_CLOSED && ps->team > 0) {
                char team[8]; snprintf(team, sizeof(team), "Team %d", ps->team);
                Font_DrawString(bs.font_small, off, 317, y, team);
            }
            /* Color badge at the PlayerColor column (.gui rect centered
             * at x≈294, one per row). Drawn only for non-empty slots. */
            if (ps->kind != TAK_SLOT_CLOSED) {
                /* Badge is drawn at the real PlayerColor cell so the
                 * thing you click is the thing that changes; the old
                 * hardcoded x could sit outside the clickable rect. */
                int bx = 294, by = y + 8;
                for (int wi = 0; wi < bs.dialog.num_children; wi++) {
                    const GUIWidget *cw = &bs.dialog.children[wi];
                    if (tak_stricmp(cw->name, "PlayerColor") != 0) continue;
                    if (bs_slot_index_from_rect(&cw->rect) != i) continue;
                    bx = cw->rect.x + cw->rect.w / 2;
                    by = cw->rect.y + cw->rect.h / 2;
                    break;
                }
                draw_color_badge(off, bx, by, ps->color, ps->side);
            }
        }
    }

    /* The NumberOfUnits label and sbutton sprite are now drawn by the
     * generic renderer using their live-updated display_text and rect. */

     {
        SDL_Rect preview = bs_preview;
        bs.preview_content = (SDL_Rect){ preview.x + 1, preview.y + 1,
                                         preview.w - 2, preview.h - 2 };
        bs.preview_map_w = bs.map_size_x * 32;
        bs.preview_map_h = bs.map_size_y * 32;
        /* Background is black — the minimap's unused portion letterboxes
         * against it. If the minimap fills the preview, this is unseen. */
        uint32_t bg = SDL_MapRGBA(off->format, 0, 0, 0, 255);
        SDL_FillRect(off, &preview, bg);
        SDL_Rect top = preview;   top.h = 1;
        SDL_Rect bot = preview;   bot.y += preview.h - 1; bot.h = 1;
        SDL_Rect lf  = preview;   lf.w = 1;
        SDL_Rect rt2 = preview;   rt2.x += preview.w - 1; rt2.w = 1;
        uint32_t border = SDL_MapRGBA(off->format, 90, 70, 40, 255);
        SDL_FillRect(off, &top, border);
        SDL_FillRect(off, &bot, border);
        SDL_FillRect(off, &lf,  border);
        SDL_FillRect(off, &rt2, border);

        // Minimap
        if (bs.tnt.minimap_rgba) {
            /* The minimap buffer is always 126x126, but the actual map
             * content within it is sized to the map's aspect ratio and
             * top-left anchored; unused rows/cols are palette-index 0
             * (padding). Crop to just the content rect, then fit it into
             * the preview preserving aspect, letterboxed with black. */
            int mw = bs.tnt.minimap_w, mh = bs.tnt.minimap_h;
            int map_w = bs.tnt.width_tiles  > 0 ? bs.tnt.width_tiles  : mw;
            int map_h = bs.tnt.height_tiles > 0 ? bs.tnt.height_tiles : mh;
            int content_w, content_h;
            if (map_w >= map_h) {
                content_w = mw;
                content_h = (mh * map_h + map_w / 2) / map_w;
            } else {
                content_w = (mw * map_w + map_h / 2) / map_h;
                content_h = mh;
            }
            if (content_w < 1) content_w = 1;
            if (content_h < 1) content_h = 1;
            if (content_w > mw) content_w = mw;
            if (content_h > mh) content_h = mh;

            int inner_w = preview.w - 2, inner_h = preview.h - 2;
            /* Fit content into inner preview preserving aspect. Use
             * floating-point only to avoid awkward rounding games. */
            int fit_w, fit_h;
            if (content_w * inner_h >= content_h * inner_w) {
                fit_w = inner_w;
                fit_h = (content_h * inner_w + content_w / 2) / content_w;
            } else {
                fit_h = inner_h;
                fit_w = (content_w * inner_h + content_h / 2) / content_h;
            }
            if (fit_w < 1) fit_w = 1;
            if (fit_h < 1) fit_h = 1;
            int off_x = (inner_w - fit_w) / 2;
            int off_y = (inner_h - fit_h) / 2;
            bs.preview_content = (SDL_Rect){ preview.x + 1 + off_x,
                                             preview.y + 1 + off_y, fit_w, fit_h };
            bs.preview_map_w = map_w;
            bs.preview_map_h = map_h;

            for (int y = 0; y < fit_h; y++) {
                int sy = y * content_h / fit_h;
                for (int x = 0; x < fit_w; x++) {
                    int sx = x * content_w / fit_w;
                    uint32_t px = bs.tnt.minimap_rgba[sy * mw + sx];
                    SDL_Rect p = { preview.x + 1 + off_x + x,
                                   preview.y + 1 + off_y + y, 1, 1 };
                    SDL_FillRect(off, &p, px);
                }
            }
        } else { // Fallback

            /* Simple grid placeholder, sized by the .ota size key. */
            int gx = bs.map_size_x > 0 ? bs.map_size_x : 6;
            int gy = bs.map_size_y > 0 ? bs.map_size_y : 6;
            if (gx > 32) gx = 32;
            if (gy > 32) gy = 32;
            int cell_w = (preview.w - 2) / gx;
            int cell_h = (preview.h - 2) / gy;
            if (cell_w < 1) cell_w = 1;
            if (cell_h < 1) cell_h = 1;
            uint32_t cell_color = SDL_MapRGBA(off->format, 60, 50, 35, 255);
            uint32_t spacer     = SDL_MapRGBA(off->format, 40, 32, 22, 255);
            for (int y = 0; y < gy; y++) {
                for (int x = 0; x < gx; x++) {
                    SDL_Rect c = {
                        preview.x + 1 + x * cell_w,
                        preview.y + 1 + y * cell_h,
                        cell_w - 1, cell_h - 1
                    };
                    SDL_FillRect(off, &c,
                        ((x + y) & 1) ? cell_color : spacer);
                }
            }
        }
    }

    /* The starts on the picture, each in the colour of the seat that
     * claimed it or that the rule deals it to. */
    {
        TAK_StartMarks marks;
        StartMarks_FromConfig(&marks, &bs.map_summary, &bs.cfg);
        StartMap_Draw(off, bs.preview_content, bs.preview_map_w, bs.preview_map_h,
                      &marks, bs.font_small);
    }

    /* Map list overlay. Rows carry the authored map name and the row
     * pitch is MapNameEntryTemplate's height (legacy:136017 clones that
     * template once per map). The overlay stops short of the scrollbar
     * so the BattleBar art stays visible. */
    if (bs.font_small) {
        SDL_Rect listrect = maplist_rect();
        SDL_FillRect(off, &listrect, SDL_MapRGBA(off->format, 16, 12, 8, 255));
        int rows = maplist_rows_visible();
        for (int r = 0; r < rows; r++) {
            int at = bs.map_scroll + r;
            if (at < 0 || at >= bs.browser.shown_count) break;
            int idx = bs.browser.shown[at];
            int y = listrect.y + r * BS_MAP_ROW_HEIGHT + 3;
            if (idx == bs.selected_map) {
                SDL_Rect sel = { listrect.x, listrect.y + r * BS_MAP_ROW_HEIGHT,
                                 listrect.w, BS_MAP_ROW_HEIGHT };
                SDL_FillRect(off, &sel, SDL_MapRGBA(off->format, 60, 50, 35, 255));
            }
            const TAK_MapRow *row = &bs.browser.rows[idx];
            Font_DrawString(bs.font_small, off, listrect.x + 6, y, row->display);
            /* Its starts and its size, as the original's lobby writes it. */
            char cell[16];
            snprintf(cell, sizeof(cell), "%d", row->players);
            if (row->players > 0)
                Font_DrawString(bs.font_small, off, listrect.x + listrect.w - 54 -
                                Font_MeasureString(bs.font_small, cell), y, cell);
            if (row->size_x > 0) {
                snprintf(cell, sizeof(cell), "%d x %d", row->size_x, row->size_y);
                Font_DrawString(bs.font_small, off, listrect.x + listrect.w - 4 -
                                Font_MeasureString(bs.font_small, cell), y, cell);
            }
        }
        MapBrowser_DrawStrip(&bs.browser, &bs_strip, off, bs.font_small);
    }


    /* Hovered-widget tooltip in the HelpText strip. */
    if (bs.font_header) {
        const GUIWidget *hw = GUIRuntime_HoveredWidget(bs.rt);
        if (hw && hw->tooltip[0]) {
            const GUIWidget *help = GUIDialog_FindByName(&bs.dialog, "HelpText");
            SDL_Rect r = help ? help->rect : (SDL_Rect){ 208, 452, 224, 30 };
            SDL_FillRect(off, &r, SDL_MapRGBA(off->format, 20, 14, 8, 255));
            int tw = Font_MeasureString(bs.font_header, hw->tooltip);
            Font_DrawString(bs.font_header, off,
                             r.x + (r.w - tw) / 2, r.y + 4, hw->tooltip);
        }
    }

}

/* Escape leaves for the menu on the frame it goes down, so a key
 * still held from a dialog that closed on it is not a press here. */
static void bs_keys(const Uint8 *keys) {
    int esc = keys[SDL_SCANCODE_ESCAPE] != 0;
    if (esc && !bs.prev_esc) bs.pending_nextstate = GAMESTATE_MENU;
    bs.prev_esc = esc;
}

int BattleSetup_Tick(TAK_Platform *platform, float frame_dt) {
    (void)frame_dt;
    if (!bs.initialized) return GAMESTATE_BATTLE_SETUP;

    if (s_autostart) {
        s_autostart = 0;
        int want = bs_autostart_map_index();
        if (want < 0 && s_autostart_map[0]) {
            fprintf(stderr, "BattleSetup: no map named \"%s\"\n", s_autostart_map);
        } else if (want >= 0 && want != bs.selected_map) {
            BattleSetup_SelectMap(want);
        }
        if (s_autostart_has_seed) bs.cfg.seed = s_autostart_seed;
        if (s_autostart_los >= 0) bs.cfg.line_of_sight = s_autostart_los;
        if (want >= 0 && bs.selected_map >= 0 && bs.browser.count > 0 &&
            World_BeginLoad(platform, &bs.cfg, bs.browser.rows[bs.selected_map].key,
                            bs.map_kingdom) == 0) {
            WebStats_Starting("skirmish", NULL);
            bs.pending_nextstate = GAMESTATE_GAME_LOADING;
        } else {
            fprintf(stderr, "BattleSetup: autostart could not begin a skirmish (%d maps)\n", bs.browser.count);
            s_autostart_failed = 1;
        }
    }

    /* The lobby's Load Game opens the same dialog the F1 menu opens
     * (legacy:137474-137477), over the lobby rather than over a
     * battle. It owns the frame while it is up. */
    if (bs.browser_open) {
        GUIRuntime_Render(bs.rt);
        SaveBrowserResult r = SaveBrowser_Tick(platform);
        int next = bs_take_browser_result(r, platform);
        UI_Present(platform);
        if (next >= 0) return next;
        return GAMESTATE_BATTLE_SETUP;
    }

    /* So does the Enhancements dialog. Ok keeps its boxes. */
    if (bs.rules_open) {
        bs_draw();
        if (!RulesDialog_Tick(platform)) {
            uint32_t mask = 0;
            if (RulesDialog_Kept(&mask)) bs.cfg.enhancements = mask;
            bs.rules_open = 0;
            bs.prev_esc = 1;
        }
        UI_Present(platform);
        return GAMESTATE_BATTLE_SETUP;
    }

    /* The options dialog owns the frame the same way, over the lobby
     * drawn as it stands. */
    if (bs.options_open) {
        bs_draw();
        if (Options_Tick(platform, 0.0f) != GAMESTATE_OPTIONS) {
            Options_Shutdown();
            bs.options_open = 0;
            bs.prev_esc = 1;
        }
        return GAMESTATE_BATTLE_SETUP;
    }

    int wx, wy, mx, my;
    SDL_GetMouseState(&wx, &wy);
    if (!TAK_Platform_MapMouseToCanvas(platform, wx, wy, &mx, &my)) {
        mx = -1; my = -1;
    }
    int mouse_state = SDL_GetMouseState(NULL, NULL);
    int mouse_left = mouse_state & SDL_BUTTON(SDL_BUTTON_LEFT);

    /* ── Slider drag handling ─────────────────────────────────────
     * Start dragging when the mouse is pressed over the slider track
     * or thumb; keep updating the value while held; stop on release. */
    {
        SDL_Point pt = { mx, my };
        SDL_Rect bar;
        bs_draw_rect(bs.idx_units_track, &bar);
        /* Expand the hit zone vertically a few pixels so grabbing the
         * thumb is forgiving. */
        SDL_Rect drag_zone = { bar.x - 4, bar.y - 4, bar.w + 8, bar.h + 8 };
        if (mouse_left && !bs.dragging_slider && SDL_PointInRect(&pt, &drag_zone)) {
            bs.dragging_slider = 1;
        }
        if (!mouse_left) bs.dragging_slider = 0;
        if (bs.dragging_slider) {
            bs.cfg.units_per_side = units_from_mouse_x(mx);
        }
    }

    /* ── Map list thumb drag ──────────────────────────────────────
     * Grab the ScrollThumb and the list follows the pointer. The thumb
     * travels only inside the BattleBar art, between the two nubs. */
    if (bs.idx_maplist_thumb >= 0 && bs.idx_maplist_track >= 0) {
        SDL_Point pt = { mx, my };
        SDL_Rect thumb_draw;
        bs_draw_rect(bs.idx_maplist_thumb, &thumb_draw);
        if (mouse_left && !bs.dragging_maplist &&
            SDL_PointInRect(&pt, &thumb_draw)) {
            bs.dragging_maplist = 1;
            bs.maplist_grab_dy  = my - thumb_draw.y;
        }
        if (!mouse_left) bs.dragging_maplist = 0;
        if (bs.dragging_maplist) {
            SDL_Rect track;
            int thumb_h = 1;
            maplist_thumb_travel(&track, &thumb_h);
            int travel = track.h - thumb_h;
            int max_scroll = maplist_max_scroll();
            if (travel > 0 && max_scroll > 0) {
                int rel = my - bs.maplist_grab_dy - track.y;
                if (rel < 0) rel = 0;
                if (rel > travel) rel = travel;
                bs.map_scroll = (rel * max_scroll + travel / 2) / travel;
                clamp_map_scroll();
                GUIWidget *tw = &bs.dialog.children[bs.idx_maplist_thumb];
                tw->rect.y = track.y + rel + (tw->rect.y - thumb_draw.y);
            }
        }
    }

    char clicked[64];
    int  clicked_idx = -1;
    /* Suppress click routing while dragging so the slider doesn't trigger
     * widget actions. */
    int  suppress_click = bs.dragging_slider || bs.dragging_maplist;
    int  got_click = suppress_click
                     ? (GUIRuntime_UpdateEx(bs.rt, mx, my, mouse_left,
                                             clicked, sizeof(clicked),
                                             &clicked_idx), 0)
                     : GUIRuntime_UpdateEx(bs.rt, mx, my, mouse_left,
                                             clicked, sizeof(clicked),
                                             &clicked_idx);
    if (got_click) bs_on_click(clicked, clicked_idx, mx, platform);

    /* Map list clicks — detect by rect lookup since the list isn't a
     * simple button widget. */
    static int prev_mouse_left = 0;
    if (!mouse_left && prev_mouse_left && !suppress_click) {
        SDL_Rect maplist = maplist_rect();
        SDL_Point pt = { mx, my };
        if (SDL_PointInRect(&pt, &maplist)) {
            int row = (my - maplist.y) / BS_MAP_ROW_HEIGHT;
            int at = bs.map_scroll + row;
            if (at >= 0 && at < bs.browser.shown_count)
                BattleSetup_SelectMap(bs.browser.shown[at]);
        }
        if (MapBrowser_StripPress(&bs.browser, &bs_strip, mx, my, 1)) bs_query_changed();

        /* Track above/below the thumb pages the list, the way a scrollbar
         * gutter does. */
        SDL_Rect track, thumb_draw;
        int thumb_h = 1;
        maplist_thumb_travel(&track, &thumb_h);
        bs_draw_rect(bs.idx_maplist_thumb, &thumb_draw);
        if (bs.idx_maplist_track >= 0 && SDL_PointInRect(&pt, &track)) {
            int rows_visible = maplist_rows_visible();
            if (my < thumb_draw.y)                bs.map_scroll -= rows_visible;
            else if (my >= thumb_draw.y + thumb_h) bs.map_scroll += rows_visible;
            clamp_map_scroll();
        }
    }
    prev_mouse_left = mouse_left;
    int mouse_right = (mouse_state & SDL_BUTTON(SDL_BUTTON_RIGHT)) != 0;
    if (!mouse_right && bs.prev_right &&
        MapBrowser_StripPress(&bs.browser, &bs_strip, mx, my, -1)) bs_query_changed();
    bs.prev_right = mouse_right;
    if (!suppress_click) bs_start_pointer(mx, my, mouse_left);
    {
        int back = platform->has_focus &&
                   SDL_GetKeyboardState(NULL)[SDL_SCANCODE_BACKSPACE];
        int press = (back && !bs.prev_back) || platform->pressed_backspace;
        if (MapBrowser_Type(&bs.browser, platform, press)) bs_query_changed();
        bs.prev_back = back;
        int at = MapBrowser_ListKeys(&bs.browser, platform,
                                     MapBrowser_ShownAt(&bs.browser, bs.selected_map),
                                     maplist_rows_visible(), &bs.map_scroll);
        if (at >= 0) {
            BattleSetup_SelectMap(bs.browser.shown[at]);
            clamp_map_scroll();
        }
    }

    /* Also accept mouse-wheel over the map list. The pump has the wheel. */
    if (platform->wheel_dy) {
        SDL_Rect maplist = maplist_rect();
        SDL_Rect track;
        int thumb_h = 1;
        maplist_thumb_travel(&track, &thumb_h);
        SDL_Point pt = { mx, my };
        if (SDL_PointInRect(&pt, &maplist) || SDL_PointInRect(&pt, &track)) {
            BattleSetup_ScrollMapList(-platform->wheel_dy);
        }
    }

    const Uint8 *keys = SDL_GetKeyboardState(NULL);
    bs_keys(keys);

    sync_checkbox_visuals();
    sync_slider_thumb_position();
    sync_units_label_text();
    sync_map_description();
    sync_maplist_thumb();

    bs_draw();
    UI_Present(platform);

    int next = (bs.pending_nextstate >= 0) ? bs.pending_nextstate
                                           : GAMESTATE_BATTLE_SETUP;
    bs.pending_nextstate = -1;
    return next;
}

void BattleSetup_Press(const char *name) {
    if (!bs.initialized || !name) return;
    bs_on_click(name, -1, 0, bs.plat);
}

int BattleSetup_BrowserOpen(void) { return bs.initialized && bs.browser_open; }
int BattleSetup_OptionsOpen(void) { return bs.initialized && bs.options_open; }
int BattleSetup_RulesOpen(void) { return bs.initialized && bs.rules_open; }

int BattleSetup_DebugKeyFrame(int scancode) {
    static Uint8 frame_keys[SDL_NUM_SCANCODES];
    if (!bs.initialized) return GAMESTATE_MENU;
    memset(frame_keys, 0, sizeof(frame_keys));
    if (scancode > 0 && scancode < SDL_NUM_SCANCODES) frame_keys[scancode] = 1;
    bs_keys(frame_keys);
    int next = (bs.pending_nextstate >= 0) ? bs.pending_nextstate
                                           : GAMESTATE_BATTLE_SETUP;
    bs.pending_nextstate = -1;
    return next;
}

int BattleSetup_DebugBrowserResult(int result, TAK_Platform *platform) {
    if (!bs.initialized || !bs.browser_open) return -1;
    return bs_take_browser_result((SaveBrowserResult)result, platform);
}
