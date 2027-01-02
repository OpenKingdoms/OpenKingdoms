/*
 * loading.c -- Loading screen (GAMESTATE_GAME_LOADING).
 *
 * Renders loadscreen.gui as the backdrop + a simple progress bar drawn
 * as a filled rect overlay. The engine lane calls Loading_SetProgress
 * as assets load. When progress reaches 1.0, Tick returns GAMESTATE_IN_GAME.
 */

#include "tak_perf_probe.h"
#include "tak_net_session.h"
#include "tak_net_match.h"
#include "tak_settings.h"
#include "tak_sim_hash.h"
#include "tak_loading.h"
#include "tak_multiplayer.h"
#include "tak_maps.h"
#include "tak_gameloop.h"
#include "tak_gui.h"
#include "tak_terrain.h"
#include "tak_unit.h"
#include "tak_features.h"
#include "tak_tex_atlas.h"
#include "tak_gui_render.h"
#include "tak_blit.h"
#include "tak_bink.h"
#include "tak_paths.h"
#include "tak_ui.h"
#include "tak_world.h"
#include "tak_tdf.h"
#include "tak_palette.h"
#include "tak_tnt.h"
#include "tak_memory.h"
#include "tak_mission.h"
#include "tak_mission_script.h"
#include "tak_map_scenario.h"
#include "tak_chat.h"
#include "tak_game_sound.h"
#include "tak_fog.h"
#include "tak_moveinfo.h"
#include "tak_util.h"
#include "tak_sides.h"
#include "tak_savegame.h"
#include "tak_message_box.h"
#include "tak_hud_layout.h"
#include "tak_click_map.h"
#include <SDL.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* Asset-load state machine. Loading_Tick advances one step per frame
 * so the progress bar + Bink remain responsive. Each step is a stub
 * until step 6 wires in real work (TDF parse, TNT load, atlas build,
 * start position extraction, camera centering). */
typedef enum {
    LS_PARSE_OTA = 0,
    LS_LOAD_PALETTE,      /* must precede LS_LOAD_TNT — TNT_Load needs
                           * the faction's RGBA table to decode the minimap */
    LS_LOAD_TNT,
    LS_LOAD_CHUNKS,
    LS_LOAD_TEXTURES,     /* unit-mesh texture atlases (tex_atlas.c)        */
    LS_LOAD_UNITS,        /* parse every units/*.fbi into the registry      */
    LS_INIT_WORLD,
    LS_POSITION_CAMERA,
    LS_FINALIZE,
    LS_DONE
} LoadingStep;

static struct {
    int          initialized;
    int          has_dialog;       /* loadscreen.gui may or may not exist */
    GUIDialog    dialog;
    GUIRuntime  *rt;
    float        progress;         /* 0.0..1.0 */
    /* The last percentage told to the other seats, and whether the
     * built world has been reported. Both meaningless outside a match. */
    uint8_t      net_reported;
    uint8_t      net_loaded_sent;
    char         status[96];
    int          held_one_frame;   /* wait one frame after 100% before transition */
    LoadingStep  step;             /* current phase of the asset loader */
    /* Nobody built a world for this screen to load. It cannot be
     * loaded and it cannot be waited for, so the screen says so and
     * goes back rather than holding a bar that will never move. */
    int          no_world;

    /* Background Bink video, played over the AnimatedControl widget.
     * NULL when the file is missing or FFmpeg is not in the build, as
     * in the browser, and then the stained glass the dialog authors
     * behind the clip is what the arch shows. */
    BinkPlayer  *bg_bink;
    SDL_Rect     bink_rect;        /* AnimatedControl widget rect          */
    SDL_Rect     bar_rect;         /* MainProgress widget rect             */
    int          next_chunk;       // Next terrain chunk idx to load
    int          prev_enter;   /* edges for the refusal box */
    int          prev_esc;
} ld;

/* The save a load is coming out of. It is set before Loading_Init runs
 * and Init clears everything it owns, so this lives outside ld, the way
 * the F1 menu keeps a restart request outside its own state.
 *
 * Setting it is not what stops the loading screen spawning an army on
 * top of the one the file carries. That is World_SetRestoring, raised
 * after World_BeginLoad by whoever brings the world up, and
 * Loading_HasPendingSave is what a path shared with an ordinary
 * restart asks before raising it. */
static TAK_SaveGame *s_pending_save;
static char          s_save_refusal[256];

void Loading_SetPendingSave(TAK_SaveGame *sg) {
    if (s_pending_save && s_pending_save != sg) Save_ReadClose(s_pending_save);
    s_pending_save = sg;
    s_save_refusal[0] = '\0';
}

const char *Loading_SaveRefusal(void) { return s_save_refusal; }

int Loading_HasPendingSave(void) { return s_pending_save != NULL; }


void Loading_SetProgress(float f) {
    if (f < 0.f) f = 0.f;
    if (f > 1.f) f = 1.f;
    ld.progress = f;
}

float Loading_Progress(void) { return ld.progress; }

void Loading_SetStatus(const char *s) {
    if (!s) { ld.status[0] = '\0'; return; }
    strncpy(ld.status, s, sizeof(ld.status) - 1);
    ld.status[sizeof(ld.status) - 1] = '\0';
}

int Loading_Init(TAK_Platform *platform) {
    (void)platform;
    memset(&ld, 0, sizeof(ld));

    /* loadscreen.gui is optional — if missing we still render a
     * flat-color backdrop so the user sees *something*. */
    if (GUIDialog_Load(&ld.dialog, "data/guis/loadscreen.gui") == 0) {
        ld.rt = GUIRuntime_Create(&ld.dialog);
        ld.has_dialog = (ld.rt != NULL);
    } else {
        fprintf(stderr, "Loading: loadscreen.gui not available; using plain backdrop\n");
    }

    /* The original starts from the dialog as authored and then clears
     * the placeholder text and hides the per-player rows before the
     * screen is ever drawn (legacy:158031). Without this the arch is
     * ringed with "Static0" and "100%" that the original never shows. */
    if (ld.rt) {
        for (int i = 0; i < 8; i++) {
            char row[24];
            snprintf(row, sizeof(row), "PlayerName%d", i);
            GUIRuntime_SetWidgetVisible(ld.rt, row, 0);
            snprintf(row, sizeof(row), "PlayerPercent%d", i);
            GUIRuntime_SetWidgetVisible(ld.rt, row, 0);
            snprintf(row, sizeof(row), "PlayerProgress%d", i);
            GUIRuntime_SetWidgetVisible(ld.rt, row, 0);
        }
        const GameWorld *world = World_Get();
        GUIRuntime_SetWidgetText(ld.rt, "LoadMap",
                                 world ? world->map_name : "");
        GUIRuntime_SetWidgetText(ld.rt, "LoadText", "");
        GUIRuntime_SetWidgetText(ld.rt, "Percent", "0%");
    }

    /* The clip plays over the AnimatedControl widget, at its top-left
     * and at its own size (legacy:158297). The stained glass authored
     * behind it stays on screen when the clip cannot open. */
    const GUIWidget *anim = ld.rt
        ? GUIRuntime_WidgetByName(ld.rt, "AnimatedControl")
        : NULL;
    ld.bink_rect = anim ? anim->rect : (SDL_Rect){ 168, 46, 423, 351 };

    /* The bar is the one the screen authors: a thin full width strip
     * along the bottom edge, below the phase line and the percentage. */
    const GUIWidget *prog = ld.rt
        ? GUIRuntime_WidgetByName(ld.rt, "MainProgress")
        : NULL;
    ld.bar_rect = prog ? prog->rect : (SDL_Rect){ 19, 444, 597, 10 };

    /* Off the disk, not the archives: the decoder wants a file. */
    ld.bg_bink = BinkPlayer_OpenClip("Movies/Gui/Loadscreen.bik");
    if (ld.bg_bink) {
        fprintf(stderr, "Loading: Loadscreen.bik opened (%dx%d, %d frames)\n",
                BinkPlayer_GetWidth(ld.bg_bink),
                BinkPlayer_GetHeight(ld.bg_bink),
                BinkPlayer_GetFrameCount(ld.bg_bink));
    } else {
        fprintf(stderr, "Loading: no Loadscreen.bik under %s, backdrop will be plain\n",
                Paths_GameDir());
    }

    strncpy(ld.status, "Loading...", sizeof(ld.status) - 1);
    ld.initialized = 1;
    return 0;
}

struct GUIRuntime *Loading_Runtime(void) {
    return ld.initialized ? ld.rt : NULL;
}

int Loading_DebugClip(int *frame, int *count) {
    if (!ld.initialized || !ld.bg_bink) return 0;
    if (frame) *frame = BinkPlayer_CurrentFrame(ld.bg_bink);
    if (count) *count = BinkPlayer_GetFrameCount(ld.bg_bink);
    return 1;
}

void Loading_Shutdown(void) {
    /* A load abandoned before the last phase still owns a reader, and
     * a refusal nobody read still owns a dialog. */
    if (s_pending_save) { Save_ReadClose(s_pending_save); s_pending_save = NULL; }
    MessageBox_Close();
    if (!ld.initialized) return;
    if (ld.bg_bink)     BinkPlayer_Close(ld.bg_bink);
    if (ld.rt)          GUIRuntime_Destroy(ld.rt);
    if (ld.has_dialog)  GUIDialog_Free(&ld.dialog);
    memset(&ld, 0, sizeof(ld));
}

static void fill_rect(SDL_Surface *s, SDL_Rect r, uint32_t rgba) {
    SDL_FillRect(s, &r, rgba);
}

/* Integer clamp helper for bounds checks (used by task 7b). */
/* The play area in window pixels, the screen less the sidebar and the
 * bottom strip, before the battle's HUD has measured it. The view
 * centres on its target in this area (legacy:120476-120481). */
static void loading_play_area(const TAK_Platform *platform, int *w, int *h) {
    int cw = HUD_AUTHORED_W, ch = HUD_AUTHORED_H;
    TAK_Platform_BattleCanvasSize(platform, &cw, &ch);
    HUD_Layout lay;
    HUD_LayoutCompute(NULL, cw, ch, &lay);
    int out[4];
    ClickMap_CanvasRectToWindow(platform->window_w, platform->window_h, cw, ch,
                                lay.play.x, lay.play.y, lay.play.w, lay.play.h,
                                out);
    *w = out[2];
    *h = out[3];
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* A unit a mission's script creates gives its seat what a placed one
 * gives it. */
static void mission_unit_joins_economy(int handle) {
    GameWorld *world = World_Get();
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    if (!world || !units || handle < 0 || handle >= n) return;
    const UnitDef *d = Units_GetDef(units[handle].def_idx);
    if (!d) return;
    /* Storage and income only: the pool takes the mogrium storage field
     * (legacy:226990-226996), a caster's maxmana is its own reserve. */
    int32_t cap_contrib = d->mogrium_storage;
    float regen_contrib = d->mogrium_income_per_sec;
    if (cap_contrib || regen_contrib) {
        Economy_OnMonarchSpawn(&world->economy, units[handle].player_id,
                               cap_contrib, regen_contrib);
    }
}

static int32_t mission_seat_mana(int player_id) {
    GameWorld *world = World_Get();
    return world ? Economy_GetMana(&world->economy, player_id) : 0;
}

/* PLAY-SOUND from a map script: flat, full volume, the low three bits
 * of its argument the priority (legacy:178318-178326). */
static void mission_script_sound(const char *name, int flags) {
    GameSound_Play2D(name, 0x7f, flags & 7);
}

/* A scripted map's line for this machine's seat, "name> text" as the
 * original writes it (legacy:171683-171727). */
static void scenario_message(int to, int from, const char *text) {
    const GameWorld *w = World_Get();
    if (!w || to != Units_LocalPlayer() || TAK_Match_IsWatching()) return;
    const char *name = from >= 1 && from <= TAK_MAX_PLAYERS ? w->cfg.players[from - 1].name : "";
    char line[CHAT_TEXT_MAX];
    snprintf(line, sizeof line, "%s> %s", name, text);
    Chat_Push(line, CHAT_TYPE_MINE, to, SDL_GetTicks());
}

/* "missions/missions/takmission01_mt.ota" to "takmission01_mt". */
static void mission_stem(const char *path, char *out, size_t cap) {
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    snprintf(out, cap, "%s", base);
    char *dot = strrchr(out, '.');
    if (dot) *dot = 0;
}

/* A player's monarch is the commander its side names in sidedata
 * (legacy:178022-178031), CRESAGE for Creon. -1 when the side names
 * none or the unit is not loaded. */
static int side_monarch_def(int side_index) {
    const TakSideInfo *side = Sides_Get(side_index);
    if (!side || !side->commander[0]) return -1;
    return Units_FindDefByName(side->commander);
}

/* A skirmish or a match hands the starts out by the lobby's claims
 * (BattleConfig_AssignStarts). Each start's player becomes the seat it
 * went to, 0 for none, and the list keeps its file order so the
 * monarchs spawn in the order they always did. */
static void assign_start_positions(GameWorld *world) {
    int n = world->num_start_positions;
    int order[TAK_MAX_PLAYERS];
    for (int i = 0; i < n; i++) order[i] = i;
    for (int i = 1; i < n; i++) {        /* by StartPos number, stable */
        int v = order[i], k = i;
        while (k > 0 && world->start_positions[order[k - 1]].player >
                        world->start_positions[v].player) {
            order[k] = order[k - 1];
            k--;
        }
        order[k] = v;
    }
    int dealt[TAK_MAX_PLAYERS];
    BattleConfig_AssignStarts(&world->cfg, n, dealt);
    int seat_of[TAK_MAX_PLAYERS];
    for (int k = 0; k < n; k++) seat_of[k] = 0;
    for (int i = 0; i < TAK_MAX_PLAYERS; i++)
        if (dealt[i] >= 0) seat_of[dealt[i]] = i + 1;
    for (int k = 0; k < n; k++)
        world->start_positions[order[k]].player = seat_of[k];
}

/* Advance the loader one phase. Called once per Loading_Tick so each
 * phase is rendered between before the next one starts — the progress
 * bar and Bink both stay smooth. Dependency order: palette must build
 * before TNT_Load (TNT needs the RGBA table for minimap decode), TNT
 * before chunk upload, everything before the world/camera init.
 * platform is threaded through for LS_LOAD_CHUNKS — it needs the GPU
 * renderer to upload textures. */
static void loading_advance_step(TAK_Platform *platform) {
    switch (ld.step) {

    case LS_PARSE_OTA: {
        Loading_SetStatus("Loading map info...");
        Loading_SetProgress(0.10f);

        GameWorld *world = World_Get();
        if (!world) { ld.no_world = 1; break; }

        /* The map pack, the maps folder and the missions folder, in
         * the order the original looks in (see tak_maps.h). */
        char ota_path[256];
        TAK_Maps_FindFile(world->map_name, "ota", ota_path, sizeof(ota_path));
        int is_campaign_ota =
            (tak_strnicmp(ota_path, "missions/", 9) == 0);
        /* A map whose .ota does not open keeps no earlier battle's roster. */
        Mission_Free(&world->mission);
        TDFFile *tdf = TDF_Open(ota_path);
        if (!tdf || TDF_Load(tdf) != 0) {
            fprintf(stderr, "LS_PARSE_OTA: could not open/parse %s.ota\n",
                    world->map_name);
            if (tdf) TDF_Close(tdf);
            ld.step = LS_LOAD_PALETTE;
            break;
        }

        /* Navigate GlobalHeader -> Map Data -> specials -> specialN.
         * API quirks:
         *  - TDF_PushSection returns 0 on success, -1 on failure. Must
         *    be compared `== 0`; a naked `if (Push...)` inverts logic.
         *  - TDF_OpenSection(idx) mutates current_section to the child,
         *    so sibling enumeration with it is broken. Use the iterator
         *    API (GetFirstSection / GetNextSection) instead — it walks
         *    a separate iter_section cursor that survives Push/Pop. */
        world->num_start_positions = 0;
        world->no_sea_level_trigger = 0;
        /* The wind blows 100 to 2000 on a map that names none
         * (legacy:168998-169001). */
        int wind_min = 100, wind_max = 2000;
        if (TDF_PushSection(tdf, "GlobalHeader") == 0) {
            world->no_sea_level_trigger =
                TDF_ReadInt(tdf, "nosealeveltrigger", 0) ? 1 : 0;
            wind_min = TDF_ReadInt(tdf, "minwindspeed", 100);
            wind_max = TDF_ReadInt(tdf, "maxwindspeed", 2000);
            TDF_PopSection(tdf);
        }
        Features_WindBegin(world, wind_min, wind_max);
        if (TDF_PushSection(tdf, "GlobalHeader") == 0 &&
            TDF_PushSection(tdf, "Map Data")     == 0 &&
            TDF_PushSection(tdf, "specials")     == 0) {
            const char *name = TDF_GetFirstSection(tdf);
            while (name && world->num_start_positions < TAK_MAX_PLAYERS) {
                if (TDF_PushSection(tdf, name) == 0) {
                    const char *what = TDF_ReadString(tdf, "specialwhat", "");
                    if (what && strncmp(what, "StartPos", 8) == 0 &&
                        what[8] >= '1' && what[8] <= '9') {
                        StartPos *sp = &world->start_positions[world->num_start_positions++];
                        sp->player = what[8] - '0';
                        sp->x      = TDF_ReadInt(tdf, "XPos", 0);
                        sp->z      = TDF_ReadInt(tdf, "ZPos", 0);
                    }
                    TDF_PopSection(tdf);
                }
                name = TDF_GetNextSection(tdf);
            }
        }
        /* PushSection stack unwinds with TDF_Close; no need to pop each
         * level individually as long as we Close next. */
        TDF_Close(tdf);
        if (!is_campaign_ota && !world->cfg.numbered_starts)
            assign_start_positions(world);

        if (is_campaign_ota && Mission_LoadOTA(ota_path, &world->mission) == 0) {
            /* LS_INIT_WORLD builds the fog from these options. */
            Mission_ApplyVisibility(&world->mission, &world->cfg);
            /* A save keeps the colours its battle was played in. */
            if (!World_IsRestoring())
                Mission_ApplySeatColors(&world->mission, &world->cfg);
            fprintf(stderr,
                    "LS_PARSE_OTA: campaign mission placements parsed: %d\n",
                    world->mission.placement_count);
        }
        /* A map's roster is the <stem>.tdf beside it, read in a match with
         * Use Map Script on, never in a skirmish (legacy:168848-168857,
         * legacy:164261-164315). It is the file the map's share carries. */
        if (!is_campaign_ota && world->cfg.map_script) {
            char tdf_path[256];
            if (TAK_Maps_FindFile(world->map_name, "tdf", tdf_path, sizeof(tdf_path)) == 0 &&
                Mission_LoadMapRoster(tdf_path, &world->mission) == 0)
                fprintf(stderr, "LS_PARSE_OTA: %s allows %d unit types\n",
                        tdf_path, world->mission.roster_count);
        }

        fprintf(stderr, "LS_PARSE_OTA: %d start positions parsed\n",
                world->num_start_positions);
        ld.step = LS_LOAD_PALETTE;
        break;
    }

    case LS_LOAD_PALETTE: {
        Loading_SetStatus("Building palette...");
        Loading_SetProgress(0.25f);

        GameWorld *world = World_Get();
        if (!world) { ld.step = LS_DONE; break; }

        /* Build the global feature registry up front so the TNT load
         * (next phase) can resolve feature_layer IDs to FeatureDefs.
         * Walks data/features/<world>/*.tdf alphabetically — matches
         * legacy load order so TNT IDs and our indices align. */
        Features_LoadAll();

        Palette pal;
        int ok = 0;
        if (world->map_kingdom[0]) {
            char pal_path[128];
            snprintf(pal_path, sizeof(pal_path),
                     "data/palettes/%s.pcx", world->map_kingdom);
            ok = (Palette_LoadPCX(&pal, pal_path) == 0);
        }
        if (!ok) {
            /* Fallback: generic gameart palette — minimap was authored
             * per-faction but this at least gives us readable tones. */
            ok = (Palette_LoadPCX(&pal, "data/palettes/gameart.pcx") == 0);
            if (ok) fprintf(stderr, "LS_LOAD_PALETTE: fell back to gameart.pcx\n");
        }
        if (ok) {
            Palette_BuildRGBATable(&pal, UI_RGBAFormat(),
                                    world->terrain_rgba, 0);
            fprintf(stderr, "LS_LOAD_PALETTE: kingdom=%s\n",
                    world->map_kingdom[0] ? world->map_kingdom : "(none)");
        } else {
            fprintf(stderr, "LS_LOAD_PALETTE: all palette loads failed\n");
            memset(world->terrain_rgba, 0, sizeof(world->terrain_rgba));
        }

        /* Features (lodestones, rocks, trees, lamps) are authored against
         * a dedicated <kingdom>_features.pcx palette. Different colours
         * than terrain — using terrain palette renders stones blue-green
         * and trees cyan. Fall back to terrain palette if the features
         * file is missing so rendering degrades instead of going black. */
        Palette feat_pal;
        int feat_ok = 0;
        if (world->map_kingdom[0]) {
            char fp_path[128];
            snprintf(fp_path, sizeof(fp_path),
                     "data/palettes/%s_features.pcx", world->map_kingdom);
            feat_ok = (Palette_LoadPCX(&feat_pal, fp_path) == 0);
        }
        if (feat_ok) {
            Palette_BuildRGBATable(&feat_pal, UI_RGBAFormat(),
                                    world->features_rgba, 0);
            fprintf(stderr, "LS_LOAD_PALETTE: features kingdom=%s\n",
                    world->map_kingdom);
        } else {
            fprintf(stderr, "LS_LOAD_PALETTE: features palette missing — "
                            "falling back to terrain palette\n");
            memcpy(world->features_rgba, world->terrain_rgba,
                   sizeof(world->features_rgba));
        }
        ld.step = LS_LOAD_TNT;
        break;
    }

    case LS_LOAD_TNT: {
        Loading_SetStatus("Loading terrain...");
        Loading_SetProgress(0.55f);

        GameWorld *world = World_Get();
        if (!world) { ld.step = LS_DONE; break; }

        char tnt_path[256];
        TAK_Maps_FindFile(world->map_name, "tnt", tnt_path, sizeof(tnt_path));
        int rc = TNT_Load(&world->tnt, tnt_path, world->terrain_rgba);
        int scale = PerfProbe_Scale();
        if (rc == 0 && scale > 1 && TNT_DebugTile(&world->tnt, scale) == 0) {
            /* Each start moves into its own copy of the map, so the
             * seats spread over the whole of it (a measurement only). */
            int ow = world->tnt.width_tiles / scale, oh = world->tnt.height_tiles / scale;
            for (int s = 0; s < world->num_start_positions; s++) {
                int t = s % (scale * scale);
                /* Starts are in map squares, as the map's own width is. */
                world->start_positions[s].x += (t % scale) * ow;
                world->start_positions[s].z += (t / scale) * oh;
            }
        }
        if (rc == 0) {
            /* The map carries its own sea level and every depth test
             * reads it, whatever the kingdom's data sheet says
             * (legacy:224912). */
            world->water_height = world->tnt.sea_level;
            fprintf(stderr, "LS_LOAD_TNT: loaded %s.tnt (%dx%d tiles, %dx%d blocks, sea %d)\n",
                    world->map_name, world->tnt.width_tiles,
                    world->tnt.height_tiles,
                    world->tnt.blocks_w, world->tnt.blocks_h,
                    world->water_height);
            /* Full per-map name table dump so we can see every feature
             * the map can spawn — even the ones that aren't currently
             * referenced by feature_layer. Helps diagnose unresolved
             * IDs (red dots at render time). */
            if (world->tnt.feature_names && world->tnt.num_feature_names > 0) {
                fprintf(stderr,
                    "LS_LOAD_TNT: per-map name table has %d entries:\n",
                    world->tnt.num_feature_names);
                for (int q = 0; q < world->tnt.num_feature_names; q++) {
                    int g = Features_FindByName(world->tnt.feature_names[q]);
                    fprintf(stderr,
                        "  [%d] '%s' -> global=%d %s\n",
                        q, world->tnt.feature_names[q], g,
                        g >= 0 ? "OK" : "UNRESOLVED");
                }
            }

            /* Walk the TNT feature_layer and capture every non-sentinel
             * cell. Each cell is a uint16: 0xFFFF / 0xFFFB are
             * sentinels (empty / continuation), anything else is a
             * feature index pointing into the global feature registry
             * built from data/features/<world>/*.tdf. We only store the
             * leading cell (the one whose tile is the feature's
             * top-left footprint) — TAK marks continuation cells with
             * sentinel values, so plain-iteration of indexed cells
             * yields one entry per feature instance. */
            int W = world->tnt.width_tiles;
            int H = world->tnt.height_tiles;
            const uint16_t *fl = world->tnt.feature_layer;
            if (fl && W > 0 && H > 0) {
                /* First pass: count. */
                int n = 0;
                for (int i = 0; i < W * H; i++) {
                    if (fl[i] < 0xFFF0u) n++;
                }
                if (n > 0) {
                    world->features =
                        (struct MapFeature *)tak_malloc((size_t)n * sizeof(*world->features));
                    if (world->features) {
                        int k = 0;
                        for (int z = 0; z < H && k < n; z++) {
                            for (int x = 0; x < W && k < n; x++) {
                                uint16_t v = fl[z * W + x];
                                if (v < 0xFFF0u) {
                                    /* Resolve LOCAL TNT id -> per-map name ->
                                     * global registry idx. The legacy engine
                                     * does the same two-step lookup: each TNT
                                     * carries its own feature_names table
                                     * (parsed at TNT offset 0x18) and the
                                     * cell value is the index into THAT table,
                                     * not the global registry. */
                                    int gidx = -1;
                                    if (world->tnt.feature_names &&
                                        v < (uint16_t)world->tnt.num_feature_names) {
                                        const char *nm = world->tnt.feature_names[v];
                                        if (nm && nm[0]) {
                                            gidx = Features_FindByName(nm);
                                        }
                                    }
                                    memset(&world->features[k], 0,
                                           sizeof(world->features[k]));
                                    world->features[k].feat_id    = v;
                                    world->features[k].tile_x     = (uint16_t)x;
                                    world->features[k].tile_z     = (uint16_t)z;
                                    world->features[k].global_idx = gidx;
                                    /* Authored scenery sits on its
                                     * footprint centre, never rots and
                                     * belongs to no player. */
                                    {
                                        const FeatureDef *afd =
                                            Features_GetByIndex(gidx);
                                        int afx = (afd && afd->footprint_x > 0)
                                                ? afd->footprint_x : 1;
                                        int afz = (afd && afd->footprint_z > 0)
                                                ? afd->footprint_z : 1;
                                        world->features[k].world_x =
                                            (int32_t)x * 16 + afx * 8;
                                        world->features[k].world_y =
                                            (int32_t)z * 16 + afz * 8;
                                    }
                                    world->features[k].heading         = 0;
                                    /* Level, not whatever the heap held:
                                     * the hash reads the tilt, so every
                                     * machine has to build the same. */
                                    world->features[k].pitch           = 0;
                                    world->features[k].roll            = 0;
                                    world->features[k].color_idx       = -1;
                                    world->features[k].decompose_ticks = -1;
                                    world->features[k].sink_ticks      = 0;
                                    world->features[k].facing          = 0;
                                    k++;
                                }
                            }
                        }
                        world->feature_count = k;
                        world->feature_cap   = n;
                        Features_NoteListReplaced();
                        Features_MarkChanged(world);
                        fprintf(stderr,
                            "LS_LOAD_TNT: %d feature cells captured (lodestones, rocks, trees etc.)\n",
                            k);
                        /* Diagnostic: print every unique LOCAL id, with
                         * the per-map name and resolved global category. */
                        int seen[256] = {0};
                        int seen_cat[256] = {0};
                        int n_seen = 0;
                        for (int q = 0; q < k; q++) {
                            int id = world->features[q].feat_id;
                            int dup = 0;
                            for (int s = 0; s < n_seen; s++) {
                                if (seen[s] == id) {
                                    seen_cat[s]++;
                                    dup = 1;
                                    break;
                                }
                            }
                            if (dup || n_seen >= 256) continue;
                            seen[n_seen] = id;
                            seen_cat[n_seen] = 1;
                            n_seen++;
                        }
                        fprintf(stderr, "  %d distinct local feature IDs:\n", n_seen);
                        for (int s = 0; s < n_seen; s++) {
                            const char *map_name =
                                (seen[s] < world->tnt.num_feature_names &&
                                 world->tnt.feature_names)
                                    ? world->tnt.feature_names[seen[s]]
                                    : "<no-name>";
                            int gidx = (map_name && map_name[0])
                                       ? Features_FindByName(map_name) : -1;
                            const FeatureDef *fd = Features_GetByIndex(gidx);
                            fprintf(stderr,
                                "    local=%d (x%d) name='%s' -> global=%d %s [%s]\n",
                                seen[s], seen_cat[s], map_name,
                                gidx,
                                fd ? fd->name : "<unresolved>",
                                fd ? (fd->category[0] ? fd->category : "(no cat)") : "?");
                        }
                    }
                }
            }
        } else {
            fprintf(stderr, "LS_LOAD_TNT: failed to load %s.tnt\n",
                    world->map_name);
            /* Later phases check tnt.width_tiles > 0 before using it. */
        }
        ld.step = LS_LOAD_CHUNKS;
        break;
    }
    case LS_LOAD_CHUNKS: {
        Loading_SetStatus("Loading terrain textures...");
        GameWorld *world = World_Get();
        if (!world || !world->tnt.block_chunk_ids) {
            ld.step = LS_INIT_WORLD;
            break;
        }

        /* Lazy-init on first entry. TerrainGrid_Init dedupes chunk_ids,
         * which is what turns CASTLE's 74K blocks into ~1K unique JPG
         * uploads. */
        if (!world->grid) {
            world->grid = TerrainGrid_Init(&world->tnt);
            if (!world->grid) {
                fprintf(stderr, "LS_LOAD_CHUNKS: TerrainGrid_Init failed\n");
                ld.step = LS_INIT_WORLD;
                break;
            }
            ld.next_chunk = 0;
        }

        /* Upload BUDGET unique chunks per tick. Each upload = VFS read
         * + JPG decode + static-texture upload (~5 ms). 5 per frame
         * keeps a 60-FPS loading screen smooth. */
        const int BUDGET = 5;
        int total = world->grid->chunk_count;
        for (int k = 0; k < BUDGET && ld.next_chunk < total; k++) {
            TerrainGrid_LoadChunk(world->grid, ld.next_chunk++, platform);
        }
        Loading_SetProgress(0.55f + 0.20f * ((float)ld.next_chunk / (float)total));

        if (ld.next_chunk >= total) {
            fprintf(stderr, "LS_LOAD_CHUNKS: %d unique chunks uploaded "
                            "(%d x %d blocks)\n",
                    total, world->grid->blocks_w, world->grid->blocks_h);
            ld.step = LS_LOAD_TEXTURES;
        }
        break;
    }
    case LS_LOAD_TEXTURES: {
        /* Build per-GAF atlases for unit/feature textures. One-shot
         * (~88 GAFs × small payloads each) — fast enough to skip the
         * per-frame budget. */
        Loading_SetStatus("Loading unit textures...");
        Loading_SetProgress(0.76f);
        TexAtlas_LoadAll(platform);
        ld.step = LS_LOAD_UNITS;
        break;
    }
    case LS_LOAD_UNITS: {
        Loading_SetStatus("Loading units...");
        Loading_SetProgress(0.78f);
        /* All-at-once: 200-ish FBI files at ~2KB each, parsed through
         * the already-hot TDF code path. Fast enough that budgeting
         * across ticks isn't worth the complexity. */
        uint64_t t_units = SDL_GetPerformanceCounter();
        GameWorld *world = World_Get();
        if (world && TAK_MoveInfo_Load(&world->moveinfo,
                                       "data/gamedata/moveinfo.tdf") == 0) {
            fprintf(stderr, "LS_LOAD_UNITS: loaded %d movement classes\n",
                    world->moveinfo.count);
        } else {
            fprintf(stderr, "LS_LOAD_UNITS: moveinfo.tdf unavailable; "
                            "using FBI slope fallbacks\n");
        }
        uint64_t t_defs = SDL_GetPerformanceCounter();
        Units_LoadDefsFor(world ? world->cfg.crusades_balance : 0);
        uint64_t t_build = SDL_GetPerformanceCounter();
        Units_LoadAllBuildables();
        Units_PlanShadeBands();
        uint64_t t_bake = SDL_GetPerformanceCounter();
        Units_ClearInstances();
        /* M6: pre-bake the canonical monarch meshes so the LS_FINALIZE
         * spawn doesn't pause for 3DO load + bake on first frame.
         * Cheap (~100ms total for 4 meshes). Other unit defs lazy-bake
         * on first sight in M4 fashion. */
        Units_BakeMonarchMeshes();
        if (getenv("TAK_LOAD_TIMES")) {
            double f = (double)SDL_GetPerformanceFrequency() / 1000.0;
            fprintf(stderr, "load-time units: moveinfo %.1f ms, defs %.1f ms, "
                    "buildables %.1f ms, monarch meshes %.1f ms" "%c",
                    (double)(t_defs - t_units) / f, (double)(t_build - t_defs) / f,
                    (double)(t_bake - t_build) / f,
                    (double)(SDL_GetPerformanceCounter() - t_bake) / f, 10);
        }
        ld.step = LS_INIT_WORLD;
        break;
    }
    case LS_INIT_WORLD: {
        Loading_SetStatus("Initializing world...");
        Loading_SetProgress(0.80f);
        GameWorld *world = World_Get();
        if (!world) {
            fprintf(stderr, "No GameWorld struct? That's not good!");
            return;
        }
        /* Here, which every load passes, even one whose map had no
         * terrain to read and so kept the last battle's types. */
        Units_ApplyMissionRoster(&world->mission);
        /* 16 px per tile — confirmed in the legacy map init at
         * line 224930 which stores W_tiles*16 as the map pixel width.
         * Block size follows: 2 tiles per block × 16 = 32 map pixels. */
        world->map_pixels_w = world->tnt.width_tiles  * 16;
        world->map_pixels_h = world->tnt.height_tiles * 16;
        loading_play_area(platform, &world->viewport_w, &world->viewport_h);
        if (Fog_Init(world) != 0) {
            fprintf(stderr, "LS_INIT_WORLD: Fog_Init failed\n");
        }
        ld.step = LS_POSITION_CAMERA;
        break;
    }

    case LS_POSITION_CAMERA: {
        /* The view opens on this machine's own start position, which
         * outside a match is the first seat's. */
        Loading_SetStatus("Positioning view...");
        Loading_SetProgress(0.90f);
        GameWorld *world = World_Get();
        if (!world) {
            fprintf(stderr, "No GameWorld struct? That's not good!");
            return;
        }
        int32_t cam_x = world->map_pixels_w / 2 - world->viewport_w / 2;
        int32_t cam_y = world->map_pixels_h / 2 - world->viewport_h / 2;
        for (int i = 0; i < world->num_start_positions; i++) {
            StartPos curr_start_pos = world->start_positions[i];
            if (curr_start_pos.player == Units_LocalPlayer()) {
                cam_x = curr_start_pos.x * 16 - world->viewport_w / 2; // 16 is a best guess scale factor.. need to figure this out
                cam_y = curr_start_pos.z * 16 - world->viewport_h / 2;
            }
        }

        world->cam_x = clamp_i32(cam_x, 0, World_CamMaxX(world));
        world->cam_y = clamp_i32(cam_y, 0, World_CamMaxY(world));
        fprintf(stderr, "LS_POSITION_CAMERA: cam=(%d, %d)\n", cam_x, cam_y);

        ld.step = LS_FINALIZE;
        break;
    }

    case LS_FINALIZE: {
        Loading_SetStatus("Starting battle...");
        Loading_SetProgress(1.0f);

        /* M7: spawn each active player's monarch at their own start
         * position with their chosen faction + team color. OTA "map
         * squares" are 16 world pixels — same scale LS_POSITION_CAMERA
         * used to center the view. */
        GameWorld *world = World_Get();
        /* A restore brings its own units, its own pools and its own
         * fog. Spawning here would stack a fresh battle under the one
         * the save is about to put back. The flag is put down as soon
         * as this phase has acted on it, rather than left for a
         * teardown an abandoned load might never reach. */
        int restoring = World_IsRestoring();
        World_SetRestoring(0);
        /* A mission's script starts with the mission, new or out of a
         * save. The save puts back where the script had got to. */
        if (world && world->mission.path[0]) {
            char stem[96];
            mission_stem(world->mission.path, stem, sizeof(stem));
            MissionScript_SetSpawnHook(mission_unit_joins_economy);
            MissionScript_SetSoundHook(mission_script_sound);
            MissionScript_SetManaHook(mission_seat_mana);
            MissionScript_Begin(stem, Units_LocalPlayer(), 0);
            MissionScript_SetUnitLimit(Units_SeatUnitCap());
        }
        /* A scripted map in a match plays its .crt, new or out of a
         * save, in place of the monarchs (legacy:177664-177693). */
        int scenario = 0;
        if (world && !world->mission.path[0] && world->cfg.map_script) {
            MapScenario_SetSpawnHook(mission_unit_joins_economy);
            MapScenario_SetMessageHook(scenario_message);
            scenario = MapScenario_Begin(world->map_name) == 1;
        }
        if (world && restoring) {
            fprintf(stderr,
                    "LS_FINALIZE: restoring from a save, nothing spawned\n");
        } else if (world && world->mission.placement_count > 0) {
            int spawned = 0;
            int selected = 0;
            int *handles = (int *)tak_malloc(
                (size_t)world->mission.placement_count * sizeof(int));
            if (handles) {
                for (int i = 0; i < world->mission.placement_count; i++) handles[i] = -1;
            }
            for (int i = 0; i < world->mission.placement_count; i++) {
                const MissionPlacement *p = &world->mission.placements[i];
                int def = Units_FindDefByName(p->unitname);
                int color = Units_PlayerColorIndex(p->player);
                if (def < 0) {
                    fprintf(stderr,
                        "LS_FINALIZE: missing mission unit def '%s' in %s; skipping\n",
                        p->unitname, p->section);
                    continue;
                }
                /* takmission18_ph places 168 units for a seat its maxunits
                 * caps at 150, so a placement is made past the seat's limit. */
                int32_t px = p->x * 16, pz = p->z * 16;
                Units_MissionPlacePoint(def, 0, &px, &pz);
                int handle = Units_SpawnUncapped(def, p->player, color, px, pz);
                if (handle >= 0) {
                    if (handles) handles[i] = handle;
                    float heading = Mission_AngleToHeading(p->angle);
                    const UnitDef *d = Units_GetDef(def);
                    /* Its roll stays in the pad Create turned, under a
                     * body set square at the mission's angle, as in the
                     * original's grabs. */
                    Units_SetHeading(handle, heading);
                    Units_SetHealthPercent(handle, p->health_percent);
                    /* A placed unit's own mana is its share of the
                     * whole, all of it unless the mission says less
                     * (legacy:178572). */
                    {
                        float cur = 0.0f, max = 0.0f;
                        if (Units_GetMana(handle, &cur, &max))
                            Units_DebugSetMana(handle, max * (float)p->mana_percent * 0.01f);
                    }
                    /* Its name for the orders that speak of it. Its own
                     * orders wait until every unit is placed, below. */
                    if (p->ident[0]) MissionOrders_NameUnit(p->ident, handle);
                    if (!handles) MissionOrders_Give(handle, p->initial_mission);
                    if (d) {
                        /* Storage and income only: the pool takes the
                         * mogrium storage field (legacy:226990-226996), a
                         * caster's maxmana is its own reserve. */
                        int32_t cap_contrib = d->mogrium_storage;
                        float regen_contrib = d->mogrium_income_per_sec;
                        if (cap_contrib || regen_contrib) {
                            Economy_OnMonarchSpawn(&world->economy, p->player,
                                                    cap_contrib, regen_contrib);
                        }
                    }
                    if (!selected && p->player == Units_LocalPlayer()) {
                        Units_SelectSingle(handle);
                        selected = 1;
                    }
                    spawned++;
                }
            }
            /* The original places every unit first and then reads each
             * one's orders, so an `i` finds a transport placed after its
             * rider (legacy:228815-228881, the parser at legacy:228246). */
            for (int i = 0; handles && i < world->mission.placement_count; i++) {
                if (handles[i] >= 0)
                    MissionOrders_Give(handles[i], world->mission.placements[i].initial_mission);
            }
            tak_free(handles);
            fprintf(stderr, "LS_FINALIZE: spawned %d campaign unit(s)\n", spawned);
        } else if (world && scenario) {
            MapScenario_Start();
        } else if (world && world->num_start_positions > 0) {
            int has_start[TAK_MAX_PLAYERS + 1] = { 0 };
            int spawnable_slots = 0;
            for (int i = 0; i < world->num_start_positions; i++) {
                int player = world->start_positions[i].player;
                if (player >= 1 && player <= TAK_MAX_PLAYERS) {
                    has_start[player] = 1;
                }
            }
            for (int player = 1; player <= TAK_MAX_PLAYERS; player++) {
                const PlayerSlot *slot = &world->cfg.players[player - 1];
                if (slot->kind == TAK_SLOT_CLOSED) continue;
                if (!has_start[player]) {
                    fprintf(stderr,
                        "LS_FINALIZE: active player %d has no start position on map '%s'\n",
                        player, world->map_name);
                    continue;
                }
                if (!Sides_Get(slot->side)) {
                    fprintf(stderr,
                        "LS_FINALIZE: active player %d has invalid side %d\n",
                        player, slot->side);
                    continue;
                }
                if (side_monarch_def(slot->side) < 0) {
                    fprintf(stderr,
                        "LS_FINALIZE: active player %d has no monarch for side %d\n",
                        player, slot->side);
                    continue;
                }
                spawnable_slots++;
            }

            int spawned = 0;
            for (int i = 0; i < world->num_start_positions; i++) {
                StartPos sp = world->start_positions[i];
                if (sp.player < 1 || sp.player > TAK_MAX_PLAYERS) continue;
                const PlayerSlot *slot = &world->cfg.players[sp.player - 1];
                if (slot->kind == TAK_SLOT_CLOSED) continue;
                const TakSideInfo *side = Sides_Get(slot->side);
                if (!side) continue;

                const char *prefix = side->prefix;
                int def = side_monarch_def(slot->side);
                if (def < 0) {
                    fprintf(stderr,
                        "LS_FINALIZE: no monarch def for side='%s' (player %d); skipping\n",
                        prefix, sp.player);
                    continue;
                }
                int32_t wx = sp.x * 16;
                int32_t wy = sp.z * 16;
                int handle = Units_Spawn(def, sp.player, slot->color, wx, wy);
                if (handle >= 0) {
                    /* Units_Spawn already faces them south, toward the
                     * viewer, which is legacy heading 0 (legacy:197689).
                     * The old debug spread put the local monarch's back
                     * to the camera with his cape over his head.
                     */

                    /* Seed mana pool from the monarch's maxmana /
                     * manarechargerate. The legacy engine does
                     * the same thing — the pool follows the monarch.
                     * Lodestones add (mogriumstorage, mogriumincome)
                     * via the same hook on their spawn. */
                    const UnitDef *d = Units_GetDef(def);
                    if (d) {
                        /* Storage and income only, the same fields a death
                         * takes back (legacy:226990-226996): the monarch's
                         * maxmana is its own reserve. */
                        int32_t cap_contrib   = d->mogrium_storage;
                        float   regen_contrib = d->mogrium_income_per_sec;
                        Economy_OnMonarchSpawn(&world->economy, sp.player,
                                                cap_contrib, regen_contrib);
                    }

                    /* Auto-select this machine's own monarch so the
                     * HUD bottom strip shows a name and a status rather
                     * than an empty box. The original opens centred on
                     * the player's monarch with it picked, and in a
                     * match that is whichever seat this machine took. */
                    if (sp.player == Units_LocalPlayer() &&
                        slot->kind == TAK_SLOT_HUMAN) {
                        Units_SelectSingle(handle);
                    }

                    spawned++;
                    fprintf(stderr,
                        "LS_FINALIZE: spawned %s for P%d (%s, tc=%d) at (%d, %d) mana=%d/%d +%.1f/s\n",
                        Units_GetDef(def)->unitname, sp.player, prefix,
                        slot->color, wx, wy,
                        Economy_GetMana(&world->economy, sp.player),
                        Economy_GetMaxMana(&world->economy, sp.player),
                        (float)Economy_GetRegenRate(&world->economy, sp.player));
                }
            }
            fprintf(stderr, "LS_FINALIZE: %d monarch(s) spawned\n", spawned);
            if (spawnable_slots < 2 || spawned < 2) {
                world->skirmish_game_over = 1;
                world->skirmish_winner_team = 0;
                world->skirmish_local_result = 0;
                strncpy(world->skirmish_end_reason, "Setup Error",
                        sizeof(world->skirmish_end_reason) - 1);
                fprintf(stderr,
                    "LS_FINALIZE: skirmish setup error, spawnable=%d spawned=%d\n",
                    spawnable_slots, spawned);
            }
        }

        if (world && !restoring) {
            uint32_t owners = Units_PlayersWithUnits();
            for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
                if (world->cfg.players[p - 1].kind != TAK_SLOT_CLOSED ||
                    (owners & (1u << p)))
                    Fog_Update(world, p);
            }
        }
        /* A restore drops the layers and builds them again itself. */
        if (world && !restoring) {
            uint64_t warm0 = SDL_GetPerformanceCounter();
            Units_WarmPathCaches(world);
            if (getenv("TAK_LOAD_TIMES"))
                fprintf(stderr, "LS_FINALIZE: route layers built in %.1f ms\n",
                        (double)(SDL_GetPerformanceCounter() - warm0) * 1000.0 /
                        (double)SDL_GetPerformanceFrequency());
        }
        World_MarkLoaded();
        ld.step = LS_DONE;
        break;
    }

    case LS_DONE:
        /* Idle at 100%. main.c's held_one_frame path fires the transition. */
        break;
    }
}

/* A battle coming out of a file is applied once the screen has built
 * the world and every registry the save names is in memory. Returns
 * 0 when there was nothing to apply or it applied, and -1 when the
 * save refused, in which case the world is already gone and the
 * player is holding the reason.
 *
 * Tearing the world down matters: a save refused here has already
 * built one, and dropping the player into a half loaded battle is
 * the worst failure this feature has. The reason is copied out
 * before the teardown, because it is a message about a world that no
 * longer exists and a refusal that arrives blank is worse than
 * none. */
static int loading_apply_pending_save(TAK_Platform *platform) {
    if (!s_pending_save) return 0;
    char err[256];
    err[0] = '\0';
    int rc = Save_Apply(s_pending_save, err, sizeof(err));
    Save_ReadClose(s_pending_save);
    s_pending_save = NULL;
    if (rc == 0) {
        /* A save made before the border could hold the camera past it. */
        GameWorld *w = World_Get();
        if (w) {
            w->cam_x = clamp_i32(w->cam_x, 0, World_CamMaxX(w));
            w->cam_y = clamp_i32(w->cam_y, 0, World_CamMaxY(w));
        }
        MP_SnapshotApplied();
        return 0;
    }
    if (MP_SnapshotApplyFailed(platform)) {
        Loading_Shutdown();
        (void)Loading_Init(platform);
        return -1;
    }
    strncpy(s_save_refusal, err[0] ? err : "This save could not be loaded.",
            sizeof(s_save_refusal) - 1);
    s_save_refusal[sizeof(s_save_refusal) - 1] = '\0';
    fprintf(stderr, "Loading: save refused: %s\n", s_save_refusal);
    World_End(platform);
    (void)MessageBox_Open(s_save_refusal);
    return -1;
}

/* The refusal box over the loading backdrop. Returns 1 once it has
 * been read. */
static int loading_read_refusal(TAK_Platform *platform) {
    SDL_Surface *off = UI_Offscreen();
    if (off) {
        SDL_Rect whole = { 0, 0, 640, 480 };
        fill_rect(off, whole, SDL_MapRGBA(off->format, 12, 10, 8, 255));
    }
    int focus = platform && platform->has_focus;
    const Uint8 *keys = SDL_GetKeyboardState(NULL);
    int enter = focus && (keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER]);
    int esc   = focus && keys[SDL_SCANCODE_ESCAPE];
    int enter_edge = enter && !ld.prev_enter;
    int esc_edge   = esc && !ld.prev_esc;
    ld.prev_enter = enter;
    ld.prev_esc = esc;
    int mx = -1, my = -1, down = 0;
    if (focus) {
        int wx = 0, wy = 0;
        uint32_t buttons = SDL_GetMouseState(&wx, &wy);
        down = (buttons & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
        if (!TAK_Platform_MapMouseToCanvas(platform, wx, wy, &mx, &my)) {
            mx = -1; my = -1;
        }
    }
    int read = MessageBox_Tick(mx, my, down, enter_edge, esc_edge);
    UI_Present(platform);
    return read;
}

/* The seven remote rows and the wait for go.
 *
 * Outside a match every one of these is a no op, which is what lets
 * one loading screen serve a skirmish, a campaign mission and a match.
 */

/* How far this client has got, told to everyone else. Sent only when
 * the number moves, because the load runs one phase a frame and a
 * message a frame for a bar that has not changed is noise. */
static void loading_report_progress(void) {
    TAK_NetClient *c = NetSession_Client();
    if (!c || c->state != TAK_NC_LOADING) return;
    uint8_t pct = (uint8_t)(ld.progress * 100.0f);
    if (pct > 100) pct = 100;
    if (pct == ld.net_reported) return;
    ld.net_reported = pct;
    (void)TAK_NetClient_ReportLoadProgress(c, pct);
}

/* The world is built. Returns 1 when the battle may start, which
 * outside a match is always and inside one is when the server says
 * go, and -1 when the link to the match went. */
static int loading_match_ready(void) {
    TAK_NetClient *c = NetSession_Client();
    if (!c) return 1;
    /* The link went under a match's world: not a battle to play alone. */
    if ((c->state == TAK_NC_GONE || c->state == TAK_NC_REFUSED) && c->start.turn_ticks)
        return -1;
    if (c->state == TAK_NC_PLAYING) {
        /* A world the relay will restart holds here for that GO. */
        if (MP_SnapshotRejected()) return 0;
        /* GO arrived. From here the simulation runs on turns. */
        if (!TAK_Match_IsLive()) {
            /* From turn 0, or from a snapshot's turn. */
            TAK_Match_BeginAt(c, c->seat, c->start.turn_ticks, c->next_turn);
            /* A tab that closes now finds its way back (#293). */
            Settings_SetStr("RejoinMatch", "1");
            Settings_Save();
        }
        return 1;
    }
    if (c->state != TAK_NC_LOADING) return 1;   /* not a match at all */

    if (!ld.net_loaded_sent) {
        ld.net_loaded_sent = 1;
        /* The hash is over the freshly built world. The server compares
         * them before the first tick, which catches a data mismatch
         * while it is still a message rather than a desync ten minutes
         * in. */
        (void)TAK_NetClient_ReportLoaded(c, (uint64_t)TAK_SimHash());
    }
    return 0;
}

int Loading_Tick(TAK_Platform *platform, float frame_dt) {
    if (!ld.initialized) return GAMESTATE_GAME_LOADING;
    /* A match keeps talking while the world builds: the other seven
     * rows are other people's progress and they are watching ours. */
    NetSession_Tick(SDL_GetTicks64());
    loading_report_progress();

    /* A save that refused after the world was built. The world is
     * already gone, so the only thing left is to let the player read
     * why and take them back to the menu. */
    if (MessageBox_IsOpen()) {
        if (loading_read_refusal(platform)) return GAMESTATE_MENU;
        return GAMESTATE_GAME_LOADING;
    }

    SDL_Surface *off = UI_Offscreen();

    /* Advance the asset-load state machine by exactly one phase this
     * frame. Running the loader and the renderer in lockstep is what
     * keeps the progress bar + Bink smooth — the user sees each phase
     * tick past instead of a frozen UI during a big synchronous load. */
    {
        /* TAK_LOAD_TIMES prints what each step and each frame's clip
         * seek cost, the numbers a faster load starts from. */
        static int timing = -1;
        if (timing < 0) timing = getenv("TAK_LOAD_TIMES") != NULL;
        int step = ld.step;
        uint64_t t0 = SDL_GetPerformanceCounter();
        loading_advance_step(platform);
        if (timing) {
            double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 /
                        (double)SDL_GetPerformanceFrequency();
            fprintf(stderr, "load-time step %d: %.1f ms\n", step, ms);
        }
    }
    if (ld.no_world) {
        fprintf(stderr, "Loading: no world to load, going back to the menu\n");
        ld.no_world = 0;
        return GAMESTATE_MENU;
    }

    /* The clip is not played, it is scrubbed: the frame on show is the
     * load's share of the clip, never before the first frame
     * (legacy:158702-158710). */
    if (ld.bg_bink) {
        int count = BinkPlayer_GetFrameCount(ld.bg_bink);
        int frame = (int)(ld.progress * (float)count);
        if (frame > count) frame = count;
        if (frame < 1) frame = 1;
        uint64_t t0 = SDL_GetPerformanceCounter();
        BinkPlayer_SeekTo(ld.bg_bink, frame - 1);
        if (getenv("TAK_LOAD_TIMES"))
            fprintf(stderr, "load-time clip seek to %d: %.1f ms\n", frame - 1,
                    (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 /
                    (double)SDL_GetPerformanceFrequency());
    }
    (void)frame_dt;

    /* The phase and the percentage go into the dialog's own labels each
     * frame, the way the original writes them (legacy:158380). */
    if (ld.rt) {
        char pct[8];
        snprintf(pct, sizeof(pct), "%d%%", (int)(ld.progress * 100.0f + 0.5f));
        GUIRuntime_SetWidgetText(ld.rt, "LoadText", ld.status);
        GUIRuntime_SetWidgetText(ld.rt, "Percent", pct);
    }

    /* The dialog paints the whole backdrop: the stone arch wall from the
     * root widget, then the unlit stained glass, then the lit glass in
     * the arch hollow. The clip, when there is one, goes over the top. */
    if (ld.has_dialog && ld.rt) {
        GUIRuntime_Render(ld.rt);
    } else {
        SDL_Rect whole = { 0, 0, 640, 480 };
        fill_rect(off, whole, SDL_MapRGBA(off->format, 20, 20, 30, 255));
    }

    /* Clip at the widget's top-left and its own size, as the original
     * hands the player only that corner (legacy:158297). It is 422x351
     * against a 423x351 widget, so the authored glass shows through the
     * last column rather than being stretched over. */
    if (ld.bg_bink) {
        const uint32_t *vpx = BinkPlayer_GetPixels(ld.bg_bink);
        int vw = BinkPlayer_GetWidth(ld.bg_bink);
        int vh = BinkPlayer_GetHeight(ld.bg_bink);
        if (vpx && vw > 0 && vh > 0) {
            Blit_RGBA(off, ld.bink_rect.x, ld.bink_rect.y, vpx, vw, vh);
        }
    }

    SDL_Rect bar_bg = ld.bar_rect;
    SDL_Rect bar_fg = bar_bg;
    bar_fg.w = (int)((float)bar_bg.w * ld.progress);
    fill_rect(off, bar_bg, SDL_MapRGBA(off->format, 40, 40, 40, 255));
    fill_rect(off, bar_fg, SDL_MapRGBA(off->format, 210, 170, 60, 255));

    UI_Present(platform);

    /* Hold on 100% for one frame so the finished bar is visible before
     * we transition. */
    if (ld.progress >= 1.0f) {
        if (ld.held_one_frame) {
            /* The world has been through the whole screen by now, so
             * this is where a save is applied to it. */
            if (loading_apply_pending_save(platform) != 0)
                return GAMESTATE_GAME_LOADING;
            /* In a match nobody starts until everyone can. The world
             * is built, so it is hashed and reported, and the screen
             * waits here for the server to say go. */
            int ready = loading_match_ready();
            if (ready < 0) {
                /* Select Game connects again and is handed the match,
                 * which this machine never left. */
                Settings_SetStr("RejoinMatch", "1");
                Settings_Save();
                World_End(platform);
                return GAMESTATE_SELECT_GAME;
            }
            if (!ready) return GAMESTATE_GAME_LOADING;
            SDL_Rect whole = { 0, 0, 640, 480 };
            fill_rect(off, whole, SDL_MapRGBA(off->format, 0, 0, 0, 0));
            return GAMESTATE_IN_GAME;
        }
        ld.held_one_frame = 1;
    }
    return GAMESTATE_GAME_LOADING;
}
