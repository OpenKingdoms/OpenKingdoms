/*
 * test_ui_screens.c — smoke tests for the data-driven UI screens.
 *
 * For each screen we exercise the Init → Tick (once) → Shutdown
 * lifecycle. This catches symbol-level regressions (missing includes,
 * bad struct offsets, wrong .gui paths) without needing a visible
 * SDL window.
 *
 * These tests require TAK_DATA_DIR to point at extracted .gui files.
 * If not, each test skips cleanly.
 */

#include "tak_obj3d.h"
#include "tak_modset.h"
#include "tak_data_fingerprint.h"
#include "test_framework.h"
#include "tak_hpi.h"
#include "tak_ui.h"
#include "tak_gui.h"
#include "tak_gui_render.h"
#include "tak_gaf.h"
#include "tak_cob_vm.h"
#include "tak_minimap.h"
#include "tak_main_menu.h"
#include "tak_credits.h"
#include "tak_bink.h"
#include "tak_memory.h"
#include "tak_util.h"
#include "tak_platform.h"
#include "tak_gameloop.h"
#include "tak_battle_config.h"
#include "tak_battle_setup.h"
#include "tak_multiplayer.h"
#include "tak_map_browser.h"
#include "tak_select_game.h"
#include "tak_net_session.h"
#include "tak_map_fingerprint.h"
#include "tak_map_share.h"
#include "tak_map_transfer.h"
#include "tak_net_match.h"
#include "tak_options.h"
#include "tak_music.h"
#include "tak_settings.h"
#include "tak_loading.h"
#include "tak_ingame.h"
#include "tak_ingame_menu.h"
#include "tak_chat.h"
#include "tak_save_browser.h"
#include "tak_message_box.h"
#include "tak_savelist.h"
#include "tak_paths.h"
#include "tak_end_screen.h"
#include "tak_battle_record.h"
#include "tak_story.h"
#include "tak_world.h"
#include "tak_unit.h"
#include "tak_command_queue.h"
#include "tak_economy.h"
#include "tak_fog.h"
#include "tak_shot_path.h"
#include "tak_pathing.h"
#include "tak_occupancy.h"
#include "tak_moveinfo.h"
#include "tak_terrain.h"
#include "tak_features.h"
#include "tak_ai.h"
#include "tak_mission_script.h"
#include "tak_map_scenario.h"
#include "tak_sim_hash.h"
#include "tak_briefing.h"
#include "tak_game_info.h"
#include "tak_view_shake.h"
#include "tak_ai_influence.h"
#include "tak_hud.h"
#include "tak_hud_layout.h"
#include "tak_build_stamp.h"
#include "tak_dataset.h"
#include "tak_maps.h"
#include "tak_palette.h"
#include "tak_crash.h"
#include "tak_game_sound.h"
#include "tak_soundclass.h"
#include "tak_sound.h"
#include "tak_sides.h"
#include "tak_features.h"
#include "tak_fog.h"
#include "tak_terrain.h"
#include "tak_perf_probe.h"
#include "tak_sim_rand.h"
#include "tak_tdf.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#ifdef _WIN32
#  include <direct.h>
#else
#  include <sys/stat.h>
#  include <unistd.h>
#endif

#ifndef TAK_GAME_DIR
#define TAK_GAME_DIR "C:/GOG Games/Total Annihilation Kingdoms"
#endif

static const char *g_test_filter = NULL;

/* -- Which shard of the suite this process runs ----------------------
 *
 * This binary is most of the suite's wall clock, so ctest runs it as N
 * shards at once. main walks the case list twice: first for names only,
 * then to run this process's share. Between the walks every case is
 * packed by its measured time from test_ui_case_times.h, longest first
 * into whichever shard is lightest, so the shards finish together. A
 * case with no measured time counts as the median. The packing depends
 * only on the names and the table, so every shard process computes the
 * same split, the shards are disjoint, and together they are the whole
 * suite.
 *
 * When the times drift, regenerate the table from a full run:
 *   python scripts/ui-case-times.py <build>/Testing/Temporary/LastTest.log
 *
 * --verify-shards walks the list and runs nothing, failing on a case
 * registered twice or a shard left empty. --list-shards=N prints the
 * split with each shard's expected time. */
#include "test_ui_case_times.h"

#define UI_MAX_SHARDS 64
#define UI_MAX_CASES 512

static int g_collecting = 0;    /* first walk: record names, run nothing */
static int g_verify_only = 0;   /* --verify-shards: plan, run nothing */
static int g_list_only = 0;     /* --list-shards: print the plan too */
static int g_shard_index = 0;   /* 1-based, 0 runs every case */
static int g_shard_count = 1;
static int g_registration_faults = 0;
static int g_selected_total = 0;

static const char *g_case_names[UI_MAX_CASES];
static int g_case_shard[UI_MAX_CASES];
static int g_case_ms[UI_MAX_CASES];
static int g_case_name_count = 0;
static int g_case_cursor = 0;   /* position in the second walk */

/* --case-list=FILE: only the cases named in FILE, one per line, the list
 * scripts/test-pick.py writes. Packed into shards among themselves. */
static char *g_case_list = NULL;

static int ui_load_case_list(const char *path) {
    FILE *f = fopen(path, "rb");
    long n;
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_case_list = (char *)calloc(1, (size_t)n + 3);
    if (!g_case_list) { fclose(f); return -1; }
    g_case_list[0] = '@';
    if (fread(g_case_list + 1, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        return -1;
    }
    fclose(f);
    /* One separator between names, so a lookup can match whole names. */
    for (long i = 1; i <= n; i++) {
        char c = g_case_list[i];
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t') g_case_list[i] = '@';
    }
    g_case_list[n + 1] = '@';
    return 0;
}

static int ui_case_listed(const char *name) {
    char key[160];
    if (!g_case_list) return 1;
    snprintf(key, sizeof key, "@%s@", name);
    return strstr(g_case_list, key) != NULL;
}

/* Nonzero when this process should actually run the case. */
static int ui_case_register(const char *name) {
    int i;
    if (g_collecting) {
        for (i = 0; i < g_case_name_count; i++) {
            if (strcmp(g_case_names[i], name) == 0) {
                printf("  %-50s BROKEN: registered twice\n", name);
                g_registration_faults++;
                break;
            }
        }
        if (g_case_name_count >= UI_MAX_CASES) {
            printf("  %-50s BROKEN: more cases than the name table holds\n",
                   name);
            g_registration_faults++;
            return 0;
        }
        g_case_names[g_case_name_count++] = name;
        return 0;
    }
    i = g_case_cursor++;
    if (i >= g_case_name_count || strcmp(g_case_names[i], name) != 0) {
        printf("  %-50s BROKEN: the second walk differs from the first\n",
               name);
        g_registration_faults++;
        return 0;
    }
    if (g_case_shard[i] < 0) return 0;
    if (g_shard_index > 0 && g_case_shard[i] != g_shard_index - 1) return 0;
    if (g_test_filter && !strstr(name, g_test_filter)) return 0;
    g_selected_total++;
    return 1;
}

static int ui_measured_ms(const char *name) {
    size_t i;
    for (i = 0; i < sizeof g_ui_case_times / sizeof g_ui_case_times[0]; i++) {
        if (g_ui_case_times[i].name && strcmp(g_ui_case_times[i].name, name) == 0)
            return g_ui_case_times[i].ms;
    }
    return -1;
}

static int ui_cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

/* Longest case first into the lightest shard, ties to the lower shard
 * and, between cases of equal time, to the earlier registered. */
static void ui_plan_shards(void) {
    static int known[UI_MAX_CASES], order[UI_MAX_CASES];
    long long load[UI_MAX_SHARDS] = {0};
    int nk = 0, i, j, median = 1000;
    for (i = 0; i < g_case_name_count; i++) {
        g_case_ms[i] = ui_measured_ms(g_case_names[i]);
        if (g_case_ms[i] >= 0) known[nk++] = g_case_ms[i];
    }
    if (nk > 0) {
        qsort(known, (size_t)nk, sizeof known[0], ui_cmp_int);
        median = known[nk / 2];
    }
    for (i = 0; i < g_case_name_count; i++) {
        if (g_case_ms[i] < 0) g_case_ms[i] = median;
        order[i] = i;
    }
    /* Insertion sort by time, longest first; stable, so equal times keep
     * registration order. */
    for (i = 1; i < g_case_name_count; i++) {
        int k = order[i];
        for (j = i - 1; j >= 0 && g_case_ms[order[j]] < g_case_ms[k]; j--)
            order[j + 1] = order[j];
        order[j + 1] = k;
    }
    for (i = 0; i < g_case_name_count; i++) {
        int best = 0;
        if (!ui_case_listed(g_case_names[order[i]])) {
            g_case_shard[order[i]] = -1;
            continue;
        }
        for (j = 1; j < g_shard_count; j++)
            if (load[j] < load[best]) best = j;
        g_case_shard[order[i]] = best;
        load[best] += g_case_ms[order[i]];
    }
    if (g_list_only) {
        for (j = 0; j < g_shard_count; j++) {
            printf("shard %d/%d: %.1f s expected\n", j + 1, g_shard_count,
                   (double)load[j] / 1000.0);
            for (i = 0; i < g_case_name_count; i++)
                if (g_case_shard[i] == j)
                    printf("  %-60s %8d ms\n", g_case_names[i], g_case_ms[i]);
        }
    }
}

/* Print the split and fold anything wrong with it into the failure
 * count, so a broken split fails the binary the way a bad assertion
 * does. */
static void ui_report_shards(void) {
    int counts[UI_MAX_SHARDS] = {0};
    int i, unmeasured = 0;
    for (i = 0; i < g_case_name_count; i++) {
        if (g_case_shard[i] >= 0) counts[g_case_shard[i]]++;
        if (ui_measured_ms(g_case_names[i]) < 0) unmeasured++;
    }
    printf("\n-- shards --\n");
    printf("  %d cases registered, %d in %d shard(s), %d selected to run\n",
           g_case_name_count, g_case_name_count, g_shard_count,
           g_selected_total);
    if (unmeasured)
        printf("  %d case(s) have no measured time and count as the median\n",
               unmeasured);
    /* A listed name that is not a case would run nothing and say so
     * nowhere, so it fails the run. */
    if (g_case_list) {
        char *p = g_case_list;
        while ((p = strchr(p, '@')) != NULL && p[1]) {
            char name[160];
            size_t n = strcspn(p + 1, "@");
            int found = 0;
            if (n > 0 && n < sizeof name) {
                memcpy(name, p + 1, n);
                name[n] = '\0';
                for (i = 0; i < g_case_name_count && !found; i++)
                    found = strcmp(g_case_names[i], name) == 0;
                if (!found) {
                    printf("  BROKEN: the case list names %s, which is not a case\n",
                           name);
                    g_registration_faults++;
                }
            }
            p += 1 + n;
        }
    }
    for (i = 0; i < g_shard_count; i++) {
        if (counts[i] == 0 && !g_case_list) {
            printf("  BROKEN: shard %d/%d has no cases\n", i + 1, g_shard_count);
            g_registration_faults++;
        }
    }
    if (!g_verify_only && g_case_cursor != g_case_name_count) {
        printf("  BROKEN: the second walk saw %d cases, the first %d\n",
               g_case_cursor, g_case_name_count);
        g_registration_faults++;
    }
    if (!g_verify_only && g_shard_index > 0 && g_selected_total == 0 &&
        !g_test_filter && !g_case_list) {
        printf("  BROKEN: shard %d/%d selected nothing\n",
               g_shard_index, g_shard_count);
        g_registration_faults++;
    }
    _tf_fail_count += g_registration_faults;
}

/* Fail the running test and jump to its teardown label: a broken
 * precondition is a failure, not a skip. */
#define FAIL_TO(label, msg) do { \
        printf("FAIL\n    %s:%d: %s\n", __FILE__, __LINE__, msg); \
        _tf_fail_count++; \
        _tf_current_failed = 1; \
        goto label; \
    } while (0)

/* Room for any transport's pickup list in the tests. */
#define UNIT_LOAD_QUEUE_CAP_TEST 64

/* mainmenu.gui button order: the snort sits fourth. */
#define MENU_CREDITS_DOOR 3

/* Every case registers by name. Which shard runs it is worked out from
 * the measured case times, not written on the line. */
#define RUN_UI_TEST(name) \
    do { \
        if (ui_case_register(#name)) RUN(name); \
    } while (0)

#ifndef TAK_DATA_DIR
#define TAK_DATA_DIR "data/extracted"
#endif

/* A fake platform with a hidden SDL window so Init/Tick can run
 * headlessly. Windows sometimes needs a real window for SDL but an
 * off-screen hidden one works. */
static int setup_platform(TAK_Platform *p) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        SKIP_MARK("SDL init failed: %s", SDL_GetError());
        return -1;
    }
    memset(p, 0, sizeof(*p));
    p->window = SDL_CreateWindow("tak-re-test",
                                  SDL_WINDOWPOS_CENTERED,
                                  SDL_WINDOWPOS_CENTERED,
                                  640, 480, SDL_WINDOW_HIDDEN);
    if (!p->window) { SKIP_MARK("window failed"); return -1; }
    p->renderer = SDL_CreateRenderer(p->window, -1, SDL_RENDERER_SOFTWARE);
    if (!p->renderer) { SKIP_MARK("renderer failed"); return -1; }
    p->renderer_gen = TAK_Platform_NewRendererGen();
    p->canvas_w = 640;
    p->canvas_h = 480;
    p->window_w = 640;
    p->window_h = 480;
    p->scale = 1.0f;
    p->offset_x = 0;
    p->offset_y = 0;
    p->has_focus = 1;
    p->canvas_tex = SDL_CreateTexture(p->renderer, SDL_PIXELFORMAT_RGBA32,
                                      SDL_TEXTUREACCESS_STREAMING,
                                      p->canvas_w, p->canvas_h);
    if (!p->canvas_tex) { SKIP_MARK("canvas texture failed"); return -1; }
    return 0;
}

static void teardown_platform(TAK_Platform *p) {
    if (p->canvas_tex) SDL_DestroyTexture(p->canvas_tex);
    if (p->renderer) SDL_DestroyRenderer(p->renderer);
    if (p->window) SDL_DestroyWindow(p->window);
    SDL_Quit();
}

static int setup_vfs(void) {
    /* A failed ASSERT returns before the test's teardown and leaves the
     * VFS open. Close it, or every later test reports a skip as a pass. */
    if (VFS_IsInitialized()) {
        printf("(an earlier test left the VFS open) ");
        VFS_Shutdown();
    }
    return VFS_Init(TAK_GAME_DIR, TAK_DATA_DIR);
}

/* The game folder as a player hands it over, archives only: with the
 * expansion's four IP*.hpi archives it is an Iron Plague install. */
static int mount_iron_plague(void) {
    if (VFS_IsInitialized()) VFS_Shutdown();
    return VFS_Init(TAK_GAME_DIR, NULL);
}

static int base_game_archive(const char *file_name) {
    return tak_strnicmp(file_name, "ip", 2) != 0;
}

/* The same folder with the IP*.hpi archives left out, which is what a
 * base game install holds (V2Rocket and V3Rocket are base patches). */
static int mount_base_game(void) {
    if (VFS_IsInitialized()) VFS_Shutdown();
    VFS_SetMountFilter(base_game_archive);
    int rc = VFS_Init(TAK_GAME_DIR, NULL);
    VFS_SetMountFilter(NULL);
    return rc;
}

/* The install really carries the expansion, so the Iron Plague tests
 * mean something. */
static int install_has_iron_plague_files(void) {
    return VFS_FileExists("camps/the iron plague.tdf") == 0 &&
           VFS_FileExists("camps/ipalt.tdf") == 0;
}

/* Transport fixtures: one sim tick, a load through the real order, a
 * point where a def can be set down, every live unit made passive, and
 * where a unit is drawn (lifted by the ground under it). */
static int tr_step(TAK_Platform *platform, Timer *timer) {
    timer->accumulator = timer->sim_dt;
    return InGame_Tick(platform, timer) == GAMESTATE_IN_GAME;
}

static int tr_load(TAK_Platform *platform, Timer *timer, int carrier,
                   int rider) {
    Units_SelectSingle(carrier);
    Units_CommandLoadSelected(rider, 0);
    Units_SelectSingle(-1);
    for (int i = 0; i < 400; i++) {
        if (!tr_step(platform, timer)) return 0;
        int n = 0;
        if (Units_GetActive(&n)[rider].alive == UNIT_ALIVE_TRANSPORTED)
            return 1;
    }
    return 0;
}

static int tr_find_drop(int def_idx, int32_t cx, int32_t cy, int rmin,
                        int rmax, int32_t *out_x, int32_t *out_y) {
    static const int dir[8][2] = {
        {1,0}, {0,1}, {-1,0}, {0,-1}, {1,1}, {-1,1}, {1,-1}, {-1,-1}
    };
    for (int r = rmin; r <= rmax; r += 16) {
        for (int k = 0; k < 8; k++) {
            int s = k < 4 ? r : (r * 181) / 256;
            int32_t x = cx + dir[k][0] * s, y = cy + dir[k][1] * s;
            if (Units_CanSetDownAt(def_idx, x, y)) {
                *out_x = x;
                *out_y = y;
                return 1;
            }
        }
    }
    return 0;
}

static void tr_passive_all(void) {
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    for (int i = 0; i < n; i++)
        if (u[i].alive == UNIT_ALIVE_ACTIVE)
            Units_DebugSetAggro(i, UNIT_AGGRO_PASSIVE);
}

static int32_t tr_drawn_y(const GameWorld *w, const Unit *u) {
    float h = (float)Terrain_SampleHeight(w, u->world_x, u->world_y) +
              u->flight_alt;
    return u->world_y - (int32_t)(h * Units_GetTanTilt());
}

static int save_and_check_canvas(const char *path) {
    SDL_Surface *canvas = UI_Offscreen();
    if (!canvas || !canvas->pixels || !canvas->format) return -1;
    if (SDL_SaveBMP(canvas, path) != 0) return -1;

    int signal_pixels = 0;
    uint32_t bins[32];
    int bin_count = 0;

    SDL_LockSurface(canvas);
    for (int y = 0; y < canvas->h; y += 2) {
        const uint8_t *row = (const uint8_t *)canvas->pixels + y * canvas->pitch;
        for (int x = 0; x < canvas->w; x += 2) {
            uint32_t pixel = ((const uint32_t *)row)[x];
            uint8_t r, g, b, a;
            SDL_GetRGBA(pixel, canvas->format, &r, &g, &b, &a);
            if (a > 0 && (r || g || b)) {
                uint32_t bin = ((uint32_t)(r >> 4) << 8) |
                               ((uint32_t)(g >> 4) << 4) |
                               (uint32_t)(b >> 4);
                int seen = 0;
                for (int i = 0; i < bin_count; i++) {
                    if (bins[i] == bin) { seen = 1; break; }
                }
                if (!seen && bin_count < (int)(sizeof(bins) / sizeof(bins[0]))) {
                    bins[bin_count++] = bin;
                }
                signal_pixels++;
            }
        }
    }
    SDL_UnlockSurface(canvas);

    if (signal_pixels < 1000) return -1;
    if (bin_count < 8) return -1;
    return 0;
}

/* Copy a small block of the UI canvas (dialog space) for comparison
 * between frames. Used to prove the unit name's first glyph lands in
 * the label's leftmost columns. */
#define HUD_STRIP_W 8
#define HUD_STRIP_H 12
static int hud_sample_strip(int x0, int y0, uint32_t *out) {
    SDL_Surface *canvas = UI_Offscreen();
    if (!canvas || !canvas->pixels || !out) return 0;
    if (x0 < 0 || y0 < 0) return 0;
    if (x0 + HUD_STRIP_W > canvas->w || y0 + HUD_STRIP_H > canvas->h) return 0;
    SDL_LockSurface(canvas);
    for (int y = 0; y < HUD_STRIP_H; y++) {
        const uint32_t *row = (const uint32_t *)((const uint8_t *)canvas->pixels +
                                                 (y0 + y) * canvas->pitch);
        for (int x = 0; x < HUD_STRIP_W; x++) {
            out[y * HUD_STRIP_W + x] = row[x0 + x];
        }
    }
    SDL_UnlockSurface(canvas);
    return 1;
}

static int save_and_check_renderer(TAK_Platform *platform, const char *path) {
    SDL_Surface *shot;
    int signal_pixels = 0;
    uint32_t bins[64];
    int bin_count = 0;

    if (!platform || !platform->renderer) return -1;
    shot = SDL_CreateRGBSurfaceWithFormat(0, platform->window_w, platform->window_h,
                                          32, SDL_PIXELFORMAT_RGBA32);
    if (!shot) return -1;
    if (SDL_RenderReadPixels(platform->renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                             shot->pixels, shot->pitch) != 0) {
        SDL_FreeSurface(shot);
        return -1;
    }
    if (SDL_SaveBMP(shot, path) != 0) {
        SDL_FreeSurface(shot);
        return -1;
    }

    SDL_LockSurface(shot);
    for (int y = 0; y < shot->h; y += 2) {
        const uint8_t *row = (const uint8_t *)shot->pixels + y * shot->pitch;
        for (int x = 0; x < shot->w; x += 2) {
            uint32_t pixel = ((const uint32_t *)row)[x];
            uint8_t r, g, b, a;
            SDL_GetRGBA(pixel, shot->format, &r, &g, &b, &a);
            if (a > 0 && (r || g || b)) {
                uint32_t bin = ((uint32_t)(r >> 4) << 8) |
                               ((uint32_t)(g >> 4) << 4) |
                               (uint32_t)(b >> 4);
                int seen = 0;
                for (int i = 0; i < bin_count; i++) {
                    if (bins[i] == bin) { seen = 1; break; }
                }
                if (!seen && bin_count < (int)(sizeof(bins) / sizeof(bins[0]))) {
                    bins[bin_count++] = bin;
                }
                signal_pixels++;
            }
        }
    }
    SDL_UnlockSurface(shot);
    SDL_FreeSurface(shot);

    if (signal_pixels < 10000) return -1;
    if (bin_count < 16) return -1;
    return 0;
}

/* ── BattleConfig ───────────────────────────────────────────────────── */

/* ── Battle setup smoke test ────────────────────────────────────────── */

/* The same folder is Iron Plague with the IP archives and the base game
 * without them. The answer comes from the files (legacy:241744-241758). */
TEST(iron_plague_is_detected_from_the_files_present) {
    if (mount_iron_plague() != 0) SKIP("no game dir");
    if (!install_has_iron_plague_files()) {
        VFS_Shutdown();
        SKIP("install has no Iron Plague");
    }
    int ip = TAK_DataSet_HasIronPlague();
    VFS_Shutdown();
    ASSERT_EQ_INT(1, ip);

    ASSERT_EQ_INT(0, mount_base_game());
    int base = TAK_DataSet_HasIronPlague();
    int alt_seen = VFS_FileExists("camps/ipalt.tdf") == 0;
    int sides_seen = VFS_FileExists("gamedata/sidedata.tdf") == 0;
    VFS_Shutdown();
    ASSERT_EQ_INT(0, base);
    ASSERT_EQ_INT(0, alt_seen);
    ASSERT_EQ_INT(1, sides_seen);
}

/* The help strip of the skirmish lobby, the way mp_help_text reads the
 * room's. */
static const char *bs_help_text(void) {
    GUIRuntime *rt = BattleSetup_Runtime();
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (w && tak_stricmp(w->name, "HelpText") == 0) return w->display_text;
    }
    return "";
}

/* Everyone on one team is a match nobody can fight. The room refuses
 * it (TAK_Room_CanStart), the original lobby refuses it
 * (legacy:135138), and the skirmish lobby has to say the same words
 * and stay put. A lineup on two teams still starts. On the way the
 * colours reach the world, and the starts are taken on the map picture. */
TEST(battle_setup_play_refuses_everyone_on_one_team) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));
    ASSERT(BattleSetup_MapCount() > 0);

    /* Cycling never lands on a colour another occupied slot holds
     * (legacy:135368) and always stays in range, and the colour a slot
     * ends up on is the index the world receives. */
    for (int step = 0; step < TAK_PLAYER_COLOR_COUNT * 2; step++) {
        BattleSetup_CyclePlayerColor(0);
        const BattleConfig *c = BattleSetup_Config();
        ASSERT(c->players[0].color >= 0);
        ASSERT(c->players[0].color < TAK_PLAYER_COLOR_COUNT);
        ASSERT(c->players[0].color != c->players[1].color);
    }
    const BattleConfig *cfg = BattleSetup_Config();
    int chosen0 = cfg->players[0].color;
    int chosen1 = cfg->players[1].color;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, cfg, BattleSetup_MapKey(0), "aramon"));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(chosen0, world->cfg.players[0].color);
    ASSERT_EQ_INT(chosen1, world->cfg.players[1].color);
    World_End(&platform);

    /* A click on a start on the map's picture takes it for the player and
     * a second click gives it back, and a drag moves the computer seat the
     * rule deals a start to onto another. */
    int map = -1;
    for (int i = 0; i < BattleSetup_MapCount(); i++)
        if (tak_stricmp(BattleSetup_MapKey(i), "king of the hill") == 0) map = i;
    ASSERT(map >= 0);
    BattleSetup_SelectMap(map);
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_Tick(&platform, 1.0f / 60.0f));
    ASSERT(BattleSetup_StartCount() >= 4);
    int x, y;
    ASSERT_EQ_INT(0, BattleSetup_StartPoint(2, &x, &y));
    ASSERT(x >= 67 && x < 67 + 110 && y >= 276 && y < 276 + 110);
    BattleSetup_StartPointer(x, y, 1);
    BattleSetup_StartPointer(x, y, 0);
    ASSERT_EQ_INT(3, BattleSetup_Config()->players[0].start_pos);
    BattleSetup_StartPointer(x, y, 1);
    BattleSetup_StartPointer(x, y, 0);
    ASSERT_EQ_INT(0, BattleSetup_Config()->players[0].start_pos);
    /* Seat 1 stands on start 2 by the rule, and is dragged to start 4. */
    int x1, y1, x3, y3;
    ASSERT_EQ_INT(0, BattleSetup_StartPoint(1, &x1, &y1));
    ASSERT_EQ_INT(0, BattleSetup_StartPoint(3, &x3, &y3));
    BattleSetup_StartPointer(x1, y1, 1);
    BattleSetup_StartPointer(x3, y3, 1);
    BattleSetup_StartPointer(x3, y3, 0);
    ASSERT_EQ_INT(4, BattleSetup_Config()->players[1].start_pos);
    ASSERT_EQ_INT(0, BattleSetup_Config()->players[0].start_pos);
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_Tick(&platform, 1.0f / 60.0f));

    /* The default lineup is the human on team 1 against an AI on team 2.
     * One press on the human's team cell joins the AI. */
    BattleSetup_CyclePlayerTeam(0);
    ASSERT_EQ_INT(TAK_SLOT_AI, cfg->players[1].kind);
    ASSERT_EQ_INT(cfg->players[1].team, cfg->players[0].team);

    BattleSetup_Press("Play");
    int next = BattleSetup_Tick(&platform, 1.0f / 60.0f);
    if (World_Get()) World_End(&platform);
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, next);
    ASSERT_EQ_STR("Not everyone can be on one team.", bs_help_text());

    /* One more press puts the human on team 3, and Play goes through. */
    BattleSetup_CyclePlayerTeam(0);
    ASSERT(cfg->players[0].team != cfg->players[1].team);
    BattleSetup_Press("Play");
    next = BattleSetup_Tick(&platform, 1.0f / 60.0f);
    if (World_Get()) World_End(&platform);
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, next);

    BattleSetup_Shutdown();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Index of the map whose .ota base name is `key`, or -1. */
static int find_map_by_key(const char *key) {
    for (int i = 0; i < BattleSetup_MapCount(); i++) {
        if (tak_stricmp(BattleSetup_MapKey(i), key) == 0) return i;
    }
    return -1;
}

/* Legacy shows the map's authored name: the translate-table entry for the
 * .ota file name, else that name with each word capitalised
 * (legacy:167724). Never the archive's lower-cased path. */
TEST(battle_setup_map_names_are_authored) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));

    ASSERT(BattleSetup_MapCount() > 0);

    /* No row may start lower-case, which was the reported symptom. */
    for (int i = 0; i < BattleSetup_MapCount(); i++) {
        const char *shown = BattleSetup_MapDisplayName(i);
        ASSERT(shown[0] != '\0');
        ASSERT(!(shown[0] >= 'a' && shown[0] <= 'z'));
    }

    /* A map the translate table names: the table wins over the file name,
     * so the "_jm" suffix never reaches the screen. */
    int idx = find_map_by_key("meredoc keys_jm");
    if (idx >= 0) {
        ASSERT_EQ_STR("Meredoc Keys", BattleSetup_MapDisplayName(idx));
    }
    idx = find_map_by_key("threesacharm");
    if (idx >= 0) {
        ASSERT_EQ_STR("Three's a Charm", BattleSetup_MapDisplayName(idx));
    }
    /* A map the table does not name falls back to per-word capitals. */
    idx = find_map_by_key("angvir's maze");
    if (idx >= 0) {
        ASSERT_EQ_STR("Angvir's Maze", BattleSetup_MapDisplayName(idx));
    }

    BattleSetup_Shutdown();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

/* Every map the player owns is on the list, and only maps: the
 * original builds the chooser from the maps folder and the map packs
 * (legacy:167671 scans Maps\*.ota then Maps\*.kmp) and never looks at
 * the missions folder, so campaign maps cannot appear. This install
 * holds 28 in maps.hpi, 2 in V2Rocket.hpi, 25 in IPData.hpi and 181
 * map packs in Maps. */
TEST(battle_setup_lists_every_installed_map) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));

    ASSERT_EQ_INT(236, BattleSetup_MapCount());

    /* One from each source. */
    ASSERT(find_map_by_key("ground war") >= 0);       /* maps.hpi */
    ASSERT(find_map_by_key("loch brynn") >= 0);       /* V2Rocket.hpi */
    ASSERT(find_map_by_key("rival hill") >= 0);       /* IPData.hpi */
    ASSERT(find_map_by_key("adamantine gate") >= 0);  /* Maps/*.kmp */

    /* Campaign maps live in the missions folder and stay out of it. */
    ASSERT_EQ_INT(-1, find_map_by_key("takmission01_mt"));
    ASSERT_EQ_INT(-1, find_map_by_key("takmission23_ph"));
    ASSERT_EQ_INT(-1, find_map_by_key("takx01_dh"));

    /* The list keys pick a map the way a click on its row does and keep
     * it in view, as the original's list box takes them
     * (legacy:319494-319530). */
    int vis = BattleSetup_MapRowsVisible(), shown = BattleSetup_ShownCount();
    ASSERT(shown > 2 * vis);
    BattleSetup_SelectMap(BattleSetup_ShownRow(0));
    uint8_t *const keys[] = { &platform.pressed_down, &platform.pressed_up,
                              &platform.pressed_end, &platform.pressed_home,
                              &platform.pressed_page_down, &platform.pressed_page_up };
    const int want_row[] = { 1, 0, shown - 1, 0, vis, 0 };
    const int want_top[] = { 0, 0, shown - vis, 0, vis, 0 };
    for (int k = 0; k < 6; k++) {
        *keys[k] = 1;
        ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_Tick(&platform, 1.0f / 60.0f));
        *keys[k] = 0;
        ASSERT_EQ_STR(BattleSetup_MapKey(BattleSetup_ShownRow(want_row[k])),
                      BattleSetup_Config()->map_name);
        ASSERT_EQ_INT(want_top[k], BattleSetup_MapScroll());
    }
    /* Down off the last row in view brings the next one in. */
    BattleSetup_SelectMap(BattleSetup_ShownRow(vis - 1));
    platform.pressed_down = 1;
    (void)BattleSetup_Tick(&platform, 1.0f / 60.0f);
    platform.pressed_down = 0;
    ASSERT_EQ_STR(BattleSetup_MapKey(BattleSetup_ShownRow(vis)), BattleSetup_Config()->map_name);
    ASSERT_EQ_INT(1, BattleSetup_MapScroll());
    /* The wheel over the list scrolls it, through the pump that takes it. */
    GUIRuntime *brt = BattleSetup_Runtime();
    const GUIWidget *list = NULL;
    for (int i = 0; i < GUIRuntime_NumWidgets(brt) && !list; i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(brt, i);
        if (w && tak_stricmp(w->name, "MapList") == 0) list = w;
    }
    ASSERT_NOT_NULL(list);
    SDL_WarpMouseInWindow(platform.window, list->rect.x + 20, list->rect.y + 10);
    SDL_Event wheel;
    memset(&wheel, 0, sizeof wheel);
    wheel.type = SDL_MOUSEWHEEL;
    wheel.wheel.y = -2;
    wheel.wheel.preciseY = -2.0f;
    ASSERT_EQ_INT(1, SDL_PushEvent(&wheel));
    ASSERT_EQ_INT(1, TAK_Platform_PumpEvents(&platform));
    (void)BattleSetup_Tick(&platform, 1.0f / 60.0f);
    platform.wheel_dy = 0;
    ASSERT_EQ_INT(3, BattleSetup_MapScroll());
    /* The search still takes typing, and the keys walk what it shows. */
    snprintf(platform.text_in, sizeof platform.text_in, "%s", "castle");
    platform.text_in_len = 6;
    platform.pressed_home = 1;
    (void)BattleSetup_Tick(&platform, 1.0f / 60.0f);
    platform.text_in_len = 0;
    platform.text_in[0] = '\0';
    platform.pressed_home = 0;
    ASSERT(BattleSetup_ShownCount() >= 2 && BattleSetup_ShownCount() < shown);
    ASSERT_EQ_STR(BattleSetup_MapKey(BattleSetup_ShownRow(0)), BattleSetup_Config()->map_name);
    platform.pressed_down = 1;
    (void)BattleSetup_Tick(&platform, 1.0f / 60.0f);
    platform.pressed_down = 0;
    ASSERT_EQ_STR(BattleSetup_MapKey(BattleSetup_ShownRow(1)), BattleSetup_Config()->map_name);

    BattleSetup_Shutdown();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A map that ships as a pack in Maps loads and plays like any other:
 * its files come from the pack's kmap/ folder. */
TEST(darien_crusades_map_runs_a_skirmish) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "adamantine gate", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.players[1].ai_difficulty = 1;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "adamantine gate", "taros"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));

    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);

    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(1, world->loaded);
    /* size=6 x 6 in the pack's .ota, so 192 tiles each way. */
    ASSERT_EQ_INT(192, world->tnt.width_tiles);
    ASSERT_EQ_INT(192, world->tnt.height_tiles);
    ASSERT_EQ_INT(2, world->num_start_positions);

    int unit_count = 0;
    Units_GetActive(&unit_count);
    ASSERT(unit_count >= 2);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    for (int frame = 0; frame < 10; frame++) {
        timer.accumulator = timer.sim_dt * 30.0;
        next = InGame_Tick(&platform, &timer);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    }
    ASSERT(world->skirmish_elapsed_ticks >= 300);
    Units_GetActive(&unit_count);
    ASSERT(unit_count >= 2);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}


/* The map list's search, filters and orders: every word has to be in
 * the name, the players filter is exact, the size classes go by area,
 * and a descending order reverses the name order within a tie too. */
TEST(the_map_query_searches_filters_and_orders) {
    static const struct { const char *key, *name; int players, sx, sy; } src[] = {
        { "a", "Angvir's Maze",    4, 10, 10 },
        { "b", "Bleak Hollow",     2,  6,  6 },
        { "c", "King of the Hill", 4, 20, 20 },
        { "d", "Vain Blessings",   8, 14, 14 },
    };
    TAK_MapRow rows[4];
    memset(rows, 0, sizeof rows);
    for (int i = 0; i < 4; i++) {
        snprintf(rows[i].key, sizeof rows[i].key, "%s", src[i].key);
        snprintf(rows[i].display, sizeof rows[i].display, "%s", src[i].name);
        TAK_MapQuery_Fold(rows[i].display, rows[i].fold, sizeof rows[i].fold);
        rows[i].players = src[i].players;
        rows[i].size_x = src[i].sx;
        rows[i].size_y = src[i].sy;
    }
    ASSERT_EQ_STR("angvirs maze", rows[0].fold);
    int out[4];
    TAK_MapQuery q;
    memset(&q, 0, sizeof q);
    ASSERT_EQ_INT(4, TAK_MapQuery_Run(rows, 4, &q, out));
    snprintf(q.text, sizeof q.text, "ANGVIR");
    ASSERT_EQ_INT(1, TAK_MapQuery_Run(rows, 4, &q, out));
    ASSERT_EQ_INT(0, out[0]);
    snprintf(q.text, sizeof q.text, "the  king");
    ASSERT_EQ_INT(1, TAK_MapQuery_Run(rows, 4, &q, out));
    ASSERT_EQ_INT(2, out[0]);
    snprintf(q.text, sizeof q.text, "king vain");
    ASSERT_EQ_INT(0, TAK_MapQuery_Run(rows, 4, &q, out));
    q.text[0] = '\0';
    q.players = 4;
    ASSERT_EQ_INT(2, TAK_MapQuery_Run(rows, 4, &q, out));
    ASSERT_EQ_INT(0, out[0]);
    ASSERT_EQ_INT(2, out[1]);
    q.players = 0;
    q.size = TAK_MAPSIZE_SMALL;
    ASSERT_EQ_INT(1, TAK_MapQuery_Run(rows, 4, &q, out));
    ASSERT_EQ_INT(1, out[0]);
    q.size = TAK_MAPSIZE_HUGE;
    ASSERT_EQ_INT(1, TAK_MapQuery_Run(rows, 4, &q, out));
    ASSERT_EQ_INT(2, out[0]);
    q.size = TAK_MAPSIZE_ANY;
    q.sort = TAK_MAPSORT_PLAYERS_DESC;
    ASSERT_EQ_INT(4, TAK_MapQuery_Run(rows, 4, &q, out));
    ASSERT_EQ_INT(3, out[0]);
    ASSERT_EQ_INT(2, out[1]);
    ASSERT_EQ_INT(0, out[2]);
    ASSERT_EQ_INT(1, out[3]);
    q.sort = TAK_MAPSORT_SIZE;
    ASSERT_EQ_INT(4, TAK_MapQuery_Run(rows, 4, &q, out));
    ASSERT_EQ_INT(1, out[0]);
    ASSERT_EQ_INT(2, out[3]);
    /* Any, then 2 to 8, round again. */
    ASSERT_EQ_INT(2, TAK_MapQuery_StepPlayers(0, 1));
    ASSERT_EQ_INT(8, TAK_MapQuery_StepPlayers(0, -1));
    ASSERT_EQ_INT(0, TAK_MapQuery_StepPlayers(8, 1));
}

/* The screen takes the map size from the size key, which is the one
 * Kingdoms maps carry, and reads every lineup numplayers lists rather
 * than the first number of it. */
TEST(battle_setup_reads_map_size_and_player_counts) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));

    int idx = find_map_by_key("ground war");
    ASSERT(idx >= 0);
    BattleSetup_SelectMap(idx);
    int w = 0, h = 0;
    ASSERT_EQ_INT(0, BattleSetup_MapSize(&w, &h));
    ASSERT_EQ_INT(5, w);
    ASSERT_EQ_INT(5, h);
    int counts[8];
    ASSERT_EQ_INT(1, BattleSetup_MapPlayerCounts(counts, 8));
    ASSERT_EQ_INT(4, counts[0]);
    ASSERT_EQ_INT(4, BattleSetup_MapMaxPlayers());

    /* Sand River Plain lists four lineups, "2, 4, 6, 8". */
    idx = find_map_by_key("sand river plain");
    ASSERT(idx >= 0);
    BattleSetup_SelectMap(idx);
    ASSERT_EQ_INT(0, BattleSetup_MapSize(&w, &h));
    ASSERT_EQ_INT(14, w);
    ASSERT_EQ_INT(14, h);
    ASSERT_EQ_INT(4, BattleSetup_MapPlayerCounts(counts, 8));
    ASSERT_EQ_INT(2, counts[0]);
    ASSERT_EQ_INT(4, counts[1]);
    ASSERT_EQ_INT(6, counts[2]);
    ASSERT_EQ_INT(8, counts[3]);
    ASSERT_EQ_INT(8, BattleSetup_MapMaxPlayers());

    /* A map pack map, to show the same reading works there. */
    idx = find_map_by_key("adamantine gate");
    ASSERT(idx >= 0);
    BattleSetup_SelectMap(idx);
    ASSERT_EQ_INT(0, BattleSetup_MapSize(&w, &h));
    ASSERT_EQ_INT(6, w);
    ASSERT_EQ_INT(6, h);
    ASSERT_EQ_INT(2, BattleSetup_MapMaxPlayers());

    BattleSetup_Shutdown();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Campaign fog starts from the mission file. The original reads the
 * mapping key and fills the explored map from it, so 0 starts the map
 * explored and 1 starts it black (legacy:168883, legacy:167193). Line of
 * sight stays on in a mission whatever lineofsight says (legacy:168885).
 * The tests seed the options opposite to the file, so a loader that
 * ignores the file fails.
 *
 * Loads a shipped mission through the real loader, finds the fog cell
 * farthest from every live unit and checks player 1's state there.
 * Returns 0 on a match, or -1 with the reason in why. */
static int campaign_fog_check(TAK_Platform *platform, const char *stem,
                              const char *kingdom, int seed_los,
                              int seed_revealed, int want,
                              char *why, size_t why_cap) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, stem, sizeof(cfg.map_name) - 1);
    cfg.line_of_sight = seed_los;
    cfg.map_revealed = seed_revealed;
    if (World_BeginLoad(platform, &cfg, stem, kingdom) != 0 ||
        Loading_Init(platform) != 0) {
        snprintf(why, why_cap, "%s did not start loading", stem);
        return -1;
    }
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    GameWorld *world = World_Get();
    if (next != GAMESTATE_IN_GAME || !world || !world->loaded) {
        snprintf(why, why_cap, "%s did not finish loading", stem);
        return -1;
    }

    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int max_sight = 0;
    for (int i = 0; i < n; i++) {
        if (units[i].alive != 1) continue;
        const UnitDef *def = Units_GetDef((int)units[i].def_idx);
        int sight = (def && def->sight_distance > 0) ? def->sight_distance : 256;
        if (sight > max_sight) max_sight = sight;
    }
    int64_t best = -1;
    int32_t bx = 0, by = 0;
    int half = world->fog_cell_px / 2;
    for (int fy = 0; fy < world->fog_h; fy++) {
        for (int fx = 0; fx < world->fog_w; fx++) {
            int32_t cx = fx * world->fog_cell_px + half;
            int32_t cy = fy * world->fog_cell_px + half;
            int64_t nearest = INT64_MAX;
            for (int i = 0; i < n; i++) {
                if (units[i].alive != 1) continue;
                int64_t dx = (int64_t)units[i].world_x - cx;
                int64_t dy = (int64_t)units[i].world_y - cy;
                if (dx * dx + dy * dy < nearest) nearest = dx * dx + dy * dy;
            }
            if (nearest > best) { best = nearest; bx = cx; by = cy; }
        }
    }
    /* Two fog cells past the widest sight, so no unit can see it. */
    int64_t clear = (int64_t)max_sight + 64;
    if (n <= 0 || best <= clear * clear) {
        snprintf(why, why_cap, "%s has no ground out of sight "
                 "(%d units, sight %d)", stem, n, max_sight);
        return -1;
    }
    int state = Fog_StateAtForPlayer(world, 1, bx, by);
    snprintf(why, why_cap, "%s fog at (%d, %d) is %d, wanted %d, "
             "line of sight %d", stem, (int)bx, (int)by, state, want,
             world->cfg.line_of_sight);
    return (state == want && world->cfg.line_of_sight == 1) ? 0 : -1;
}

/* takmission01_mt carries mapping=0, so its whole map starts drawn. */
TEST(campaign_mapping_off_starts_the_map_explored) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    char why[192];
    if (UI_Init() != 0) FAIL_TO(done, "UI_Init failed");
    if (campaign_fog_check(&platform, "takmission01_mt", "aramon", 1, 0,
                           TAK_FOG_EXPLORED, why, sizeof(why)) != 0)
        FAIL_TO(done, why);
done:
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* takmission10_dh carries mapping=1, so it starts black even when the
 * options asked for a revealed map. */
TEST(campaign_mapping_on_starts_the_map_black) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    char why[192];
    if (UI_Init() != 0) FAIL_TO(done, "UI_Init failed");
    if (campaign_fog_check(&platform, "takmission10_dh", "aramon", 1, 1,
                           TAK_FOG_UNEXPLORED, why, sizeof(why)) != 0)
        FAIL_TO(done, why);
done:
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* takmission04_ph carries lineofsight=0 and mapping=0. The campaign
 * ignores the first, so fog stays on over explored ground even when the
 * options had line of sight off. */
TEST(campaign_keeps_line_of_sight_whatever_the_file_says) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    char why[192];
    if (UI_Init() != 0) FAIL_TO(done, "UI_Init failed");
    if (campaign_fog_check(&platform, "takmission04_ph", "veruna", 0, 0,
                           TAK_FOG_EXPLORED, why, sizeof(why)) != 0)
        FAIL_TO(done, why);
done:
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Slow Game and Units share row y=193 in the shipped dialog and Slow Game
 * is authored invisible, so honouring the .gui's visibility flag is what
 * keeps them from overprinting (legacy:312621). */
TEST(battle_setup_game_info_rows_do_not_overlap) {
    if (setup_vfs() != 0) SKIP("no data dir");

    GUIDialog dlg;
    ASSERT_EQ_INT(0, GUIDialog_Load(&dlg, "data/guis/battlemenusingle.gui"));

    /* Collect the visible labels in the Game Information column. */
    SDL_Rect rects[32];
    int n = 0;
    int saw_units = 0, saw_slow_game = 0;
    for (int i = 0; i < dlg.num_children; i++) {
        const GUIWidget *w = &dlg.children[i];
        if (w->type != GUI_WT_LABEL) continue;
        if (w->rect.x < 400) continue;
        if (strcmp(w->display_text, "Units") == 0 && w->visible) saw_units = 1;
        if (strcmp(w->display_text, "Slow Game") == 0 && w->visible) saw_slow_game = 1;
        if (!w->visible) continue;
        if (n < (int)(sizeof(rects) / sizeof(rects[0]))) rects[n++] = w->rect;
    }
    ASSERT(n > 0);
    ASSERT_EQ_INT(1, saw_units);
    ASSERT_EQ_INT(0, saw_slow_game);

    for (int a = 0; a < n; a++) {
        for (int b = a + 1; b < n; b++) {
            ASSERT_EQ_INT(SDL_FALSE, SDL_HasIntersection(&rects[a], &rects[b]));
        }
    }

    /* The hidden checkbox goes with its hidden label. */
    GUIWidget *slow = GUIDialog_FindByName(&dlg, "SlowGame");
    ASSERT_NOT_NULL(slow);
    ASSERT_EQ_INT(0, slow->visible);

    GUIDialog_Free(&dlg);
    VFS_Shutdown();
}

/* ── Select Game ────────────────────────────────────────────────────── */

/* The screen reads the room list off the session and never touches a
 * socket, so these drive it by feeding the session client the messages
 * a server would have sent. No server, no port, no waiting. */

static size_t sg_encode_welcome(uint8_t *out, size_t cap, uint32_t session_id) {
    TAK_MsgWelcome w;
    memset(&w, 0, sizeof w);
    w.session_id = session_id;
    w.protocol_min = TAK_NET_PROTOCOL_VERSION;
    w.protocol_max = TAK_NET_PROTOCOL_VERSION;
    memcpy(w.server_name, "test relay", 11);
    return TAK_Msg_WelcomeEncode(&w, out, cap);
}

/* `compat` non zero is a room this build cannot join. */
static size_t sg_encode_room_list(uint8_t *out, size_t cap, int count,
                                  uint8_t compat_of_second) {
    TAK_MsgRoomList rl;
    memset(&rl, 0, sizeof rl);
    rl.flags = TAK_ROOMLISTF_FULL;
    rl.count = (uint8_t)count;
    for (int i = 0; i < count; i++) {
        rl.room[i].room_id = (uint32_t)(i + 1);
        snprintf(rl.room[i].name, sizeof rl.room[i].name, "game %d", i + 1);
        snprintf(rl.room[i].map_name, sizeof rl.room[i].map_name, "two castles");
        rl.room[i].players = 1;
        rl.room[i].max_players = 4;
        if (i == 1) rl.room[i].compat = compat_of_second;
    }
    return TAK_Msg_RoomListEncode(&rl, out, cap);
}

static void sg_feed(const uint8_t *msg, size_t len) {
    TAK_NetClient *c = NetSession_Client();
    if (c) (void)TAK_NetClient_OnMessage(c, msg, len, 1000);
}

/* Game Information. Reported from play: the panel beside the list was
 * always empty. The labels selectgame.gui authors take the chosen
 * game's name, host, map, rules, players and state, which the server
 * now lists with each room. */
static size_t sg_encode_room_list_described(uint8_t *out, size_t cap, uint8_t running_compat) {
    TAK_MsgRoomList rl;
    memset(&rl, 0, sizeof rl);
    rl.flags = TAK_ROOMLISTF_FULL;
    rl.count = 2;
    for (int i = 0; i < 2; i++) {
        rl.room[i].room_id = (uint32_t)(i + 1);
        snprintf(rl.room[i].name, sizeof rl.room[i].name, "game %d", i + 1);
        snprintf(rl.room[i].host_name, sizeof rl.room[i].host_name, "host %d", i + 1);
        snprintf(rl.room[i].map_name, sizeof rl.room[i].map_name, "two castles");
        rl.room[i].players = (uint8_t)(2 + i);
        rl.room[i].max_players = 8;
    }
    rl.room[0].options = TAK_ROOMOPT_LINE_OF_SIGHT | TAK_ROOMOPT_MONARCH_EXPEND;
    rl.room[0].flags = TAK_ROOMF_LISTED | TAK_ROOMF_IRON_PLAGUE;
    rl.room[0].status = TAK_ROOM_OPEN;
    rl.room[1].options = TAK_ROOMOPT_MAP_REVEALED;
    rl.room[1].flags = TAK_ROOMF_LISTED;
    rl.room[1].status = TAK_ROOM_IN_PROGRESS;
    /* A relay lists a game under way as closed, or open to a drop in. */
    rl.room[1].compat = running_compat;
    return TAK_Msg_RoomListEncode(&rl, out, cap);
}

static void sg_expect_label(const char *name, const char *want) {
    char got[64] = { 0 };
    if (!SelectGame_LabelText(name, got, sizeof got)) return;   /* not authored */
    if (strcmp(got, want) != 0)
        printf("[%s: wanted \"%s\", got \"%s\"] ", name, want, got);
    ASSERT_EQ_STR(want, got);
}

/* The hello tells the server what game data this player has, so it can
 * keep apart two players who would play different games. It went out
 * with zero hashes, and a player with a modded unit file could join a
 * vanilla game and drift out of step partway through. And a join link
 * hands the lobby a code that it joins as soon as the server answers,
 * rather than listing the games there. */
TEST(the_lobby_says_what_data_it_has_and_joins_a_linked_game) {
    /* The hello's determinism class is the one float environment every
     * platform shares now. The retired per platform classes keep their
     * numbers, so a build from before cannot share a room with this one. */
    uint8_t mine = NetSession_DeterminismClass();
    if (mine != TAK_Net_DeterminismClass())
        printf("(it said %u, this platform is %u) ", (unsigned)mine,
               (unsigned)TAK_Net_DeterminismClass());
    ASSERT_EQ_INT(TAK_Net_DeterminismClass(), mine);
    ASSERT_EQ_INT(TAK_CLASS_OWN_TRIG, mine);
    ASSERT(mine != TAK_CLASS_UNKNOWN);
    ASSERT(TAK_CLASS_OWN_TRIG != TAK_CLASS_WINDOWS);
    ASSERT(TAK_CLASS_OWN_TRIG != TAK_CLASS_MACOS);
    ASSERT(TAK_CLASS_OWN_TRIG != TAK_CLASS_LINUX);
    ASSERT(TAK_CLASS_OWN_TRIG != TAK_CLASS_BROWSER);

    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    SelectGame_SetJoinCode("k7qx-2z");
    ASSERT_EQ_STR("K7QX2Z", SelectGame_JoinCode());
    ASSERT_EQ_INT(0, SelectGame_Init(&platform));
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    ASSERT_NOT_NULL(c);

    uint8_t out[TAK_NET_FRAME_MAX];
    size_t n = TAK_NetClient_TakeMessage(c, out, sizeof out);
    ASSERT(n > 0);
    TAK_NetFrame f;
    ASSERT_EQ_INT(0, TAK_Net_Split(out, n, &f));
    ASSERT_EQ_INT(TAK_MSG_HELLO, (int)f.type);
    TAK_MsgHello h;
    ASSERT_EQ_INT(0, TAK_Msg_HelloDecode(&h, f.payload, f.payload_len));
    const TAK_DataFingerprint *fp = TAK_DataFingerprint_Get();
    ASSERT_NOT_NULL(fp);
    printf("(content %016llx, units %d files) ", (unsigned long long)h.content_hash,
           fp->files[TAK_DATA_GROUP_UNITS]);
    ASSERT(h.content_hash != 0);
    ASSERT(h.content_hash == fp->content);
    ASSERT(h.schema_hash == fp->schema);
    for (int g = 0; g < TAK_DATA_GROUP_COUNT; g++) ASSERT(h.group_hash[g] == fp->group[g]);
    ASSERT(fp->files[TAK_DATA_GROUP_UNITS] > 50);
    ASSERT(fp->files[TAK_DATA_GROUP_SCRIPTS] > 50);

    /* Welcomed: the linked game is joined by its code, not listed. */
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t m = sg_encode_welcome(msg, sizeof msg, 7);
    ASSERT(m > 0);
    sg_feed(msg, m);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    n = TAK_NetClient_TakeMessage(c, out, sizeof out);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_Net_Split(out, n, &f));
    ASSERT_EQ_INT(TAK_MSG_JOIN_ROOM, (int)f.type);
    TAK_MsgJoinRoom jr;
    ASSERT_EQ_INT(0, TAK_Msg_JoinRoomDecode(&jr, f.payload, f.payload_len));
    ASSERT_EQ_STR("K7QX2Z", jr.code);
    ASSERT_EQ_INT(0, (int)jr.room_id);

    /* A code that finds no game leaves the player on the list. */
    TAK_MsgReject rj;
    memset(&rj, 0, sizeof rj);
    rj.reason = TAK_REJECT_NO_SUCH_ROOM;
    m = TAK_Msg_RejectEncode(&rj, msg, sizeof msg);
    ASSERT(m > 0);
    sg_feed(msg, m);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_STR("", SelectGame_JoinCode());
    n = TAK_NetClient_TakeMessage(c, out, sizeof out);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_Net_Split(out, n, &f));
    ASSERT_EQ_INT(TAK_MSG_LIST_ROOMS, (int)f.type);

    SelectGame_Shutdown();
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* TAK Enhanced, the best known mod set, mounted the way a player
 * installs it: its Mods folder and its presets under the game folder, or
 * wherever TAK_TEST_MOD_ROOT points. A skirmish loads and plays on it,
 * and its data fingerprint differs from the game's in the groups it
 * patches, units and scripts, and nowhere else. It runs only when asked
 * for, since the mod is not part of any install. */
TEST(tak_enhanced_plays_a_skirmish) {
    const char *root = getenv("TAK_TEST_MOD_ROOT");
    static TAK_ModSet sets[TAK_MODSET_MAX];
    int n = TAK_ModSet_Scan(root, sets, TAK_MODSET_MAX);
    const TAK_ModSet *te = TAK_ModSet_Find(sets, n, "tak-enhanced");
    ASSERT_NOT_NULL(te);
    const char *paths[TAK_MODSET_PATHS];
    for (int i = 0; i < te->count; i++) paths[i] = te->path[i];
    printf("(%s, %d archives) ", te->name, te->count);

    /* The game's own fingerprint first. */
    VFS_SetModArchives(NULL, 0);
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_DataFingerprint game;
    ASSERT_EQ_INT(0, TAK_DataFingerprint_Compute(&game));
    VFS_Shutdown();

    VFS_SetModArchives(paths, te->count);
    TAK_ModSet_SetActive(te);
    ASSERT_EQ_INT(0, setup_vfs());
    ASSERT_EQ_INT(te->count, VFS_ModArchiveCount());
    TAK_DataFingerprint mod;
    ASSERT_EQ_INT(0, TAK_DataFingerprint_Compute(&mod));
    printf("(content %016llx against %016llx) ", (unsigned long long)mod.content,
           (unsigned long long)game.content);
    ASSERT(mod.content != game.content);
    ASSERT(mod.group[TAK_DATA_GROUP_UNITS] != game.group[TAK_DATA_GROUP_UNITS]);
    ASSERT(mod.group[TAK_DATA_GROUP_SCRIPTS] != game.group[TAK_DATA_GROUP_SCRIPTS]);
    ASSERT(mod.group[TAK_DATA_GROUP_FEATURES] == game.group[TAK_DATA_GROUP_FEATURES]);
    ASSERT(mod.group[TAK_DATA_GROUP_AI] == game.group[TAK_DATA_GROUP_AI]);

    /* And a skirmish on it plays. */
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) return;
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[0].kind = TAK_SLOT_AI;
    cfg.players[1].kind = TAK_SLOT_AI;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugPlayWithoutHumans(1);
    InGame_DebugRunSimTicks(60 * 60 * 3);
    int count = 0, alive = 0, built = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++) if (units[i].alive == UNIT_ALIVE_ACTIVE) alive++;
    GameWorld *w = World_Get();
    for (int p = 1; p <= 2; p++) built += w ? w->stats[p].units_built : 0;
    printf("(three minutes in: %d alive, %d built) ", alive, built);
    ASSERT(alive > 2);
    ASSERT(built > 2);
    InGame_DebugPlayWithoutHumans(0);
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
}

/* The browser page's plate goes in this room on the menu, so no door,
 * button or line of text may reach into it. */
TEST(main_menu_plate_room_holds_no_control) {
    SDL_Rect room = MainMenu_PlateRoom(), rects[16];
    int n = MainMenu_DebugControlRects(rects, 16);
    ASSERT(n >= 12);
    ASSERT(room.w > 0 && room.h > 0);
    ASSERT(room.x >= 0 && room.y >= 0 && room.x + room.w <= 640 && room.y + room.h <= 480);
    for (int i = 0; i < n; i++)
        ASSERT(!SDL_HasIntersection(&room, &rects[i]));
}

/* The list a server offers, and everything a row says: its ping, the
 * Game Information panel, a game this build cannot join, the arrows,
 * and the switch to the room the server puts us in. */
TEST(select_game_lists_the_rooms_a_server_offers) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, SelectGame_Init(&platform));

    /* A session with no link under it, which is the seam that lets a
     * screen be tested with no server. */
    NetSession_BeginWithoutLink("Player");
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 7);
    ASSERT(n > 0);
    sg_feed(msg, n);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME,
                  SelectGame_Tick(&platform, 1.0f / 60.0f));
    /* Welcomed, so the screen asked for the list on its own. */
    ASSERT_EQ_INT(0, SelectGame_RowCount());

    n = sg_encode_room_list(msg, sizeof msg, 3, 0);
    ASSERT(n > 0);
    sg_feed(msg, n);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME,
                  SelectGame_Tick(&platform, 1.0f / 60.0f));

    ASSERT_EQ_INT(3, SelectGame_RowCount());
    ASSERT_EQ_STR("game 1", SelectGame_RowName(0));
    ASSERT_EQ_STR("game 3", SelectGame_RowName(2));
    ASSERT_EQ_INT(0, save_and_check_canvas("test_ui_select_game_list.bmp"));

    /* Ping (#295, D-030). Each row ends with its host's ping, blank until
     * the server has one, and the status line gives the player's own when
     * it has nothing else to say. The heartbeat's list keeps an unread line. */
    TAK_MsgRoomList rl;
    memset(&rl, 0, sizeof rl);
    rl.flags = TAK_ROOMLISTF_FULL;
    rl.count = 2;
    for (int i = 0; i < 2; i++) {
        rl.room[i].room_id = (uint32_t)(i + 1);
        snprintf(rl.room[i].name, sizeof rl.room[i].name, "game %d", i + 1);
        snprintf(rl.room[i].host_name, sizeof rl.room[i].host_name, "host %d", i + 1);
        rl.room[i].max_players = 4;
    }
    rl.room[0].host_ping_ms = 85;
    n = TAK_Msg_RoomListEncode(&rl, msg, sizeof msg);
    sg_feed(msg, n);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(2, SelectGame_RowCount());
    char ping[16];
    ASSERT_EQ_INT(1, SelectGame_RowPing(0, ping, sizeof ping));
    ASSERT_EQ_STR("85", ping);
    ASSERT_EQ_INT(0, SelectGame_RowPing(1, ping, sizeof ping));
    ASSERT_EQ_STR("", ping);
    ASSERT_EQ_STR("", SelectGame_Status());
    ASSERT_EQ_STR("", SelectGame_StatusLine());
    NetSession_Client()->ping_ms = 45;
    ASSERT_EQ_STR("Your ping to the server is 45 ms.", SelectGame_StatusLine());
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(0, save_and_check_canvas("test_ui_select_game_ping.bmp"));
    SelectGame_Press("Join");
    ASSERT_EQ_STR("Choose a game first.", SelectGame_Status());
    ASSERT_EQ_STR("Choose a game first.", SelectGame_StatusLine());
    rl.room[1].host_ping_ms = 120;
    n = TAK_Msg_RoomListEncode(&rl, msg, sizeof msg);
    sg_feed(msg, n);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_STR("Choose a game first.", SelectGame_Status());
    ASSERT_EQ_INT(1, SelectGame_RowPing(1, ping, sizeof ping));
    ASSERT_EQ_STR("120", ping);

    /* Game Information. Reported from play: the panel beside the list was
     * always empty. Nothing chosen, nothing said. */
    n = sg_encode_room_list_described(msg, sizeof msg, TAK_REJECT_GAME_CLOSED);
    ASSERT(n > 0);
    sg_feed(msg, n);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(2, SelectGame_RowCount());
    char got[64] = { 0 };
    ASSERT_EQ_INT(1, SelectGame_LabelText("Game", got, sizeof got));
    ASSERT_EQ_STR("", got);
    SelectGame_SelectRow(0);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    sg_expect_label("Game", "game 1");
    sg_expect_label("Host", "host 1");
    sg_expect_label("MapName", "two castles");
    sg_expect_label("MonarchDeath", "Expendable");
    sg_expect_label("LOS", "Yes");
    sg_expect_label("Mapping", "No");
    sg_expect_label("NumPlayers", "2/8");
    sg_expect_label("GameStatus", "Open");
    sg_expect_label("ScriptedStatus", "No");
    sg_expect_label("Creon", "Yes");
    SelectGame_SelectRow(1);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    sg_expect_label("Game", "game 2");
    sg_expect_label("Host", "host 2");
    sg_expect_label("MonarchDeath", "Fatal");
    sg_expect_label("LOS", "No");
    sg_expect_label("Mapping", "Yes");
    sg_expect_label("NumPlayers", "3/8");
    sg_expect_label("GameStatus", "Playing");
    sg_expect_label("Creon", "No");
    ASSERT_EQ_INT(0, save_and_check_canvas("test_ui_select_game_info.bmp"));
    /* The same game with a computer's seat to take says so (#292). */
    n = sg_encode_room_list_described(msg, sizeof msg, 0);
    sg_feed(msg, n);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    SelectGame_SelectRow(1);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    sg_expect_label("GameStatus", "Drop in");
    SelectGame_SelectRow(-1);

    /* The original dropped a game it could not join off the list without
     * a word. Ours lists it, the middle room here. */
    n = sg_encode_room_list(msg, sizeof msg, 3, TAK_REJECT_DATA_MISMATCH);
    sg_feed(msg, n);
    (void)SelectGame_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(3, SelectGame_RowCount());
    ASSERT_EQ_STR("game 2", SelectGame_RowName(1));
    /* A host that names its mod set has it on the row, and choosing the
     * greyed row says which mod set it needs (#284). */
    memset(&rl, 0, sizeof rl);
    rl.flags = TAK_ROOMLISTF_FULL;
    rl.count = 2;
    for (int i = 0; i < 2; i++) {
        rl.room[i].room_id = (uint32_t)(i + 1);
        snprintf(rl.room[i].name, sizeof rl.room[i].name, "game %d", i + 1);
        rl.room[i].max_players = 4;
    }
    snprintf(rl.room[0].mod_name, sizeof rl.room[0].mod_name, "Vanilla");
    snprintf(rl.room[1].mod_name, sizeof rl.room[1].mod_name, "TAK Enhanced");
    snprintf(rl.room[1].mod_version, sizeof rl.room[1].mod_version, "1.4");
    rl.room[1].content_hash = 0xe4a1;
    rl.room[1].compat = TAK_REJECT_DATA_MISMATCH;
    n = TAK_Msg_RoomListEncode(&rl, msg, sizeof msg);
    sg_feed(msg, n);
    (void)SelectGame_Tick(&platform, 1.0f / 60.0f);
    char row[160];
    ASSERT_EQ_INT(1, SelectGame_RowText(0, row, sizeof row));
    ASSERT_EQ_STR("game 1 (Vanilla)", row);
    ASSERT_EQ_INT(1, SelectGame_RowText(1, row, sizeof row));
    ASSERT_EQ_STR("game 2 (TAK Enhanced 1.4)", row);
    TAK_ModSet_SetInstalled(NULL, 0);
    SelectGame_SelectRow(1);
    ASSERT_EQ_STR("That game plays TAK Enhanced 1.4, which you do not have.", SelectGame_Status());
    SelectGame_Press("Join");
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_STR("That game plays TAK Enhanced 1.4, which you do not have.", SelectGame_Status());
    ASSERT_EQ_INT(0, save_and_check_canvas("test_ui_select_game_greyed.bmp"));
    /* A match reads no game folder models, so a host whose folder holds
     * other ones is not sent to that folder. */
    snprintf(rl.room[1].mod_name, sizeof rl.room[1].mod_name, "%s", TAK_ModSet_ActiveModName());
    snprintf(rl.room[1].mod_version, sizeof rl.room[1].mod_version, "%s",
             TAK_ModSet_ActiveVersion());
    const TAK_DataFingerprint *fp = TAK_DataFingerprint_Get();
    ASSERT_NOT_NULL(fp);
    rl.room[1].loose_models = 7;
    rl.room[1].loose_hash = fp->loose_hash ^ 0x77u;
    n = TAK_Msg_RoomListEncode(&rl, msg, sizeof msg);
    sg_feed(msg, n);
    (void)SelectGame_Tick(&platform, 1.0f / 60.0f);
    SelectGame_SelectRow(1);
    ASSERT(strstr(SelectGame_Status(), "objects3d") == NULL);
    SelectGame_SelectRow(-1);

    /* A list longer than the box scrolls by its arrows, clamped at the
     * last page. */
    int vis = SelectGame_RowsVisible();
    int count = vis + 2;
    n = sg_encode_room_list(msg, sizeof msg, count, 0);
    ASSERT(n > 0);
    sg_feed(msg, n);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, SelectGame_Tick(&platform, 1.0f / 60.0f));
    int rows = SelectGame_RowCount();
    int s0 = SelectGame_Scroll();
    SelectGame_Press("decbutton");
    int s1 = SelectGame_Scroll();
    SelectGame_Press("decbutton");
    SelectGame_Press("decbutton");
    int s2 = SelectGame_Scroll();
    SelectGame_Press("incbutton");
    int s3 = SelectGame_Scroll();
    printf("[vis=%d rows=%d scroll %d %d %d %d] ", vis, rows, s0, s1, s2, s3);
    ASSERT_EQ_INT(count, rows);
    ASSERT_EQ_INT(0, s0);
    ASSERT_EQ_INT(1, s1);
    ASSERT_EQ_INT(2, s2);
    ASSERT_EQ_INT(1, s3);

    /* The server says we are in a room, so the battle room takes over.
     * The screen does not wait to be told twice. */
    TAK_MsgRoomState rs;
    memset(&rs, 0, sizeof rs);
    rs.room_id = 4;
    rs.revision = 1;
    memcpy(rs.name, "a game", 7);
    rs.slot[0].client_id = 7;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    ASSERT(n > 0);
    sg_feed(msg, n);
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER,
                  SelectGame_Tick(&platform, 1.0f / 60.0f));

    SelectGame_Shutdown();
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A desktop build has no address to guess from, and guessing at a host
 * is how a deployment detail ends up in a repository. It says so
 * instead of connecting to nothing. */
#define SG_SCRATCH_DIR "select_game_scratch"

/* What SDL would have delivered, handed over the way the platform
 * hands it over, and then one tick of the screen that reads it. */
static void sg_feed_text(TAK_Platform *platform, const char *text) {
    snprintf(platform->text_in, sizeof platform->text_in, "%s", text);
    platform->text_in_len = (int)strlen(text);
    (void)SelectGame_Tick(platform, 1.0f / 60.0f);
    platform->text_in_len = 0;
    platform->text_in[0] = '\0';
}

/* Both boxes on this screen were boxes you could not type in: nothing
 * started SDL text input. The case drives the real path, the caret into
 * a box and the platform's text handed over, and what is typed is kept
 * with the player's settings for next time. */
TEST(select_game_takes_typing_in_both_of_its_boxes) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    Settings_SetDirectory(SG_SCRATCH_DIR);
    remove(Settings_FilePath());
    /* The store is one table for the process, so an earlier case's
     * name is still in it. This is the state of a fresh install. */
    Settings_SetStr("PlayerName", "");
    Settings_SetStr("ServerAddress", "");

    /* A desktop build has no address to guess from, and says what to do
     * instead of connecting to nothing. */
    char def[128];
    NetSession_DefaultAddress(def, sizeof def);
    ASSERT_EQ_INT(0, (int)def[0]);

    /* Left on, so that "off" below is this screen's doing and not a
     * leftover from whichever screen ran before. */
    SDL_StartTextInput();
    ASSERT_EQ_INT(0, SelectGame_Init(&platform));
    if (SDL_IsTextInputActive())
        printf("(the screen never took charge of the caret) ");
    ASSERT_EQ_INT(0, (int)SDL_IsTextInputActive());
    (void)SelectGame_Tick(&platform, 1.0f / 60.0f);
    ASSERT(SelectGame_Status()[0] != '\0');
    ASSERT_EQ_INT(0, (int)NetSession_State());   /* NET_SESSION_OFF */
    /* A player who has typed nothing still has a name. */
    ASSERT_EQ_STR("Player", SelectGame_PlayerName());
    ASSERT_EQ_STR("", SelectGame_Address());

    SelectGame_HandleClick("Name");
    if (!SDL_IsTextInputActive())
        printf("(the name box has the caret and SDL is still not sending) ");
    ASSERT_EQ_INT(1, (int)SDL_IsTextInputActive());
    sg_feed_text(&platform, "Lokken");
    ASSERT_EQ_STR("Lokken", SelectGame_PlayerName());

    /* And the address box, which is the only way to a server the page
     * does not already know about. */
    SelectGame_HandleClick("EnterTCPIPAddress");
    ASSERT_EQ_INT(1, (int)SDL_IsTextInputActive());
    sg_feed_text(&platform, "ws://relay.example:8443/relay");
    ASSERT_EQ_STR("ws://relay.example:8443/relay", SelectGame_Address());

    /* Leaving the screen puts it back, or every screen after this one
     * collects keystrokes it never asked for. */
    SelectGame_Shutdown();
    ASSERT_EQ_INT(0, (int)SDL_IsTextInputActive());

    /* A fresh screen, from the file rather than from memory. */
    ASSERT_EQ_INT(0, Settings_Load());
    ASSERT_EQ_INT(0, SelectGame_Init(&platform));
    if (strcmp(SelectGame_PlayerName(), "Lokken") != 0)
        printf("(the name came back as \"%s\") ", SelectGame_PlayerName());
    ASSERT_EQ_STR("Lokken", SelectGame_PlayerName());
    if (strcmp(SelectGame_Address(), "ws://relay.example:8443/relay") != 0)
        printf("(the address came back as \"%s\") ", SelectGame_Address());
    ASSERT_EQ_STR("ws://relay.example:8443/relay", SelectGame_Address());

    SelectGame_Shutdown();
    Settings_SetDirectory(NULL);
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── Loading into a match ──────────────────────────────────────────── */

/* In a match the loading screen has two more jobs than in a skirmish:
 * it tells the other seats how far it has got, and it does not start
 * the battle until the server says everyone can. These drive it with
 * the messages a server would have sent. */

static size_t pl_encode_start(uint8_t *out, size_t cap, uint8_t seat) {
    TAK_MsgStartGame sg;
    memset(&sg, 0, sizeof sg);
    sg.match_id = 11;
    sg.seed = 4242;
    sg.your_seat = seat;
    sg.turn_ticks = 3;
    memcpy(sg.map_name, "two castles", 12);
    return TAK_Msg_StartGameEncode(&sg, out, cap);
}

/* Run the loading screen until it either starts the battle or gives
 * up. Returns the state it settled on. */
static int pl_run_loading(TAK_Platform *platform, int max_frames) {
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < max_frames && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    return next;
}

/* A match's world waits for the server's GO, opens on the seat this
 * machine plays, and sends the verdict to the server once. */
TEST(a_match_does_not_start_until_the_server_says_go) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    NetSession_Disconnect();

    /* Two humans on a real map, and this machine is the second. Every
     * one of start, monarch and sidebar read the first seat, so the
     * joiner opened on the host's corner with the host's monarch. */
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[0].side = TAK_SIDE_ARAMON;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    cfg.players[1].side = TAK_SIDE_TAROS;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "two castles", "aramon"));
    Units_SetLocalPlayer(2);
    ASSERT_EQ_INT(0, Loading_Init(&platform));

    /* A session part way into a match: welcomed, then told to build a
     * world, which is the state the battle room hands over in. */
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    ASSERT_NOT_NULL(c);
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 21);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1000));
    n = pl_encode_start(msg, sizeof msg, 1);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));
    ASSERT_EQ_INT(TAK_NC_LOADING, c->state);

    /* The world builds and the screen stops at the end of it. Nobody
     * starts until everyone can. */
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, pl_run_loading(&platform, 900));
    ASSERT_EQ_INT(0, TAK_Match_IsLive());

    /* And it said so on the way: the other seats were told how far
     * this one had got, and the built world was reported. */
    int saw_progress = 0, saw_loaded = 0;
    uint8_t out[TAK_NET_FRAME_MAX];
    size_t sent;
    while ((sent = TAK_NetClient_TakeMessage(c, out, sizeof out)) > 0) {
        TAK_NetFrame f;
        if (TAK_Net_Split(out, sent, &f) != 0) continue;
        if (f.type == TAK_MSG_LOAD_PROGRESS) saw_progress++;
        if (f.type == TAK_MSG_LOADED) {
            saw_loaded++;
            TAK_MsgLoaded m;
            ASSERT_EQ_INT(0, TAK_Msg_LoadedDecode(&m, f.payload, f.payload_len));
            /* The hash is over the world that was just built, which is
             * what the server compares before the first tick. */
            ASSERT(m.world_hash != 0);
        }
    }
    ASSERT(saw_progress > 0);
    ASSERT_EQ_INT(1, saw_loaded);

    /* Go. From here the simulation runs on turns. */
    TAK_MsgGo go;
    go.first_turn = 0;
    n = TAK_Msg_GoEncode(&go, msg, sizeof msg);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1200));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, pl_run_loading(&platform, 8));
    ASSERT_EQ_INT(1, TAK_Match_IsLive());
    ASSERT_EQ_INT(1, (int)TAK_Match_Seat());

    /* And the battle is held at tick zero until a turn arrives, which
     * is the whole of lockstep reaching the loop that runs it. */
    ASSERT_EQ_INT(0, (int)TAK_Match_TickLimit());
    ASSERT_EQ_INT(0, TAK_Match_CanAdvance());

    /* The monarch the screen picked is this machine's, not seat one's,
     * and the kingdom every screen reads is the one being played. */
    int n_sel = 0;
    const int *sel = Units_GetSelection(&n_sel);
    if (n_sel != 1) printf("(nothing was picked) ");
    ASSERT_EQ_INT(1, n_sel);
    int owner = g_units_get_player(sel[0]);
    if (owner != 2) printf("(it picked player %d's monarch) ", owner);
    ASSERT_EQ_INT(2, owner);
    ASSERT_EQ_INT(TAK_SIDE_TAROS, Units_PlayerSide(Units_LocalPlayer()));

    /* The verdict goes to the server for the leaderboard: one
     * MATCH_RESULT with the end screen's columns for every seat, sent
     * once. The tallies are set by hand: the first seat stands, the
     * second's army was removed at once. */
    ASSERT_EQ_INT(0, TAK_Match_Reported());
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    world->skirmish_end_tick = 5400;
    world->stats[1].units_built = 40;
    world->stats[1].kills = 12;
    world->stats[1].losses = 3;
    world->stats[1].score = 7992;
    world->stats[1].last_alive_tick = 5400;
    world->stats[2].units_built = 25;
    world->stats[2].kills = 3;
    world->stats[2].losses = 12;
    world->stats[2].score = 1998;
    world->stats[2].last_alive_tick = 5300;
    world->stats[2].eliminated = 1;
    int present[TAK_MAX_PLAYERS + 1] = { 0 };
    present[1] = 5;
    while (TAK_NetClient_TakeMessage(c, out, sizeof out) > 0) { }
    int offers = NetSession_LeaderboardOffers();
    Settings_SetStr("RejoinMatch", "1");
    InGame_ReportMatchResult(world, present);
    ASSERT_EQ_INT(1, TAK_Match_Reported());
    /* A decided match is nothing to go back to after a reload. */
    ASSERT_EQ_STR("", Settings_GetStr("RejoinMatch", ""));
    /* The page is asked to link this device's leaderboard page, once. */
    ASSERT_EQ_INT(offers + 1, NetSession_LeaderboardOffers());
    ASSERT(NetSession_PlayerId() != 0);
    int results = 0;
    TAK_MsgMatchResult r;
    while ((sent = TAK_NetClient_TakeMessage(c, out, sizeof out)) > 0) {
        TAK_NetFrame f;
        if (TAK_Net_Split(out, sent, &f) != 0 || f.type != TAK_MSG_MATCH_RESULT) continue;
        ASSERT_EQ_INT(0, TAK_Msg_MatchResultDecode(&r, f.payload, f.payload_len));
        results++;
    }
    ASSERT_EQ_INT(1, results);
    /* The match START_GAME named, the tally set, and one entry per
     * open slot with the simulation's player turned into a seat. */
    ASSERT_EQ_INT(11, (int)r.match_id);
    ASSERT_EQ_INT(TAK_NET_STATS_VERSION, r.stats_version);
    ASSERT_EQ_INT(5400, (int)r.end_tick);
    ASSERT_EQ_INT(2, r.count);
    ASSERT_EQ_INT(0, r.entry[0].seat);
    ASSERT_EQ_INT(1, r.entry[0].standing);
    ASSERT_EQ_INT(0, r.entry[0].eliminated);
    ASSERT_EQ_INT(40, r.entry[0].units_built);
    ASSERT_EQ_INT(12, r.entry[0].kills);
    ASSERT_EQ_INT(3, r.entry[0].losses);
    ASSERT_EQ_INT(7992, r.entry[0].score);
    ASSERT_EQ_INT(5400, r.entry[0].last_alive_tick);
    ASSERT_EQ_INT(1, r.entry[1].seat);
    ASSERT_EQ_INT(0, r.entry[1].standing);
    ASSERT_EQ_INT(1, r.entry[1].eliminated);
    ASSERT_EQ_INT(1998, r.entry[1].score);
    ASSERT_EQ_INT(5300, r.entry[1].last_alive_tick);
    /* The rules fire once, and a second call sends nothing more. */
    InGame_ReportMatchResult(world, present);
    ASSERT_EQ_INT(0, (int)TAK_NetClient_TakeMessage(c, out, sizeof out));
    ASSERT_EQ_INT(offers + 1, NetSession_LeaderboardOffers());

    /* Leaving the battle leaves the match, so a seat is not left to the
     * relay's lost player countdown. */
    InGame_Shutdown();
    ASSERT_EQ_INT(0, (int)NetSession_State());   /* NET_SESSION_OFF */

    TAK_Match_End();
    NetSession_Disconnect();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* The hello this machine sends: the rejoin flag, and its token. */
static int rj_hello(TAK_MsgHello *h) {
    TAK_NetClient *c = NetSession_Client();
    uint8_t out[TAK_NET_FRAME_MAX];
    size_t n;
    while (c && (n = TAK_NetClient_TakeMessage(c, out, sizeof out)) > 0) {
        TAK_NetFrame f;
        if (TAK_Net_Split(out, n, &f) == 0 && f.type == TAK_MSG_HELLO)
            return TAK_Msg_HelloDecode(h, f.payload, f.payload_len);
    }
    return -1;
}

/* A player whose tab closed gets back into the match (#293). The hello
 * asks for its match by a token kept with the settings, the same one on
 * every connection; Select Game builds the world a START_GAME describes
 * instead of dropping it; and the battle runs the turns it holds far
 * faster than four ticks a frame until it has caught up. The relay's
 * half, handing the match back and replaying the log, was already
 * there and nothing asked it. */
TEST(a_player_whose_tab_closed_gets_back_into_the_match) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    /* The link goes while a match's world waits for GO. The battle is not
     * played alone: the screen goes to Select Game to be handed it back. */
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    ASSERT_NOT_NULL(c);
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 21);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1000));
    n = pl_encode_start(msg, sizeof msg, 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, pl_run_loading(&platform, 900));
    TAK_NetClient_OnClose(c);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, pl_run_loading(&platform, 8));
    ASSERT_EQ_INT(0, TAK_Match_IsLive());
    NetSession_Disconnect();
    Loading_Shutdown();
    World_End(&platform);

    /* One token, kept, on every hello, which asks to rejoin. */
    NetSession_BeginWithoutLink("Player");
    TAK_MsgHello h1, h2;
    ASSERT_EQ_INT(0, rj_hello(&h1));
    NetSession_BeginWithoutLink("Player");
    ASSERT_EQ_INT(0, rj_hello(&h2));
    ASSERT(h1.flags & TAK_HELLOF_WANTS_REJOIN);
    ASSERT_EQ_INT(0, memcmp(h1.device_token, h2.device_token, TAK_NET_TOKEN_BYTES));
    int blank = 1;
    for (int i = 0; i < TAK_NET_TOKEN_BYTES; i++) if (h1.device_token[i]) blank = 0;
    ASSERT_EQ_INT(0, blank);

    /* The lobby of a tab that closed in a match, welcomed, is handed the
     * match back. The marker is as a restart reads it, a number, which
     * asked for as text is no marker at all. */
    Settings_SetInt("RejoinMatch", 1);
    ASSERT_EQ_INT(0, SelectGame_Init(&platform));
    c = NetSession_Client();
    n = sg_encode_welcome(msg, sizeof msg, 21);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1000));
    n = pl_encode_start(msg, sizeof msg, 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));
    int next = SelectGame_Tick(&platform, 1.0f / 60.0f);
    printf("(lobby says: %s) ", SelectGame_Status());
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, next);
    SelectGame_Shutdown();
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, pl_run_loading(&platform, 900));

    /* The server's GO at turn 0, then the game so far: 200 turns. */
    TAK_MsgGo go;
    go.first_turn = 0;
    n = TAK_Msg_GoEncode(&go, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1200));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, pl_run_loading(&platform, 8));
    TAK_MsgTurn turn;
    memset(&turn, 0, sizeof turn);
    turn.turn = 0;
    turn.empty_run = 200;
    n = TAK_Msg_TurnEncode(&turn, msg, sizeof msg);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1300));
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.accumulator = timer.sim_dt;
    uint32_t t0 = TAK_CmdQueue_Tick();
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    uint32_t ran = TAK_CmdQueue_Tick() - t0;
    printf("(one frame ran %u ticks of %u held) ", (unsigned)ran, (unsigned)TAK_Match_TickLimit());
    ASSERT(ran > 20);

    /* The link goes under a battle still being played (this data has no
     * monarchs, so it reads as over) and the battle leaves for Select
     * Game, still in the match, to be handed it back. */
    World_Get()->skirmish_stats_open = 0;
    World_Get()->skirmish_game_over = 0;
    TAK_NetClient_OnClose(c);
    ASSERT_EQ_INT(GAMESTATE_SELECT_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(1, InGame_TakeReconnect());
    ASSERT(Settings_GetStr("RejoinMatch", "")[0] != '\0');

    TAK_Match_End();
    NetSession_Disconnect();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    Settings_SetStr("RejoinMatch", "");
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A map a player made, big enough to come in several pieces, with no
 * name any install already has. */
static uint8_t mp_share_tnt[50000];
static const char MP_SHARE_OTA[] =
    "[GlobalHeader]\n{\nmissionname=Shared Isle Test;\nnumplayers=2;\n}\n";

static void mp_share_files(TAK_MapShareFiles *f, uint8_t fp[TAK_MAP_FINGERPRINT_BYTES]) {
    uint32_t x = 12345u;
    for (size_t i = 0; i < sizeof mp_share_tnt; i++) {
        x = x * 1103515245u + 12345u;
        mp_share_tnt[i] = (uint8_t)(x >> 16);
    }
    /* A TNT header, 32 tiles by 32, before the noise. */
    memcpy(mp_share_tnt, "\x00\x40\x00\x00\x20\x00\x00\x00\x20\x00\x00\x00", 12);
    memset(f, 0, sizeof *f);
    f->map.tnt = mp_share_tnt;  f->map.tnt_size = sizeof mp_share_tnt;
    f->map.ota = MP_SHARE_OTA;  f->map.ota_size = sizeof MP_SHARE_OTA - 1;
    (void)TAK_MapFingerprint_FromFiles(&f->map, fp);
}

static void mp_share_forget(const char *name) {
    char path[1200];
    snprintf(path, sizeof path, "%s%s.kmp", Paths_ReceivedMapDir(), name);
    (void)VFS_DropMapPack(path);
    remove(path);
}

/* What the session queued, read for the edits and requests in it. */
typedef struct MpSent {
    int asks, share_edits, have_map, state_edits;
    uint32_t ask_offset[16];
    uint32_t share_value;
    uint8_t have_fp[TAK_NET_FINGERPRINT_BYTES];
    TAK_MsgMapData piece;
    uint8_t piece_bytes[TAK_NET_MAP_CHUNK];
    int pieces;
} MpSent;

static void mp_read_sent(TAK_NetClient *c, MpSent *out) {
    static uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n;
    while ((n = TAK_NetClient_TakeMessage(c, msg, sizeof msg)) > 0) {
        TAK_NetFrame f;
        if (TAK_Net_Split(msg, n, &f) != 0) continue;
        if (f.type == TAK_MSG_MAP_REQUEST) {
            TAK_MsgMapRequest q;
            if (TAK_Msg_MapRequestDecode(&q, f.payload, f.payload_len) == 0 && out->asks < 16)
                out->ask_offset[out->asks++] = q.offset;
        } else if (f.type == TAK_MSG_MAP_DATA) {
            if (TAK_Msg_MapDataDecode(&out->piece, f.payload, f.payload_len) == 0) {
                memcpy(out->piece_bytes, out->piece.data, out->piece.len);
                out->piece.data = out->piece_bytes;
                out->pieces++;
            }
        } else if (f.type == TAK_MSG_ROOM_EDIT) {
            TAK_MsgRoomEdit e;
            if (TAK_Msg_RoomEditDecode(&e, f.payload, f.payload_len) != 0) continue;
            if (e.field == TAK_EDIT_MAP_SHARE) { out->share_edits++; out->share_value = e.value; }
            if (e.field == TAK_EDIT_MAP_STATE) out->state_edits++;
            /* The word that it came, not the first one saying it had not. */
            int some = 0;
            for (int i = 0; i < TAK_NET_FINGERPRINT_BYTES; i++) some |= e.fingerprint[i];
            if (e.field == TAK_EDIT_HAVE_MAP && some) {
                out->have_map++;
                memcpy(out->have_fp, e.fingerprint, sizeof out->have_fp);
            }
        }
    }
}

/* The reporter's room: the host has a map this player lacks, and the
 * host's copy comes to them before the battle, a few pieces at a time,
 * is checked and kept, and the room is told they have it. */
TEST(mp_room_takes_a_map_a_player_made_from_the_host) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));
    mp_share_forget("Shared Isle Test");
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    static uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 41);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1000);

    TAK_MapShareFiles files;
    uint8_t fp[TAK_MAP_FINGERPRINT_BYTES], got[TAK_MAP_FINGERPRINT_BYTES];
    mp_share_files(&files, fp);
    ASSERT(TAK_MapFingerprint_FromName("Shared Isle Test", got) != 0);
    uint8_t *bundle = NULL;
    uint32_t len = 0;
    ASSERT_EQ_INT(0, TAK_MapShare_Pack(&files, &bundle, &len));
    ASSERT(len > TAK_NET_MAP_CHUNK);

    TAK_MsgRoomState rs;
    memset(&rs, 0, sizeof rs);
    rs.room_id = 6;
    rs.revision = 1;
    rs.seat_count = TAK_NET_SEATS;
    memcpy(rs.map_name, "Shared Isle Test", 17);
    memcpy(rs.map_fingerprint, fp, sizeof fp);
    rs.host_client_id = 40;
    rs.map_share = TAK_MAPSHARE_OFFERED;
    rs.slot[0].kind = 1; rs.slot[0].connected = 1; rs.slot[0].client_id = 40;
    rs.slot[1].kind = 1; rs.slot[1].connected = 1; rs.slot[1].client_id = 41;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));

    /* The host answers every request with the piece it names. */
    MpSent sent;
    memset(&sent, 0, sizeof sent);
    int answered = 0, most_asked = 0;
    for (int frame = 0; frame < 60 && !sent.have_map; frame++) {
        ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
        sent.asks = 0;
        mp_read_sent(c, &sent);
        if (sent.asks > most_asked) most_asked = sent.asks;
        for (int k = 0; k < sent.asks; k++) {
            TAK_MsgMapData d;
            memset(&d, 0, sizeof d);
            d.client_id = 41;
            memcpy(d.fingerprint, fp, sizeof fp);
            d.total = len;
            d.offset = sent.ask_offset[k];
            uint32_t left = len - d.offset;
            d.len = (uint16_t)(left < TAK_NET_MAP_CHUNK ? left : TAK_NET_MAP_CHUNK);
            d.data = bundle + d.offset;
            n = TAK_Msg_MapDataEncode(&d, msg, sizeof msg);
            ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1200 + (uint64_t)frame));
            answered++;
        }
    }
    tak_free(bundle);
    int pieces = (int)((len + TAK_NET_MAP_CHUNK - 1) / TAK_NET_MAP_CHUNK);
    if (!sent.have_map) printf("(no word that the map came: \"%s\") ", MapTransfer_Text());
    ASSERT_EQ_INT(1, sent.have_map);
    ASSERT_EQ_INT(0, memcmp(sent.have_fp, fp, sizeof fp));
    ASSERT_EQ_INT(pieces, answered);
    ASSERT(most_asked <= 4);
    ASSERT(sent.state_edits >= 1);
    /* It is this install's map now, kept where received maps go. */
    ASSERT_EQ_INT(0, TAK_MapFingerprint_FromName("Shared Isle Test", got));
    ASSERT_EQ_INT(0, memcmp(got, fp, sizeof fp));
    char path[512];
    ASSERT_EQ_INT(0, TAK_Maps_FindFile("Shared Isle Test", "ota", path, sizeof path));
    ASSERT_EQ_INT(VFS_ORIGIN_RECEIVED, VFS_FileOrigin(path, NULL, 0));
    ASSERT(strstr(MapTransfer_Text(), "has come from the host") != NULL);

    mp_share_forget("Shared Isle Test");
    Multiplayer_Shutdown();
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* As host: a map the game ships is said not to be sent, and a map a
 * player made is offered and its pieces go to whoever asks. */
TEST(mp_room_host_offers_only_a_map_a_player_made) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));
    mp_share_forget("Shared Isle Test");
    NetSession_BeginWithoutLink("Host");
    TAK_NetClient *c = NetSession_Client();
    static uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 40);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1000);

    TAK_MsgRoomState rs;
    memset(&rs, 0, sizeof rs);
    rs.room_id = 7;
    rs.revision = 1;
    rs.seat_count = TAK_NET_SEATS;
    memcpy(rs.map_name, "two castles", 12);
    ASSERT_EQ_INT(0, TAK_MapFingerprint_FromName("two castles", rs.map_fingerprint));
    rs.host_client_id = 40;
    rs.slot[0].kind = 1; rs.slot[0].connected = 1; rs.slot[0].client_id = 40;
    rs.slot[1].kind = 1; rs.slot[1].connected = 1; rs.slot[1].client_id = 41;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));
    MpSent sent;
    memset(&sent, 0, sizeof sent);
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    mp_read_sent(c, &sent);
    ASSERT_EQ_INT(1, sent.share_edits);
    ASSERT_EQ_INT(TAK_MAPSHARE_GAME, (int)sent.share_value);
    /* Asked anyway, it says no and sends nothing of it. */
    TAK_MsgMapRequest q;
    memset(&q, 0, sizeof q);
    q.client_id = 41;
    memcpy(q.fingerprint, rs.map_fingerprint, sizeof q.fingerprint);
    n = TAK_Msg_MapRequestEncode(&q, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1150));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    memset(&sent, 0, sizeof sent);
    mp_read_sent(c, &sent);
    ASSERT_EQ_INT(1, sent.pieces);
    ASSERT_EQ_INT(0, (int)sent.piece.total);
    ASSERT_EQ_INT(0, sent.share_edits);

    /* A map a player made, kept from an earlier room. */
    TAK_MapShareFiles files;
    uint8_t fp[TAK_MAP_FINGERPRINT_BYTES];
    mp_share_files(&files, fp);
    ASSERT_EQ_INT(0, TAK_MapShare_Keep(Paths_ReceivedMapDir(), "Shared Isle Test", &files));
    memcpy(rs.map_name, "Shared Isle Test", 17);
    memcpy(rs.map_fingerprint, fp, sizeof fp);
    rs.revision = 2;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1200));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    memset(&sent, 0, sizeof sent);
    mp_read_sent(c, &sent);
    ASSERT_EQ_INT(1, sent.share_edits);
    ASSERT_EQ_INT(TAK_MAPSHARE_OFFERED, (int)sent.share_value);
    memcpy(q.fingerprint, fp, sizeof fp);
    q.offset = TAK_NET_MAP_CHUNK;
    n = TAK_Msg_MapRequestEncode(&q, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1250));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    memset(&sent, 0, sizeof sent);
    mp_read_sent(c, &sent);
    ASSERT_EQ_INT(1, sent.pieces);
    ASSERT_EQ_INT(41, (int)sent.piece.client_id);
    ASSERT_EQ_INT((int)TAK_NET_MAP_CHUNK, (int)sent.piece.offset);
    ASSERT(sent.piece.total > TAK_NET_MAP_CHUNK);
    ASSERT_EQ_INT(0, memcmp(sent.piece.fingerprint, fp, sizeof fp));

    mp_share_forget("Shared Isle Test");
    Multiplayer_Shutdown();
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── Multiplayer battle room ────────────────────────────────────────── */

/* The room is a view of the server's snapshot. These feed the session
 * client the room states a server would have sent and read the rows
 * back off the screen, so the whole thing runs with no server. */

static size_t mp_encode_room(uint8_t *out, size_t cap, uint32_t revision,
                             int seats_taken, uint32_t our_id) {
    TAK_MsgRoomState rs;
    memset(&rs, 0, sizeof rs);
    rs.room_id = 9;
    rs.revision = revision;
    rs.seat_count = TAK_NET_SEATS;
    memcpy(rs.name, "the room", 9);
    memcpy(rs.map_name, "two castles", 12);
    for (int i = 0; i < seats_taken; i++) {
        rs.slot[i].kind = 1;                  /* a human sits here */
        rs.slot[i].connected = 1;
        rs.slot[i].side = (uint8_t)i;
        rs.slot[i].team = (uint8_t)(i + 1);
        rs.slot[i].ping_ms = (uint16_t)(20 + i * 5);
        rs.slot[i].client_id = (uint32_t)(100 + i);
        snprintf(rs.slot[i].name, sizeof rs.slot[i].name, "player %d", i + 1);
    }
    if (our_id) rs.slot[1].client_id = our_id;
    return TAK_Msg_RoomStateEncode(&rs, out, cap);
}

/* The text a row is showing, by widget name and row. NULL when the
 * screen does not have that row. */
static const char *mp_row_text(GUIRuntime *rt, const char *widget, int row) {
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (!w || tak_stricmp(w->name, widget) != 0) continue;
        if (w->rect.x >= 400 || w->rect.y < 58) continue;
        if ((w->rect.y - 58) / 22 != row) continue;
        return w->display_text;
    }
    return NULL;
}

/* The loading screen loads a world, it does not make one, so the room
 * has to build one before it hands over. Everything it builds from
 * comes off the wire: a value a machine picks for itself is a desync
 * waiting for the first tick. */
TEST(mp_room_builds_the_world_the_server_described) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 606);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1000);
    n = mp_encode_room(msg, sizeof msg, 1, 2, 606);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1100);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    /* The host launches while this player is in Options, with a change
     * made there and not kept. */
    ASSERT_EQ_INT(1, Multiplayer_HandleClick("Options", -1));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(1, Multiplayer_OptionsOpen());
    int bars = Settings_GetInt("DisplayDamageBars", 0) != 0;
    ASSERT_EQ_INT(1, Options_ClickWidget("Visual"));
    ASSERT_EQ_INT(1, Options_ClickWidget("ShowDamage"));
    ASSERT_EQ_INT(!bars, Settings_GetInt("DisplayDamageBars", 0) != 0);

    /* A match on a real map, with two seats the server has already
     * decided everything about. */
    TAK_MsgStartGame sg;
    memset(&sg, 0, sizeof sg);
    sg.match_id = 4;
    sg.seed = 987654321u;
    sg.your_seat = 1;
    sg.turn_ticks = 3;
    memcpy(sg.map_name, "two castles", 12);
    sg.unit_cap = 700;
    sg.options = TAK_ROOMOPT_LINE_OF_SIGHT | TAK_ROOMOPT_POWER_CODES;
    /* A joiner's own kept options are not the room's. */
    BattleConfig mine;
    BattleConfig_SetDefaults(&mine);
    mine.crusades_balance = 1;
    mine.map_revealed = 1;
    mine.units_per_side = 300;
    BattleSetup_SaveGameOptions(&mine, TAK_GAMEOPTS_NETGAME, 0);
    sg.slot[0].kind = TAK_NSLOT_HUMAN;
    sg.slot[0].side = TAK_SIDE_VERUNA;
    sg.slot[0].team = 2;
    sg.slot[0].colour = 4;
    sg.slot[1].kind = TAK_NSLOT_COMPUTER;
    sg.slot[1].side = TAK_SIDE_ZHON;
    sg.slot[1].team = 3;
    sg.slot[1].colour = 7;
    sg.slot[1].start_pos = 2;
    n = TAK_Msg_StartGameEncode(&sg, msg, sizeof msg);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1200));

    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING,
                  Multiplayer_Tick(&platform, 1.0f / 60.0f));

    const GameWorld *w = World_Get();
    if (!w) printf("(it went to the loading screen with no world) ");
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_STR("two castles", w->map_name);
    ASSERT_EQ_INT(987654321, (int)w->cfg.seed);
    ASSERT_EQ_INT(700, w->cfg.units_per_side);
    ASSERT_EQ_INT(1, w->cfg.line_of_sight);
    ASSERT_EQ_INT(1, w->cfg.power_codes);
    ASSERT_EQ_INT(0, w->cfg.map_revealed);
    ASSERT_EQ_INT(0, w->cfg.monarch_expendable);
    BattleConfig_SetDefaults(&mine);
    BattleSetup_SaveGameOptions(&mine, TAK_GAMEOPTS_NETGAME, 0);
    ASSERT_EQ_INT(0, w->cfg.crusades_balance);
    ASSERT_EQ_INT(TAK_SLOT_HUMAN, (int)w->cfg.players[0].kind);
    ASSERT_EQ_INT(TAK_SIDE_VERUNA, w->cfg.players[0].side);
    ASSERT_EQ_INT(2, w->cfg.players[0].team);
    ASSERT_EQ_INT(4, w->cfg.players[0].color);
    ASSERT_EQ_INT(TAK_SLOT_AI, (int)w->cfg.players[1].kind);
    ASSERT_EQ_INT(TAK_SIDE_ZHON, w->cfg.players[1].side);
    ASSERT_EQ_INT(3, w->cfg.players[1].team);
    ASSERT_EQ_INT(7, w->cfg.players[1].color);
    ASSERT_EQ_INT(0, w->cfg.players[0].start_pos);
    ASSERT_EQ_INT(2, w->cfg.players[1].start_pos);
    /* Seats nobody took are closed, not a third army. */
    ASSERT_EQ_INT(TAK_SLOT_CLOSED, (int)w->cfg.players[2].kind);
    /* And this machine plays the seat the server gave it. Seats count
     * from zero on the wire and players from one in the simulation, so
     * seat 1 is player 2. Getting this wrong gives every client the
     * first seat's sidebar and fog, and one army nobody drives. */
    if (Units_LocalPlayer() != 2)
        printf("(it is playing player %d) ", Units_LocalPlayer());
    ASSERT_EQ_INT(2, Units_LocalPlayer());
    /* Its models come from the archives alone, and the next skirmish
     * reads the game folder's again. */
    ASSERT_EQ_INT(0, Obj3D_GameFolderModels());
    World_End(&platform);
    BattleConfig_SetDefaults(&mine);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &mine, "two castles", "aramon"));
    ASSERT_EQ_INT(1, Obj3D_GameFolderModels());

    World_End(&platform);
    Multiplayer_Shutdown();
    /* Leaving the room put Options away as Cancel would. */
    ASSERT_EQ_INT(0, Multiplayer_OptionsOpen());
    ASSERT_EQ_INT(0, Options_ClickWidget("Ok"));
    ASSERT_EQ_INT(bars, Settings_GetInt("DisplayDamageBars", 0) != 0);
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A loading screen with no world cannot load one and cannot wait for
 * one. It used to hold the bar at ten per cent for ever with nothing
 * on screen to say why, which is the worst way to fail. */
TEST(loading_with_no_world_goes_back_rather_than_holding_the_bar) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    NetSession_Disconnect();
    World_End(&platform);
    ASSERT_NULL(World_Get());
    ASSERT_EQ_INT(0, Loading_Init(&platform));

    int next = GAMESTATE_GAME_LOADING;
    int frames = 0;
    for (; frames < 600 && next == GAMESTATE_GAME_LOADING; frames++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    if (next == GAMESTATE_GAME_LOADING)
        printf("(it held the bar for %d frames) ", frames);
    ASSERT_EQ_INT(GAMESTATE_MENU, next);

    Loading_Shutdown();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Only your own row is yours to change, which is the server's rule as
 * well as the screen's. A press on someone else's row sends nothing. */
/* Defined with the other lookups further down. Named here because
 * the room cases above them use it, and clang and gcc refuse an
 * implicit declaration that MSVC lets through. */
static int widget_index_named(GUIRuntime *rt, const char *name);

/* A room where we are the host, in seat 0, with the rules and the cap
 * the server would carry. mp_encode_room above seats us second. */
static size_t mp_encode_room_hosted(uint8_t *out, size_t cap, uint32_t revision,
                                    uint32_t our_id, uint32_t options,
                                    uint16_t unit_cap, int ready0) {
    TAK_MsgRoomState rs;
    memset(&rs, 0, sizeof rs);
    rs.room_id = 9;
    rs.revision = revision;
    rs.seat_count = TAK_NET_SEATS;
    rs.host_client_id = our_id;
    rs.options = options;
    rs.unit_cap = unit_cap;
    memcpy(rs.name, "the room", 9);
    memcpy(rs.map_name, "two castles", 12);
    for (int i = 0; i < 2; i++) {
        rs.slot[i].kind = 1;
        rs.slot[i].connected = 1;
        rs.slot[i].side = (uint8_t)i;
        rs.slot[i].team = (uint8_t)(i + 1);
        rs.slot[i].colour = (uint8_t)(i * 3);
        rs.slot[i].client_id = (uint32_t)(100 + i);
        snprintf(rs.slot[i].name, sizeof rs.slot[i].name, "player %d", i + 1);
    }
    rs.slot[0].client_id = our_id;
    rs.slot[0].ready = (uint8_t)ready0;
    return TAK_Msg_RoomStateEncode(&rs, out, cap);
}

/* The index of the widget called `name` on row `row` of the table. */
static int mp_row_widget(const char *name, int row) {
    GUIRuntime *rt = Multiplayer_Runtime();
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (!w || tak_stricmp(w->name, name) != 0) continue;
        if (w->rect.x >= 400 || w->rect.y < 58) continue;
        if ((w->rect.y - 58) / 22 == row) return i;
    }
    return -1;
}

static const char *mp_help_text(void) {
    GUIRuntime *rt = Multiplayer_Runtime();
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (w && tak_stricmp(w->name, "HelpText") == 0) return w->display_text;
    }
    return "";
}

/* One room edit off the queue, or -1 when nothing went out. */
static int mp_take_edit(TAK_NetClient *c, TAK_MsgRoomEdit *e) {
    uint8_t out[TAK_NET_FRAME_MAX];
    size_t sent = TAK_NetClient_TakeMessage(c, out, sizeof out);
    if (!sent) return -1;
    TAK_NetFrame f;
    if (TAK_Net_Split(out, sent, &f) != 0 || f.type != TAK_MSG_ROOM_EDIT) return -1;
    return TAK_Msg_RoomEditDecode(e, f.payload, f.payload_len);
}

static void mp_drain(TAK_NetClient *c) {
    uint8_t out[TAK_NET_FRAME_MAX];
    while (TAK_NetClient_TakeMessage(c, out, sizeof out) > 0) { }
}

/* The room is a view of the server's snapshot: the rows, our seat, a
 * later snapshot, presses a guest may and may not make, and saying
 * whether we have the room's map. */
TEST(mp_room_shows_the_players_the_server_says_are_in_it) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));

    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    ASSERT_NOT_NULL(c);
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 555);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1000));

    /* Three seats taken, and the second one is ours. */
    n = mp_encode_room(msg, sizeof msg, 1, 3, 555);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER,
                  Multiplayer_Tick(&platform, 1.0f / 60.0f));

    GUIRuntime *rt = Multiplayer_Runtime();
    ASSERT_NOT_NULL(rt);
    ASSERT_EQ_STR("player 1", mp_row_text(rt, "PlayerName", 0));
    ASSERT_EQ_STR("player 3", mp_row_text(rt, "PlayerName", 2));
    /* A seat nobody holds reads Empty, not a stale name. */
    const char *empty = mp_row_text(rt, "PlayerName", 5);
    ASSERT_NOT_NULL(empty);
    ASSERT(tak_stricmp(empty, "player 1") != 0);
    /* And the seat the server gave us is the one the client found. */
    ASSERT_EQ_INT(1, (int)c->seat);
    ASSERT_EQ_INT(0, save_and_check_canvas("test_ui_mp_room_filled.bmp"));

    /* A press on someone else's row sends nothing, on our own row one
     * room edit stamped with our seat, which the server insists on. */
    uint8_t out[TAK_NET_FRAME_MAX];
    mp_drain(c);
    int ours = -1, theirs = -1;
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (!w || tak_stricmp(w->name, "PlayerSide") != 0) continue;
        if (w->rect.x >= 400 || w->rect.y < 58) continue;
        int row = (w->rect.y - 58) / 22;
        if (row == 1) ours = i;
        if (row == 2) theirs = i;
    }
    ASSERT(ours >= 0 && theirs >= 0);
    (void)Multiplayer_HandleClick("PlayerSide", theirs);
    ASSERT_EQ_INT(0, (int)TAK_NetClient_TakeMessage(c, out, sizeof out));
    (void)Multiplayer_HandleClick("PlayerSide", ours);
    size_t sent = TAK_NetClient_TakeMessage(c, out, sizeof out);
    ASSERT(sent > 0);
    TAK_NetFrame f;
    ASSERT_EQ_INT(0, TAK_Net_Split(out, sent, &f));
    ASSERT_EQ_INT(TAK_MSG_ROOM_EDIT, f.type);
    TAK_MsgRoomEdit got;
    ASSERT_EQ_INT(0, TAK_Msg_RoomEditDecode(&got, f.payload, f.payload_len));
    ASSERT_EQ_INT(TAK_EDIT_SIDE, (int)got.field);
    ASSERT_EQ_INT(1, (int)got.seat);

    /* A guest cannot change the rules, and the help strip says why. */
    mp_drain(c);
    (void)Multiplayer_HandleClick("LineOfSight", widget_index_named(rt, "LineOfSight"));
    TAK_MsgRoomEdit e;
    ASSERT_EQ_INT(-1, mp_take_edit(c, &e));
    ASSERT(mp_help_text()[0] != '\0');

    /* Someone joined. The room did not decide that, the server did. */
    n = mp_encode_room(msg, sizeof msg, 2, 4, 555);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1200);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_STR("player 4", mp_row_text(rt, "PlayerName", 3));

    /* The host cannot start until every human has said it has the map,
     * and saying nothing reads as no. A room on a real map, us second. */
    TAK_MsgRoomState rs;
    memset(&rs, 0, sizeof rs);
    rs.room_id = 5;
    rs.revision = 1;
    rs.seat_count = TAK_NET_SEATS;
    memcpy(rs.name, "a game", 7);
    memcpy(rs.map_name, "two castles", 12);
    ASSERT_EQ_INT(0, TAK_MapFingerprint_FromName("two castles",
                                                 rs.map_fingerprint));
    rs.slot[0].kind = 1; rs.slot[0].connected = 1; rs.slot[0].client_id = 40;
    rs.slot[1].kind = 1; rs.slot[1].connected = 1; rs.slot[1].client_id = 555;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1300));
    mp_drain(c);
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER,
                  Multiplayer_Tick(&platform, 1.0f / 60.0f));
    /* One edit went out saying so, stamped with our own seat, with the
     * fingerprint this install computed for that map. */
    int saw_have_map = 0;
    while ((sent = TAK_NetClient_TakeMessage(c, msg, sizeof msg)) > 0) {
        if (TAK_Net_Split(msg, sent, &f) != 0) continue;
        if (f.type != TAK_MSG_ROOM_EDIT) continue;
        if (TAK_Msg_RoomEditDecode(&e, f.payload, f.payload_len) != 0) continue;
        if (e.field != TAK_EDIT_HAVE_MAP) continue;
        saw_have_map++;
        ASSERT_EQ_INT(1, (int)e.seat);
        ASSERT_EQ_INT(0, memcmp(e.fingerprint, rs.map_fingerprint,
                                TAK_NET_FINGERPRINT_BYTES));
    }
    if (!saw_have_map) printf("(nothing said whether we have the map) ");
    ASSERT_EQ_INT(1, saw_have_map);
    /* Another room on the same map has heard nothing from us yet. */
    rs.room_id = 6;
    rs.revision = 1;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1400));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    int again = 0;
    while ((sent = TAK_NetClient_TakeMessage(c, msg, sizeof msg)) > 0) {
        if (TAK_Net_Split(msg, sent, &f) == 0 && f.type == TAK_MSG_ROOM_EDIT &&
            TAK_Msg_RoomEditDecode(&e, f.payload, f.payload_len) == 0 &&
            e.field == TAK_EDIT_HAVE_MAP &&
            memcmp(e.fingerprint, rs.map_fingerprint, TAK_NET_FINGERPRINT_BYTES) == 0)
            again++;
    }
    ASSERT_EQ_INT(1, again);

    Multiplayer_Shutdown();
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* The host changes a rule and the unit limit and the map, and each is
 * one edit to the server, which owns the room. A guest pressing the
 * same box sends nothing and is told whose it is. */
/* Reported from play: a scrollbar moves by dragging the ball but not
 * by its arrows. The arrows are hit tested against the .gui cell while
 * the art draws at the cell less the frame hotspot, at the art's own
 * size, so the pointer can be on the arrow and inside no widget. Every
 * dialog the port loads that authors a pair is checked here. */
/* Case blind substring for the probe. */
static int probe_has_ci(const char *hay, const char *needle) {
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (tak_strnicmp(hay, needle, n) == 0) return 1;
    return 0;
}

/* Reported from play: Taros fire demons do not attack. Their weapon
 * is type Guided, a class shared by every dragon, every mage and the
 * priests, so this asks the whole class the same question. */
TEST(every_guided_weapon_unit_fires_at_an_enemy_in_range) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "takmission01_mt", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "takmission01_mt", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    /* Nothing else on the map takes part, and its mission's roster
     * would bar most of the class. */
    Units_ApplyMissionRoster(NULL);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    for (int i = 0; i < unit_count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE)
            Units_DebugSetAggro(i, UNIT_AGGRO_PASSIVE);

    int32_t ax = 0, ay = 0;
    for (int i = 0; i < unit_count; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 1) {
            ax = units[i].world_x; ay = units[i].world_y; break;
        }
    }
    ASSERT(ax > 0 || ay > 0);

    int foe_def = Units_FindDefByName("TARARCH");
    ASSERT(foe_def >= 0);
    int tried = 0, silent = 0;
    int ndefs = Units_GetDefCount();
    for (int d = 0; d < ndefs; d++) {
        const UnitDef *ud = Units_GetDef(d);
        if (!ud || ud->num_weapons <= 0) continue;
        if (!probe_has_ci(ud->weapons[0].type, "guided")) continue;
        if (ud->max_velocity <= 0.0f && !ud->can_fly) continue;
        int32_t range = ud->weapons[0].range;
        if (range <= 0) continue;
        int32_t gap = range / 2;
        if (gap < 48) gap = 48;

        /* A troop, since some of these weapons cannot hurt a monarch and a
         * search passes over what the weapon cannot hurt. */
        int shooter = Units_Spawn(d, 1, 0, ax, ay);
        int foe = Units_Spawn(foe_def, 2, 1, ax + 100, ay);
        if (shooter < 0 || foe < 0) {
            if (shooter >= 0) Units_DebugKillHandle(shooter);
            if (foe >= 0) Units_DebugKillHandle(foe);
            continue;
        }
        Units_DebugSetAggro(shooter, UNIT_AGGRO_OFFENSIVE);
        Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
        tried++;

        /* A shot that crosses 70 px at 900 px a second is dead before
         * the next tick, so a live projectile is the wrong thing to
         * look for. The weapon's cooldown is charged only when a shot
         * is taken, so a cooldown that was ever non zero is a launch. */
        int fired = 0;
        for (int t = 0; t < 900 && !fired; t++) {
            Units_TickEngines();
            units = Units_GetActive(&unit_count);
            if (units[shooter].weapon_state[0].cooldown_ticks > 0) fired = 1;
        }
        if (!fired) {
            silent++;
            units = Units_GetActive(&unit_count);
            printf("[%s never fires: target=%d anim=%d flying=%d cd=%d aimthr=%d aimticks=%d range=%d gap=%d] ",
                   ud->unitname, units[shooter].target,
                   (int)units[shooter].anim_state, (int)units[shooter].flying,
                   (int)units[shooter].weapon_state[0].cooldown_ticks,
                   (int)units[shooter].weapon_state[0].aim_thread_slot,
                   (int)units[shooter].weapon_state[0].aim_ticks, range, gap);
        }
        Units_DebugKillHandle(shooter);
        Units_DebugKillHandle(foe);
        for (int t = 0; t < 4; t++) Units_TickEngines();
    }
    printf("[%d guided shooters, %d silent] ", tried, silent);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
    ASSERT(tried > 0);
    ASSERT_EQ_INT(0, silent);
}

TEST(a_click_on_a_scroll_arrow_reaches_the_arrow) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    static const char *files[] = {
        "data/guis/loadgame.gui",     "data/guis/savegame.gui",
        "data/guis/selectgame.gui",   "data/guis/choosemap.gui",
        "data/guis/soundoptions.gui", "data/guis/musicoptions.gui",
        "data/guis/visualoptions.gui", "data/guis/interfaceoptions.gui",
        "data/guis/battlemenusingle.gui", "data/guis/battlemenumulti.gui",
        "data/guis/playerdialogue.gui", "data/guis/viewmap.gui",
    };
    int checked = 0, missed = 0;
    for (size_t f = 0; f < sizeof files / sizeof files[0]; f++) {
        GUIDialog dlg;
        if (GUIDialog_Load(&dlg, files[f]) != 0) continue;
        GUIRuntime *rt = GUIRuntime_Create(&dlg);
        if (!rt) { GUIDialog_Free(&dlg); continue; }
        GUIRuntime_Render(rt);
        for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
            const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
            if (!w) continue;
            if (tak_stricmp(w->name, "incbutton") != 0 &&
                tak_stricmp(w->name, "decbutton") != 0) continue;
            SDL_Rect d;
            if (GUIRuntime_WidgetDrawRect(rt, i, &d) != 0) continue;
            if (d.w <= 0 || d.h <= 0) continue;
            int cx = d.x + d.w / 2;
            int cy = d.y + d.h / 2;
            char name[64];
            int idx = -1;
            (void)GUIRuntime_UpdateEx(rt, cx, cy, 1, name, sizeof name, &idx);
            int got = GUIRuntime_UpdateEx(rt, cx, cy, 0, name, sizeof name, &idx);
            checked++;
            if (!got || idx != i) {
                missed++;
                printf("[%s %s click (%d,%d) reached %s] ",
                       files[f], w->name, cx, cy, got ? name : "nothing");
            }
        }
        GUIRuntime_Destroy(rt);
        GUIDialog_Free(&dlg);
    }
    printf("[%d arrows, %d unreachable] ", checked, missed);

    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
    ASSERT(checked > 0);
    ASSERT_EQ_INT(0, missed);
}


/* The room edits the start clicks send, taken off the client's queue. */
static int mp_take_edits(TAK_NetClient *c, TAK_MsgRoomEdit *out, int cap) {
    uint8_t frame[TAK_NET_FRAME_MAX];
    size_t n;
    int k = 0;
    while ((n = TAK_NetClient_TakeMessage(c, frame, sizeof frame)) > 0) {
        TAK_NetFrame f;
        if (TAK_Net_Split(frame, n, &f) != 0 || f.type != TAK_MSG_ROOM_EDIT) continue;
        if (k < cap && TAK_Msg_RoomEditDecode(&out[k], f.payload, f.payload_len) == 0) k++;
    }
    return k;
}

static void mp_click_start(int start) {
    int x = -1, y = -1;
    (void)Multiplayer_StartPoint(start, &x, &y);
    Multiplayer_StartPointer(x, y, 1);
    Multiplayer_StartPointer(x, y, 0);
}

/* A hosted room with seat 1 in the given kind, held by client 101 when
 * it is a human. host_id names the host, ours or another's. */
static size_t mp_encode_room_seat1(uint8_t *out, size_t cap, uint32_t revision,
                                   uint32_t our_id, uint32_t host_id, int kind1) {
    TAK_MsgRoomState rs;
    memset(&rs, 0, sizeof rs);
    rs.room_id = 9;
    rs.revision = revision;
    rs.seat_count = TAK_NET_SEATS;
    rs.host_client_id = host_id;
    rs.unit_cap = 500;
    memcpy(rs.name, "the room", 9);
    memcpy(rs.map_name, "two castles", 12);
    rs.slot[0].kind = TAK_NSLOT_HUMAN;
    rs.slot[0].connected = 1;
    rs.slot[0].client_id = our_id;
    rs.slot[0].team = 1;
    snprintf(rs.slot[0].name, sizeof rs.slot[0].name, "player 1");
    rs.slot[1].kind = (uint8_t)kind1;
    rs.slot[1].colour = 3;
    rs.slot[1].team = 2;
    if (kind1 == TAK_NSLOT_HUMAN) {
        rs.slot[1].connected = 1;
        rs.slot[1].client_id = 101;
        snprintf(rs.slot[1].name, sizeof rs.slot[1].name, "player 2");
    } else if (kind1 == TAK_NSLOT_COMPUTER) {
        rs.slot[1].connected = 1;
        rs.slot[1].ready = 1;
        snprintf(rs.slot[1].name, sizeof rs.slot[1].name, "Computer");
    }
    return TAK_Msg_RoomStateEncode(&rs, out, cap);
}

static const char *mp_seat_text(const char *name, int row) {
    int i = mp_row_widget(name, row);
    const GUIWidget *w = i >= 0 ? GUIRuntime_WidgetAt(Multiplayer_Runtime(), i) : NULL;
    return w ? w->display_text : "";
}

/* The host clicks a slot's name to cycle it: open, computer, closed,
 * open, and a human out of it (legacy:136190-136218). */
TEST(mp_room_host_cycles_a_slot_by_its_name) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 702);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1000);
    TAK_MsgRoomEdit e;
    uint32_t rev = 1;

    #define MP_SEAT1(kind, host) do { \
        n = mp_encode_room_seat1(msg, sizeof msg, rev++, 702, (host), (kind)); \
        (void)TAK_NetClient_OnMessage(c, msg, n, 1000 + rev); \
        (void)Multiplayer_Tick(&platform, 1.0f / 60.0f); \
        mp_drain(c); \
    } while (0)

    MP_SEAT1(TAK_NSLOT_EMPTY, 702);
    ASSERT_EQ_STR("Empty", mp_seat_text("PlayerName", 1));
    (void)Multiplayer_HandleClick("PlayerName", mp_row_widget("PlayerName", 1));
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_ADD_COMPUTER, (int)e.field);
    ASSERT_EQ_INT(1, (int)e.seat);

    MP_SEAT1(TAK_NSLOT_COMPUTER, 702);
    ASSERT_EQ_STR("Computer", mp_seat_text("PlayerName", 1));
    (void)Multiplayer_HandleClick("PlayerName", mp_row_widget("PlayerName", 1));
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_REMOVE_COMPUTER, (int)e.field);
    ASSERT_EQ_INT(1, (int)e.seat);
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_BLOCK_SLOT, (int)e.field);
    ASSERT_EQ_INT(1, (int)e.seat);

    /* The host sets a computer seat's team, side and colour, which the
     * original left to the machine hosting it (legacy:135290-135293). */
    (void)Multiplayer_HandleClick("PlayerTeam", mp_row_widget("PlayerTeam", 1));
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_TEAM, (int)e.field);
    ASSERT_EQ_INT(1, (int)e.seat);
    ASSERT_EQ_INT(3, (int)e.value);
    (void)Multiplayer_HandleClick("PlayerSide", mp_row_widget("PlayerSide", 1));
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_SIDE, (int)e.field);
    ASSERT_EQ_INT(1, (int)e.seat);
    (void)Multiplayer_HandleClick("PlayerColor", mp_row_widget("PlayerColor", 1));
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_COLOUR, (int)e.field);
    ASSERT_EQ_INT(1, (int)e.seat);
    ASSERT_EQ_INT(4, (int)e.value);
    /* A guest may not, and nobody sets another human's row. */
    MP_SEAT1(TAK_NSLOT_COMPUTER, 101);
    (void)Multiplayer_HandleClick("PlayerTeam", mp_row_widget("PlayerTeam", 1));
    ASSERT_EQ_INT(-1, mp_take_edit(c, &e));
    ASSERT_EQ_STR("Only the host changes a computer player.", mp_help_text());
    MP_SEAT1(TAK_NSLOT_HUMAN, 702);
    (void)Multiplayer_HandleClick("PlayerTeam", mp_row_widget("PlayerTeam", 1));
    ASSERT_EQ_INT(-1, mp_take_edit(c, &e));

    MP_SEAT1(TAK_NSLOT_BLOCKED, 702);
    ASSERT_EQ_STR("Closed", mp_seat_text("PlayerName", 1));
    (void)Multiplayer_HandleClick("PlayerName", mp_row_widget("PlayerName", 1));
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_UNBLOCK_SLOT, (int)e.field);
    ASSERT_EQ_INT(1, (int)e.seat);

    MP_SEAT1(TAK_NSLOT_HUMAN, 702);
    ASSERT_EQ_STR("player 2", mp_seat_text("PlayerName", 1));
    (void)Multiplayer_HandleClick("PlayerName", mp_row_widget("PlayerName", 1));
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_KICK, (int)e.field);
    ASSERT_EQ_INT(1, (int)e.seat);

    /* Not the host's own row, and not for anyone but the host. */
    (void)Multiplayer_HandleClick("PlayerName", mp_row_widget("PlayerName", 0));
    ASSERT_EQ_INT(-1, mp_take_edit(c, &e));
    MP_SEAT1(TAK_NSLOT_EMPTY, 101);
    (void)Multiplayer_HandleClick("PlayerName", mp_row_widget("PlayerName", 1));
    ASSERT_EQ_INT(-1, mp_take_edit(c, &e));
    #undef MP_SEAT1

    Multiplayer_Shutdown();
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* The game options stay as the player last left them, as the original
 * keeps them under its own names, one set for a skirmish and one for a
 * game the player hosts (legacy:131635-131657, legacy:136553-136560):
 * the next skirmish starts with them, a hosted room with the hosted set,
 * and a host's change in the room is kept too. */
static void go_put(const char *section, const char *name, int v) {
    char k[96];
    snprintf(k, sizeof k, "%s.%s", section, name);
    Settings_SetInt(k, v);
}

static int go_get(const char *section, const char *name) {
    char k[96];
    snprintf(k, sizeof k, "%s.%s", section, name);
    return Settings_GetInt(k, -1);
}

TEST(the_game_options_are_kept_for_the_next_battle) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
#ifdef _WIN32
    _mkdir("gameoptions_scratch");
#else
    mkdir("gameoptions_scratch", 0755);
#endif
    Settings_SetDirectory("gameoptions_scratch");
    remove(Settings_FilePath());
    BattleConfig defaults;
    BattleConfig_SetDefaults(&defaults);
    BattleSetup_SaveGameOptions(&defaults, TAK_GAMEOPTS_SKIRMISH, 1);
    BattleSetup_SaveGameOptions(&defaults, TAK_GAMEOPTS_NETGAME, 0);
    /* What a last skirmish left: 700 units, Zhon against Veruna. */
    go_put(TAK_GAMEOPTS_SKIRMISH, "FavoriteUnitsPerPlayer", 700);
    go_put(TAK_GAMEOPTS_SKIRMISH, "Side", TAK_SIDE_ZHON);
    go_put(TAK_GAMEOPTS_SKIRMISH, "EnemySide", TAK_SIDE_VERUNA);

    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));
    BattleConfig first = *BattleSetup_Config();
    static const char *boxes[] = { "LineOfSight", "Mapping", "MonarchDeath",
                                   "StartLocations", "CheatCodes", "CrusadesBalance" };
    for (int i = 0; i < 6; i++) BattleSetup_Press(boxes[i]);
    BattleSetup_Shutdown();
    /* A fresh start, from the file rather than from memory. */
    static const char *keys[] = { "LosOn", "MappingOn", "MonarchDeath",
                                  "RandomStartLocations", "AllowCheating",
                                  "CrusadesBalance", "FavoriteUnitsPerPlayer",
                                  "Side", "EnemySide" };
    for (int i = 0; i < 9; i++) go_put(TAK_GAMEOPTS_SKIRMISH, keys[i], -1);
    ASSERT_EQ_INT(0, Settings_Load());
    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));
    BattleConfig next = *BattleSetup_Config();
    /* The Remastered Battlefield row is ours (D-036), one row under the
     * original's last rule, and it sets the rule. Iron Plague only. */
    int ip = install_has_iron_plague_files();
    GUIRuntime *rt = BattleSetup_Runtime();
    int box = widget_index_named(rt, "Remastered");
    int crus = widget_index_named(rt, "CrusadesBalance");
    int cap = widget_index_named(rt, "RemasteredText");
    SDL_Rect rb = { 0 }, rc = { 0 };
    if (box >= 0) rb = GUIRuntime_WidgetAt(rt, box)->rect;
    if (crus >= 0) rc = GUIRuntime_WidgetAt(rt, crus)->rect;
    int remastered_before = BattleSetup_Config()->remastered;
    BattleSetup_Press("Remastered");
    int remastered_after = BattleSetup_Config()->remastered;
    (void)BattleSetup_Tick(&platform, 1.0f / 60.0f);
    (void)save_and_check_canvas("test_render_remastered_skirmish.bmp");
    BattleSetup_Shutdown();
    int saved_los = go_get(TAK_GAMEOPTS_SKIRMISH, "LosOn");
    int saved_mapping = go_get(TAK_GAMEOPTS_SKIRMISH, "MappingOn");
    int saved_death = go_get(TAK_GAMEOPTS_SKIRMISH, "MonarchDeath");

    /* The hosted set is its own: the skirmish's choices are not in it. */
    go_put(TAK_GAMEOPTS_NETGAME, "MappingOn", 0);
    go_put(TAK_GAMEOPTS_NETGAME, "FavoriteUnitsPerPlayer", 900);
    ASSERT_EQ_INT(0, SelectGame_Init(&platform));
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 707);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1000);
    (void)SelectGame_Tick(&platform, 1.0f / 60.0f);
    while (TAK_NetClient_TakeMessage(c, msg, sizeof msg) > 0) { }
    SelectGame_HandleClick("HostGame");
    TAK_MsgCreateRoom cr;
    memset(&cr, 0, sizeof cr);
    TAK_NetFrame f;
    n = TAK_NetClient_TakeMessage(c, msg, sizeof msg);
    int hosted = n > 0 && TAK_Net_Split(msg, n, &f) == 0 &&
                 f.type == TAK_MSG_CREATE_ROOM &&
                 TAK_Msg_CreateRoomDecode(&cr, f.payload, f.payload_len) == 0;
    /* The rules the player last hosted under, which the room names. */
    BattleConfig rules;
    BattleConfig_SetDefaults(&rules);
    BattleSetup_LoadGameOptions(&rules, TAK_GAMEOPTS_NETGAME, 0);
    SelectGame_Shutdown();

    /* The host turns Use Crusades Units off and the limit up. */
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));
    n = mp_encode_room_hosted(msg, sizeof msg, 1, 707,
                              TAK_ROOMOPT_LINE_OF_SIGHT | TAK_ROOMOPT_CRUSADES_BALANCE,
                              500, 0);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1100);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    mp_drain(c);
    (void)Multiplayer_HandleClick("Crusades", widget_index_named(Multiplayer_Runtime(), "Crusades"));
    TAK_MsgRoomEdit e;
    memset(&e, 0, sizeof e);
    int took = mp_take_edit(c, &e);
    GUIRuntime *mrt = Multiplayer_Runtime();
    for (int i = 0; i < GUIRuntime_NumWidgets(mrt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(mrt, i);
        if (w && tak_stricmp(w->name, "incbutton") == 0 && w->rect.y < 240) {
            (void)Multiplayer_HandleClick("incbutton", i);
            break;
        }
    }
    /* The server takes both and says so. */
    n = mp_encode_room_hosted(msg, sizeof msg, 2, 707, TAK_ROOMOPT_LINE_OF_SIGHT,
                              500 + TAK_UNITS_PER_SIDE_STEP, 0);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1200);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    (void)save_and_check_canvas("test_render_remastered_room.bmp");
    /* The room's Remastered box sends the rule as an option bit. */
    mp_drain(c);
    int mbox = widget_index_named(mrt, "Remastered");
    TAK_MsgRoomEdit re;
    memset(&re, 0, sizeof re);
    int took_remastered = -1;
    if (mbox >= 0) {
        (void)Multiplayer_HandleClick("Remastered", mbox);
        took_remastered = mp_take_edit(c, &re);
    }
    Multiplayer_Shutdown();
    NetSession_Disconnect();
    go_put(TAK_GAMEOPTS_NETGAME, "CrusadesBalance", 1);
    ASSERT_EQ_INT(0, Settings_Load());
    int kept_crusades = go_get(TAK_GAMEOPTS_NETGAME, "CrusadesBalance");
    int kept_units = go_get(TAK_GAMEOPTS_NETGAME, "FavoriteUnitsPerPlayer");
    int kept_skirmish = go_get(TAK_GAMEOPTS_SKIRMISH, "CrusadesBalance");

    BattleSetup_SaveGameOptions(&defaults, TAK_GAMEOPTS_SKIRMISH, 1);
    BattleSetup_SaveGameOptions(&defaults, TAK_GAMEOPTS_NETGAME, 0);
    Settings_SetDirectory(NULL);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();

    printf("(first: los %d revealed %d expendable %d random %d codes %d crusades %d, "
           "%d units, sides %d %d. next: los %d revealed %d expendable %d random %d codes %d "
           "crusades %d. hosted room options 0x%x cap %d. kept %d crusades, %d units) ",
           first.line_of_sight, first.map_revealed, first.monarch_expendable,
           first.random_start_locations, first.power_codes, first.crusades_balance,
           first.units_per_side, first.players[0].side, first.players[1].side,
           next.line_of_sight, next.map_revealed, next.monarch_expendable,
           next.random_start_locations, next.power_codes, next.crusades_balance,
           (unsigned)cr.options, (int)cr.unit_cap, kept_crusades, kept_units);
    ASSERT_EQ_INT(defaults.line_of_sight, first.line_of_sight);
    ASSERT_EQ_INT(0, first.crusades_balance);
    ASSERT_EQ_INT(700, first.units_per_side);
    ASSERT_EQ_INT(TAK_SIDE_ZHON, first.players[0].side);
    ASSERT_EQ_INT(TAK_SIDE_VERUNA, first.players[1].side);
    ASSERT_EQ_INT(!first.line_of_sight, next.line_of_sight);
    ASSERT_EQ_INT(!first.map_revealed, next.map_revealed);
    ASSERT_EQ_INT(!first.monarch_expendable, next.monarch_expendable);
    ASSERT_EQ_INT(!first.random_start_locations, next.random_start_locations);
    ASSERT_EQ_INT(!first.power_codes, next.power_codes);
    ASSERT_EQ_INT(1, next.crusades_balance);
    ASSERT_EQ_INT(700, next.units_per_side);
    ASSERT_EQ_INT(TAK_SIDE_ZHON, next.players[0].side);
    ASSERT_EQ_INT(TAK_SIDE_VERUNA, next.players[1].side);
    /* The original's names hold the original's sense. */
    ASSERT_EQ_INT(next.line_of_sight, saved_los);
    ASSERT_EQ_INT(!next.map_revealed, saved_mapping);
    ASSERT_EQ_INT(!next.monarch_expendable, saved_death);
    ASSERT_EQ_INT(1, hosted);
    ASSERT_EQ_INT((int)(defaults.line_of_sight ? TAK_ROOMOPT_LINE_OF_SIGHT : 0u) |
                  (int)TAK_ROOMOPT_MAP_REVEALED | (int)TAK_ROOMOPT_MAP_SCRIPT,
                  (int)cr.options);
    ASSERT_EQ_INT(900, (int)cr.unit_cap);
    ASSERT_EQ_INT(0, took);
    ASSERT_EQ_INT((int)TAK_ROOMOPT_LINE_OF_SIGHT, (int)e.value);
    ASSERT_EQ_INT(0, kept_crusades);
    ASSERT_EQ_INT(500 + TAK_UNITS_PER_SIDE_STEP, kept_units);
    ASSERT_EQ_INT(1, kept_skirmish);
    /* A room with no map can never be started, so hosting chooses one,
     * with its fingerprint since two installs can hold different maps
     * under one name. */
    ASSERT(cr.map_name[0] != '\0');
    int any = 0;
    for (int i = 0; i < TAK_NET_FINGERPRINT_BYTES; i++)
        if (cr.map_fingerprint[i]) any = 1;
    if (!any) printf("(the room carries no fingerprint) ");
    ASSERT_EQ_INT(1, any);
    /* Sending no rules reads as every rule off, a different battle. */
    ASSERT_EQ_INT(rules.units_per_side, (int)cr.unit_cap);
    ASSERT_EQ_INT(rules.line_of_sight, (cr.options & TAK_ROOMOPT_LINE_OF_SIGHT) != 0);
    ASSERT_EQ_INT(rules.map_revealed, (cr.options & TAK_ROOMOPT_MAP_REVEALED) != 0);
    ASSERT_EQ_INT(rules.monarch_expendable, (cr.options & TAK_ROOMOPT_MONARCH_EXPEND) != 0);
    ASSERT_EQ_INT(rules.random_start_locations, (cr.options & TAK_ROOMOPT_RANDOM_STARTS) != 0);
    ASSERT_EQ_INT(rules.power_codes, (cr.options & TAK_ROOMOPT_POWER_CODES) != 0);
    ASSERT_EQ_INT(rules.slow_game, (cr.options & TAK_ROOMOPT_SLOW_GAME) != 0);
    ASSERT_EQ_INT(rules.crusades_balance, (cr.options & TAK_ROOMOPT_CRUSADES_BALANCE) != 0);
    /* A dropped player's seat waits a minute by default. */
    ASSERT_EQ_INT(60, (int)cr.timeout_secs);
    if (!ip) {
        SKIP_MARK("install has no Iron Plague, so no Remastered row");
        return;
    }
    ASSERT(box >= 0 && crus >= 0 && cap >= 0);
    ASSERT_EQ_INT(rc.x, rb.x);
    /* The panel has the Units row under Crusades, so the rows close up. */
    ASSERT(rb.y > rc.y + 13 && rb.y + 13 < 193);
    ASSERT_EQ_INT(0, remastered_before);
    ASSERT_EQ_INT(1, remastered_after);
    ASSERT(mbox >= 0);
    ASSERT_EQ_INT(0, took_remastered);
    ASSERT_EQ_INT(TAK_EDIT_OPTIONS, (int)re.field);
    ASSERT_EQ_INT((int)(TAK_ROOMOPT_LINE_OF_SIGHT | TAK_ROOMOPT_REMASTERED), (int)re.value);
}

/* The host's room: the boxes draw the room's rules and send edits, the
 * starts are claimed on the map dialog's picture, the chooser scrolls by
 * its bar and keys, the Go box follows the snapshot, and a refusal lands
 * on the help strip. */
TEST(mp_room_host_sets_the_rules_the_cap_and_the_map) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 702);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1000);
    n = mp_encode_room_hosted(msg, sizeof msg, 1, 702,
                              TAK_ROOMOPT_LINE_OF_SIGHT, 500, 0);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1100);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    mp_drain(c);

    /* The boxes draw the room's rules: line of sight on, the rest off.
     * The Go box too, 3 the empty box and 4 the ticked one. */
    GUIRuntime *rt = Multiplayer_Runtime();
    ASSERT_EQ_INT(4, GUIRuntime_FrameOverrideAt(rt, widget_index_named(rt, "LineOfSight")));
    ASSERT_EQ_INT(3, GUIRuntime_FrameOverrideAt(rt, widget_index_named(rt, "Mapping")));
    int box = mp_row_widget("PlayerReady", 0);
    ASSERT(box >= 0);
    ASSERT_EQ_INT(3, GUIRuntime_FrameOverrideAt(rt, box));

    /* A rule box: the bit flips in one edit. */
    TAK_MsgRoomEdit e;
    (void)Multiplayer_HandleClick("Mapping", widget_index_named(rt, "Mapping"));
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_OPTIONS, (int)e.field);
    ASSERT_EQ_INT((int)(TAK_ROOMOPT_LINE_OF_SIGHT | TAK_ROOMOPT_MAP_REVEALED), (int)e.value);

    /* The unit limit, one step up. */
    int inc = -1;
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (w && tak_stricmp(w->name, "incbutton") == 0 && w->rect.y < 240) inc = i;
    }
    ASSERT(inc >= 0);
    (void)Multiplayer_HandleClick("incbutton", inc);
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_UNIT_CAP, (int)e.field);
    ASSERT_EQ_INT(500 + TAK_UNITS_PER_SIDE_STEP, (int)e.value);

    /* The room screen has no picture of its own, as the original's has
     * none, so the starts are claimed on the map dialog's picture. */
    ASSERT_EQ_INT(0, Multiplayer_StartCount());
    Multiplayer_OpenMapChooser(1);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    ASSERT(Multiplayer_StartCount() >= 2);
    int x, y;
    ASSERT_EQ_INT(0, Multiplayer_StartPoint(1, &x, &y));
    /* On the dialog's picture, right of its list. */
    ASSERT(x >= 360 && x < 530 && y >= 80 && y < 240);
    TAK_MsgRoomEdit es[4];
    /* Nobody has claimed a start, so a drag moves the seat the rule
     * deals the first start to: seat 1 stands on start 2. */
    int xa, ya, xb, yb;
    ASSERT_EQ_INT(0, Multiplayer_StartPoint(1, &xa, &ya));
    ASSERT_EQ_INT(0, Multiplayer_StartPoint(0, &xb, &yb));
    Multiplayer_StartPointer(xa, ya, 1);
    Multiplayer_StartPointer(xb, yb, 1);
    Multiplayer_StartPointer(xb, yb, 0);
    ASSERT_EQ_INT(1, mp_take_edits(c, es, 4));
    ASSERT_EQ_INT(TAK_EDIT_MOVE_START, es[0].field);
    ASSERT_EQ_INT(1, es[0].seat);
    ASSERT_EQ_INT(0, (int)es[0].value);
    /* A click on a free start claims it. */
    mp_click_start(1);
    ASSERT_EQ_INT(1, mp_take_edits(c, es, 4));
    ASSERT_EQ_INT(TAK_EDIT_START, es[0].field);
    ASSERT_EQ_INT(0, es[0].seat);
    ASSERT_EQ_INT(1, (int)es[0].value);
    /* The server's answer: we hold start 2, seat 1 holds start 1. */
    TAK_MsgRoomState rs;
    TAK_NetFrame f;
    n = mp_encode_room_hosted(msg, sizeof msg, 2, 702, TAK_ROOMOPT_LINE_OF_SIGHT, 500, 0);
    ASSERT_EQ_INT(0, TAK_Net_Split(msg, n, &f));
    ASSERT_EQ_INT(0, TAK_Msg_RoomStateDecode(&rs, f.payload, f.payload_len));
    rs.slot[0].start_pos = 2;
    rs.slot[1].start_pos = 1;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1200);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    mp_drain(c);
    /* A click on ours gives it back, the host's click on a held one
     * moves us there by swapping, and the host's drag moves the seat
     * that stands on it. */
    mp_click_start(1);
    ASSERT_EQ_INT(1, mp_take_edits(c, es, 4));
    ASSERT_EQ_INT(TAK_EDIT_START, es[0].field);
    ASSERT_EQ_INT(0xffffffffu, es[0].value);
    mp_click_start(0);
    ASSERT_EQ_INT(1, mp_take_edits(c, es, 4));
    ASSERT_EQ_INT(TAK_EDIT_MOVE_START, es[0].field);
    ASSERT_EQ_INT(0, es[0].seat);
    ASSERT_EQ_INT(0, (int)es[0].value);
    int x0, y0, x1, y1;
    ASSERT_EQ_INT(0, Multiplayer_StartPoint(0, &x0, &y0));
    ASSERT_EQ_INT(0, Multiplayer_StartPoint(1, &x1, &y1));
    if (x0 == x1 && y0 == y1) printf("(two starts on one pixel) ");
    Multiplayer_StartPointer(x0, y0, 1);
    Multiplayer_StartPointer(x1, y1, 1);
    Multiplayer_StartPointer(x1, y1, 0);
    ASSERT_EQ_INT(1, mp_take_edits(c, es, 4));
    ASSERT_EQ_INT(TAK_EDIT_MOVE_START, es[0].field);
    ASSERT_EQ_INT(1, es[0].seat);
    ASSERT_EQ_INT(1, (int)es[0].value);
    Multiplayer_CloseMapChooser();

    /* The map: the chooser opens, lists what the install has, and OK
     * sends the name with the fingerprint this install computed. */
    (void)Multiplayer_HandleClick("Map", widget_index_named(rt, "Map"));
    ASSERT_EQ_INT(1, Multiplayer_MapChooserOpen());
    ASSERT(Multiplayer_MapChooserRowCount() > 1);
    Multiplayer_MapChooserSelect(1);
    char picked[96];
    snprintf(picked, sizeof picked, "%s", Multiplayer_MapChooserRowKey(1));
    Multiplayer_MapChooserPress("OK");
    ASSERT_EQ_INT(0, Multiplayer_MapChooserOpen());
    ASSERT_EQ_INT(0, mp_take_edit(c, &e));
    ASSERT_EQ_INT(TAK_EDIT_MAP, (int)e.field);
    ASSERT_EQ_STR(picked, e.text);
    int any = 0;
    for (int i = 0; i < TAK_NET_FINGERPRINT_BYTES; i++) any |= e.fingerprint[i];
    if (!any) printf("(the map went out with no fingerprint) ");
    ASSERT(any);

    /* The chooser's own scrollbar. Reported from play: the bar could not
     * be used, and the first row drew two names on top of each other.
     * The thumb drags, the track pages, the thumb follows the list. */
    (void)Multiplayer_HandleClick("Map", widget_index_named(rt, "Map"));
    ASSERT_EQ_INT(1, Multiplayer_MapChooserOpen());
    int count = Multiplayer_MapChooserRowCount();
    int vis = Multiplayer_MapChooserRowsVisible();
    printf("[%d maps, %d rows showing] ", count, vis);
    ASSERT(count > vis + 2);
    /* The template's label is art, not a row of its own. */
    ASSERT_EQ_INT(1, Multiplayer_MapChooserWidgetHidden("MapName"));
    Multiplayer_MapChooserSelect(0);
    ASSERT_EQ_INT(0, Multiplayer_MapChooserScroll());
    SDL_Rect track, thumb;
    ASSERT_EQ_INT(1, Multiplayer_MapChooserTrackRect(&track));
    ASSERT_EQ_INT(1, Multiplayer_MapChooserThumbRect(&thumb));
    ASSERT(track.h > thumb.h + 20);
    ASSERT_EQ_INT(track.y, thumb.y);
    /* Grab the thumb and drag it past the bottom of the track. */
    int tx = thumb.x + thumb.w / 2, ty = thumb.y + thumb.h / 2;
    Multiplayer_MapChooserPointer(tx, ty, 1);
    Multiplayer_MapChooserPointer(tx, track.y + track.h + 40, 1);
    Multiplayer_MapChooserPointer(tx, track.y + track.h + 40, 0);
    int max_scroll = count - vis;
    ASSERT_EQ_INT(max_scroll, Multiplayer_MapChooserScroll());
    ASSERT_EQ_INT(1, Multiplayer_MapChooserThumbRect(&thumb));
    ASSERT_EQ_INT(track.y + track.h - thumb.h, thumb.y);
    /* A press on the track above the thumb pages up. */
    Multiplayer_MapChooserPointer(tx, track.y + 2, 1);
    Multiplayer_MapChooserPointer(tx, track.y + 2, 0);
    ASSERT_EQ_INT(max_scroll - vis > 0 ? max_scroll - vis : 0,
                  Multiplayer_MapChooserScroll());
    /* Picking the first row brings the list and the thumb back up. */
    Multiplayer_MapChooserSelect(0);
    ASSERT_EQ_INT(0, Multiplayer_MapChooserScroll());
    ASSERT_EQ_INT(1, Multiplayer_MapChooserThumbRect(&thumb));
    ASSERT_EQ_INT(track.y, thumb.y);
    /* The list keys pick a row the way a click does and keep it in view
     * (legacy:319494-319530). */
    uint8_t *const keys[] = { &platform.pressed_down, &platform.pressed_up,
                              &platform.pressed_end, &platform.pressed_home,
                              &platform.pressed_page_down, &platform.pressed_page_up };
    const int want_row[] = { 1, 0, count - 1, 0, vis, 0 };
    const int want_top[] = { 0, 0, count - vis, 0, vis, 0 };
    for (int k = 0; k < 6; k++) {
        *keys[k] = 1;
        ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
        *keys[k] = 0;
        ASSERT_EQ_INT(want_row[k], Multiplayer_MapChooserSelected());
        ASSERT_EQ_INT(want_top[k], Multiplayer_MapChooserScroll());
    }
    Multiplayer_MapChooserSelect(vis - 1);
    platform.pressed_down = 1;
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    platform.pressed_down = 0;
    ASSERT_EQ_INT(vis, Multiplayer_MapChooserSelected());
    ASSERT_EQ_INT(1, Multiplayer_MapChooserScroll());
    /* The search still takes typing, and the keys walk what it shows. */
    snprintf(platform.text_in, sizeof platform.text_in, "%s", "castle");
    platform.text_in_len = 6;
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    platform.text_in_len = 0;
    platform.text_in[0] = '\0';
    int found = Multiplayer_MapChooserRowCount();
    ASSERT(found >= 2 && found < count);
    platform.pressed_home = 1;
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    platform.pressed_home = 0;
    platform.pressed_down = 1;
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    platform.pressed_down = 0;
    ASSERT_EQ_INT(1, Multiplayer_MapChooserSelected());
    /* OK sends the row the keys chose. */
    snprintf(picked, sizeof picked, "%s", Multiplayer_MapChooserRowKey(1));
    mp_drain(c);
    Multiplayer_MapChooserPress("OK");
    TAK_MsgRoomEdit ed[2];
    ASSERT_EQ_INT(1, mp_take_edits(c, ed, 2));
    ASSERT_EQ_INT(TAK_EDIT_MAP, ed[0].field);
    ASSERT_EQ_STR(picked, ed[0].text);
    /* Escape puts the chooser away and stays with it, though it is still
     * down on the room's next frames. The test sets SDL's own key array. */
    (void)Multiplayer_HandleClick("Map", widget_index_named(rt, "Map"));
    ASSERT_EQ_INT(1, Multiplayer_MapChooserOpen());
    Uint8 *held = (Uint8 *)SDL_GetKeyboardState(NULL);
    held[SDL_SCANCODE_ESCAPE] = 1;
    int closing = Multiplayer_Tick(&platform, 1.0f / 60.0f);
    int still_open = Multiplayer_MapChooserOpen();
    int after = Multiplayer_Tick(&platform, 1.0f / 60.0f);
    held[SDL_SCANCODE_ESCAPE] = 0;
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, closing);
    ASSERT_EQ_INT(0, still_open);
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, after);
    Multiplayer_CloseMapChooser();

    /* The Go box draws what the server says. It stayed empty, so nobody
     * could tell a press that landed from one that did not. The team cell
     * follows the snapshot too, the colour cell is painted, not framed. */
    n = mp_encode_room_hosted(msg, sizeof msg, 3, 702, TAK_ROOMOPT_LINE_OF_SIGHT, 500, 1);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1300);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    int frame = GUIRuntime_FrameOverrideAt(Multiplayer_Runtime(), box);
    if (frame != 4) printf("(the ready box draws frame %d) ", frame);
    ASSERT_EQ_INT(4, frame);
    int team = mp_row_widget("PlayerTeam", 1);
    ASSERT(team >= 0);
    ASSERT_EQ_STR("2", GUIRuntime_WidgetAt(Multiplayer_Runtime(), team)->display_text);

    /* A refusal from the server lands on the help strip. It landed
     * nowhere, so Play with a seat not ready did nothing anyone saw. */
    TAK_MsgReject rj;
    memset(&rj, 0, sizeof rj);
    rj.reason = TAK_REJECT_NOT_READY;
    memcpy(rj.text, "Not everyone is ready.", 23);
    n = TAK_Msg_RejectEncode(&rj, msg, sizeof msg);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1400));
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    if (!mp_help_text()[0]) printf("(the strip is empty) ");
    ASSERT_EQ_STR("Not everyone is ready.", mp_help_text());

    Multiplayer_Shutdown();
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Chat: the room opens with its invite, what is typed goes to the room
 * on Enter, and a line from the server lands in the log. */
TEST(mp_room_chat_goes_out_and_comes_in) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    ASSERT_NOT_NULL(c);
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 555);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1000));

    /* The invite comes first in the chat, so asking a friend in is one
     * paste. A desktop on a server of its own gives the code. */
    TAK_MsgRoomState rs;
    memset(&rs, 0, sizeof rs);
    rs.room_id = 9;
    rs.revision = 1;
    rs.seat_count = TAK_NET_SEATS;
    memcpy(rs.code, "K7QX2Z", 7);
    memcpy(rs.map_name, "two castles", 12);
    rs.slot[0].kind = 1;
    rs.slot[0].client_id = 555;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    ASSERT(Multiplayer_ChatLineCount() >= 1);
    printf("(%s) ", Multiplayer_ChatLine(0));
    ASSERT_NOT_NULL(strstr(Multiplayer_ChatLine(0), "K7QX2Z"));
    /* A second state of the same room says it once. */
    rs.revision = 2;
    n = TAK_Msg_RoomStateEncode(&rs, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1200));
    int lines = Multiplayer_ChatLineCount();
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(lines, Multiplayer_ChatLineCount());

    /* The same room, now with a second player and us in seat two. */
    n = mp_encode_room(msg, sizeof msg, 3, 2, 555);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1250);
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    mp_drain(c);
    ASSERT_EQ_INT(lines, Multiplayer_ChatLineCount());

    /* Text input is on for the room, so a player can just type. */
    ASSERT_EQ_INT(1, (int)SDL_IsTextInputActive());
    snprintf(platform.text_in, sizeof platform.text_in, "%s", "hello");
    platform.text_in_len = 5;
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    platform.text_in_len = 0;
    platform.text_in[0] = '\0';
    ASSERT_EQ_STR("hello", Multiplayer_ChatTyping());
    Multiplayer_ChatSend();
    uint8_t out[TAK_NET_FRAME_MAX];
    size_t sent = TAK_NetClient_TakeMessage(c, out, sizeof out);
    ASSERT(sent > 0);
    TAK_NetFrame f;
    ASSERT_EQ_INT(0, TAK_Net_Split(out, sent, &f));
    ASSERT_EQ_INT(TAK_MSG_CHAT, f.type);
    TAK_MsgChat cm;
    ASSERT_EQ_INT(0, TAK_Msg_ChatDecode(&cm, f.payload, f.payload_len));
    ASSERT_EQ_STR("hello", cm.text);
    ASSERT_EQ_INT(TAK_CHAT_ROOM, (int)cm.scope);
    ASSERT_EQ_STR("", Multiplayer_ChatTyping());

    /* A line from someone else, as the server relays it. */
    memset(&cm, 0, sizeof cm);
    cm.scope = TAK_CHAT_ROOM;
    cm.from_seat = 0;
    memcpy(cm.name, "player 1", 9);
    memcpy(cm.text, "welcome", 8);
    n = TAK_Msg_ChatEncode(&cm, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1300));
    (void)Multiplayer_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(lines + 1, Multiplayer_ChatLineCount());
    ASSERT_EQ_STR("player 1: welcome", Multiplayer_ChatLine(lines));

    /* Options opens over the room (legacy:137340-137347) and the room
     * stays live under it: a line said meanwhile comes in, and what is
     * typed meanwhile is not chat. */
    GUIRuntime *rt = Multiplayer_Runtime();
    ASSERT_EQ_INT(1, Multiplayer_HandleClick("Options", widget_index_named(rt, "Options")));
    ASSERT_EQ_INT(1, Multiplayer_OptionsOpen());
    memcpy(cm.text, "still here", 11);
    n = TAK_Msg_ChatEncode(&cm, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1400));
    snprintf(platform.text_in, sizeof platform.text_in, "%s", "typed");
    platform.text_in_len = 5;
    platform.pressed_up = 1;
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    platform.text_in_len = 0;
    platform.text_in[0] = '\0';
    platform.pressed_up = 0;
    ASSERT_EQ_INT(1, Multiplayer_OptionsOpen());
    ASSERT_EQ_INT(lines + 2, Multiplayer_ChatLineCount());
    ASSERT_EQ_STR("player 1: still here", Multiplayer_ChatLine(lines + 1));
    ASSERT_EQ_STR("", Multiplayer_ChatTyping());
    /* Cancel puts it away onto the room. An Escape that cancels is still
     * down on the room's next frames, and leaves the room only once it
     * has come up and gone down again. The test sets SDL's own key array. */
    ASSERT_EQ_INT(1, Options_ClickWidget("Cancel"));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(0, Multiplayer_OptionsOpen());
    Uint8 *held = (Uint8 *)SDL_GetKeyboardState(NULL);
    int got[4];
    held[SDL_SCANCODE_ESCAPE] = 1;
    got[0] = Multiplayer_Tick(&platform, 1.0f / 60.0f);
    got[1] = Multiplayer_Tick(&platform, 1.0f / 60.0f);
    held[SDL_SCANCODE_ESCAPE] = 0;
    got[2] = Multiplayer_Tick(&platform, 1.0f / 60.0f);
    held[SDL_SCANCODE_ESCAPE] = 1;
    got[3] = Multiplayer_Tick(&platform, 1.0f / 60.0f);
    held[SDL_SCANCODE_ESCAPE] = 0;
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, got[0]);
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, got[1]);
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, got[2]);
    ASSERT_EQ_INT(GAMESTATE_MENU, got[3]);

    Multiplayer_Shutdown();
    ASSERT_EQ_INT(0, (int)SDL_IsTextInputActive());
    NetSession_Disconnect();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}


/* A header's drawn text box, by the text it carries. */
static int header_text_box(GUIRuntime *rt, const char *text, SDL_Rect *out) {
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (strcmp(w->display_text, text) != 0) continue;
        if (GUIRuntime_TextDrawRect(rt, i, out) == 0) return 1;
    }
    return 0;
}

/* The index of the first widget carrying a name. */
static int widget_index_named(GUIRuntime *rt, const char *name) {
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        if (tak_stricmp(GUIRuntime_WidgetAt(rt, i)->name, name) == 0) return i;
    }
    return -1;
}

/* At open the original hides every row's ready box (legacy:136181-136196),
 * then fills each slot. An empty slot reads "Empty" and shows no side,
 * ping, colour, team or ready box (legacy:134822-134826,
 * legacy:136310-136334). The local host's row shows its name, side and
 * ready box (legacy:136313-136318, legacy:136336-136357). */
TEST(mp_room_rows_show_the_host_and_empty_slots) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Multiplayer_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_MULTIPLAYER, Multiplayer_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(0, save_and_check_canvas("test_ui_multiplayer.bmp"));

    GUIRuntime *rt = Multiplayer_Runtime();
    ASSERT_NOT_NULL(rt);
    int names = 0, host_ready = 0, host_side = 0, wrong = 0;
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (w->rect.x >= 400 || w->rect.y < 58 || w->rect.y >= 58 + 8 * 22) continue;
        int row = (w->rect.y - 58) / 22;
        int shown = !GUIRuntime_WidgetHiddenAt(rt, i);
        if (strcmp(w->name, "PlayerName") == 0) {
            const char *want = row == 0 ? "Player" : "Empty";
            if (!shown || strcmp(w->display_text, want) != 0) {
                printf("row %d name '%s' shown %d ", row, w->display_text, shown);
                wrong++;
            }
            names++;
            continue;
        }
        int control = strcmp(w->name, "PlayerReady") == 0 ||
                      strcmp(w->name, "PlayerSide") == 0 ||
                      strcmp(w->name, "PlayerPing") == 0 ||
                      strcmp(w->name, "PlayerColor") == 0 ||
                      strcmp(w->name, "PlayerTeam") == 0;
        if (!control) continue;
        if (row > 0 && shown) {
            printf("row %d shows %s ", row, w->name);
            wrong++;
        }
        if (row == 0 && shown && strcmp(w->name, "PlayerReady") == 0) host_ready = 1;
        if (row == 0 && shown && strcmp(w->name, "PlayerSide") == 0 &&
            strcmp(w->display_text, "Aramon") == 0) host_side = 1;
    }
    ASSERT_EQ_INT(8, names);
    ASSERT_EQ_INT(0, wrong);
    ASSERT_EQ_INT(1, host_ready);
    ASSERT_EQ_INT(1, host_side);

    /* The headers and labels are string keys (_MPGo_, _MPUnits_) the
     * original runs through the translate table before drawing
     * (legacy:267931). None may reach the screen raw. */
    int raw = 0, saw_units = 0, saw_color = 0;
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        if (GUIRuntime_WidgetHiddenAt(rt, i)) continue;
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (strncmp(w->display_text, "_MP", 3) == 0 ||
            strncmp(w->tooltip, "_MP", 3) == 0) {
            printf("raw key '%s' '%s' ", w->display_text, w->tooltip);
            raw++;
        }
        if (strcmp(w->display_text, "Units") == 0) saw_units = 1;
        if (strcmp(w->display_text, "Color") == 0) saw_color = 1;
    }
    ASSERT_EQ_INT(0, raw);
    ASSERT_EQ_INT(1, saw_units);
    ASSERT_EQ_INT(1, saw_color);

    /* ChatTemplate and its children are the chat list's line template,
     * which the original deletes from the dialog (legacy:136856-136864,
     * legacy:311889). No two strings on the screen may overprint. */
    SDL_Rect box[64];
    const char *text[64];
    int n = 0;
    for (int i = 0; i < GUIRuntime_NumWidgets(rt) && n < 64; i++) {
        if (GUIRuntime_TextDrawRect(rt, i, &box[n]) != 0) continue;
        text[n++] = GUIRuntime_WidgetAt(rt, i)->display_text;
    }
    ASSERT(n > 0);
    int overprints = 0;
    for (int a = 0; a < n; a++) {
        for (int b = a + 1; b < n; b++) {
            if (!SDL_HasIntersection(&box[a], &box[b])) continue;
            printf("'%s' overprints '%s' ", text[a], text[b]);
            overprints++;
        }
    }
    ASSERT_EQ_INT(0, overprints);
    ASSERT_EQ_INT(1, GUIRuntime_WidgetHidden(rt, "ChatTemplate"));
    ASSERT_EQ_INT(1, GUIRuntime_WidgetHidden(rt, "ChatPlayerName"));
    ASSERT_EQ_INT(1, GUIRuntime_WidgetHidden(rt, "Message"));

    /* The bottom buttons' art keeps its authored 49x62, the well behind
     * it, rather than squeezing into the 39x51 cell (legacy:318493-318513,
     * legacy:315122). */
    int idx = widget_index_named(rt, "Previous");
    ASSERT(idx >= 0);
    SDL_Rect art;
    ASSERT_EQ_INT(0, GUIRuntime_WidgetDrawRect(rt, idx, &art));
    printf("(Previous art %dx%d at %d,%d) ", art.w, art.h, art.x, art.y);
    ASSERT_EQ_INT(59, art.x);
    ASSERT_EQ_INT(407, art.y);
    ASSERT_EQ_INT(49, art.w);
    ASSERT_EQ_INT(62, art.h);

    /* The unit count sits right of its cell, and the 69 px bar art stops
     * short of it. Stretched to its 91 px cell it ran over the "5". */
    int bar = widget_index_named(rt, "MaxUnits");
    int val = widget_index_named(rt, "NumberOfUnits");
    ASSERT(bar >= 0);
    ASSERT(val >= 0);
    SDL_Rect bar_art, value;
    ASSERT_EQ_INT(0, GUIRuntime_WidgetDrawRect(rt, bar, &bar_art));
    ASSERT_EQ_INT(0, GUIRuntime_TextDrawRect(rt, val, &value));
    printf("(bar %d..%d value %d..%d) ", bar_art.x, bar_art.x + bar_art.w,
           value.x, value.x + value.w);
    ASSERT_EQ_INT(SDL_FALSE, SDL_HasIntersection(&bar_art, &value));

    /* Each .gui string carries its alignment (legacy:313470-313478), and
     * the column headers rely on it. From the left edge they read as
     * "ColorTeam", here and on the skirmish screen below. */
    SDL_Rect color, team;
    ASSERT_EQ_INT(1, header_text_box(rt, "Color", &color));
    ASSERT_EQ_INT(1, header_text_box(rt, "Team", &team));
    printf("(room Color %d..%d Team %d..%d) ",
           color.x, color.x + color.w, team.x, team.x + team.w);
    ASSERT(team.x - (color.x + color.w) >= 2);

    /* MapName, under the chat, carries the chosen map's name
     * (legacy:137716-137722), never the .gui's "Map Info" placeholder. */
    const GUIWidget *mn = GUIRuntime_WidgetByName(rt, "MapName");
    ASSERT_NOT_NULL(mn);
    ASSERT_EQ_INT(0, GUIRuntime_WidgetHidden(rt, "MapName"));
    printf("(MapName '%s') ", mn->display_text);
    ASSERT(mn->display_text[0] != '\0');
    ASSERT(strcmp(mn->display_text, "Map Info") != 0);
    /* A map the table does not name shows its file name with each word
     * capitalised, and the table's name wins when it has one
     * (legacy:167724). */
    ASSERT_EQ_INT(0, Multiplayer_SelectMap("angvir's maze"));
    Multiplayer_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_STR("Angvir's Maze", mn->display_text);
    if (Multiplayer_SelectMap("meredoc keys_jm") == 0) {
        Multiplayer_Tick(&platform, 1.0f / 60.0f);
        ASSERT_EQ_STR("Meredoc Keys", mn->display_text);
    }
    /* A map that ships as a pack in Maps is a map like any other
     * here, so the room can pick one of the 181 (see tak_maps.h). */
    ASSERT_EQ_INT(0, Multiplayer_SelectMap("adamantine gate"));
    Multiplayer_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_STR("Adamantine Gate", mn->display_text);
    ASSERT(Multiplayer_SelectMap("no such map") != 0);
    Multiplayer_Shutdown();

    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));
    BattleSetup_Tick(&platform, 1.0f / 60.0f);
    rt = BattleSetup_Runtime();
    ASSERT_NOT_NULL(rt);
    ASSERT_EQ_INT(1, header_text_box(rt, "Color", &color));
    ASSERT_EQ_INT(1, header_text_box(rt, "Team", &team));
    printf("(skirmish Color %d..%d Team %d..%d) ",
           color.x, color.x + color.w, team.x, team.x + team.w);
    ASSERT(team.x - (color.x + color.w) >= 2);
    BattleSetup_Shutdown();

    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* The swatch RGB in the shared table is the dominant colour of the
 * authored team-logo frame for that index, so the square we fall back to
 * and the badge we blit agree. The table holds the Iron Plague sheet
 * (2000). The base sheet (1999) is a duller repaint of the same ten
 * colours and a loose dev tree serves that one instead. The widest gap
 * between the two is Maroon's blue channel, 206 against 127, so the
 * tolerance sits just above it. */
TEST(battle_setup_swatches_match_authored_frames) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    GAFFile *gaf = NULL;
    uint32_t rgba[256];
    if (UI_LoadGAFWithPalette("data/anims/colorlogos2.gaf",
                              "data/anims/colorlogos2.pcx", &gaf, rgba) != 0) {
        SKIP_MARK("no colorlogos2");
        UI_Shutdown();
        teardown_platform(&platform);
        VFS_Shutdown();
        return;
    }
    int entry = GAF_FindSequence(gaf, "arateam");
    ASSERT(entry >= 0);
    EntryHeader *eh = (EntryHeader *)(gaf->data + entry);
    int nframes = (int)eh->num_frames;
    ASSERT(nframes >= TAK_PLAYER_COLOR_COUNT);
    int base = (nframes >= TAK_PLAYER_COLOR_COUNT + 2) ? 2 : 0;
    int worst = 0;

    for (int c = 0; c < TAK_PLAYER_COLOR_COUNT; c++) {
        int w = 0, h = 0;
        uint32_t *px = UI_DecodeFrame(gaf, entry, base + c, rgba, &w, &h);
        ASSERT_NOT_NULL(px);
        ASSERT(w > 0 && h > 0);

        /* Dominant opaque pixel value. */
        uint32_t vals[64];
        int      cnts[64];
        int      nd = 0;
        for (int p = 0; p < w * h; p++) {
            uint8_t pr, pg, pb, pa;
            SDL_GetRGBA(px[p], UI_RGBAFormat(), &pr, &pg, &pb, &pa);
            if (pa == 0) continue;
            int found = 0;
            for (int k = 0; k < nd; k++) {
                if (vals[k] == px[p]) { cnts[k]++; found = 1; break; }
            }
            if (!found && nd < 64) { vals[nd] = px[p]; cnts[nd] = 1; nd++; }
        }
        ASSERT(nd > 0);
        int best = 0;
        for (int k = 1; k < nd; k++) if (cnts[k] > cnts[best]) best = k;

        uint8_t fr, fg, fb, fa;
        SDL_GetRGBA(vals[best], UI_RGBAFormat(), &fr, &fg, &fb, &fa);
        const TakPlayerColor *pc = BattleConfig_PlayerColor(c);
        int dr = (int)fr - (int)pc->r, dg = (int)fg - (int)pc->g,
            db = (int)fb - (int)pc->b;
        if (dr < 0) dr = -dr;
        if (dg < 0) dg = -dg;
        if (db < 0) db = -db;
        if (dr > 80 || dg > 80 || db > 80 || getenv("TAK_SWATCH_TRACE")) {
            printf("colour %d '%s' art=(%d,%d,%d) table=(%d,%d,%d) ",
                   c, pc->name, fr, fg, fb, pc->r, pc->g, pc->b);
        }
        if (dr > worst) worst = dr;
        if (dg > worst) worst = dg;
        if (db > worst) worst = db;
        tak_free(px);
    }
    ASSERT(worst <= 80);

    GAF_Close(gaf);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── Options smoke test ─────────────────────────────────────────────── */

/* The Music page moves the mixer and the dialog only keeps it on Ok, the
 * way the help strip says (`#enter#Ok#esc#Cancel` in options.gui). The
 * level shows as 0-100 over a mixer that counts to 127, so the case also
 * walks every level it can set to prove the conversion loses nothing. */
TEST(options_music_level_is_kept_by_ok_and_undone_by_cancel) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    Settings_SetDirectory(".");

    TAK_Music_SetVolume(64);
    Settings_SetInt("MusicOn", 1);
    Options_SetReturnState(GAMESTATE_MENU);

    /* Unticked, the slider will not answer and the level stays put.
     * Ticked again, it answers and the level is still there. */
    ASSERT_EQ_INT(0, Options_Init(&platform));
    ASSERT_EQ_INT(1, Options_ClickWidget("Music"));
    ASSERT_EQ_INT(1, Options_ClickWidget("MusicOn"));
    ASSERT_EQ_INT(0, Settings_GetInt("MusicOn", 1));
    ASSERT_EQ_INT(0, Options_DebugSetVolume(20));
    ASSERT_EQ_INT(50, Options_DebugVolume());
    ASSERT_EQ_INT(1, Options_ClickWidget("MusicOn"));
    ASSERT_EQ_INT(1, Settings_GetInt("MusicOn", 0));
    ASSERT_EQ_INT(1, Options_DebugSetVolume(20));
    ASSERT_EQ_INT(20, Options_DebugVolume());
    /* Down to zero is off, and coming back up off zero is on again. */
    ASSERT_EQ_INT(1, Options_DebugSetVolume(0));
    ASSERT_EQ_INT(0, Settings_GetInt("MusicOn", 1));
    ASSERT_EQ_INT(0, Options_DebugSetVolume(40));
    ASSERT_EQ_INT(1, Options_ClickWidget("Cancel"));
    Options_Shutdown();
    TAK_Music_SetVolume(64);
    Settings_SetInt("MusicOn", 1);

    /* Cancel puts back the level the dialog opened on. */
    ASSERT_EQ_INT(0, Options_Init(&platform));
    ASSERT_EQ_INT(1, Options_ClickWidget("Music"));
    ASSERT_EQ_INT(50, Options_DebugVolume());   /* 64 of 127 reads as 50 */
    ASSERT_EQ_INT(1, Options_DebugSetVolume(80));
    ASSERT_EQ_INT(80, Options_DebugVolume());
    ASSERT_EQ_INT(1, Options_ClickWidget("Cancel"));
    ASSERT_EQ_INT(64, TAK_Music_GetVolume());
    Options_Shutdown();

    /* Ok keeps it, in the mixer and in the store alike. */
    ASSERT_EQ_INT(0, Options_Init(&platform));
    ASSERT_EQ_INT(1, Options_ClickWidget("Music"));
    ASSERT_EQ_INT(1, Options_DebugSetVolume(80));
    ASSERT_EQ_INT(1, Options_ClickWidget("Ok"));
    ASSERT_EQ_INT(80, Settings_GetInt("MusicVolume", -1));
    ASSERT_EQ_INT(102, TAK_Music_GetVolume());   /* 80 of 100 is 102 of 127 */
    Options_Shutdown();

    /* Every level the dialog can show survives the round trip through
     * the mixer, so the slider never drifts off the number beside it. */
    ASSERT_EQ_INT(0, Options_Init(&platform));
    ASSERT_EQ_INT(1, Options_ClickWidget("Music"));
    /* From 1, since zero is the switch rather than a level. */
    for (int pct = 1; pct <= 100; pct++) {
        ASSERT_EQ_INT(1, Options_DebugSetVolume(pct));
        ASSERT_EQ_INT(pct, Options_DebugVolume());
    }
    /* The arrows either side of the track step it, and stop at the ends. */
    ASSERT_EQ_INT(1, Options_DebugSetVolume(50));
    ASSERT_EQ_INT(1, Options_ClickWidget("incbutton"));
    ASSERT_EQ_INT(51, Options_DebugVolume());
    ASSERT_EQ_INT(1, Options_ClickWidget("decbutton"));
    ASSERT_EQ_INT(50, Options_DebugVolume());
    ASSERT_EQ_INT(1, Options_DebugSetVolume(100));
    ASSERT_EQ_INT(1, Options_ClickWidget("incbutton"));
    ASSERT_EQ_INT(100, Options_DebugVolume());

    /* Every page names its arrows the same way and the Interface page
     * has four sliders of its own, so a page with no level of its own
     * leaves them to whoever does own them. */
    ASSERT_EQ_INT(1, Options_ClickWidget("Interface"));
    ASSERT_EQ_INT(-1, Options_DebugVolume());
    ASSERT_EQ_INT(0, Options_ClickWidget("incbutton"));
    /* The Visual page's arrows step its Resolution slider, from Fit to
     * the Original scale and back, and Cancel undoes the step. */
    ASSERT_EQ_INT(1, Options_ClickWidget("Visual"));
    ASSERT_EQ_INT(-1, Options_DebugVolume());
    ASSERT_EQ_INT(HUD_SCALE_FIT, platform.scale_mode);
    ASSERT_EQ_INT(1, Options_ClickWidget("incbutton"));
    ASSERT_EQ_INT(HUD_SCALE_ORIGINAL, platform.scale_mode);
    ASSERT_EQ_STR("original", Settings_GetStr(TAK_SETTING_SCALE, ""));
    /* Started under Fit on Windows: the page says a restart finishes it. */
    platform.started_scale = HUD_SCALE_FIT;
    ASSERT_EQ_INT(1, Options_ClickWidget("decbutton"));
    ASSERT_EQ_STR("", Options_DebugHelpNote());
    ASSERT_EQ_INT(1, Options_ClickWidget("incbutton"));
    ASSERT_NOT_NULL(strstr(Options_DebugHelpNote(), "restart"));
    ASSERT_EQ_INT(1, Options_ClickWidget("decbutton"));
    ASSERT_EQ_INT(HUD_SCALE_FIT, platform.scale_mode);
    ASSERT_EQ_STR("fit", Settings_GetStr(TAK_SETTING_SCALE, ""));
    ASSERT_EQ_INT(1, Options_ClickWidget("incbutton"));

    ASSERT_EQ_INT(1, Options_ClickWidget("Cancel"));
    ASSERT_EQ_INT(HUD_SCALE_FIT, platform.scale_mode);
    Options_Shutdown();

    /* The mixer and the store are both global, and Ok wrote to the file,
     * so hand back all three the way they were found. */
    TAK_Music_SetVolume(64);
    Settings_SetInt("MusicOn", 1);
    Settings_SetInt("MusicVolume", 50);
    ASSERT_EQ_INT(0, Settings_Save());

    /* Sound On is the top switch of its page: off it silences the
     * effects, refuses the level and locks the Unit Sounds box under it.
     * Unit Sounds alone takes the voices. Neither reaches the music. */
    TAK_Sound_SetMasterVolume(64);
    TAK_Sound_SetEnabled(1);
    GameSound_SetUnitVoicesOn(1);
    Settings_SetInt("SoundOn", 1);
    ASSERT_EQ_INT(0, Options_Init(&platform));
    ASSERT_EQ_INT(1, Options_ClickWidget("Sound"));
    ASSERT_EQ_INT(50, Options_DebugVolume());
    ASSERT_EQ_INT(1, Options_ClickWidget("SoundOn"));
    ASSERT_EQ_INT(0, TAK_Sound_IsEnabled());
    ASSERT_EQ_INT(0, Options_DebugSetVolume(20));
    ASSERT_EQ_INT(50, Options_DebugVolume());
    ASSERT_EQ_INT(1, Options_ClickWidget("incbutton"));   /* taken, ignored */
    ASSERT_EQ_INT(50, Options_DebugVolume());
    ASSERT_EQ_INT(1, Options_ClickWidget("UnitSounds"));
    ASSERT_EQ_INT(1, GameSound_UnitVoicesOn());   /* locked, so unchanged */
    ASSERT_EQ_INT(64, TAK_Music_GetVolume());
    ASSERT_EQ_INT(1, Settings_GetInt("MusicOn", 0));
    /* On again: the level answers and is where it was left. */
    ASSERT_EQ_INT(1, Options_ClickWidget("SoundOn"));
    ASSERT_EQ_INT(1, TAK_Sound_IsEnabled());
    ASSERT_EQ_INT(1, Options_DebugSetVolume(20));
    ASSERT_EQ_INT(20, Options_DebugVolume());
    ASSERT_EQ_INT(1, Options_ClickWidget("UnitSounds"));
    ASSERT_EQ_INT(0, GameSound_UnitVoicesOn());
    ASSERT_EQ_INT(1, TAK_Sound_IsEnabled());
    ASSERT_EQ_INT(20, Options_DebugVolume());
    /* Cancel puts the page back where it was found. */
    ASSERT_EQ_INT(1, Options_ClickWidget("Cancel"));
    ASSERT_EQ_INT(1, TAK_Sound_IsEnabled());
    ASSERT_EQ_INT(1, GameSound_UnitVoicesOn());
    ASSERT_EQ_INT(64, TAK_Sound_GetMasterVolume());
    Options_Shutdown();
    /* Ok writes the page out, and the file is what a later run reads. */
    ASSERT_EQ_INT(0, Options_Init(&platform));
    ASSERT_EQ_INT(1, Options_ClickWidget("Sound"));
    ASSERT_EQ_INT(1, Options_DebugSetVolume(30));
    ASSERT_EQ_INT(1, Options_ClickWidget("UnitSounds"));
    ASSERT_EQ_INT(1, Options_ClickWidget("Ok"));
    Options_Shutdown();
    Settings_SetInt("SoundVolume", -1);
    Settings_SetInt("UnitSounds", -1);
    ASSERT_EQ_INT(0, Settings_Load());
    ASSERT_EQ_INT(30, Settings_GetInt("SoundVolume", -1));
    ASSERT_EQ_INT(0,  Settings_GetInt("UnitSounds", -1));
    /* The switches and the level are global, Ok wrote them to the file,
     * and the cases after this one play unit voices. */
    TAK_Sound_SetEnabled(1);
    TAK_Sound_SetMasterVolume(64);
    GameSound_SetUnitVoicesOn(1);
    Settings_SetInt("SoundOn", 1);
    Settings_SetInt("UnitSounds", 1);
    Settings_SetInt("SoundVolume", 50);
    ASSERT_EQ_INT(0, Settings_Save());

    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Music off leaves no level to set: the original greys the slider out
 * and stops it answering, and moving a level that is already audible
 * says nothing about a box the player unticked on purpose. */
/* A playtester's report: the menu's music is not the retail game's.
 * The original draws its tracks from a list that changes with the
 * screen: the interface's own outside a battle, one track on this
 * install (gamedata/interface.tdf, legacy:160180-160200), and the
 * local player's side's in one (sidedata.tdf, legacy:243484), each in
 * a random order (legacy:308656-308703). We played track one onward
 * everywhere. */
TEST(music_follows_the_screen) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, TAK_Sound_Init());
    if (TAK_Music_Init(TAK_GAME_DIR) != 0 || TAK_Music_GetTrackCount() < 20) {
        SKIP_MARK("no music tracks");
        TAK_Music_Shutdown(); TAK_Sound_Shutdown(); teardown_platform(&platform); VFS_Shutdown();
        return;
    }
    TAK_Music_SetVolume(0);
    TAK_Music_SetMode(TAK_MUSIC_SEQUENTIAL);

    /* The interface: track 15, and 15 again after it. */
    TAK_Music_UseInterfaceList();
    TAK_Music_Update();
    ASSERT_EQ_INT(15, TAK_Music_CurrentTrack());
    TAK_Music_DebugSkip();
    ASSERT_EQ_INT(15, TAK_Music_CurrentTrack());

    /* Aramon in a battle: 1, 3, 4 and 5, each of them within two
     * rounds, and nothing else. */
    const TakSideInfo *aramon = Sides_Get(0);
    ASSERT_NOT_NULL(aramon);
    ASSERT_EQ_INT(4, aramon->music_track_count);
    TAK_Music_UseSideList(0);
    int seen[21] = { 0 };
    for (int i = 0; i < 8; i++) {
        if (i) TAK_Music_DebugSkip(); else TAK_Music_Update();
        int t = TAK_Music_CurrentTrack();
        ASSERT(t == 1 || t == 3 || t == 4 || t == 5);
        seen[t]++;
    }
    printf("(Aramon played 1 x%d, 3 x%d, 4 x%d, 5 x%d) ", seen[1], seen[3], seen[4], seen[5]);
    ASSERT(seen[1] && seen[3] && seen[4] && seen[5]);

    /* Back at the menu, the interface's again. */
    TAK_Music_UseInterfaceList();
    TAK_Music_Update();
    ASSERT_EQ_INT(15, TAK_Music_CurrentTrack());

    TAK_Music_Shutdown();
    TAK_Sound_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A playtester's report, #276: Cancel on the options dialog opened from
 * the skirmish screen went to the main menu. The original opens the
 * dialog over the lobby and closes it back onto the lobby as it was
 * (legacy:137340-137347), by Ok, Cancel or the key for either. */
TEST(the_lobbys_options_close_back_onto_the_lobby) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    Settings_SetDirectory(".");
    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));
    BattleSetup_CyclePlayerSide(0);
    int side = BattleSetup_Config()->players[0].side;

    BattleSetup_Press("Options");
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(1, BattleSetup_OptionsOpen());
    ASSERT_EQ_INT(1, Options_ClickWidget("Cancel"));
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(0, BattleSetup_OptionsOpen());
    ASSERT_EQ_INT(side, BattleSetup_Config()->players[0].side);
    /* The Escape that cancels it is still down on the lobby's next
     * frame, and is not a second press. */
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_DebugKeyFrame(SDL_SCANCODE_ESCAPE));
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_DebugKeyFrame(0));
    ASSERT_EQ_INT(GAMESTATE_MENU, BattleSetup_DebugKeyFrame(SDL_SCANCODE_ESCAPE));

    /* Ok comes back the same way. */
    BattleSetup_Press("Options");
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(1, Options_ClickWidget("Ok"));
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, BattleSetup_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(0, BattleSetup_OptionsOpen());
    ASSERT_EQ_INT(side, BattleSetup_Config()->players[0].side);
    BattleSetup_Shutdown();

    /* Options remembers where it goes back to, and the lobby set that to
     * itself. The main menu's Options still goes back to the main menu. */
    Options_SetReturnState(GAMESTATE_BATTLE_SETUP);
    ASSERT_EQ_INT(0, MainMenu_Init(&platform));
    MainMenu_DebugPress(4);
    ASSERT_EQ_INT(GAMESTATE_OPTIONS, MainMenu_Tick(&platform, 1.0f / 60.0f));
    MainMenu_Shutdown();
    ASSERT_EQ_INT(0, Options_Init(&platform));
    ASSERT_EQ_INT(1, Options_ClickWidget("Cancel"));
    ASSERT_EQ_INT(GAMESTATE_MENU, Options_Tick(&platform, 1.0f / 60.0f));
    Options_Shutdown();

    Settings_SetDirectory(NULL);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── Loading smoke test ─────────────────────────────────────────────── */

/* ── Loading backdrop ───────────────────────────────────────────────── */

/* Decode one entry of a GAF through the same loader the dialog uses, so
 * a wrong palette shows up as a pixel mismatch and not just a name. */
static uint32_t *decode_gaf_entry(const char *gaf_path, const char *pcx_path,
                                  const char *sequence, int *out_w, int *out_h) {
    GAFFile *gaf = NULL;
    uint32_t table[256];
    if (UI_LoadGAFWithPalette(gaf_path, pcx_path, &gaf, table) != 0 || !gaf)
        return NULL;
    int entry = GAF_FindSequence(gaf, sequence);
    if (entry < 0) { GAF_Close(gaf); return NULL; }
    uint32_t *pix = UI_DecodeFrame(gaf, entry, 0, table, out_w, out_h);
    GAF_Close(gaf);
    return pix;
}

static uint32_t canvas_pixel(SDL_Surface *s, int x, int y) {
    const uint8_t *row = (const uint8_t *)s->pixels + (size_t)y * s->pitch;
    return ((const uint32_t *)row)[x];
}

/* One canvas pixel against an opaque colour spelled out in the test. */
static int canvas_pixel_is(SDL_Surface *s, int x, int y,
                           int want_r, int want_g, int want_b) {
    uint8_t r, g, b, a;
    SDL_GetRGBA(canvas_pixel(s, x, y), s->format, &r, &g, &b, &a);
    return a == 255 && r == want_r && g == want_g && b == want_b;
}

/* The original builds the load screen out of loadscreen.gui: the stone
 * wall from the root widget, the unlit stained glass in the arch, then
 * the lit glass, and it plays the clip over that same corner
 * (legacy:158031, legacy:158297). This pins the art each layer resolves
 * and the pixels that reach the canvas, so a change that swaps either
 * the image or its palette fails here. */
TEST(loading_backdrop_is_the_arch_and_its_glass) {
    if (setup_vfs() != 0) SKIP("no data dir");

    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }

    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, Loading_Init(&platform));

    GUIRuntime *rt = Loading_Runtime();
    ASSERT_NOT_NULL(rt);

    /* The arch art is authored past the progress bars, so every widget
     * has to parse for it to exist at all. */
    ASSERT_EQ_INT(27, GUIRuntime_NumWidgets(rt));

    const GUIWidget *unlit = GUIRuntime_WidgetByName(rt, "Background");
    ASSERT_NOT_NULL(unlit);
    ASSERT(unlit->num_frames >= 1);
    ASSERT_EQ_STR("loadingbw.gaf", unlit->frames[0].gaf);
    ASSERT_EQ_STR("LoadingBW", unlit->frames[0].sequence);
    ASSERT_EQ_INT(0, unlit->frames[0].frame_index);
    ASSERT_EQ_INT(168, unlit->rect.x);
    ASSERT_EQ_INT(46,  unlit->rect.y);
    ASSERT_EQ_INT(423, unlit->rect.w);
    ASSERT_EQ_INT(351, unlit->rect.h);

    const GUIWidget *lit = GUIRuntime_WidgetByName(rt, "AnimatedControl");
    ASSERT_NOT_NULL(lit);
    ASSERT(lit->num_frames >= 1);
    ASSERT_EQ_STR("loadingc.gaf", lit->frames[0].gaf);
    ASSERT_EQ_STR("LoadingC", lit->frames[0].sequence);
    ASSERT_EQ_INT(0, lit->frames[0].frame_index);
    ASSERT_EQ_INT(168, lit->rect.x);
    ASSERT_EQ_INT(46,  lit->rect.y);
    ASSERT_EQ_INT(423, lit->rect.w);
    ASSERT_EQ_INT(351, lit->rect.h);

    /* The per-player rows are authored visible and the original hides
     * them before the screen is drawn. */
    ASSERT_EQ_INT(1, GUIRuntime_WidgetHidden(rt, "PlayerName0"));
    ASSERT_EQ_INT(1, GUIRuntime_WidgetHidden(rt, "PlayerProgress0"));
    ASSERT_EQ_INT(1, GUIRuntime_WidgetHidden(rt, "PlayerPercent6"));
    ASSERT_EQ_INT(0, GUIRuntime_WidgetHidden(rt, "Background"));
    ASSERT_EQ_INT(0, GUIRuntime_WidgetHidden(rt, "AnimatedControl"));

    /* One rendered frame, then the dialog again. A clip, where FFmpeg
     * can open one, covers all but the widget's last column, and the
     * still art underneath is what the browser build shows. */
    Loading_Tick(&platform, 1.0f / 60.0f);
    GUIRuntime_Render(rt);
    ASSERT_EQ_INT(0, save_and_check_canvas("test_ui_loading_backdrop.bmp"));

    SDL_Surface *off = UI_Offscreen();
    ASSERT_NOT_NULL(off);

    int wall_w = 0, wall_h = 0;
    uint32_t *wall = decode_gaf_entry("data/anims/loadingbg.gaf",
                                      "data/anims/loadingbg.pcx",
                                      "LoadingBG", &wall_w, &wall_h);
    ASSERT_NOT_NULL(wall);
    ASSERT_EQ_INT(640, wall_w);
    ASSERT_EQ_INT(480, wall_h);

    int glass_w = 0, glass_h = 0;
    uint32_t *glass = decode_gaf_entry("data/anims/loadingc.gaf",
                                       "data/anims/loadingc.pcx",
                                       "LoadingC", &glass_w, &glass_h);
    ASSERT_NOT_NULL(glass);
    ASSERT_EQ_INT(423, glass_w);
    ASSERT_EQ_INT(351, glass_h);

    /* Outside the arch the canvas is loadingbg's own pixels. */
    static const int wall_pts[][2] = {
        { 8, 8 }, { 20, 20 }, { 60, 240 }, { 600, 60 }, { 631, 471 }
    };
    for (int i = 0; i < 5; i++) {
        int x = wall_pts[i][0], y = wall_pts[i][1];
        ASSERT_EQ_INT((int)wall[(size_t)y * 640 + x],
                      (int)canvas_pixel(off, x, y));
    }

    /* Inside the arch it is loadingc's, at the widget's own corner and
     * at native size. */
    static const int glass_pts[][2] = {
        { 200, 240 }, { 300, 150 }, { 379, 221 }, { 420, 300 }, { 500, 200 }
    };
    for (int i = 0; i < 5; i++) {
        int x = glass_pts[i][0], y = glass_pts[i][1];
        uint32_t want = glass[(size_t)(y - 46) * 423 + (x - 168)];
        ASSERT_EQ_INT((int)want, (int)canvas_pixel(off, x, y));
    }

    /* A few colours spelled out, so a palette that resolves to the same
     * file names but different entries still fails. */
    ASSERT(canvas_pixel_is(off, 20, 20, 37, 26, 14));
    ASSERT(canvas_pixel_is(off, 379, 221, 53, 143, 207));
    ASSERT(canvas_pixel_is(off, 500, 200, 210, 211, 173));

    tak_free(wall);
    tak_free(glass);

    Loading_Shutdown();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Issue #19. The first mission, started from the book. It opens paused
 * under its briefing: the chapter, the chapter's title, and what the
 * mission asks for, the text file beside its .ota (legacy:153077,
 * legacy:154523-154602). It cannot be won from its .ota alone: the hero
 * it is about, Emen, is nowhere in its placements. The mission's map
 * script makes him (missions\\takmission01_mt.cob, Start), and a garrison
 * told "w 15, a ARASWORD" stands for fifteen seconds before it goes for
 * a swordsman. */
TEST(the_first_mission_runs_its_script_and_its_orders) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    char text[1024];
    ASSERT_EQ_INT(1, Briefing_LoadText("takmission01_mt", text, sizeof(text)));
    ASSERT_NOT_NULL(strstr(text, "Protect Emen at all costs."));
    /* Trimmed at the end, and no file is no text. */
    ASSERT(text[strlen(text) - 1] == '.');
    ASSERT_EQ_INT(0, Briefing_LoadText("no such mission", text, sizeof(text)));

    int next = Story_StartMissionFile(&platform, "takmission01_mt.ota");
    ASSERT(next == GAMESTATE_GAME_LOADING || next == GAMESTATE_CREDITS);
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    /* Water sits at the level the map itself carries, which the original
     * reads out of the TNT header and keeps for the whole battle
     * (legacy:224912): 55 here, where Aramon's data sheet says 40. */
    ASSERT_EQ_INT(55, world->tnt.sea_level);
    ASSERT_EQ_INT(55, world->water_height);
    ASSERT_EQ_INT(1, MissionScript_HasScript());
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    ASSERT_EQ_INT(1, Briefing_IsOpen());
    ASSERT_EQ_INT(1, InGame_IsPaused());
    printf("[%s] [%s] [%s] ", Briefing_Line(0), Briefing_Line(1), Briefing_Line(2));
    ASSERT_EQ_STR("Chapter 1", Briefing_Line(0));
    ASSERT(Briefing_Line(1)[0] != 0);
    ASSERT_NOT_NULL(strstr(Briefing_Line(2), "Go north and find the town of Abiad."));
    ASSERT_NOT_NULL(strstr(Briefing_Line(4), "Protect Emen at all costs."));
    ASSERT_EQ_STR("", Briefing_Line(5));

    /* A playtester's report: at 1280x600 the pause screen's objectives
     * sat centred in a larger font. The original draws the battle one
     * pixel to one, centres the panel over the 1152x551 play area and
     * sets the text flush left under a centred chapter and title, bullet
     * first. Measured off the original, the first objective's ink runs
     * from x 356 to 589. */
    int scale0 = platform.scale_mode, w0 = platform.window_w, h0 = platform.window_h;
    platform.scale_mode = HUD_SCALE_ORIGINAL;
    platform.window_w = 1280;
    platform.window_h = 600;
    Timer timer;
    Timer_Init(&timer);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(1280, UI_Offscreen()->w);
    ASSERT_EQ_INT(600, UI_Offscreen()->h);
    SDL_Rect play = { 0, 0, 0, 0 };
    ASSERT_EQ_INT(1, HUD_GetViewportCanvasRect(&play));
    ASSERT_EQ_INT(1152, play.w);
    ASSERT_EQ_INT(552, play.h);
    int bx = 0, by = 0, bw = 0, bh = 0;
    ASSERT_EQ_INT(0, Briefing_LineBox(2, &bx, &by, &bw, &bh));
    printf("(objective %d,%d %dx%d) ", bx, by, bw, bh);
    ASSERT_EQ_INT(356, bx);
    ASSERT_EQ_INT(235, bw);
    /* The chapter line is centred in its 440 px cell at x 356. */
    ASSERT_EQ_INT(0, Briefing_LineBox(0, &bx, NULL, &bw, NULL));
    ASSERT(abs((bx + bw / 2) - (356 + 220)) <= 1);
    platform.scale_mode = scale0;
    platform.window_w = w0;
    platform.window_h = h0;
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));

    /* Nothing moves until the player puts it away. A letter is not an
     * answer, Enter is. */
    InGame_DebugRunSimTicks(30);
    ASSERT_EQ_INT(0, world->mission_elapsed_ticks);
    InGame_DebugKeyFrame(SDL_SCANCODE_A, NULL);
    ASSERT_EQ_INT(1, Briefing_IsOpen());
    InGame_DebugKeyFrame(0, NULL);
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    ASSERT_EQ_INT(0, Briefing_IsOpen());
    ASSERT_EQ_INT(0, InGame_IsPaused());
    InGame_DebugRunSimTicks(30);
    ASSERT_EQ_INT(30, world->mission_elapsed_ticks);

    /* A long line is broken at the panel's width and takes the next
     * label down, and a press that was already down does not close it,
     * a new one does. */
    ASSERT_EQ_INT(0, Briefing_Open(NULL, "A title",
        "one two three four five six seven eight nine ten eleven twelve "
        "thirteen fourteen fifteen sixteen seventeen eighteen nineteen twenty "
        "twenty-one twenty-two twenty-three twenty-four twenty-five"));
    ASSERT_EQ_STR("A title", Briefing_Line(0));
    ASSERT(strncmp(Briefing_Line(1), "one two", 7) == 0);
    ASSERT(Briefing_Line(2)[0] != 0);
    ASSERT_NULL(strstr(Briefing_Line(1), "twenty-five"));
    ASSERT_EQ_INT(0, Briefing_Tick(10, 10, 1, 0));
    ASSERT_EQ_INT(0, Briefing_Tick(10, 10, 0, 0));
    ASSERT_EQ_INT(1, Briefing_Tick(10, 10, 1, 0));
    ASSERT_EQ_INT(0, Briefing_IsOpen());

    int emen_def = Units_FindDefByName("NPCEMEN");
    ASSERT(emen_def >= 0);
    int waiter = -1;
    for (int i = 0; i < world->mission.placement_count; i++) {
        if (strncmp(world->mission.placements[i].initial_mission, "w 15", 4) == 0) {
            waiter = i;
        }
    }
    ASSERT(waiter >= 0);

    InGame_DebugRunSimTicks(60);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int emen = -1;
    for (int i = 0; i < unit_count; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && (int)units[i].def_idx == emen_def) emen = i;
    }
    ASSERT(emen >= 0);
    ASSERT_EQ_INT(1, (int)units[emen].player_id);
    /* And the script's SetAttribute ArmorPercentage 150 took (#266). */
    ASSERT_EQ_INT(150, Units_GetArmorPercent(emen));
    /* Where the script put him, give or take his first second and a half. */
    ASSERT(units[emen].world_x > 72 * 16 - 64 && units[emen].world_x < 72 * 16 + 64);
    ASSERT(units[emen].world_y > 172 * 16 - 64 && units[emen].world_y < 172 * 16 + 64);

    /* The garrison waits out its fifteen seconds. */
    ASSERT_EQ_INT(1, MissionOrders_Running(waiter));
    ASSERT(units[waiter].cmd_kind != UNIT_CMD_ATTACK);
    InGame_DebugRunSimTicks(60 * 10);
    units = Units_GetActive(&unit_count);
    ASSERT(units[waiter].cmd_kind != UNIT_CMD_ATTACK);
    InGame_DebugRunSimTicks(60 * 6);
    units = Units_GetActive(&unit_count);
    if (units[waiter].alive == UNIT_ALIVE_ACTIVE) {
        ASSERT_EQ_INT(UNIT_CMD_ATTACK, (int)units[waiter].cmd_kind);
        ASSERT(units[waiter].target >= 0);
        ASSERT_EQ_INT(Units_FindDefByName("ARASWORD"),
                      (int)units[units[waiter].target].def_idx);
    }

    /* Emen dead is the mission lost, which only the script says. */
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    Units_DebugRemove(emen);
    InGame_DebugRunSimTicks(4);
    ASSERT_EQ_INT(1, world->skirmish_game_over);
    ASSERT_EQ_INT(-1, world->skirmish_local_result);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Black Peace from the Book of Deeds: seat colours, the herd left alone,
 * the roster, and the win on the second seat's army (legacy:177711-177749,
 * legacy:164277-164355, legacy:240354-240377). */
TEST(black_peace_follows_its_mission_file) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    int next = Story_StartMissionFile(&platform, "takmission05_dh.ota");
    ASSERT(next == GAMESTATE_GAME_LOADING || next == GAMESTATE_CREDITS);
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    uint32_t thinks = TAK_AI_DebugThinks(2);

    /* Player1 is "logo 1 taros", Player2 "logo 3 aramon", and seats 9
     * and 10 name no logo, so they take their own numbers from nought. */
    const struct { const char *name; int player, color; } want[] = {
        { "TARCASTL", 1, 1 }, { "ARASWORD", 2, 3 },
        { "LIFWOLF", 9, 8 },  { "LIFCOW", 10, 9 },
    };
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    for (size_t k = 0; k < sizeof(want) / sizeof(want[0]); k++) {
        int def = Units_FindDefByName(want[k].name), seen = 0;
        for (int i = 0; i < unit_count; i++) {
            if (units[i].alive != UNIT_ALIVE_ACTIVE || (int)units[i].def_idx != def) continue;
            ASSERT_EQ_INT(want[k].player, (int)units[i].player_id);
            ASSERT_EQ_INT(want[k].color, (int)units[i].team_color_idx);
            seen = 1;
        }
        ASSERT(seen);
    }
    ASSERT_EQ_INT(1, Units_PlayerColorIndex(1));

    /* Every search passes seat 10's herd over but its own, and an order
     * still reaches it. Seat 9's wolves are fair game. */
    ASSERT_EQ_INT(1, Units_HoldsFireOn(1, 10));
    ASSERT_EQ_INT(1, Units_HoldsFireOn(2, 10));
    ASSERT_EQ_INT(0, Units_HoldsFireOn(10, 1));
    ASSERT_EQ_INT(0, Units_HoldsFireOn(1, 9));
    ASSERT_EQ_INT(1, Units_PlayersAreEnemies(1, 10));
    int cow = -1;   /* the one out west, clear of the town */
    for (int i = 0; i < unit_count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 10 &&
            (int)units[i].def_idx == Units_FindDefByName("LIFCOW") &&
            (cow < 0 || units[i].world_x < units[cow].world_x)) cow = i;
    ASSERT(cow >= 0);
    int zombie = Units_Spawn(Units_FindDefByName("TARZOM"), 1, 1,
                             units[cow].world_x + 32, units[cow].world_y);
    ASSERT(zombie >= 0);
    InGame_DebugRunSimTicks(120);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)units[cow].alive);
    ASSERT(units[zombie].target != cow);
    Units_CommandAttackUnit(zombie, cow);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(cow, (int)units[zombie].target);
    Units_StopUnit(zombie);
    /* A strategic seat does not answer a neutral seat's bite. */
    int sword = -1;
    for (int i = 0; i < unit_count && sword < 0; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 2 &&
            (int)units[i].def_idx == Units_FindDefByName("ARASWORD")) sword = i;
    ASSERT(sword >= 0);
    int wolf = Units_Spawn(Units_FindDefByName("LIFWOLF"), 10, 9,
                           units[sword].world_x + 24, units[sword].world_y);
    ASSERT(wolf >= 0);
    Units_CommandAttackUnit(wolf, sword);
    InGame_DebugRunSimTicks(90);
    units = Units_GetActive(&unit_count);
    ASSERT(units[sword].health < units[sword].max_health);
    ASSERT(units[sword].target != wolf);
    Units_DebugRemove(wolf);

    /* The monarch lays the castle and the lodestone, not the dungeon or
     * the hell gate on the way to the dragon, and no dragon is made. */
    int menu[64];
    int n = Units_GetBuildables(Units_FindDefByName("TARNECRO"), menu, 64);
    int castle = 0, hell = 0;
    for (int i = 0; i < n; i++) {
        castle |= menu[i] == Units_FindDefByName("TARCASTL");
        hell |= menu[i] == Units_FindDefByName("TARHELL");
    }
    ASSERT_EQ_INT(1, castle);
    ASSERT_EQ_INT(0, hell);
    ASSERT_EQ_INT(-1, Units_Spawn(Units_FindDefByName("TARDRAG"), 1, 1,
                                  128 * 16, 118 * 16));

    /* The second seat, strategic, is the computer's, but not the builder
     * its list tells to wait (legacy:177742, legacy:228755). */
    InGame_DebugRunSimTicks(30);
    ASSERT(TAK_AI_DebugThinks(2) > thinks);
    units = Units_GetActive(&unit_count);
    int mage = -1;
    for (int i = 0; i < unit_count && mage < 0; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 2 &&
            (int)units[i].def_idx == Units_FindDefByName("ARABUILD")) mage = i;
    ASSERT(mage >= 0);
    ASSERT_EQ_INT(1, MissionOrders_Holds(mage));
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)units[mage].cmd_kind);

    /* Every mobile unit of the second seat gone is the win. */
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    for (int i = 0; i < unit_count; i++) {
        const UnitDef *d = Units_GetDef((int)units[i].def_idx);
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 2 &&
            d && d->max_velocity > 0.0f)
            Units_DebugRemove(i);
    }
    InGame_DebugRunSimTicks(4);
    ASSERT_EQ_INT(1, world->skirmish_game_over);
    ASSERT_EQ_INT(1, world->skirmish_local_result);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

extern double g_sim_prof_ms[4];
extern double g_eng_prof_ms[4];
extern double g_path_plan_calls;


/* ── Hostility: four seats, one human, three AIs ─────────────────────
 *
 * Each AI gets a small army at its start so the target, march and
 * defence rules act from the first tick instead of after a build-up.
 * King of the Hill has four starts on a small map. */

static int hostility_combat_def_for_side(int side) {
    static const char *prefixes[4] = { "ARA", "TAR", "VER", "ZON" };
    if (side < 0 || side > 3) return -1;
    int n = Units_GetDefCount();
    for (int i = 0; i < n; i++) {
        const UnitDef *d = Units_GetDef(i);
        if (!d || strncmp(d->category, prefixes[side], 3) != 0) continue;
        if (!strstr(d->category, "MELEE")) continue;
        if (d->max_velocity <= 0.0f || d->num_weapons <= 0 || d->can_fly) continue;
        if (d->cap_flags & UNIT_CAP_BUILDER) continue;
        if (strstr(d->category, "Monarch")) continue;
        return i;
    }
    return -1;
}

static int hostility_start_of(const GameWorld *world, int player,
                              int32_t *x, int32_t *y) {
    for (int s = 0; s < world->num_start_positions; s++) {
        if (world->start_positions[s].player != player) continue;
        *x = world->start_positions[s].x * 16;
        *y = world->start_positions[s].z * 16;
        return 0;
    }
    return -1;
}

static int hostility_monarch_of(int player) {
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    for (int i = 0; i < unit_count; i++) {
        if (units[i].alive != UNIT_ALIVE_ACTIVE || units[i].player_id != player) continue;
        const UnitDef *def = Units_GetDef(units[i].def_idx);
        if (def && strstr(def->category, "Monarch")) return i;
    }
    return -1;
}

static void hostility_teardown(TAK_Platform *platform) {
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

static int claims_load(TAK_Platform *platform, const BattleConfig *cfg) {
    if (World_BeginLoad(platform, cfg, cfg->map_name, "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    return next == GAMESTATE_IN_GAME ? 0 : -1;
}

/* A seat keeps the start it claimed, and the other open seats take the
 * starts left in seat order, a closed seat between them taking none. */
TEST(a_claimed_start_is_kept_and_the_rest_fill_in_seat_order) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "King of the Hill", sizeof(cfg.map_name) - 1);
    cfg.players[2].kind = TAK_SLOT_AI;
    cfg.players[3].kind = TAK_SLOT_AI;
    cfg.players[3].color = 3;
    ASSERT_EQ_INT(0, claims_load(&platform, &cfg));
    int32_t sx[5], sy[5];
    for (int p = 1; p <= 4; p++)
        ASSERT_EQ_INT(0, hostility_start_of(World_Get(), p, &sx[p], &sy[p]));
    Loading_Shutdown();
    World_End(&platform);

    cfg.players[0].start_pos = 3;
    cfg.players[2].kind = TAK_SLOT_CLOSED;
    ASSERT_EQ_INT(0, claims_load(&platform, &cfg));
    GameWorld *world = World_Get();
    int32_t x, y;
    ASSERT_EQ_INT(0, hostility_start_of(world, 1, &x, &y));
    ASSERT_EQ_INT(sx[3], x); ASSERT_EQ_INT(sy[3], y);
    ASSERT_EQ_INT(0, hostility_start_of(world, 2, &x, &y));
    ASSERT_EQ_INT(sx[1], x); ASSERT_EQ_INT(sy[1], y);
    ASSERT_EQ_INT(0, hostility_start_of(world, 4, &x, &y));
    ASSERT_EQ_INT(sx[2], x); ASSERT_EQ_INT(sy[2], y);
    ASSERT_EQ_INT(-1, hostility_start_of(world, 3, &x, &y));
    int m = hostility_monarch_of(1);
    ASSERT(m >= 0);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(abs(units[m].world_x - sx[3]) <= 64);
    ASSERT(abs(units[m].world_y - sy[3]) <= 64);
    Loading_Shutdown();
    World_End(&platform);

    /* A battle saved before claims keeps each seat on its numbered start. */
    cfg.players[0].start_pos = 0;
    cfg.numbered_starts = 1;
    ASSERT_EQ_INT(0, claims_load(&platform, &cfg));
    world = World_Get();
    ASSERT_EQ_INT(0, hostility_start_of(world, 2, &x, &y));
    ASSERT_EQ_INT(sx[2], x); ASSERT_EQ_INT(sy[2], y);
    ASSERT_EQ_INT(0, hostility_start_of(world, 4, &x, &y));
    ASSERT_EQ_INT(sx[4], x); ASSERT_EQ_INT(sy[4], y);
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Structures of a player: the first finished producer, the finished
 * lodestones and the production buildings still under construction. */
static void rebuild_scan(int player, int *factory, int *lodes,
                         int *prod_frames) {
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    *factory = -1;
    *lodes = 0;
    *prod_frames = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != player) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!d || d->max_velocity > 0.0f) continue;
        if (u->under_construction) {
            if (d->cap_flags & UNIT_CAP_BUILDER) (*prod_frames)++;
            continue;
        }
        if (d->cap_flags & UNIT_CAP_BUILDER) {
            if (*factory < 0) *factory = i;
        } else if (d->mogrium_storage > 0 || d->mogrium_income_per_sec > 0.0f) {
            (*lodes)++;
        }
    }
}

/* A player's monarch building a structure that is gone or finished is
 * the only way a BUILD order can point at a dead unit. */
static int rebuild_stuck_on_dead_frame(const Unit *units, int h) {
    int bt = units[h].build_target;
    return units[h].cmd_kind == UNIT_CMD_BUILD &&
           (bt < 0 || units[bt].alive != UNIT_ALIVE_ACTIVE);
}

static int rebuild_at_work(const Unit *units, int h) {
    int bt = units[h].build_target;
    return units[h].cmd_kind == UNIT_CMD_BUILD && bt >= 0 &&
           units[bt].alive == UNIT_ALIVE_ACTIVE;
}

/* Reported from play: with its only production building and its
 * lodestones razed the AI stood idle, and when attacked it did not
 * fight back. It must start over, answer a raider on its monarch at
 * work, build again after the fight, and not be left standing when a
 * frame is destroyed under the monarch. */
TEST(ai_rebuilds_and_fights_back_after_losing_its_base) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 0;
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.players[1].ai_difficulty = 2;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    /* The AI raises a production building and a lodestone. */
    int ticks = 0, factory = -1, lodes = 0, frames = 0;
    for (; ticks < 60 * 60 * 10 && !world->skirmish_game_over; ticks += 60) {
        InGame_DebugRunSimTicks(60);
        rebuild_scan(2, &factory, &lodes, &frames);
        if (factory >= 0 && lodes > 0) break;
    }
    ASSERT(factory >= 0 && lodes > 0);
    int monarch = hostility_monarch_of(2);
    ASSERT(monarch >= 0);

    /* Every structure it has goes, finished or not. */
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    for (int i = 0; i < unit_count; i++) {
        const UnitDef *d = Units_GetDef(units[i].def_idx);
        if (units[i].alive != UNIT_ALIVE_ACTIVE || units[i].player_id != 2) continue;
        if (!d || d->max_velocity > 0.0f) continue;
        ASSERT_EQ_INT(i, Units_DebugKillHandle(i));
    }

    /* It starts over, and what it starts is a production building. */
    int rebuilt = 0;
    for (int t = 0; t < 60 * 120 && !rebuilt && !world->skirmish_game_over; t += 60) {
        InGame_DebugRunSimTicks(60);
        rebuild_scan(2, &factory, &lodes, &frames);
        rebuilt = factory >= 0 || frames > 0;
    }
    ASSERT(rebuilt);

    /* A raider on the monarch at its work is answered and killed. */
    units = Units_GetActive(&unit_count);
    int raider_def = hostility_combat_def_for_side(cfg.players[0].side);
    ASSERT(raider_def >= 0);
    int raider = Units_Spawn(raider_def, 1, cfg.players[0].color,
                             units[monarch].world_x + 64, units[monarch].world_y);
    ASSERT(raider >= 0);
    Units_CommandAttackUnitScript(raider, monarch);
    for (int t = 0; t < 60 * 60 && !world->skirmish_game_over; t += 30) {
        InGame_DebugRunSimTicks(30);
        units = Units_GetActive(&unit_count);
        if (units[raider].alive != UNIT_ALIVE_ACTIVE) break;
    }
    units = Units_GetActive(&unit_count);
    ASSERT(units[raider].alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, units[monarch].alive);

    /* After the fight it builds again. */
    int back = -1;
    for (int t = 0; t < 60 * 90 && back < 0 && !world->skirmish_game_over; t += 60) {
        InGame_DebugRunSimTicks(60);
        units = Units_GetActive(&unit_count);
        if (rebuild_at_work(units, monarch)) back = units[monarch].build_target;
    }
    ASSERT(back >= 0);

    /* A frame destroyed under it ends the order, and it builds again. */
    ASSERT_EQ_INT(back, Units_DebugKillHandle(back));
    InGame_DebugRunSimTicks(30);
    units = Units_GetActive(&unit_count);
    ASSERT(!rebuild_stuck_on_dead_frame(units, monarch));
    int again = 0;
    for (int t = 0; t < 60 * 90 && !again && !world->skirmish_game_over; t += 60) {
        InGame_DebugRunSimTicks(60);
        units = Units_GetActive(&unit_count);
        again = rebuild_at_work(units, monarch);
    }
    ASSERT(again);
    hostility_teardown(&platform);
}


/* Drives a probe scenario to its end or to the wall clock cap. With
 * render on, each pass is a whole frame and feeds the probe the frame
 * time its percentiles come from. With it off, only the simulation
 * runs: a Debug build draws far too slowly to reach a 600-tick window
 * with an army on the map, and the frame figures come from the browser
 * run anyway. */
static void perf_probe_drive(TAK_Platform *platform, double wall_cap_s,
                             int render) {
    Timer timer;
    Timer_Init(&timer);
    double freq = (double)SDL_GetPerformanceFrequency();
    Uint64 wall0 = SDL_GetPerformanceCounter();
    printf("%s", "\n");
    while (!PerfProbe_Finished()) {
        Uint64 f0 = SDL_GetPerformanceCounter();
        if (render) {
            timer.accumulator = timer.sim_dt;
            if (InGame_Tick(platform, &timer) != GAMESTATE_IN_GAME) {
                PerfProbe_Finish("left the battle");
                break;
            }
            PerfProbe_EndFrame((double)(SDL_GetPerformanceCounter() - f0)
                               * 1000.0 / freq);
        } else {
            InGame_DebugRunSimTicks(1);
        }
        if ((double)(SDL_GetPerformanceCounter() - wall0) / freq > wall_cap_s) {
            printf("perf-probe: wall clock cap after %d ticks\n",
                   PerfProbe_Ticks());
            PerfProbe_Finish("capped");
            break;
        }
    }
    printf("%s", "  ");
}

TEST(perf_probe_duel) {
    if (setup_vfs() != 0) SKIP("no data dir");

    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }

    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[0].kind = TAK_SLOT_AI;
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.players[1].ai_difficulty = 2;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    /* 12000 ticks is 200 sim seconds, one line per 600. The wall clock
     * cap keeps a slow build reporting instead of hanging the suite. */
    PerfProbe_BeginMeasureOnly("duel", 12000);
    perf_probe_drive(&platform, 90.0, 1);
    int windows = PerfProbe_Windows();
    PerfProbe_Stop();
    ASSERT(windows >= 1);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Four AI armies on the largest four-start map, each topped up to 75
 * units a minute. The browser run does the full twelve minutes. */
TEST(perf_probe_ffa) {
    if (setup_vfs() != 0) SKIP("no data dir");

    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }

    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, PerfProbe_Select("ffa"));
    PerfProbe_SetTicks(1200);
    ASSERT_EQ_INT(0, PerfProbe_BeginWorld(&platform));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    perf_probe_drive(&platform, 120.0, 0);
    int windows = PerfProbe_Windows();
    int units = PerfProbe_LastUnits();
    PerfProbe_Stop();
    ASSERT(windows >= 1);
    ASSERT(units >= 200);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── How much a computer player builds ──────────────────────────────
 *
 * The build scenarios spawn nothing, so every unit on the map is one a
 * seat built for itself. Two floors: what a seat holds, and how much
 * of what it started died with nobody to credit. TAK_PROBE_TICKS
 * lengthens a run without changing what the suite costs.
 */
#define BUILD_RATE_TICKS 21600      /* six sim minutes */

static int build_probe_ticks(void) {
    const char *e = getenv("TAK_PROBE_TICKS");
    int n = e ? atoi(e) : 0;
    return n > 0 ? n : BUILD_RATE_TICKS;
}

typedef struct SeatCensus {
    int built;        /* every unit this seat ever started */
    int alive;        /* standing, finished */
    int lost;
    int enemy_kills;  /* what every other seat took off it */
    int frames_lost;  /* lost unfinished, which credits no killer */
    int unattended;   /* finished, and lost with nobody to credit */
} SeatCensus;

static void seat_census(int player, SeatCensus *out) {
    memset(out, 0, sizeof(*out));
    const GameWorld *w = World_Get();
    if (!w) return;
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++) {
        if (units[i].player_id != player) continue;
        if (units[i].alive != UNIT_ALIVE_ACTIVE) continue;
        if (units[i].under_construction) continue;
        out->alive++;
    }
    out->built = (int)w->stats[player].units_built;
    out->lost  = (int)w->stats[player].losses;
    for (int q = 1; q <= TAK_MAX_PLAYERS; q++) {
        if (q == player) continue;
        out->enemy_kills += (int)w->stats[q].kills;
    }
    /* A frame the enemy destroys is a loss with no kill credited, by
     * the original's own rule. It is not a unit that died unattended. */
    out->frames_lost = (int)Units_DebugFramesLost(player);
    out->unattended = out->lost - out->enemy_kills - out->frames_lost;
    if (out->unattended < 0) out->unattended = 0;
}

/* The wall cap is far above the minute these runs take, so tripping it
 * is a performance collapse and not a slow machine. */
#define BUILD_PROBE_WALL_S 300.0

/* Runs a build scenario to its end. Returns 0 with the world still
 * standing so the caller can read the census off it, -1 on a setup
 * failure. A run that ran out of wall clock rather than ticks sets
 * out_capped, and its census measures the machine. */
static int build_probe_run(TAK_Platform *platform, const char *scenario,
                           int ticks, int *out_capped) {
    *out_capped = 0;
    if (UI_Init() != 0) return -1;
    if (PerfProbe_Select(scenario) != 0) return -1;
    PerfProbe_SetTicks(ticks);
    if (PerfProbe_BeginWorld(platform) != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 2000 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) return -1;
    if (InGame_Init(platform) != 0) return -1;
    double freq = (double)SDL_GetPerformanceFrequency();
    Uint64 t0 = SDL_GetPerformanceCounter();
    perf_probe_drive(platform, BUILD_PROBE_WALL_S, 0);
    if ((double)(SDL_GetPerformanceCounter() - t0) / freq >= BUILD_PROBE_WALL_S)
        *out_capped = 1;
    return 0;
}

static void build_probe_end(TAK_Platform *platform) {
    PerfProbe_Stop();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* A measuring tool, not a case. TAK_SPIKE_PROBE=<minutes> plays the
 * big8 scenario flat out with the map revealed, as the remaster's soak
 * does. TAK_PERF_SPIKE, TAK_PERF_MAP and TAK_PERF_SEATS pick what it
 * prints and where it plays. Registered only when asked for. */
TEST(sim_spike_probe) {
    const char *ask = getenv("TAK_SPIKE_PROBE");
    if (!ask || atoi(ask) <= 0) return;
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, PerfProbe_Select("big8"));
    PerfProbe_SetTicks(atoi(ask) * 3600);
    PerfProbe_SetRevealed(1);
    ASSERT_EQ_INT(0, PerfProbe_BeginWorld(&platform));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 2000 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    perf_probe_drive(&platform, 3600.0, 0);
    PerfProbe_SetRevealed(0);
    build_probe_end(&platform);
}

/* The same rate with all eight starts taken, so a regression that only
 * shows up with a full table cannot hide. Seat one is the seat that
 * never acts, so the seven counted here are the computer players. */
TEST(eight_ai_seats_each_build_an_army) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    int ticks = build_probe_ticks(), capped = 0;
    int ok = build_probe_run(&platform, "build8", ticks, &capped);
    SeatCensus seat[9];
    int total_alive = 0, worst_built = 0, ran = 0;
    memset(seat, 0, sizeof(seat));
    if (ok == 0) {
        worst_built = 1 << 30;
        ran = PerfProbe_Ticks();
        for (int p = 2; p <= 8; p++) {
            seat_census(p, &seat[p]);
            total_alive += seat[p].alive;
            if (seat[p].built < worst_built) worst_built = seat[p].built;
        }
    }
    build_probe_end(&platform);
    ASSERT_EQ_INT(0, ok);
    printf("\n    build8 asked=%d ran=%d capped=%d", ticks, ran, capped);
    for (int p = 2; p <= 8; p++) {
        printf(" p%d=%d/%d", p, seat[p].alive, seat[p].built);
    }
    printf(" total_alive=%d worst_built=%d ", total_alive, worst_built);
    ASSERT_EQ_INT(0, capped);
    /* Standing armies, not a per-seat handful. A seat can be beaten
     * down in an eight-way, so the per-seat floor is on what it
     * started and what they hold is counted together. The floor was
     * 12 while a finished lodestone also paid 1000 mana into the pool. */
    ASSERT(worst_built >= 8);
    ASSERT(total_alive >= 70);
}

/* Two blobs of 150 walkers of mixed classes, ordered through each
 * other once a minute. */
TEST(perf_probe_crowd) {
    if (setup_vfs() != 0) SKIP("no data dir");

    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }

    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, PerfProbe_Select("crowd"));
    PerfProbe_SetTicks(1200);
    ASSERT_EQ_INT(0, PerfProbe_BeginWorld(&platform));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    perf_probe_drive(&platform, 120.0, 0);
    int windows = PerfProbe_Windows();
    int walkers = PerfProbe_Spawned();
    PerfProbe_Stop();
    ASSERT(windows >= 1);
    ASSERT(walkers >= 200);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── Full skirmish progression (handoff item 1) ──────────────────────
 *
 * Proves the AI plays real opening moves against the real systems:
 *   economy construction → completion → mana caps rise → production
 *   structure → completion → mobile combat unit produced in-yard →
 *   unit exits, marches cross-map to the enemy, combat happens.
 *
 * Per-batch invariants (violations counted, asserted zero at the end):
 *   - every alive mobile unit stands on terrain walkable for its
 *     movement class (no wall/void/slope crossing)
 *   - projectiles only spawn when shooter→target is within weapon
 *     range (+slack for batch latency)
 *   - the local monarch only loses HP when an enemy unit or projectile
 *     is plausibly in range (no invisible cross-map damage)
 */
#define PROGRESSION_PROJ_CAP 4096

static int test_max_weapon_range(const UnitDef *d) {
    int r = 0;
    if (!d) return 0;
    for (int w = 0; w < d->num_weapons; w++) {
        if (d->weapons[w].range > r) r = d->weapons[w].range;
    }
    return r;
}

static int test_unit_walk_slope(const GameWorld *w, const UnitDef *d) {
    const MoveClassDef *mc = NULL;
    if (w && d && d->movement_class[0]) {
        mc = TAK_MoveInfo_Find(&w->moveinfo, d->movement_class);
    }
    if (mc && mc->max_slope > 0) return mc->max_slope;
    return d ? d->max_slope : 0;
}

/* The unitname of a player's live monarch, "" when it has none. */
static const char *live_monarch_name(int player) {
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    for (int i = 0; i < n; i++) {
        if (u[i].alive != UNIT_ALIVE_ACTIVE || u[i].player_id != player) continue;
        const UnitDef *d = Units_GetDef(u[i].def_idx);
        if (d && d->commander) return d->unitname;
    }
    return "";
}

/* Two Castles with the human on `human_side` and one computer player
 * on `ai_side`. 0 once the game is running. */
static int load_side_skirmish(TAK_Platform *platform, int human_side,
                              int ai_side) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[0].side = human_side;
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.players[1].side = ai_side;
    cfg.players[1].ai_difficulty = 2;
    if (World_BeginLoad(platform, &cfg, "two castles", "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    return next == GAMESTATE_IN_GAME ? 0 : -1;
}

/* 1 when the HUD's sidebar holds a widget drawn from `gaf`. */
static int hud_has_art_from(const char *gaf) {
    GUIRuntime *rt = HUD_DebugRuntime();
    if (!rt) return 0;
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        for (int f = 0; w && f < w->num_frames; f++)
            if (tak_stricmp(w->frames[f].gaf, gaf) == 0) return 1;
    }
    return 0;
}

/* A base game install has no Creon units at all, and its skirmish
 * spawns the kingdoms' monarchs as it always did. With Iron Plague the
 * human and a computer player both take Creon. Each monarch is the
 * side's commander from sidedata, CRESAGE (legacy:178022-178031), the
 * local player gets <nameprefix>ingame.gui, creingame.gui with its
 * Creonig art (legacy:243412-243460), and the game runs a few hundred
 * ticks with both of them in it. */
TEST(creon_skirmish_plays_with_two_sages) {
    if (mount_base_game() != 0) SKIP("no game dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, load_side_skirmish(&platform, TAK_SIDE_ARAMON,
                                        TAK_SIDE_ZHON));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    ASSERT_EQ_STR("ARAKING", live_monarch_name(1));
    ASSERT_EQ_STR("ZONHUNT", live_monarch_name(2));
    ASSERT(Units_FindDefByName("CRESAGE") < 0);
    ASSERT(Units_GetDefCount() > 0);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    ASSERT_EQ_STR("data/guis/araingame.gui", HUD_DialogPath());
    ASSERT_EQ_INT(0, hud_has_art_from("Creonig.gaf"));
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();

    if (mount_iron_plague() != 0) SKIP("no game dir");
    if (!install_has_iron_plague_files()) {
        VFS_Shutdown();
        SKIP("install has no Iron Plague");
    }
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, load_side_skirmish(&platform, TAK_SIDE_CREON,
                                        TAK_SIDE_CREON));
    world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    ASSERT_EQ_STR("CRESAGE", live_monarch_name(1));
    ASSERT_EQ_STR("CRESAGE", live_monarch_name(2));
    ASSERT_EQ_STR("data/guis/creingame.gui", HUD_DialogPath());
    ASSERT_EQ_INT(1, hud_has_art_from("Creonig.gaf"));

    InGame_DebugRunSimTicks(300);
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    ASSERT_EQ_STR("CRESAGE", live_monarch_name(1));
    ASSERT_EQ_STR("CRESAGE", live_monarch_name(2));

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A measuring tool, not a case. TAK_AI_DUEL=<minutes> plays two
 * computer seats against each other on Two Castles, one with the
 * behaviours named by TAK_AI_DUEL_MASK (all of them when unset) and one
 * with those of TAK_AI_DUEL_BASE (none when unset), for
 * TAK_AI_DUEL_GAMES seeds (2 when unset), each seed twice with the
 * seats swapped so the ground favours nobody, under the remastered
 * battlefield rules when TAK_AI_DUEL_REMASTERED is 1, and prints what
 * each side killed and lost, the lodestones it held, the fighters it
 * raised, its walkers on the enemy's land over water and what it had
 * standing at the end. TAK_AI_DUEL_FIRST is the first seed's number,
 * TAK_AI_DUEL_PLAIN=1 or 2 plays only the games with the plain seat
 * there, and TAK_AI_DUEL_STARTS=a,b claims the map's starts a and b for
 * the seats. It is registered only when asked for. */
#define DUEL_DEFS 512
typedef struct DuelTally {
    int     lode_seconds[3];
    int     lodes_at[3][4];          /* at minutes 5, 10, 15 and 20 */
    int     raised[3][DUEL_DEFS];    /* mobile fighters by type */
    int64_t standing[3];             /* build cost of what stands at the end */
    int64_t home_s[3], away_s[3];    /* fighter seconds near the start and away */
    int     pads;                    /* sacred pads on the map */
    uint32_t counted[TAK_MAX_UNITS]; /* the stable id a slot was counted at */
    /* Builder seconds, the own movers within 96 px over them, stuck
     * seconds of builders and of all movers, transports and yards raised,
     * and the buildings and the gaps to their nearest neighbour at the end. */
    int64_t builder_s[3], crowd[3], builder_stuck_s[3], mover_stuck_s[3];
    int     transports[3], yards[3];
    int     buildings[3], touching[3];
    int64_t gap_sum[3];
    /* Monarch seconds more than 1280 px from its start, and whether it fell. */
    int64_t monarch_far_s[3];
    int     monarch_lost[3];
    /* Walker seconds on ground that walks to the enemy's start and not to
     * the seat's own, the most there at once, and buildings at the end. */
    int64_t over_s[3];
    int     over_peak[3];
    int     buildings_end[3];
} DuelTally;
static char g_duel_names[DUEL_DEFS][16];

static int duel_is_lodestone(const UnitDef *d) {
    return d && d->max_velocity <= 0.0f && !(d->cap_flags & UNIT_CAP_BUILDER) &&
           (d->yardmap_sacred || d->mogrium_income_per_sec > 0.0f);
}

static int duel_makes_transport(int def_idx) {
    int kids[32];
    int n = Units_GetBuildables(def_idx, kids, 32);
    for (int k = 0; k < n; k++) {
        const UnitDef *d = Units_GetDef(kids[k]);
        if (d && d->max_velocity > 0.0f && (d->cap_flags & UNIT_CAP_TRANSPORT) &&
            d->transport_capacity > 0) return 1;
    }
    return 0;
}

static void duel_sample(DuelTally *t, int second) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    const GameWorld *world = World_Get();
    int32_t sx[3] = { 0, 0, 0 }, sy[3] = { 0, 0, 0 };
    int has_start[3] = { 0, 0, 0 };
    for (int s = 0; world && s < world->num_start_positions; s++) {
        int q = world->start_positions[s].player;
        if (q < 1 || q > 2) continue;
        sx[q] = world->start_positions[s].x * 16;
        sy[q] = world->start_positions[s].z * 16;
        has_start[q] = 1;
    }
    int lodes[3] = { 0, 0, 0 }, over[3] = { 0, 0, 0 };
    for (int i = 0; i < count && i < TAK_MAX_UNITS; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id < 1 || u->player_id > 2)
            continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!d || u->under_construction) continue;
        if (duel_is_lodestone(d)) lodes[u->player_id]++;
        int q = 3 - u->player_id;
        if (has_start[q] && has_start[u->player_id])
            over[u->player_id] += TAK_AI_DebugOverWater(i, sx[u->player_id], sy[u->player_id],
                                                        sx[q], sy[q]);
        if (d->commander && has_start[u->player_id]) {
            int64_t dx = u->world_x - sx[u->player_id], dy = u->world_y - sy[u->player_id];
            if (dx * dx + dy * dy > 1280 * 1280) t->monarch_far_s[u->player_id]++;
        }
        if (d->max_velocity > 0.0f && d->num_weapons > 0 &&
            !(d->cap_flags & UNIT_CAP_BUILDER) && !d->commander &&
            has_start[u->player_id]) {
            int64_t dx = u->world_x - sx[u->player_id], dy = u->world_y - sy[u->player_id];
            if (dx * dx + dy * dy <= 1536 * 1536) t->home_s[u->player_id]++;
            else t->away_s[u->player_id]++;
        }
        if (t->counted[i] != u->stable_id && d->max_velocity > 0.0f &&
            d->num_weapons > 0 && !(d->cap_flags & UNIT_CAP_BUILDER) &&
            !d->commander && u->def_idx < DUEL_DEFS) {
            t->raised[u->player_id][u->def_idx]++;
            t->counted[i] = u->stable_id;
            snprintf(g_duel_names[u->def_idx], sizeof(g_duel_names[0]), "%s",
                     d->unitname);
            if ((d->cap_flags & UNIT_CAP_TRANSPORT) && d->transport_capacity > 0)
                t->transports[u->player_id]++;
        } else if (t->counted[i] != u->stable_id && d->max_velocity > 0.0f &&
                   (d->cap_flags & UNIT_CAP_TRANSPORT) && d->transport_capacity > 0 &&
                   !d->commander) {
            t->transports[u->player_id]++;
            t->counted[i] = u->stable_id;
        } else if (t->counted[i] != u->stable_id && d->max_velocity <= 0.0f &&
                   duel_makes_transport(u->def_idx)) {
            t->yards[u->player_id]++;
            t->counted[i] = u->stable_id;
        }
    }
    for (int p = 1; p <= 2; p++) {
        t->over_s[p] += over[p];
        if (over[p] > t->over_peak[p]) t->over_peak[p] = over[p];
        t->lode_seconds[p] += lodes[p];
        if (second > 0 && second % 300 == 0 && second / 300 <= 4)
            t->lodes_at[p][second / 300 - 1] = lodes[p];
    }
}

static int duel_stuck(const Unit *u) {
    return u->cmd_kind != UNIT_CMD_NONE && (u->path_failed || u->stall_esc > 0);
}

/* Crowding and stalls among a seat's movers, one reading a second. */
static void duel_sample_crowd(DuelTally *t) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count && i < TAK_MAX_UNITS; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id < 1 || u->player_id > 2) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!d || u->under_construction || d->max_velocity <= 0.0f || d->can_fly) continue;
        int p = u->player_id;
        if (duel_stuck(u)) t->mover_stuck_s[p]++;
        if (!(d->cap_flags & UNIT_CAP_BUILDER)) continue;
        t->builder_s[p]++;
        if (duel_stuck(u)) t->builder_stuck_s[p]++;
        for (int k = 0; k < count && k < TAK_MAX_UNITS; k++) {
            const Unit *v = &units[k];
            if (k == i || v->alive != UNIT_ALIVE_ACTIVE || v->player_id != p) continue;
            const UnitDef *vd = Units_GetDef(v->def_idx);
            if (!vd || vd->max_velocity <= 0.0f || vd->can_fly) continue;
            int64_t dx = v->world_x - u->world_x, dy = v->world_y - u->world_y;
            if (dx * dx + dy * dy <= 96 * 96) t->crowd[p]++;
        }
    }
}

/* The gap from each standing building to its seat's nearest other. */
static void duel_read_base(DuelTally *t) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    int buildings[3] = { 0, 0, 0 }, touching[3] = { 0, 0, 0 };
    int64_t gaps[3] = { 0, 0, 0 };
    for (int i = 0; i < count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id < 1 || u->player_id > 2) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!d || d->max_velocity > 0.0f || duel_is_lodestone(d)) continue;
        int32_t best = -1;
        for (int k = 0; k < count; k++) {
            const Unit *v = &units[k];
            if (k == i || v->alive != UNIT_ALIVE_ACTIVE || v->player_id != u->player_id) continue;
            const UnitDef *vd = Units_GetDef(v->def_idx);
            if (!vd || vd->max_velocity > 0.0f || duel_is_lodestone(vd)) continue;
            int32_t gx = abs(u->world_x - v->world_x) - (d->footprint_x + vd->footprint_x) * 8;
            int32_t gy = abs(u->world_y - v->world_y) - (d->footprint_z + vd->footprint_z) * 8;
            int32_t gap = gx > gy ? gx : gy;
            if (gap < 0) gap = 0;
            if (best < 0 || gap < best) best = gap;
        }
        if (best < 0) continue;
        buildings[u->player_id]++;
        gaps[u->player_id] += best;
        if (best < 16) touching[u->player_id]++;
    }
    /* A base is read at its fullest, not after the enemy has been at it. */
    for (int p = 1; p <= 2; p++) {
        t->buildings_end[p] = buildings[p];
        if (buildings[p] < t->buildings[p]) continue;
        t->buildings[p] = buildings[p];
        t->touching[p] = touching[p];
        t->gap_sum[p] = gaps[p];
    }
}

static void duel_print_mix(const char *who, const int *raised) {
    int total = 0, top = -1;
    for (int k = 0; k < DUEL_DEFS; k++) {
        total += raised[k];
        if (raised[k] > 0 && (top < 0 || raised[k] > raised[top])) top = k;
    }
    fprintf(stderr, "duel:   %s raised %d fighters", who, total);
    for (int k = 0; k < DUEL_DEFS; k++)
        if (raised[k] > 0) fprintf(stderr, " %s %d", g_duel_names[k], raised[k]);
    if (top >= 0 && total > 0)
        fprintf(stderr, ", the most raised is %d%% of them", raised[top] * 100 / total);
    fprintf(stderr, "\n");
}

static void ai_duel_once(TAK_Platform *platform, int plain_seat, int mask,
                         int base, int remastered, int minutes, uint32_t seed,
                         int32_t kills[3], int32_t losses[3], int *winner,
                         DuelTally *tally) {
    const char *map = getenv("TAK_AI_DUEL_MAP");
    const char *kingdom = getenv("TAK_AI_DUEL_WORLD");
    const char *sides = getenv("TAK_AI_DUEL_SIDES");
    if (!map || !*map) map = "two castles";
    if (!kingdom || !*kingdom) kingdom = "aramon";
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, map, sizeof(cfg.map_name) - 1);
    cfg.seed = seed;
    cfg.remastered = remastered;
    if (getenv("TAK_AI_DUEL_EXPENDABLE"))
        cfg.monarch_expendable = atoi(getenv("TAK_AI_DUEL_EXPENDABLE")) != 0;
    if (sides) sscanf(sides, "%d,%d", &cfg.players[0].side, &cfg.players[1].side);
    if (getenv("TAK_AI_DUEL_STARTS"))
        sscanf(getenv("TAK_AI_DUEL_STARTS"), "%d,%d", &cfg.players[0].start_pos, &cfg.players[1].start_pos);
    cfg.players[0].kind = TAK_SLOT_AI;
    cfg.players[0].ai_difficulty = 2;
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.players[1].ai_difficulty = 2;
    *winner = 0;
    if (World_BeginLoad(platform, &cfg, map, kingdom) != 0) return;
    if (Loading_Init(platform) != 0) return;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    if (next != GAMESTATE_IN_GAME) return;
    GameWorld *world = World_Get();
    if (!world || InGame_Init(platform) != 0) return;
    TAK_AI_DebugSetTactics(plain_seat, base);
    TAK_AI_DebugSetTactics(3 - plain_seat, mask);
    InGame_DebugPlayWithoutHumans(1);
    const int total = minutes * 60 * 60;
    int fire_seconds = 0, rubble = 0;
    memset(tally, 0, sizeof(*tally));
    for (int i = 0; i < world->feature_count; i++) {
        const FeatureDef *fd = Features_GetByIndex(world->features[i].global_idx);
        if (fd && fd->sacred_site > 0.0f) tally->pads++;
    }
    for (int t = 0; t < total && !world->skirmish_game_over; t += 60) {
        InGame_DebugRunSimTicks(60);
        for (int i = 0; i < world->feature_count; i++)
            fire_seconds += world->features[i].fx == FEATURE_FX_BURNING;
        duel_sample(tally, t / 60 + 1);
        duel_sample_crowd(tally);
        if (t % 3600 == 0) duel_read_base(tally);
    }
    duel_read_base(tally);
    {
        int count = 0;
        const Unit *units = Units_GetActive(&count);
        int monarchs[3] = { 0, 0, 0 };
        for (int i = 0; i < count; i++) {
            const Unit *u = &units[i];
            if ((u->alive != UNIT_ALIVE_ACTIVE && u->alive != UNIT_ALIVE_TRANSPORTED) ||
                u->player_id < 1 || u->player_id > 2)
                continue;
            const UnitDef *d = Units_GetDef(u->def_idx);
            if (d && d->commander) monarchs[u->player_id]++;
            if (u->alive != UNIT_ALIVE_ACTIVE) continue;
            if (d && !d->commander) tally->standing[u->player_id] += d->build_cost;
        }
        for (int p = 1; p <= 2; p++) tally->monarch_lost[p] = monarchs[p] == 0;
    }
    for (int i = 0; i < world->feature_count; i++) rubble += world->features[i].rubble;
    for (int p = 1; p <= 2; p++) {
        kills[p] = world->stats[p].kills;
        losses[p] = world->stats[p].losses;
    }
    if (world->skirmish_game_over) {
        int count = 0;
        const Unit *units = Units_GetActive(&count);
        int alive[3] = { 0, 0, 0 };
        for (int i = 0; i < count; i++)
            if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id >= 1 &&
                units[i].player_id <= 2) alive[units[i].player_id]++;
        *winner = alive[1] > 0 && alive[2] == 0 ? 1
                : alive[2] > 0 && alive[1] == 0 ? 2 : 0;
    }
    fprintf(stderr, "duel: seed %u plain seat %d: seat 1 killed %d lost %d, "
            "seat 2 killed %d lost %d, ended tick %d winner %d, burning "
            "feature seconds %d, rubble left %d\n",
            (unsigned)seed, plain_seat, kills[1], losses[1], kills[2],
            losses[2], world->skirmish_elapsed_ticks, *winner, fire_seconds,
            rubble);
    for (int p = 1; p <= 2; p++) {
        fprintf(stderr, "duel:   seat %d%s strikes %d held %d break offs %d raids %d "
                "ejected %d spent %d builder retreats %d stragglers %d "
                "reinforced %d squad waits %d sweeps %d fire steps %d\n", p,
                p == plain_seat ? " (plain)" : "",
                TAK_AI_DebugCount(p, TAK_AI_COUNT_STRIKES),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_HELD),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_BREAK_OFFS),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_RAIDS),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_EJECTED),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_SPENT),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_BUILDER_RETREATS),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_STRAGGLERS),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_REINFORCED),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_SQUAD_WAITS),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_SWEEPS),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_FIRE_STEPS));
        fprintf(stderr, "duel:   seat %d rides %d, %d set ashore\n", p,
                TAK_AI_DebugCount(p, TAK_AI_COUNT_RIDES), TAK_AI_DebugCount(p, TAK_AI_COUNT_ASHORE));
        fprintf(stderr, "duel:   seat %d walker seconds over the water %lld, most at once %d, "
                "buildings %d at the end of %d at most, ferries sunk %d\n", p,
                (long long)tally->over_s[p], tally->over_peak[p], tally->buildings_end[p],
                tally->buildings[p], TAK_AI_DebugCount(p, TAK_AI_COUNT_FERRIES_SUNK));
        fprintf(stderr, "duel:   seat %d monarch %s, %lld s past 1280 px of home, sent home %d, "
                "took secondary %d special %d\n", p,
                tally->monarch_lost[p] ? "lost" : "standing",
                (long long)tally->monarch_far_s[p],
                TAK_AI_DebugCount(p, TAK_AI_COUNT_MONARCH_HOME),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_ARMED_SECONDARY),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_ARMED_SPECIAL));
        fprintf(stderr, "duel:   seat %d escorts %d pressed on %d held ground %d "
                "regrouped %d ferries %d landings %d first ashore at %d s\n", p,
                TAK_AI_DebugCount(p, TAK_AI_COUNT_ESCORTS),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_PRESSED),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_HOLDS),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_REGROUPED),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_FERRIES),
                TAK_AI_DebugCount(p, TAK_AI_COUNT_LANDINGS),
                TAK_AI_DebugFirstLanding(p) >= 0 ? TAK_AI_DebugFirstLanding(p) / 60 : -1);
        int secs = world->skirmish_elapsed_ticks / 60;
        int64_t fs = tally->home_s[p] + tally->away_s[p];
        fprintf(stderr, "duel:   seat %d lodestones on average %d.%02d of %d pads, at "
                "5/10/15/20 min %d %d %d %d, fighters at home %d%% of the time, "
                "standing worth %lld\n", p,
                secs > 0 ? tally->lode_seconds[p] / secs : 0,
                secs > 0 ? tally->lode_seconds[p] * 100 / secs % 100 : 0,
                tally->pads, tally->lodes_at[p][0], tally->lodes_at[p][1],
                tally->lodes_at[p][2], tally->lodes_at[p][3],
                fs > 0 ? (int)(tally->home_s[p] * 100 / fs) : 0,
                (long long)tally->standing[p]);
        duel_print_mix(p == plain_seat ? "plain" : "with", tally->raised[p]);
        fprintf(stderr, "duel:   seat %d transports raised %d yards %d, builder seconds "
                "%lld with %d.%02d movers within 96 px, builders stuck %d.%d%%, movers "
                "stuck %lld s, %d buildings mean gap %d px and %d touching\n", p,
                tally->transports[p], tally->yards[p], (long long)tally->builder_s[p],
                tally->builder_s[p] ? (int)(tally->crowd[p] / tally->builder_s[p]) : 0,
                tally->builder_s[p] ? (int)(tally->crowd[p] * 100 / tally->builder_s[p] % 100) : 0,
                tally->builder_s[p] ? (int)(tally->builder_stuck_s[p] * 100 / tally->builder_s[p]) : 0,
                tally->builder_s[p] ? (int)(tally->builder_stuck_s[p] * 1000 / tally->builder_s[p] % 10) : 0,
                (long long)tally->mover_stuck_s[p], tally->buildings[p],
                tally->buildings[p] ? (int)(tally->gap_sum[p] / tally->buildings[p]) : 0,
                tally->touching[p]);
    }
    InGame_DebugPlayWithoutHumans(0);
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
}

/* ── The computer on the remastered battlefield (A-011) ────────────── */

static int corpse_find_clear_ground(const GameWorld *world,
                                    int32_t near_x, int32_t near_y,
                                    int half_px, int32_t *out_x,
                                    int32_t *out_y);

TEST(ai_duel_tactics_against_none) {
    const char *ask = getenv("TAK_AI_DUEL");
    if (!ask || atoi(ask) <= 0) return;
    /* TAK_AI_DUEL_ARCHIVES=1 plays off the archives alone, as a player's
     * folder does, rather than the extracted tree. */
    const char *arc = getenv("TAK_AI_DUEL_ARCHIVES");
    if ((arc && atoi(arc) ? mount_iron_plague() : setup_vfs()) != 0)
        SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    int minutes = atoi(ask);
    const char *m = getenv("TAK_AI_DUEL_MASK");
    int mask = m ? atoi(m) : TAK_AI_TACTIC_ALL;
    const char *g = getenv("TAK_AI_DUEL_GAMES");
    int games = g && atoi(g) > 0 ? atoi(g) : 2;
    /* What the plain seat keeps, none by default, and whether both play
     * the remastered battlefield rules (D-036). */
    const char *b = getenv("TAK_AI_DUEL_BASE");
    int base = b ? atoi(b) : 0;
    const char *r = getenv("TAK_AI_DUEL_REMASTERED");
    int remastered = r && atoi(r) != 0;
    int32_t with_k = 0, with_l = 0, plain_k = 0, plain_l = 0;
    int with_wins = 0, plain_wins = 0, with_ahead = 0, plain_ahead = 0;
    int with_mlost = 0, plain_mlost = 0;
    int64_t with_far = 0, plain_far = 0;
    int64_t with_lode = 0, plain_lode = 0;
    int64_t with_home = 0, with_away = 0, plain_home = 0, plain_away = 0;
    static DuelTally tally;
    static int with_raised[DUEL_DEFS], plain_raised[DUEL_DEFS];
    memset(with_raised, 0, sizeof(with_raised));
    memset(plain_raised, 0, sizeof(plain_raised));
    const char *first = getenv("TAK_AI_DUEL_FIRST");
    int s0 = first && atoi(first) > 0 ? atoi(first) : 1;
    const char *only = getenv("TAK_AI_DUEL_PLAIN");
    for (int s = s0; s < s0 + games; s++) {
        for (int plain = 1; plain <= 2; plain++) {
            if (only && atoi(only) > 0 && atoi(only) != plain) continue;
            int32_t kills[3] = { 0 }, losses[3] = { 0 };
            int winner = 0;
            ai_duel_once(&platform, plain, mask, base, remastered, minutes,
                         (uint32_t)(s * 7919), kills, losses, &winner, &tally);
            int with = 3 - plain;
            with_k += kills[with];   with_l += losses[with];
            plain_k += kills[plain]; plain_l += losses[plain];
            if (winner == with) with_wins++;
            if (winner == plain) plain_wins++;
            /* A game still on at the end goes to whoever has more standing. */
            if (winner == 0 && tally.standing[with] > tally.standing[plain]) with_ahead++;
            if (winner == 0 && tally.standing[plain] > tally.standing[with]) plain_ahead++;
            with_lode += tally.lode_seconds[with];
            plain_lode += tally.lode_seconds[plain];
            with_mlost += tally.monarch_lost[with];
            plain_mlost += tally.monarch_lost[plain];
            with_far += tally.monarch_far_s[with];
            plain_far += tally.monarch_far_s[plain];
            with_home += tally.home_s[with];   with_away += tally.away_s[with];
            plain_home += tally.home_s[plain]; plain_away += tally.away_s[plain];
            for (int k = 0; k < DUEL_DEFS; k++) {
                with_raised[k] += tally.raised[with][k];
                plain_raised[k] += tally.raised[plain][k];
            }
        }
    }
    printf("(mask %d against %d%s over %d games of %d minutes: with killed %d "
           "lost %d won %d ahead %d lodestone minutes %lld, without killed %d "
           "lost %d won %d ahead %d lodestone minutes %lld) ", mask, base,
           remastered ? " remastered" : "", games * 2, minutes,
           with_k, with_l, with_wins, with_ahead, (long long)(with_lode / 60),
           plain_k, plain_l, plain_wins, plain_ahead, (long long)(plain_lode / 60));
    fprintf(stderr, "duel: monarchs lost with %d without %d, monarch seconds past "
            "1280 px of home with %lld without %lld, won or ahead with %d without %d\n",
            with_mlost, plain_mlost, (long long)with_far, (long long)plain_far,
            with_wins + with_ahead, plain_wins + plain_ahead);
    fprintf(stderr, "duel: fighters at home %d%% of the time with, %d%% without\n",
            with_home + with_away > 0 ? (int)(with_home * 100 / (with_home + with_away)) : 0,
            plain_home + plain_away > 0 ? (int)(plain_home * 100 / (plain_home + plain_away)) : 0);
    duel_print_mix("all games, with", with_raised);
    duel_print_mix("all games, plain", plain_raised);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A measuring tool, not a case. TAK_AI_MONARCH_DUEL=<duels> sets two
 * monarchs of one kingdom on each other in the open on Two Castles, one
 * taking its attacks as a computer's unit does and one keeping its
 * first, for each kingdom of TAK_AI_MONARCH_DUEL_SIDES ("0,1,2,3,7" when
 * unset), each duel with the seats swapped, and prints who stood. Both
 * seats are human, so nothing but the choice of attack differs. */
static int monarch_duel_once(TAK_Platform *platform, int side, int chooser,
                             uint32_t seed, int *ticks, int *hp_left) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.seed = seed;
    cfg.monarch_expendable = 1;
    for (int k = 0; k < 2; k++) {
        cfg.players[k].kind = TAK_SLOT_HUMAN;
        cfg.players[k].side = side;
        cfg.players[k].color = k;
    }
    *ticks = 0;
    *hp_left = 0;
    if (World_BeginLoad(platform, &cfg, cfg.map_name, "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    GameWorld *world = World_Get();
    int winner = -1;
    if (next == GAMESTATE_IN_GAME && world && InGame_Init(platform) == 0) {
        InGame_DebugPlayWithoutHumans(1);
        int m[3] = { -1, hostility_monarch_of(1), hostility_monarch_of(2) };
        int32_t ax = 0, ay = 0, bx = 0, by = 0, x = 0, y = 0;
        if (m[1] >= 0 && m[2] >= 0 && hostility_start_of(world, 1, &ax, &ay) == 0 &&
            hostility_start_of(world, 2, &bx, &by) == 0 &&
            corpse_find_clear_ground(world, (ax + bx) / 2, (ay + by) / 2, 128, &x, &y)) {
            /* In each other's sight, the seed setting which side of whom. */
            int32_t off = (seed & 1) ? 96 : -96;
            Units_DebugPlace(m[1], x - off, y);
            Units_DebugPlace(m[2], x + off, y);
            winner = 0;
            for (int t = 0; t < 5 * 60 * 60 && winner == 0; t += 60) {
                int count = 0;
                const Unit *units = Units_GetActive(&count);
                int up[3] = { 0, 0, 0 };
                for (int p = 1; p <= 2; p++)
                    up[p] = units[m[p]].alive == UNIT_ALIVE_ACTIVE;
                if (!up[1] || !up[2]) {
                    winner = up[1] ? 1 : up[2] ? 2 : 3;
                    *ticks = t;
                    *hp_left = up[1] ? units[m[1]].health : up[2] ? units[m[2]].health : 0;
                    break;
                }
                for (int p = 1; p <= 2; p++) {
                    const Unit *u = &units[m[p]];
                    if (u->cmd_kind != UNIT_CMD_ATTACK || u->target != m[3 - p])
                        Units_CommandAttackUnit(m[p], m[3 - p]);
                    if (p == chooser) TAK_AI_DebugPickArms(m[p]);
                }
                InGame_DebugRunSimTicks(60);
            }
        }
        InGame_DebugPlayWithoutHumans(0);
        InGame_Shutdown();
    }
    Loading_Shutdown();
    World_End(platform);
    return winner;
}

TEST(ai_monarch_duel_against_its_first_attack) {
    const char *ask = getenv("TAK_AI_MONARCH_DUEL");
    if (!ask || atoi(ask) <= 0) return;
    if (mount_iron_plague() != 0) SKIP("no game dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    int duels = atoi(ask);
    const char *list = getenv("TAK_AI_MONARCH_DUEL_SIDES");
    if (!list || !*list) list = "0,1,2,3,7";
    int all_with = 0, all_plain = 0, all = 0;
    for (const char *c = list; *c; ) {
        int side = atoi(c);
        int with = 0, plain = 0, neither = 0;
        int64_t with_t = 0, with_hp = 0;
        for (int d = 0; d < duels; d++) {
            for (int chooser = 1; chooser <= 2; chooser++) {
                int ticks = 0, hp = 0;
                int w = monarch_duel_once(&platform, side, chooser,
                                          (uint32_t)(d * 7919 + chooser), &ticks, &hp);
                if (w == chooser) { with++; with_t += ticks; with_hp += hp; }
                else if (w == 3 - chooser) plain++;
                else neither++;
                fprintf(stderr, "monarch duel: side %d duel %d chooser seat %d: winner %d "
                        "after %d s with %d hp\n", side, d, chooser, w, ticks / 60, hp);
            }
        }
        fprintf(stderr, "monarch duel: side %d: the chooser won %d, the first attack %d, "
                "neither %d, the chooser's wins took %d s on average with %d hp left\n",
                side, with, plain, neither, with ? (int)(with_t / with / 60) : 0,
                with ? (int)(with_hp / with) : 0);
        all_with += with;
        all_plain += plain;
        all += 2 * duels;
        while (*c && *c != ',') c++;
        if (*c == ',') c++;
    }
    printf("(monarch duels: the chooser won %d, the first attack %d, of %d) ",
           all_with, all_plain, all);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A measuring tool, not a case. TAK_AI_RUSH=<minute> plays a human seat
 * against a computer with Monarch Expendable off on Two Castles
 * (TAK_AI_RUSH_MAP). At that minute the human's monarch and an early
 * army of TAK_AI_RUSH_ARMY troops (eight) go for the computer's monarch
 * wherever it stands, and they play on six minutes or to a monarch's
 * fall. Each game is played with the computer's behaviours as
 * TAK_AI_RUSH_MASK (all) and as TAK_AI_RUSH_BASE (all but A-017 and the
 * choice of attack), over TAK_AI_RUSH_GAMES seeds (3) on both starts,
 * for each kingdom of TAK_AI_RUSH_SIDES ("0,1,2,3,7"), the rusher of the
 * same kingdom. It prints how often the computer's monarch stood. */
/* A walking melee troop of the kingdom, Creon's as well. */
static int rush_troop_def(int side) {
    if (side != TAK_SIDE_CREON) return hostility_combat_def_for_side(side);
    int n = Units_GetDefCount();
    for (int i = 0; i < n; i++) {
        const UnitDef *d = Units_GetDef(i);
        if (!d || strncmp(d->category, "CRE", 3) != 0 || !strstr(d->category, "MELEE")) continue;
        if (d->max_velocity <= 0.0f || d->num_weapons <= 0 || d->can_fly) continue;
        if ((d->cap_flags & UNIT_CAP_BUILDER) || strstr(d->category, "Monarch")) continue;
        return i;
    }
    return hostility_combat_def_for_side(TAK_SIDE_ARAMON);
}

static int rush_once(TAK_Platform *platform, int side, int mask, int minute, int army,
                     uint32_t seed, int ai_seat, int *rusher_lost, int *ai_far_s) {
    const char *map = getenv("TAK_AI_RUSH_MAP");
    if (!map || !*map) map = "two castles";
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, map, sizeof(cfg.map_name) - 1);
    cfg.seed = seed;
    cfg.monarch_expendable = 0;
    int rs = 3 - ai_seat;
    for (int k = 0; k < 2; k++) {
        cfg.players[k].side = side;
        cfg.players[k].color = k;
    }
    cfg.players[ai_seat - 1].kind = TAK_SLOT_AI;
    cfg.players[ai_seat - 1].ai_difficulty = 2;
    cfg.players[rs - 1].kind = TAK_SLOT_HUMAN;
    *rusher_lost = 0;
    *ai_far_s = 0;
    if (World_BeginLoad(platform, &cfg, map, "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    GameWorld *world = World_Get();
    int stood = -1;
    if (next == GAMESTATE_IN_GAME && world && InGame_Init(platform) == 0) {
        TAK_AI_DebugSetTactics(ai_seat, mask);
        InGame_DebugPlayWithoutHumans(1);
        int troop = rush_troop_def(side);
        int32_t hx = 0, hy = 0, ax = 0, ay = 0;
        hostility_start_of(world, ai_seat, &ax, &ay);
        int rusher = hostility_monarch_of(rs);
        int band[16], n = 0;
        const int end = (minute + 6) * 3600;
        for (int t = 0; t < end && !world->skirmish_game_over; t += 60) {
            int count = 0;
            const Unit *units = Units_GetActive(&count);
            int target = hostility_monarch_of(ai_seat);
            if (target >= 0) {
                int64_t dx = units[target].world_x - ax, dy = units[target].world_y - ay;
                if (dx * dx + dy * dy > 1280 * 1280) (*ai_far_s)++;
            }
            if (t == minute * 3600 && rusher >= 0 && troop >= 0) {
                hx = units[rusher].world_x;
                hy = units[rusher].world_y;
                band[n++] = rusher;
                for (int k = 0; k < army && n < 16; k++) {
                    int h = Units_Spawn(troop, rs, rs - 1, hx + 48 * (k % 4) - 72,
                                        hy + 48 * (k / 4) + 64);
                    if (h >= 0) band[n++] = h;
                }
                units = Units_GetActive(&count);
            }
            for (int k = 0; t >= minute * 3600 && target >= 0 && k < n; k++) {
                const Unit *u = &units[band[k]];
                if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != rs) continue;
                if (u->cmd_kind == UNIT_CMD_ATTACK && u->target == target) continue;
                if (Fog_IsVisibleForPlayer(world, rs, units[target].world_x,
                                           units[target].world_y))
                    Units_CommandAttackUnit(band[k], target);
                else if (u->cmd_kind != UNIT_CMD_ATTACK)
                    Units_CommandMoveUnit(band[k], units[target].world_x, units[target].world_y);
            }
            InGame_DebugRunSimTicks(60);
        }
        int count = 0;
        const Unit *units = Units_GetActive(&count);
        stood = hostility_monarch_of(ai_seat) >= 0;
        *rusher_lost = hostility_monarch_of(rs) < 0;
        (void)units;
        InGame_DebugPlayWithoutHumans(0);
        InGame_Shutdown();
    }
    Loading_Shutdown();
    World_End(platform);
    return stood;
}

TEST(ai_rush_on_the_computers_monarch) {
    const char *ask = getenv("TAK_AI_RUSH");
    if (!ask || atoi(ask) <= 0) return;
    if (mount_iron_plague() != 0) SKIP("no game dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    int minute = atoi(ask);
    const char *a = getenv("TAK_AI_RUSH_ARMY");
    int army = a && atoi(a) > 0 ? atoi(a) : 8;
    const char *g = getenv("TAK_AI_RUSH_GAMES");
    int games = g && atoi(g) > 0 ? atoi(g) : 3;
    const char *m = getenv("TAK_AI_RUSH_MASK");
    const char *b = getenv("TAK_AI_RUSH_BASE");
    int masks[2] = { m ? atoi(m) : TAK_AI_TACTIC_ALL,
                     b ? atoi(b) : TAK_AI_TACTIC_ALL & ~(TAK_AI_TACTIC_MONARCH |
                                                         TAK_AI_TACTIC_WEAPONS) };
    const char *list = getenv("TAK_AI_RUSH_SIDES");
    if (!list || !*list) list = "0,1,2,3,7";
    int stood[2] = { 0, 0 }, rushers_lost[2] = { 0, 0 }, played[2] = { 0, 0 };
    int64_t far[2] = { 0, 0 };
    for (const char *c = list; *c; ) {
        int side = atoi(c);
        for (int s = 1; s <= games; s++) {
            for (int ai_seat = 1; ai_seat <= 2; ai_seat++) {
                for (int v = 0; v < 2; v++) {
                    int rl = 0, fs = 0;
                    int r = rush_once(&platform, side, masks[v], minute, army,
                                      (uint32_t)(s * 7919), ai_seat, &rl, &fs);
                    if (r < 0) continue;
                    played[v]++;
                    stood[v] += r;
                    rushers_lost[v] += rl;
                    far[v] += fs;
                    fprintf(stderr, "rush: side %d seed %d computer seat %d mask %d: its monarch "
                            "%s, the rusher's %s, %d s past 1280 px of home\n", side, s,
                            ai_seat, masks[v], r ? "stood" : "fell", rl ? "fell" : "stood", fs);
                }
            }
        }
        while (*c && *c != ',') c++;
        if (*c == ',') c++;
    }
    fprintf(stderr, "rush: mask %d: the computer's monarch stood %d of %d, the rusher's fell "
            "%d, %lld s past 1280 px; mask %d: stood %d of %d, the rusher's fell %d, %lld s\n",
            masks[0], stood[0], played[0], rushers_lost[0], (long long)far[0],
            masks[1], stood[1], played[1], rushers_lost[1], (long long)far[1]);
    printf("(rush at minute %d: with %d of %d stood, without %d of %d) ", minute,
           stood[0], played[0], stood[1], played[1]);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* The length of (dx, dy), rounded up. */
static int32_t lure_dist(int64_t dx, int64_t dy) {
    int32_t e = 0;
    while ((int64_t)e * e < dx * dx + dy * dy) e++;
    return e;
}

/* A measuring tool, not a case. TAK_AI_LURE=<minute> plays an Aramon seat
 * against a Veruna one on Two Castles. At that minute, or once he stands
 * idle with TAK_AI_LURE_IDLE, Kirenna is set TAK_AI_LURE_PASS px (160) from
 * Elsin, strikes him for four seconds unless she was set further, and walks
 * home, where six troops of hers stand. Elsin is a computer's, or the
 * player's own on its default stance with TAK_AI_LURE_HUMAN=1, and
 * TAK_AI_LURE_NOLOS=1 plays with line of sight off. For Monarch Expendable
 * off and on over TAK_AI_LURE_GAMES seeds (3) it prints how far he follows. */
static int lure_once(TAK_Platform *platform, int minute, int human, int expendable,
                     uint32_t seed, int *closest, int *fell, int *base_s,
                     int *chase_s, int *far) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.seed = seed;
    cfg.monarch_expendable = expendable;
    if (getenv("TAK_AI_LURE_NOLOS")) cfg.line_of_sight = 0;
    cfg.players[0].side = TAK_SIDE_ARAMON;
    cfg.players[1].side = TAK_SIDE_VERUNA;
    for (int k = 0; k < 2; k++) cfg.players[k].color = k;
    cfg.players[0].kind = human ? TAK_SLOT_HUMAN : TAK_SLOT_AI;
    cfg.players[0].ai_difficulty = 2;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    *closest = 1 << 30;
    *fell = *base_s = *chase_s = *far = 0;
    if (World_BeginLoad(platform, &cfg, cfg.map_name, "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    GameWorld *world = World_Get();
    int ran = -1;
    if (next == GAMESTATE_IN_GAME && world && InGame_Init(platform) == 0) {
        InGame_DebugPlayWithoutHumans(1);
        int32_t bx = 0, by = 0, hx = 0, hy = 0;
        hostility_start_of(world, 2, &bx, &by);
        hostility_start_of(world, 1, &hx, &hy);
        int elsin = hostility_monarch_of(1), kirenna = hostility_monarch_of(2);
        int troop = hostility_combat_def_for_side(TAK_SIDE_VERUNA);
        InGame_DebugRunSimTicks(minute * 3600);
        int count = 0;
        const Unit *units = Units_GetActive(&count);
        for (int w = 0; getenv("TAK_AI_LURE_IDLE") && elsin >= 0 && w < 180 &&
                        units[elsin].alive == UNIT_ALIVE_ACTIVE &&
                        units[elsin].cmd_kind != UNIT_CMD_NONE; w++) {
            InGame_DebugRunSimTicks(60);
            units = Units_GetActive(&count);
        }
        if (elsin >= 0 && kirenna >= 0 && units[elsin].alive == UNIT_ALIVE_ACTIVE) {
            ran = 0;
            for (int k = 0; k < 6 && troop >= 0; k++)
                Units_Spawn(troop, 2, 1, bx + 48 * (k % 3) - 48, by + 48 * (k / 3) - 24);
            /* Kirenna on the side of him nearer her home. */
            const char *ps = getenv("TAK_AI_LURE_PASS");
            int32_t off = ps && atoi(ps) > 0 ? atoi(ps) : 0;
            int64_t dx = bx - units[elsin].world_x, dy = by - units[elsin].world_y;
            int32_t len = 1;
            while ((int64_t)len * len < dx * dx + dy * dy) len++;
            int32_t kx = units[elsin].world_x + (int32_t)(dx * (off ? off : 160) / len);
            int32_t ky = units[elsin].world_y + (int32_t)(dy * (off ? off : 160) / len);
            int32_t gx = kx, gy = ky;
            corpse_find_clear_ground(world, kx, ky, 64, &gx, &gy);
            Units_DebugPlace(kirenna, gx, gy);
            if (off) Units_OrderStop(kirenna);
            else Units_CommandAttackUnit(kirenna, elsin);
            for (int s = 0; s < 150; s++) {
                if (s == 4) Units_CommandMoveUnit(kirenna, bx, by);
                InGame_DebugRunSimTicks(60);
                units = Units_GetActive(&count);
                if (units[elsin].alive != UNIT_ALIVE_ACTIVE) { *fell = 1; break; }
                int32_t e = lure_dist(units[elsin].world_x - bx, units[elsin].world_y - by);
                int32_t o = lure_dist(units[elsin].world_x - hx, units[elsin].world_y - hy);
                if (e < *closest) *closest = e;
                if (e < 640) (*base_s)++;
                if (o > *far) *far = o;
                if (units[elsin].target == kirenna) (*chase_s)++;
            }
        }
        InGame_DebugPlayWithoutHumans(0);
        InGame_Shutdown();
    }
    Loading_Shutdown();
    World_End(platform);
    return ran;
}

TEST(ai_monarch_follows_a_lure) {
    const char *ask = getenv("TAK_AI_LURE");
    if (!ask || atoi(ask) <= 0) return;
    if (mount_iron_plague() != 0) SKIP("no game dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    const char *hu = getenv("TAK_AI_LURE_HUMAN");
    int human = hu && atoi(hu) != 0;
    const char *g = getenv("TAK_AI_LURE_GAMES");
    int games = g && atoi(g) > 0 ? atoi(g) : 3;
    for (int exp = 0; exp <= 1; exp++) {
        int fell = 0, inside = 0, played = 0;
        for (int s = 1; s <= games; s++) {
            int closest = 0, f = 0, base_s = 0, chase_s = 0, far = 0;
            if (lure_once(&platform, atoi(ask), human, exp, (uint32_t)(s * 7919),
                          &closest, &f, &base_s, &chase_s, &far) < 0) continue;
            played++;
            fell += f;
            inside += base_s > 0;
            fprintf(stderr, "lure: %s Elsin, expendable %d, seed %d: on her %d s, %d px from "
                    "his home at most, came within %d px of hers, %d s inside 640 px, %s\n",
                    human ? "the player's" : "a computer's", exp, s, chase_s, far, closest,
                    base_s, f ? "fell" : "stood");
        }
        fprintf(stderr, "lure: expendable %d: into her base in %d of %d, fell in %d\n",
                exp, inside, played, fell);
    }
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A measuring tool, not a case. TAK_AI_STARVE=<minute> plays two computer
 * seats of one kingdom on Two Castles and at that minute takes seat 2's
 * lodestones, its fighters and its pool, the aftermath of a lost battle.
 * For each kingdom of TAK_AI_STARVE_SIDES ("0,1,2,3,7") over
 * TAK_AI_STARVE_GAMES seeds (1) it prints its producers every 15 s, what
 * it made in the five minutes after and how long every one stood idle. */
static void starve_once(TAK_Platform *platform, int side, int minute, uint32_t seed,
                        int *made, int *idle_s) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.seed = seed;
    for (int k = 0; k < 2; k++) {
        cfg.players[k].kind = TAK_SLOT_AI;
        cfg.players[k].ai_difficulty = 2;
        cfg.players[k].side = side;
        cfg.players[k].color = k;
    }
    *made = *idle_s = 0;
    if (World_BeginLoad(platform, &cfg, cfg.map_name, "aramon") != 0) return;
    if (Loading_Init(platform) != 0) return;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    GameWorld *world = World_Get();
    if (next == GAMESTATE_IN_GAME && world && InGame_Init(platform) == 0) {
        InGame_DebugPlayWithoutHumans(1);
        const int start = minute * 60, end = start + 300;
        int built0 = 0;
        for (int s = 0; s < end && !world->skirmish_game_over; s++) {
            int count = 0;
            const Unit *units = Units_GetActive(&count);
            if (s == start) {
                for (int i = 0; i < count; i++) {
                    const UnitDef *d = Units_GetDef(units[i].def_idx);
                    if (units[i].alive != UNIT_ALIVE_ACTIVE || units[i].player_id != 2 ||
                        !d || d->commander || (d->cap_flags & UNIT_CAP_BUILDER)) continue;
                    if (d->mogrium_income_per_sec >= 0.01f ||
                        (d->max_velocity > 0.0f && d->num_weapons > 0))
                        Units_DebugKillHandle(i);
                }
                world->economy.players[1].mana = 0.0f;
                built0 = world->stats[2].units_built;
            }
            InGame_DebugRunSimTicks(60);
            units = Units_GetActive(&count);
            int fac = 0, idle = 0, army = 0;
            for (int i = 0; i < count; i++) {
                const Unit *u = &units[i];
                if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != 2) continue;
                const UnitDef *d = Units_GetDef(u->def_idx);
                if (!d) continue;
                if (d->max_velocity > 0.0f && d->num_weapons > 0 && !d->commander) army++;
                if (d->max_velocity > 0.0f || u->under_construction ||
                    !TAK_AI_DebugIsProductionStructure(u->def_idx)) continue;
                fac++;
                idle += u->cmd_kind == UNIT_CMD_NONE && u->build_target < 0;
            }
            if (s >= start && fac > 0 && idle == fac) (*idle_s)++;
            if (s % 15 == 0 && s >= start - 60)
                fprintf(stderr, "starve: side %d seed %u t %d s mana %d/%d income %d spend %d "
                        "share %.2f factories %d idle %d army %d built %d\n",
                        side, (unsigned)seed, s, Economy_GetMana(&world->economy, 2),
                        Economy_GetMaxMana(&world->economy, 2),
                        Economy_GetIncome(&world->economy, 2),
                        Economy_GetSpend(&world->economy, 2),
                        (double)Economy_GetShare(&world->economy, 2), fac, idle, army,
                        world->stats[2].units_built);
        }
        *made = world->stats[2].units_built - built0;
        InGame_DebugPlayWithoutHumans(0);
        InGame_Shutdown();
    }
    Loading_Shutdown();
    World_End(platform);
}

TEST(ai_starved_seat_trains_again) {
    const char *ask = getenv("TAK_AI_STARVE");
    if (!ask || atoi(ask) <= 0) return;
    if (mount_iron_plague() != 0) SKIP("no game dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    const char *g = getenv("TAK_AI_STARVE_GAMES");
    int games = g && atoi(g) > 0 ? atoi(g) : 1;
    const char *list = getenv("TAK_AI_STARVE_SIDES");
    if (!list || !*list) list = "0,1,2,3,7";
    for (const char *c = list; *c; ) {
        int side = atoi(c);
        for (int s = 1; s <= games; s++) {
            int made = 0, idle = 0;
            starve_once(&platform, side, atoi(ask), (uint32_t)(s * 7919), &made, &idle);
            fprintf(stderr, "starve: side %d seed %d: %d made in the five minutes after, "
                    "every producer idle %d s of them\n", side, s, made, idle);
        }
        while (*c && *c != ',') c++;
        if (*c == ',') c++;
    }
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

TEST(skirmish_ai_full_progression) {
    if (setup_vfs() != 0) SKIP("no data dir");

    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }

    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 0;
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.players[1].ai_difficulty = 2;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));

    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);

    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(1, world->loaded);
    ASSERT_EQ_INT(1, world->cfg.line_of_sight);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int local_monarch = -1, ai_monarch = -1;
    for (int i = 0; i < unit_count; i++) {
        const UnitDef *def = Units_GetDef(units[i].def_idx);
        if (!def || !strstr(def->category, "Monarch")) continue;
        if (units[i].player_id == 1) local_monarch = i;
        if (units[i].player_id == 2) ai_monarch = i;
    }
    ASSERT(local_monarch >= 0);
    ASSERT(ai_monarch >= 0);
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    int ai_cap0   = Economy_GetMaxMana(&world->economy, 2);
    int ai_regen0 = Economy_GetRegenRate(&world->economy, 2);
    ASSERT(ai_cap0 > 0);   /* monarch seeded the AI pool */
    int local_monarch_hp0 = units[local_monarch].health;

    /* Stage flags — each flips exactly once, with a timeline print. */
    int econ_handle = -1, econ_done = 0;
    int factory_handle = -1, factory_done = 0;
    int troop_handle = -1, troop_done = 0;
    int troop_moved = 0, saw_troop_moving_anim = 0;
    int contact = 0, combat_damage = 0, saw_attack_anim = 0;
    int32_t troop_home_x = 0, troop_home_y = 0;

    /* Invariant counters. */
    int walk_violations = 0;
    int proj_range_violations = 0;
    int damage_locality_violations = 0;

    static uint8_t proj_prev_alive[PROGRESSION_PROJ_CAP];
    memset(proj_prev_alive, 0, sizeof(proj_prev_alive));
    int prev_local_hp = local_monarch_hp0;

    const int BATCH = 10;
    const int MAX_TICKS = 60 * 60 * 12;   /* 12 sim-minutes budget */
    int ticks = 0;
    for (; ticks < MAX_TICKS; ticks += BATCH) {
        InGame_DebugRunSimTicks(BATCH);
        if (world->skirmish_game_over) break;
        units = Units_GetActive(&unit_count);

        /* ── Invariant: mobile units stand on walkable terrain ── */
        for (int i = 0; i < unit_count; i++) {
            const Unit *u = &units[i];
            if (u->alive != UNIT_ALIVE_ACTIVE) continue;
            const UnitDef *d = Units_GetDef(u->def_idx);
            if (!d || d->max_velocity <= 0.0f) continue;
            if (d->can_fly) continue;   /* flyers ignore terrain */
            if (!Terrain_IsWalkable(world, u->world_x, u->world_y,
                                    test_unit_walk_slope(world, d))) {
                if (walk_violations < 5) {
                    fprintf(stderr,
                        "progression: tick %d: %s (h=%d) on blocked "
                        "terrain at (%d,%d)\n",
                        ticks, d->unitname, i, u->world_x, u->world_y);
                }
                walk_violations++;
            }
        }

        /* ── Invariant: projectiles spawn within weapon range ── */
        int pcount = 0;
        const Projectile *projs = Units_GetProjectiles(&pcount);
        if (pcount > PROGRESSION_PROJ_CAP) pcount = PROGRESSION_PROJ_CAP;
        for (int i = 0; i < pcount; i++) {
            const Projectile *p = &projs[i];
            if (p->alive && !proj_prev_alive[i]) {
                if (p->shooter >= 0 && p->shooter < unit_count &&
                    p->target >= 0 && p->target < unit_count) {
                    const Unit *s = &units[p->shooter];
                    const Unit *t = &units[p->target];
                    const UnitDef *sd = Units_GetDef(s->def_idx);
                    int64_t dx = (int64_t)t->world_x - s->world_x;
                    int64_t dy = (int64_t)t->world_y - s->world_y;
                    int64_t lim = (int64_t)test_max_weapon_range(sd) + 96;
                    if (dx * dx + dy * dy > lim * lim) {
                        if (proj_range_violations < 5) {
                            fprintf(stderr,
                                "progression: tick %d: projectile from "
                                "%s beyond range (d2=%lld lim=%lld)\n",
                                ticks, sd ? sd->unitname : "?",
                                (long long)(dx * dx + dy * dy),
                                (long long)(lim * lim));
                        }
                        proj_range_violations++;
                    }
                }
            }
            proj_prev_alive[i] = p->alive;
        }

        /* ── Invariant: local monarch damage has a plausible source ── */
        if (local_monarch < unit_count &&
            units[local_monarch].alive == UNIT_ALIVE_ACTIVE) {
            int hp = units[local_monarch].health;
            if (hp < prev_local_hp) {
                int found_source = 0;
                for (int i = 0; i < unit_count && !found_source; i++) {
                    const Unit *u = &units[i];
                    if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != 2)
                        continue;
                    const UnitDef *d = Units_GetDef(u->def_idx);
                    int64_t dx = (int64_t)u->world_x
                               - units[local_monarch].world_x;
                    int64_t dy = (int64_t)u->world_y
                               - units[local_monarch].world_y;
                    int64_t lim = (int64_t)test_max_weapon_range(d) + 64;
                    if (dx * dx + dy * dy <= lim * lim) found_source = 1;
                }
                for (int i = 0; i < pcount && !found_source; i++) {
                    if (projs[i].alive &&
                        projs[i].target == local_monarch) found_source = 1;
                }
                if (!found_source) {
                    if (damage_locality_violations < 5) {
                        fprintf(stderr,
                            "progression: tick %d: monarch damaged with "
                            "no enemy in range\n", ticks);
                    }
                    damage_locality_violations++;
                }
            }
            prev_local_hp = hp;
        }

        /* ── Stage machine ── */
        for (int i = 0; i < unit_count; i++) {
            const Unit *u = &units[i];
            if (u->player_id != 2) continue;
            if (u->alive != UNIT_ALIVE_ACTIVE) continue;
            const UnitDef *d = Units_GetDef(u->def_idx);
            if (!d) continue;
            int is_monarch = strstr(d->category, "Monarch") != NULL;
            int is_econ = !is_monarch &&
                          !(d->cap_flags & UNIT_CAP_BUILDER) &&
                          (d->mogrium_storage > 0 ||
                           d->mogrium_income_per_sec > 0.0f ||
                           d->max_mana > 0 ||
                           d->mana_recharge_per_sec > 0.0f ||
                           strstr(d->unitname, "LODE") != NULL);
            int is_factory = !is_econ && !is_monarch &&
                             d->max_velocity <= 0.0f &&
                             (d->cap_flags & UNIT_CAP_BUILDER);
            int is_troop = !is_monarch &&
                           d->max_velocity > 0.0f && d->num_weapons > 0;

            if (is_econ && econ_handle < 0) {
                econ_handle = i;
                fprintf(stderr, "progression: tick %d: economy build "
                        "started (%s)\n", ticks, d->unitname);
            }
            if (is_econ && i == econ_handle && !econ_done &&
                !u->under_construction && u->health >= u->max_health) {
                econ_done = 1;
                fprintf(stderr, "progression: tick %d: economy complete; "
                        "cap %d→%d regen %d→%d\n", ticks,
                        ai_cap0, Economy_GetMaxMana(&world->economy, 2),
                        ai_regen0, Economy_GetRegenRate(&world->economy, 2));
            }
            if (is_factory && factory_handle < 0) {
                factory_handle = i;
                fprintf(stderr, "progression: tick %d: production "
                        "structure started (%s)\n", ticks, d->unitname);
            }
            if (is_factory && i == factory_handle && !factory_done &&
                !u->under_construction && u->health >= u->max_health) {
                factory_done = 1;
                fprintf(stderr, "progression: tick %d: production "
                        "structure complete\n", ticks);
            }
            if (is_troop && troop_handle < 0) {
                troop_handle = i;
                troop_home_x = u->world_x;
                troop_home_y = u->world_y;
                fprintf(stderr, "progression: tick %d: combat unit "
                        "production started (%s)\n", ticks, d->unitname);
            }
            if (is_troop && i == troop_handle) {
                if (!troop_done && !u->under_construction &&
                    u->health >= u->max_health) {
                    troop_done = 1;
                    fprintf(stderr, "progression: tick %d: combat unit "
                            "complete\n", ticks);
                }
                if (troop_done) {
                    int64_t dx = (int64_t)u->world_x - troop_home_x;
                    int64_t dy = (int64_t)u->world_y - troop_home_y;
                    if (!troop_moved && dx * dx + dy * dy > 48 * 48) {
                        troop_moved = 1;
                        fprintf(stderr, "progression: tick %d: combat "
                                "unit left the yard\n", ticks);
                    }
                    if (u->anim_state == UNIT_ANIM_MOVING)
                        saw_troop_moving_anim = 1;
                }
            }
            /* Contact: any AI mobile combat unit near a player-1 unit. */
            if (is_troop && !contact) {
                for (int j = 0; j < unit_count; j++) {
                    const Unit *e = &units[j];
                    if (e->alive != UNIT_ALIVE_ACTIVE || e->player_id != 1)
                        continue;
                    int64_t dx = (int64_t)u->world_x - e->world_x;
                    int64_t dy = (int64_t)u->world_y - e->world_y;
                    if (dx * dx + dy * dy <= 300 * 300) {
                        contact = 1;
                        fprintf(stderr, "progression: tick %d: contact "
                                "with enemy\n", ticks);
                        break;
                    }
                }
            }
        }
        for (int i = 0; i < unit_count && !saw_attack_anim; i++) {
            if (units[i].alive == UNIT_ALIVE_ACTIVE &&
                units[i].anim_state == UNIT_ANIM_ATTACKING) {
                saw_attack_anim = 1;
                fprintf(stderr, "progression: tick %d: attack animation "
                        "state observed\n", ticks);
            }
        }
        if (contact && !combat_damage) {
            int damaged = 0;
            if (local_monarch < unit_count &&
                units[local_monarch].health <
                    units[local_monarch].max_health) damaged = 1;
            for (int i = 0; i < unit_count && !damaged; i++) {
                const Unit *u = &units[i];
                if (u->player_id != 2 || u->alive != UNIT_ALIVE_ACTIVE)
                    continue;
                if (u->under_construction) continue;
                const UnitDef *d = Units_GetDef(u->def_idx);
                if (!d || d->max_velocity <= 0.0f || d->num_weapons <= 0)
                    continue;
                if (u->health < u->max_health) damaged = 1;
            }
            if (damaged) {
                combat_damage = 1;
                fprintf(stderr, "progression: tick %d: combat damage "
                        "dealt\n", ticks);
            }
        }

        if (econ_done && factory_done && troop_done && troop_moved &&
            saw_troop_moving_anim && contact && combat_damage &&
            saw_attack_anim) {
            break;
        }
    }
    fprintf(stderr, "progression: finished at tick %d "
            "(econ=%d factory=%d troop=%d moved=%d anim=%d contact=%d "
            "damage=%d attack_anim=%d)\n",
            ticks, econ_done, factory_done, troop_done, troop_moved,
            saw_troop_moving_anim, contact, combat_damage, saw_attack_anim);

    /* Diagnostic: when the production structure never sites, dump an
     * ASCII walkability map around the AI monarch so the blocked
     * neighborhood is visible in the test log. */
    if (factory_handle < 0 && ai_monarch < unit_count) {
        const Unit *am = &units[ai_monarch];
        fprintf(stderr, "progression: AI monarch at (%d,%d), map %dx%d px\n",
                am->world_x, am->world_y,
                world->map_pixels_w, world->map_pixels_h);
        for (int gy = -24; gy <= 24; gy += 2) {
            char row[100];
            int ri = 0;
            for (int gx = -48; gx <= 48; gx += 2) {
                int32_t wx = am->world_x + gx * 16;
                int32_t wy = am->world_y + gy * 16;
                char c = Terrain_IsWalkable(world, wx, wy, 255) ? '.' : '#';
                if (gx == 0 && gy == 0) c = 'M';
                row[ri++] = c;
            }
            row[ri] = '\0';
            fprintf(stderr, "progression: %s\n", row);
        }
    }

    /* Stage asserts — in progression order so the first failure names
     * the earliest missing gameplay piece. */
    ASSERT(econ_handle >= 0);
    ASSERT(econ_done);
    ASSERT(Economy_GetMaxMana(&world->economy, 2) > ai_cap0);
    ASSERT(Economy_GetRegenRate(&world->economy, 2) > ai_regen0);
    ASSERT(factory_handle >= 0);
    ASSERT(factory_done);
    ASSERT(troop_handle >= 0);
    ASSERT(troop_done);
    ASSERT(troop_moved);
    ASSERT(saw_troop_moving_anim);
    ASSERT(contact);
    ASSERT(saw_attack_anim);
    ASSERT(combat_damage);

    /* Rule-validity asserts. */
    ASSERT_EQ_INT(0, walk_violations);
    ASSERT_EQ_INT(0, proj_range_violations);
    ASSERT_EQ_INT(0, damage_locality_violations);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Per-site build rules, all on one map load (the suite is a 32-bit
 * process and each load is expensive):
 *   - a lodestone (yardmap 'S') is legal only where its 'S' cells
 *     cover a sacred site's whole footprint (legacy:218858-218889);
 *   - a click anywhere on the pad snaps to the pad's cells
 *     (legacy:184168);
 *   - hulls and land structures obey the water-depth window
 *     (legacy:219149-219156, :218890-218911). */
/* A caster's reserve starts empty (legacy:226669). Cases about the
 * spell and not the wait fill it. */
static void fill_mana(int handle) {
    float cur = 0.0f, max = 0.0f;
    if (handle >= 0 && Units_GetMana(handle, &cur, &max)) Units_DebugSetMana(handle, max);
}

/* A two castles skirmish with nobody but humans, loaded and a tick
 * in, for the economy cases. */
static int pool_battle(TAK_Platform *platform, GameWorld **out) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    if (World_BeginLoad(platform, &cfg, "two castles", "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    if (next != GAMESTATE_IN_GAME || InGame_Init(platform) != 0) return -1;
    InGame_DebugPlayWithoutHumans(1);
    InGame_DebugRunSimTicks(2);
    *out = World_Get();
    return *out ? 0 : -1;
}

static void pool_battle_end(TAK_Platform *platform) {
    InGame_DebugPlayWithoutHumans(0);
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* Open ground near the player's monarch that `def` sites on. */
static int pool_site_near(int player, int def, int32_t *x, int32_t *y) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++) {
        if (units[i].player_id != player || units[i].alive != UNIT_ALIVE_ACTIVE) continue;
        for (int r = 96; r <= 512; r += 32)
            for (int a = 0; a < 8; a++) {
                static const int dx[8] = { 1, 0, -1, 0, 1, -1, 1, -1 };
                static const int dy[8] = { 0, 1, 0, -1, 1, 1, -1, -1 };
                int32_t cx = units[i].world_x + dx[a] * r, cy = units[i].world_y + dy[a] * r;
                if (Units_IsBuildSiteClear(def, cx, cy)) {
                    Units_SnapBuildSite(def, &cx, &cy);
                    *x = cx; *y = cy;
                    return 1;
                }
            }
        return 0;
    }
    return 0;
}

/* A shot that lands after its shooter fell still counts for the player
 * who fired it: the original credits the player recorded on the victim
 * (legacy:227300-227319), where ours dropped the kill, the score and
 * the bounty with the shooter. */
TEST(a_shot_still_in_the_air_when_its_shooter_falls_scores_its_player) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *w = NULL;
    ASSERT_EQ_INT(0, pool_battle(&platform, &w));
    int shooter_def = -1, range = 0;
    for (int i = 0; i < Units_GetDefCount(); i++) {
        const UnitDef *d = Units_GetDef(i);
        if (!d || d->is_feature || d->commander || d->can_fly || d->num_weapons <= 0) continue;
        if (d->weapons[0].is_los || d->weapons[0].range <= range) continue;
        shooter_def = i;
        range = d->weapons[0].range;
    }
    ASSERT(shooter_def >= 0);
    int prey_def = Units_FindDefByName("ARASWORD");
    int32_t sx = 0, sy = 0;
    ASSERT_EQ_INT(1, pool_site_near(1, shooter_def, &sx, &sy));
    int shooter = Units_Spawn(shooter_def, 1, 0, sx, sy);
    int prey = Units_Spawn(prey_def, 2, 1, sx + range / 2, sy);
    ASSERT(shooter >= 0 && prey >= 0);
    Units_DebugSetAggro(prey, UNIT_AGGRO_PASSIVE);
    Units_SetHealthPercent(prey, 1);
    int kills0 = w->stats[1].kills;
    Units_CommandAttackUnit(shooter, prey);
    int n = 0, in_air = 0;
    for (int t = 0; t < 1200 && !in_air; t++) {
        InGame_DebugRunSimTicks(1);
        const Projectile *p = Units_GetProjectiles(&n);
        for (int i = 0; i < n && p; i++) if (p[i].alive && p[i].player_id == 1) in_air = 1;
    }
    ASSERT(in_air);
    ASSERT_EQ_INT(shooter, Units_DebugKillHandle(shooter));
    int count = 0;
    for (int t = 0; t < 1200; t++) {
        InGame_DebugRunSimTicks(1);
        if (Units_GetActive(&count)[prey].alive != UNIT_ALIVE_ACTIVE) break;
    }
    printf("(%s shot, player 1 kills %d -> %d) ", Units_GetDef(shooter_def)->unitname,
           kills0, w->stats[1].kills);
    ASSERT(Units_GetActive(&count)[prey].alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(kills0 + 1, w->stats[1].kills);
    pool_battle_end(&platform);
}

/* Visual probe (not part of the default suite pass criteria beyond
 * rendering without crashing): spawn a completed ARABUILD + a walking
 * ARAKING near the camera and save a frame for eyeball inspection.
 * Run with: test_ui_screens.exe render_probe */
TEST(render_probe_building_and_walker) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    /* No fog at all: Map Revealed is the option that explores the
     * whole map, Line of Sight off only grants full sight. */
    cfg.line_of_sight = 0;
    cfg.map_revealed = 1;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    /* Spawn WEST of the monarch — the right side of the screen is
     * covered by the HUD sidebar + minimap and occludes anything
     * standing there (the original "partial building" red herring). */
    int barracks_def = Units_FindDefByName("ARABUILD");
    ASSERT(barracks_def >= 0);
    int barracks = Units_Spawn(barracks_def, 1, 0, cx - 160, cy - 48);
    ASSERT(barracks >= 0);

    /* Walk EAST — the cape-vs-torso worst case (side-on view). */
    int walker = Units_Spawn(units[0].def_idx, 1, 0, cx - 260, cy + 64);
    ASSERT(walker >= 0);
    Units_CommandMoveUnit(walker, cx + 600, cy + 64);

    /* Center camera on the scene. */
    world->cam_x = cx - world->viewport_w / 2;
    world->cam_y = cy - world->viewport_h / 2;

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    /* Let Create scripts settle + walker mid-stride. */
    for (int frame = 0; frame < 40; frame++) {
        timer.accumulator = timer.sim_dt * 3.0;
        next = InGame_Tick(&platform, &timer);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    }
    ASSERT_EQ_INT(0, save_and_check_renderer(&platform,
                                             "test_render_probe.bmp"));

    /* Same scene with backface culling OFF — isolates whether cape
     * artifacts come from culling single-sided cloth polys. */
    Units_SetBackfaceCullOn(0);
    timer.accumulator = timer.sim_dt;
    next = InGame_Tick(&platform, &timer);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, save_and_check_renderer(&platform,
                                             "test_render_probe_culloff.bmp"));
    Units_SetBackfaceCullOn(1);

    /* Second frame with ALL piece state zeroed (no hides, identity
     * transforms) and COB stopped — isolates piece-state-driven
     * invisibility from static mesh/submit-path bugs. */
    units = Units_GetActive(&unit_count);
    if (barracks < unit_count && units[barracks].cob) {
        Unit *bu = (Unit *)&units[barracks];   /* test-only mutation */
        Cob_KillAllThreads(bu->cob);
        for (int n = 0; n < bu->cob->piece_count; n++) {
            memset(&bu->cob->pieces[n], 0, sizeof(CobPiece));
        }
        timer.accumulator = timer.sim_dt;
        next = InGame_Tick(&platform, &timer);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
        ASSERT_EQ_INT(0, save_and_check_renderer(&platform,
                                                 "test_render_probe_zeroed.bmp"));
    }

    /* Dump the probe unit's live COB piece state — shows which pieces
     * the runtime scripts hid/moved with real host values. */
    units = Units_GetActive(&unit_count);
    if (barracks < unit_count && units[barracks].cob) {
        const CobEngine *e = units[barracks].cob;
        const UnitDef *bd = Units_GetDef(units[barracks].def_idx);
        const UnitMesh *m = bd ? bd->mesh_per_color[0] : NULL;
        fprintf(stderr, "probe: ARABUILD alive=%d hp=%d/%d anim=%d "
                "threads=%d\n",
                units[barracks].alive, units[barracks].health,
                units[barracks].max_health, units[barracks].anim_state,
                Cob_AliveThreadCount(e));
        for (int n = 0; m && n < m->node_count && n < e->piece_count; n++) {
            const CobPiece *p = &e->pieces[n];
            if (p->hidden || p->rot[0] || p->rot[1] || p->rot[2] ||
                p->pos[0] || p->pos[1] || p->pos[2]) {
                fprintf(stderr, "probe:   node[%2d] %-12s%s rot=(%d,%d,%d) "
                        "pos=(%d,%d,%d)\n", n, m->nodes[n].name,
                        p->hidden ? " HIDDEN" : "",
                        p->rot[0], p->rot[1], p->rot[2],
                        p->pos[0], p->pos[1], p->pos[2]);
            }
        }
    }

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Model parity probe + guard: ARALODE proportions and ARAKING piece
 * draw order. Frames one lodestone and one monarch large on the left
 * half of the canvas (the HUD sidebar owns the right) and pins the
 * numbers the two owner-reported bugs moved.
 *
 * ARALODE is a single camera-aligned billboard quad: 53.8 model units
 * wide, and its one tilted edge (dy 29.0, dz 47.8) projects through
 * sy = -z - (y >> 1) (legacy:197689) to 62.3 px, so the 64x64
 * `araplainlode` texture lands near 1 texel per pixel. Getting the
 * model's z sense backwards collapses that to 33 px.
 *
 * ARAKING draws its nodes in reverse table order (legacy:197658,
 * legacy:197944) under a per-pixel height key = base + model y
 * (legacy:197697) that the rasteriser depth-tests (legacy:265317).
 * Head triangles sit above cape and torso ones in y, so they must
 * submit last. */
TEST(render_probe_models) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.line_of_sight = 0;
    cfg.map_revealed = 1;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    fprintf(stderr, "probe: anchor unit at (%d, %d)\n", cx, cy);
    int lode_def = Units_FindDefByName("ARALODE");
    int king_def = Units_FindDefByName("ARAKING");
    int keep_def = Units_FindDefByName("ARAKEEP");
    int cast_def = Units_FindDefByName("ARACASTL");
    ASSERT(lode_def >= 0);
    ASSERT(king_def >= 0);
    ASSERT(keep_def >= 0);
    ASSERT(cast_def >= 0);

    /* Row 1: lodestone, monarch facing the camera, monarch facing away.
     * Row 2 (a screen down): keep and castle. */
    int lode   = Units_Spawn(lode_def, 1, 0, cx - 150, cy + 40);
    int king   = Units_Spawn(king_def, 1, 0, cx - 40,  cy + 40);
    int king_n = Units_Spawn(king_def, 1, 0, cx + 60,  cy + 40);
    int keep   = Units_Spawn(keep_def, 1, 0, cx - 190, cy + 420);
    int castle = Units_Spawn(cast_def, 1, 0, cx + 20,  cy + 420);
    ASSERT(lode >= 0);
    ASSERT(king >= 0);
    ASSERT(king_n >= 0);
    ASSERT(keep >= 0);
    ASSERT(castle >= 0);
    /* Heading 0 is north in our convention, so this one shows its back
     * and the cape reads against the body. */
    Units_SetHeading(king_n, 0.0f);

    world->cam_x = cx - world->viewport_w / 2;
    world->cam_y = cy - world->viewport_h / 2;

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    for (int frame = 0; frame < 40; frame++) {
        /* Pin the camera every frame so successive probe runs are
         * pixel-comparable. */
        world->cam_x = cx - world->viewport_w / 2;
        world->cam_y = cy - world->viewport_h / 2;
        timer.accumulator = timer.sim_dt * 3.0;
        next = InGame_Tick(&platform, &timer);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    }
    ASSERT_EQ_INT(0, save_and_check_renderer(&platform,
                                             "test_render_probe_models.bmp"));

    /* Pan down to the strongholds and take a second frame. They stand
     * ~330 px tall once projected, so the camera sits low enough to
     * keep the flag pole on screen. */
    world->cam_y = cy + 420 - 340;
    timer.accumulator = timer.sim_dt;
    next = InGame_Tick(&platform, &timer);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, save_and_check_renderer(&platform,
                                             "test_render_probe_holds.bmp"));
    /* Restore the framing the bounds/order checks below expect. */
    world->cam_y = cy - world->viewport_h / 2;

    {   /* Where each probe model landed, for eyeballing the BMPs. */
        static const char *nm[] = { "ARALODE", "ARAKING-S", "ARAKING-N" };
        const int hs[] = { lode, king, king_n };
        for (int i = 0; i < 3; i++) {
            float a[2], z[2];
            if (Units_DebugProjectedBounds(hs[i], world, a, z) == 0) {
                fprintf(stderr, "probe: %s screen box (%.0f,%.0f)-(%.0f,%.0f)\n",
                        nm[i], (double)a[0], (double)a[1],
                        (double)z[0], (double)z[1]);
            }
        }
    }

    /* ── ARALODE proportions ─────────────────────────────────────── */
    float lo[2], hi[2];
    ASSERT_EQ_INT(0, Units_DebugProjectedBounds(lode, world, lo, hi));
    float lw = hi[0] - lo[0], lh = hi[1] - lo[1];
    fprintf(stderr, "probe: ARALODE projected %.1f x %.1f px (aspect %.3f)\n",
            (double)lw, (double)lh, (double)(lw / lh));

    /* One model unit is one world pixel (legacy:197689), so the quad's
     * 53.8 units of width and its 29.0/47.8 lean projecting to 62.3 px
     * of height land on the screen unchanged. */
    ASSERT(lw > 52.0f && lw < 56.0f);
    ASSERT(lh > 60.0f && lh < 65.0f);

    /* Same scale rule, checked against shipped footprint data: ARAAT's
     * model is exactly 3 cells wide and its FBI says footprintx 3, so
     * the tower must project to 3 x 16 px. */
    int at_def = Units_FindDefByName("ARAAT");
    ASSERT(at_def >= 0);
    int tower = Units_Spawn(at_def, 1, 0, cx - 150, cy + 180);
    ASSERT(tower >= 0);
    const UnitDef *atd = Units_GetDef((uint16_t)at_def);
    ASSERT_NOT_NULL(atd);
    ASSERT_EQ_INT(0, Units_DebugProjectedBounds(tower, world, lo, hi));
    float tw = hi[0] - lo[0];
    fprintf(stderr, "probe: ARAAT projected %.1f px wide, footprintx %d\n",
            (double)tw, atd->footprint_x);
    ASSERT_EQ_INT(3, atd->footprint_x);
    ASSERT(tw > 46.0f && tw < 50.0f);

    /* ── ARAKING piece draw order ────────────────────────────────── */
    const UnitDef *kd = Units_GetDef((uint16_t)king_def);
    ASSERT_NOT_NULL(kd);
    const UnitMesh *km = kd->mesh_per_color[0];
    ASSERT_NOT_NULL(km);
    int head = -1, torso = -1, cape1 = -1;
    for (int n = 0; n < km->node_count; n++) {
        if (strcmp(km->nodes[n].name, "Head") == 0)  head  = n;
        if (strcmp(km->nodes[n].name, "Torso") == 0) torso = n;
        if (strcmp(km->nodes[n].name, "Cape1") == 0) cape1 = n;
    }
    ASSERT(head >= 0 && torso >= 0 && cape1 >= 0);

    /* First submit slot of each piece, in real draw order. */
    static uint16_t order[8192];
    static float    keys[8192];
    const int order_cap = (int)(sizeof(order) / sizeof(order[0]));
    int ntri = Units_DebugSubmitOrder(king, world, order, keys, order_cap);
    ASSERT(ntri > 0);
    int at_head = -1, at_torso = -1;
    for (int t = 0; t < ntri; t++) {
        if (at_head  < 0 && order[t] == head)  at_head  = t;
        if (at_torso < 0 && order[t] == torso) at_torso = t;
    }
    fprintf(stderr, "probe: ARAKING front submit slots of %d tris: "
            "torso=%d head=%d\n", ntri, at_torso, at_head);
    /* Head is the tallest of the two, so it submits last and stays
     * visible over the torso, the reported "no head" bug. */
    ASSERT(at_torso >= 0);
    ASSERT(at_head > at_torso);

    /* From behind, the cape is front-facing and survives the cull.
     * The torso still carries the taller key at any shared pixel, so
     * both torso and head submit after it. */
    ntri = Units_DebugSubmitOrder(king_n, world, order, keys, order_cap);
    ASSERT(ntri > 0);
    at_head = at_torso = -1;
    int at_cape = -1;
    for (int t = 0; t < ntri; t++) {
        if (at_head  < 0 && order[t] == head)  at_head  = t;
        if (at_torso < 0 && order[t] == torso) at_torso = t;
        if (at_cape  < 0 && order[t] == cape1) at_cape  = t;
    }
    fprintf(stderr, "probe: ARAKING rear submit slots of %d tris: "
            "cape1=%d torso=%d head=%d\n", ntri, at_cape, at_torso, at_head);
    ASSERT(at_cape >= 0);
    ASSERT(at_torso > at_cape);
    ASSERT(at_head  > at_cape);

    /* ── ARAKEEP stronghold layering ─────────────────────────────── */
    const UnitDef *kpd = Units_GetDef((uint16_t)keep_def);
    ASSERT_NOT_NULL(kpd);
    const UnitMesh *kpm = kpd->mesh_per_color[0];
    ASSERT_NOT_NULL(kpm);
    int base = -1, pole = -1;
    for (int n = 0; n < kpm->node_count; n++) {
        if (strcmp(kpm->nodes[n].name, "Base") == 0) base = n;
        if (strcmp(kpm->nodes[n].name, "Pole") == 0) pole = n;
    }
    ASSERT(base >= 0 && pole >= 0);

    ntri = Units_DebugSubmitOrder(keep, world, order, keys, order_cap);
    ASSERT(ntri > 0);
    int base_tris = 0, base_before_pole = 0;
    int at_pole = -1;
    for (int t = 0; t < ntri; t++) {
        if (order[t] == base) {
            base_tris++;
            if (at_pole < 0) base_before_pole++;
        }
        if (at_pole < 0 && order[t] == pole) at_pole = t;
    }
    fprintf(stderr, "probe: ARAKEEP %d tris, pole at %d, %d/%d Base tris "
            "before it\n", ntri, at_pole, base_before_pole, base_tris);
    ASSERT(base_tris > 0);
    /* The whole keep lives in one 120-prim Base node, so authored order
     * alone cannot layer it. The flag pole tops the model out, so most
     * of Base must already be down before the pole goes on. */
    ASSERT(at_pole > 0);
    ASSERT(base_before_pole * 2 > base_tris);

    /* A building's or a ship's faces show where the original's per
     * pixel height key puts them (legacy:265317) at nearly every pixel,
     * the Veruna bastion's front walls over the fins inside it among
     * them. */
    {
        int bastion_def = Units_FindDefByName("VERTOWER");
        ASSERT(bastion_def >= 0);
        int bastion = Units_Spawn(bastion_def, 1, 2, cx + 420, cy + 420);
        ASSERT(bastion >= 0);
        /* A ship's too: the Man of War's rigging behind its sails. */
        int ship_def = Units_FindDefByName("VERMAN");
        ASSERT(ship_def >= 0);
        int ship = Units_Spawn(ship_def, 1, 2, cx + 420, cy + 120);
        ASSERT(ship >= 0);
        Units_SetHeading(ship, 2.4f);
        static const char *bn[] = { "ARAKEEP", "ARACASTL", "VERTOWER", "VERMAN" };
        const int bh[] = { keep, castle, bastion, ship };
        for (int i = 0; i < 4; i++) {
            int covered = 0;
            int wrong = Units_DebugOrderMismatch(bh[i], world, &covered);
            fprintf(stderr, "probe: %s %d of %d px off the height key\n", bn[i], wrong,
                    covered);
            ASSERT(covered > 1000);
            ASSERT(wrong >= 0 && wrong * 10 < covered);
        }
    }

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Snapshot the renderer target as RGBA32 (R in the low byte). */
static uint32_t *probe_read_pixels(TAK_Platform *platform) {
    const int w = platform->window_w, h = platform->window_h;
    uint32_t *px = (uint32_t *)malloc((size_t)w * (size_t)h * 4u);
    if (!px) return NULL;
    if (SDL_RenderReadPixels(platform->renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                             px, w * 4) != 0) {
        free(px);
        return NULL;
    }
    return px;
}

static int probe_px_changed(uint32_t a, uint32_t b) {
    return (a & 0x00FFFFFFu) != (b & 0x00FFFFFFu);
}

/* Issue #21: a built ARALODE covers its sacred pad. The model has two
 * cards, `aralode` and the wider `aralode_off` with the team ring. Its
 * script never hides the second, and the original has no naming rule
 * (visibility is vertex count plus HIDE/SHOW, legacy:198762-198765),
 * so both draw and the union hides the pad. */
/* A playtester's report, "subtle": a dock's planks showing whole where
 * they reach past the known map. A feature is ground and the fog covers
 * ground, so the part of one past the edge of what the player has seen
 * is black, the way the terrain under it is. */
TEST(a_feature_past_the_known_map_is_cut_by_the_fog) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_NOT_NULL(world->fog_layers[1]);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Units_SetShadowsOn(0);
    /* No pointer: its cursor animates by the clock and would count as ink. */
    platform.has_focus = 0;

    Timer timer;
    Timer_Init(&timer);
    const int W = platform.window_w, H = platform.window_h;
    InGame_SetPaused(1);

    /* Sprite features the camera can be centred on, widest first, until
     * one leaves ink in the frame: some of the widest are markers with
     * nothing to draw. Three frames each: the whole map known, then
     * only a three by three block at the feature known,
     * then the whole map known with the feature gone. The clock is
     * stopped, so nothing recomputes the fog in between. What differs
     * between the first and the last is the feature's own ink. */
    int pick = -1, fx = 0;
    int ink_past = 0, black_past = 0, ink_inside = 0, kept_inside = 0;
    int tried = 0;
    while (pick < 0 && tried < 6) {
        int cand = -1, cand_fx = 0, cand_fz = 1;
        for (int i = 0; i < world->feature_count; i++) {
            const FeatureDef *fd = Features_GetByIndex(world->features[i].global_idx);
            if (!fd || fd->object[0] || fd->footprint_x <= cand_fx) continue;
            int32_t cx = world->features[i].tile_x * 16, cy = world->features[i].tile_z * 16;
            if (cx < world->viewport_w / 2 + 128 || cy < world->viewport_h / 2 + 128 ||
                cx > world->map_pixels_w - world->viewport_w / 2 - 128 ||
                cy > world->map_pixels_h - world->viewport_h / 2 - 128) continue;
            cand = i;
            cand_fx = fd->footprint_x;
            cand_fz = fd->footprint_z > 0 ? fd->footprint_z : 1;
        }
        ASSERT(cand >= 0);
        tried++;
        int32_t wx = world->features[cand].tile_x * 16 + cand_fx * 8;
        int32_t wy = world->features[cand].tile_z * 16 + cand_fz * 8;
        /* The feature's own fog cell is the known block's south-west
         * cell, so the feature draws and its west part lies past it. */
        int cell_x = wx / TAK_FOG_CELL_PX + 1;
        int cell_y = wy / TAK_FOG_CELL_PX - 1;
        world->cam_x = wx - world->viewport_w / 2;
        world->cam_y = wy - world->viewport_h / 2;

        uint32_t *known = NULL, *edge = NULL, *bare = NULL;
        for (int pass = 0; pass < 3; pass++) {
            size_t cells = (size_t)world->fog_w * world->fog_h;
            memset(world->fog_layers[1], pass == 1 ? TAK_FOG_UNEXPLORED : TAK_FOG_VISIBLE, cells);
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    int cx = cell_x + dx, cy = cell_y + dy;
                    if (cx < 0 || cy < 0 || cx >= world->fog_w || cy >= world->fog_h) continue;
                    world->fog_layers[1][cy * world->fog_w + cx] = TAK_FOG_VISIBLE;
                }
            }
            /* Gone for good, so a candidate that drew nothing is not
             * picked again either. */
            if (pass == 2) ASSERT_EQ_INT(0, Features_RemoveInstance(world, cand));
            for (int f = 0; f < 3; f++) {
                timer.accumulator = timer.sim_dt;
                ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
            }
            ASSERT_EQ_INT(wx - world->viewport_w / 2, world->cam_x);
            ASSERT_EQ_INT(wy - world->viewport_h / 2, world->cam_y);
            uint32_t *px = probe_read_pixels(&platform);
            ASSERT_NOT_NULL(px);
            if (pass == 0) known = px; else if (pass == 1) edge = px; else bare = px;
        }
        /* Past the known block the overlay is solid, so the feature's
         * ink there is black, the way the ground under it is. Inside
         * the middle cell it is what it was. */
        /* The overlay ramps between cell centres, so the solid dark
         * starts at the centre of the first unknown cell on each side.
         * Its rows are drawn TAK_FOG_LIFT_PX up the picture. */
        int lift_y = world->cam_y + TAK_FOG_LIFT_PX;
        int dark_x0 = (cell_x - 2) * TAK_FOG_CELL_PX + TAK_FOG_CELL_PX / 2 - world->cam_x;
        int dark_x1 = (cell_x + 2) * TAK_FOG_CELL_PX + TAK_FOG_CELL_PX / 2 - world->cam_x;
        int dark_y0 = (cell_y - 2) * TAK_FOG_CELL_PX + TAK_FOG_CELL_PX / 2 - lift_y;
        int dark_y1 = (cell_y + 2) * TAK_FOG_CELL_PX + TAK_FOG_CELL_PX / 2 - lift_y;
        int inside_x = cell_x * TAK_FOG_CELL_PX - world->cam_x;
        int inside_y = cell_y * TAK_FOG_CELL_PX - lift_y;
        ink_past = black_past = ink_inside = kept_inside = 0;
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                size_t o = (size_t)y * W + (size_t)x;
                if ((known[o] & 0x00FFFFFFu) == (bare[o] & 0x00FFFFFFu)) continue;
                if (x >= dark_x1 || x < dark_x0 || y >= dark_y1 || y < dark_y0) {
                    ink_past++;
                    if ((edge[o] & 0x00FFFFFFu) == 0) black_past++;
                } else if (x >= inside_x && x < inside_x + TAK_FOG_CELL_PX &&
                           y >= inside_y && y < inside_y + TAK_FOG_CELL_PX) {
                    ink_inside++;
                    if ((edge[o] & 0x00FFFFFFu) == (known[o] & 0x00FFFFFFu)) kept_inside++;
                }
            }
        }
        free(known);
        free(edge);
        free(bare);
        if (ink_past > 20 && ink_inside > 0) { pick = cand; fx = cand_fx; }
    }
    printf("(feature %d, %d tiles wide, %d tried: %d ink past the known ground, %d of it black, %d inside, %d kept) ",
           pick, fx, tried, ink_past, black_past, ink_inside, kept_inside);
    ASSERT(pick >= 0);
    ASSERT_EQ_INT(ink_past, black_past);
    ASSERT(ink_inside > 0);
    ASSERT_EQ_INT(ink_inside, kept_inside);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

TEST(render_probe_lodestone_covers_pad) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    /* An idle opponent. A computer player's first site goes up beside
     * this pad, and a site is drawn from the moment it is placed. */
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    cfg.line_of_sight = 0;
    cfg.map_revealed = 1;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    /* The highest-tier sacred pad with no unit near it. */
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int pad = -1;
    float tier = 0.0f;
    int32_t ax = 0, ay = 0;
    for (int i = 0; i < world->feature_count; i++) {
        const FeatureDef *fd =
            Features_GetByIndex(world->features[i].global_idx);
        if (!fd || fd->sacred_site <= 0.0f || fd->object[0]) continue;
        int32_t x = world->features[i].tile_x * 16 + fd->footprint_x * 8;
        int32_t y = world->features[i].tile_z * 16 + fd->footprint_z * 8;
        int crowded = 0;
        for (int u = 0; u < unit_count; u++) {
            if (units[u].alive != UNIT_ALIVE_ACTIVE) continue;
            if (abs(units[u].world_x - x) < 300 &&
                abs(units[u].world_y - y) < 300) crowded = 1;
        }
        if (crowded || fd->sacred_site <= tier) continue;
        tier = fd->sacred_site;
        pad = i;
        ax = x;
        ay = y;
    }
    ASSERT(pad >= 0);
    const FeatureDef *pfd = Features_GetByIndex(world->features[pad].global_idx);
    ASSERT_NOT_NULL(pfd);

    char path[128];
    snprintf(path, sizeof(path), "data/anims/%s.gaf", pfd->filename);
    GAFFile *gaf = NULL;
    ASSERT_EQ_INT(0, GAF_Open(&gaf, path));
    int seq = GAF_FindSequence(gaf, pfd->seqname);
    ASSERT(seq >= 0);
    FrameHeader *fh = NULL;
    ASSERT_EQ_INT(0, GAF_GetFrameInfo(gaf, (uint32_t)seq, 0, &fh));
    const int pw = fh->width, ph = fh->height;
    const int pox = fh->offset_x, poy = fh->offset_y;
    uint32_t *pad_px = GAF_DecodeFrameRGBA(gaf, fh, world->features_rgba);
    GAF_Close(gaf);
    ASSERT_NOT_NULL(pad_px);
    fprintf(stderr, "probe: pad %s (tier %.1f) at (%d,%d) frame %dx%d "
            "hotspot (%d,%d)\n", pfd->name, (double)tier, ax, ay,
            pw, ph, pox, poy);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Units_SetHealthBarsOn(0);
    /* Shadows and build sparkles off: this probe measures the model's
     * own coverage, and either would widen the mask. */
    Units_SetShadowsOn(0);
    Units_SetBuildSparklesOn(0);
    /* Take the pad out of the frame first. The mask below is then the
     * lodestone's own coverage against bare ground: with the pad drawn
     * its dark rim and the model's dark outline match colour where
     * they overlap, and a colour match reads as "not covered". */
    ASSERT_EQ_INT(0, Features_RemoveInstance(world, pad));
    Timer timer;
    Timer_Init(&timer);
    for (int f = 0; f < 5; f++) {
        world->cam_x = ax - world->viewport_w / 2;
        world->cam_y = ay - world->viewport_h / 2;
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    const int32_t cam_x = world->cam_x, cam_y = world->cam_y;
    uint32_t *before = probe_read_pixels(&platform);
    ASSERT_NOT_NULL(before);
    (void)save_and_check_renderer(&platform,
                                  "test_render_probe_lodestone_bare.bmp");

    int lode_def = Units_FindDefByName("ARALODE");
    ASSERT(lode_def >= 0);
    const int lode = Units_Spawn(lode_def, 1, 0, ax, ay);
    ASSERT(lode >= 0);
    for (int f = 0; f < 40; f++) {
        world->cam_x = ax - world->viewport_w / 2;
        world->cam_y = ay - world->viewport_h / 2;
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    ASSERT_EQ_INT(cam_x, world->cam_x);
    ASSERT_EQ_INT(cam_y, world->cam_y);
    uint32_t *after = probe_read_pixels(&platform);
    ASSERT_NOT_NULL(after);
    (void)save_and_check_renderer(&platform, "test_render_probe_lodestone.bmp");

    /* The pad sprite's screen rect, placed the way render_features
     * places it. */
    const int W = platform.window_w, H = platform.window_h;
    const int sx = ax - cam_x;
    const int sy = ay - cam_y -
        (int)((float)Terrain_SampleHeight(world, ax, ay) * Units_GetTanTilt());
    const int dx = sx - pox, dy = sy - poy;
    SDL_Rect vr = { 0, 0, W, H };
    (void)HUD_GetViewportRect(&platform, &vr);
    int x0 = dx - 40, x1 = dx + pw + 40, y0 = dy - 90, y1 = dy + ph + 40;
    if (x0 < vr.x) x0 = vr.x;
    if (y0 < vr.y) y0 = vr.y;
    if (x1 > vr.x + vr.w) x1 = vr.x + vr.w;
    if (y1 > vr.y + vr.h) y1 = vr.y + vr.h;
    ASSERT(dx >= x0 && dx + pw <= x1 && dy >= y0 && dy + ph <= y1);

    /* Keep only the changed blob that touches the anchor: animated
     * features nearby change too and must not count. */
    const int ww = x1 - x0, wh = y1 - y0;
    uint8_t *blob = (uint8_t *)calloc((size_t)ww * (size_t)wh, 1);
    int *stack = (int *)malloc(sizeof(int) * (size_t)ww * (size_t)wh);
    ASSERT_NOT_NULL(blob);
    ASSERT_NOT_NULL(stack);
    int sp = 0, seed = -1;
    for (int r = 0; r <= 6 && seed < 0; r++)
        for (int y = sy - r; y <= sy + r && seed < 0; y++)
            for (int x = sx - r; x <= sx + r && seed < 0; x++)
                if (x >= x0 && x < x1 && y >= y0 && y < y1 &&
                    probe_px_changed(before[y * W + x], after[y * W + x]))
                    seed = (y - y0) * ww + (x - x0);
    ASSERT(seed >= 0);
    blob[seed] = 1;
    stack[sp++] = seed;
    while (sp > 0) {
        const int c = stack[--sp], cx = c % ww, cy = c / ww;
        for (int k = 0; k < 4; k++) {
            const int nx = cx + (k == 0) - (k == 1), ny = cy + (k == 2) - (k == 3);
            if (nx < 0 || ny < 0 || nx >= ww || ny >= wh) continue;
            const int n = ny * ww + nx;
            const int gx = nx + x0, gy = ny + y0;
            if (blob[n] || !probe_px_changed(before[gy * W + gx],
                                             after[gy * W + gx])) continue;
            blob[n] = 1;
            stack[sp++] = n;
        }
    }
    free(stack);

    int widest = 0, widest_row = -1, lowest = -1;
    for (int y = y0; y < y1; y++) {
        int lo = -1, hi = -1;
        for (int x = x0; x < x1; x++) {
            if (!blob[(y - y0) * ww + (x - x0)]) continue;
            if (lo < 0) lo = x;
            hi = x;
            lowest = y;
        }
        if (hi >= 0 && hi - lo + 1 > widest) {
            widest = hi - lo + 1;
            widest_row = y;
        }
    }

    /* How much of the pad sprite the lodestone covers, overall and in
     * the two regions the reported bug showed rim in. */
    const int band = ph / 4;
    int pad_bottom = -1, opaque = 0, open_total = 0;
    int left_half = 0, bottom_band = 0, left_open = 0, bottom_open = 0;
    for (int fy = 0; fy < ph; fy++) {
        for (int fx = 0; fx < pw; fx++) {
            if ((pad_px[fy * pw + fx] >> 24) == 0) continue;
            const int x = dx + fx, y = dy + fy;
            opaque++;
            if (dy + fy > pad_bottom) pad_bottom = dy + fy;
            if (fx < pw / 2) left_half++;
            if (fy >= ph - band) bottom_band++;
            if (probe_px_changed(before[y * W + x], after[y * W + x])) continue;
            open_total++;
            if (fx < pw / 2) left_open++;
            if (fy >= ph - band) bottom_open++;
        }
    }
    fprintf(stderr, "probe: lodestone widest row %d px (screen row %d) vs "
            "pad frame %d px; lowest changed row %d vs pad bottom %d (%+d)\n",
            widest, widest_row, pw, lowest, pad_bottom, pad_bottom - lowest);
    fprintf(stderr, "probe: pad opaque %d px, uncovered %d (%.1f%%), "
            "left half %d of %d, bottom band %d of %d\n",
            opaque, open_total, 100.0 * open_total / (opaque ? opaque : 1),
            left_open, left_half, bottom_open, bottom_band);

    /* The logo card is 60 of its 64 texels wide and the card projects
     * to 53.8 px, so the hexagon lands near 50 px, wider than the pad
     * sprite. With only the plain card drawn it measured 40 px, and
     * cropping the atlas entry's edge texels stretched it to 53. */
    ASSERT(widest >= 49 && widest <= 52);
    ASSERT(widest > pw);
    /* The card's lower edge falls inside the pad's last row. The test
     * renderer is SDL's software rasteriser, which truncates vertices
     * to whole pixels and so drops that final part-row. Every
     * accelerated backend fills it. */
    ASSERT(lowest >= pad_bottom - 1);
    /* Rim showing through was the reported bug: a fifth of the pad
     * stood uncovered, and a fifth of its left half. */
    ASSERT(open_total * 10 <= opaque);
    ASSERT(left_open * 20 <= left_half);
    ASSERT(bottom_open * 5 <= bottom_band);

    free(blob);
    free(before);
    free(after);
    tak_free(pad_px);
    Units_SetShadowsOn(1);
    Units_SetBuildSparklesOn(1);
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Factory production queue + rally + cancel (manual §Summoning Units):
 * queue two products on a completed TARCASTL, verify sequential
 * production, rally-point exit, and cancel-current advancing the
 * queue. */
/* Issue #101. A factory with an order always makes progress, at the
 * rate the mana coming in allows. The original pays what it can and
 * scales the tick by that share (legacy:39483-39496), so an empty
 * treasury slows a build down rather than stopping it for good. */
/* Ticks until the factory has a product up, its yard opening first
 * (legacy:9330-9340). Its handle, or -1. */
static int factory_frame_up(int factory) {
    int n = 0;
    for (int t = 0; t < 1800; t++) {
        const Unit *u = Units_GetActive(&n);
        if (u[factory].build_target >= 0) return u[factory].build_target;
        Units_TickEngines();
    }
    return -1;
}

/* Products must materialise on the yard's build pad, the ring at the
 * front of the structure named by the COB QueryBuildInfo piece
 * (legacy:9347-9362), and then walk clear of it, not appear inside
 * the building. Then the yard opening and shutting around its pad. */
TEST(factory_product_spawns_on_build_pad) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_NOT_NULL(World_Get());

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    int castle_def = Units_FindDefByName("TARCASTL");
    int troop_def  = Units_FindDefByName("TARTROOP");
    ASSERT(castle_def >= 0);
    ASSERT(troop_def >= 0);
    int castle = Units_Spawn(castle_def, 1, 0, cx - 400, cy);
    ASSERT(castle >= 0);
    Economy_AdjustCaps(&World_Get()->economy, 1, 100000, 500.0f);
    Economy_Earn(&World_Get()->economy, 1, 100000);

    units = Units_GetActive(&unit_count);
    int32_t fx = units[castle].world_x;
    int32_t fy = units[castle].world_y;

    /* TARCASTL's QueryBuildInfo names piece `emitbuild`, a child of the
     * `buildpad` ring at the front of the castle. Structures place
     * facing south, so the pad sits south of centre. */
    int32_t pad_x = 0, pad_y = 0;
    ASSERT_EQ_INT(1, Units_FactoryBuildSpot(castle, &pad_x, &pad_y));
    ASSERT(pad_x != fx || pad_y != fy);
    ASSERT(pad_y > fy + 100);
    /* On the pad, not off in the next field: `emitbuild` lands ~176 px
     * out, right at the footprint edge (footprintz 20 = 160 px). */
    int half_z = Units_GetFootprintZ(castle_def) * 8;
    int half_x = Units_GetFootprintX(castle_def) * 8;
    ASSERT(pad_y - fy <= half_z + 32);
    ASSERT(pad_x - fx <= half_x && fx - pad_x <= half_x);

    /* A script with no QueryBuildInfo reports no pad, which is what
     * makes production fall back to the yard centre. No shipped factory
     * is in that state, but every mobile unit's script is. */
    int troop_probe = Units_Spawn(troop_def, 1, 0, cx - 700, cy);
    ASSERT(troop_probe >= 0);
    int32_t nx = 12345, ny = 54321;
    ASSERT_EQ_INT(0, Units_FactoryBuildSpot(troop_probe, &nx, &ny));
    ASSERT_EQ_INT(12345, nx);
    ASSERT_EQ_INT(54321, ny);

    /* The real thing: the queued product spawns on that pad. */
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(castle, troop_def));
    int troop = factory_frame_up(castle);
    ASSERT(troop >= 0);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(troop_def, units[troop].def_idx);
    ASSERT_EQ_INT(pad_x, units[troop].world_x);
    ASSERT_EQ_INT(pad_y, units[troop].world_y);

    /* Then it walks off the pad: no rally set, so the exit target must
     * still leave the footprint (legacy:9430 hands it a move order the
     * moment getbuilt runs). */
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    /* Orders wait for completion: the product cannot be walked off the
     * pad while the factory is still building it. */
    Units_SelectSingle(troop);
    Units_CommandMoveSelected(cx + 900, cy + 900);
    Units_SelectSingle(-1);
    for (int frame = 0; frame < 10; frame++) {
        timer.accumulator = timer.sim_dt;
        next = InGame_Tick(&platform, &timer);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    }
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(1, (int)units[troop].under_construction);
    ASSERT_EQ_INT(pad_x, units[troop].world_x);
    ASSERT_EQ_INT(pad_y, units[troop].world_y);
    for (int frame = 0; frame < 600; frame++) {
        timer.accumulator = timer.sim_dt * 30.0;
        next = InGame_Tick(&platform, &timer);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
        units = Units_GetActive(&unit_count);
        if (!units[troop].under_construction) break;
    }
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(0, (int)units[troop].under_construction);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, units[troop].cmd_kind);
    int32_t ex = units[troop].cmd_x - fx;
    int32_t ey = units[troop].cmd_y - fy;
    int64_t exit_d2 = (int64_t)ex * ex + (int64_t)ey * ey;
    int64_t pad_d2  = (int64_t)(pad_x - fx) * (pad_x - fx) +
                      (int64_t)(pad_y - fy) * (pad_y - fy);
    ASSERT(exit_d2 > pad_d2);
    Units_DebugRemove(troop);
    Units_DebugRemove(troop_probe);
    Units_DebugRemove(castle);

    /* A factory opens its yard before it trains, so a unit on the pad
     * holds its own cell and takes the shots aimed at it, and the yard
     * shuts once the unit has left (legacy:9330-9340, 217987-217988,
     * 245414-245424). */
    int abyss_def = Units_FindDefByName("TARDUNG");
    int archer_def = Units_FindDefByName("TARARCH");
    ASSERT(abyss_def >= 0 && archer_def >= 0);
    int abyss = Units_Spawn(abyss_def, 1, 0, cx - 400, cy);
    ASSERT(abyss >= 0);
    Economy_Earn(&World_Get()->economy, 1, 100000);
    /* Shut while it idles, open by the time the product goes up. */
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(0, (int)units[abyss].cob_yard_open);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(abyss, archer_def));
    int archer = factory_frame_up(abyss);
    ASSERT(archer >= 0);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(1, (int)units[abyss].cob_yard_open);
    /* Finished and told to stand where it is, on the pad. */
    for (int t = 0; t < 3000 && units[archer].under_construction; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
    }
    ASSERT_EQ_INT(0, (int)units[archer].under_construction);
    ASSERT_EQ_INT(1, Units_OrderStop(archer));
    int32_t apad_x = units[archer].world_x, apad_y = units[archer].world_y;
    int shooter = Units_Spawn(archer_def, 2, 1, apad_x, apad_y + 180);
    ASSERT(shooter >= 0);
    ASSERT_EQ_INT(1, Units_OrderAttack(shooter, archer));
    Units_DebugSetAggro(archer, UNIT_AGGRO_PASSIVE);
    units = Units_GetActive(&unit_count);
    int32_t abyss_hp = units[abyss].health, archer_hp = units[archer].health;
    for (int t = 0; t < 600 && units[archer].health >= archer_hp; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
    }
    printf("(archer %d of %d, abyss %d of %d) ", units[archer].health, archer_hp,
           units[abyss].health, abyss_hp);
    ASSERT(units[archer].health < archer_hp);
    ASSERT_EQ_INT(abyss_hp, units[abyss].health);
    ASSERT_EQ_INT(apad_x, units[archer].world_x);
    ASSERT_EQ_INT(apad_y, units[archer].world_y);
    /* It stays open under the unit, and shuts behind it. */
    ASSERT_EQ_INT(1, (int)units[abyss].cob_yard_open);
    ASSERT_EQ_INT(1, Units_OrderStop(shooter));
    ASSERT_EQ_INT(1, Units_OrderMove(archer, apad_x + 200, apad_y + 300));
    for (int t = 0; t < 1200 && units[abyss].cob_yard_open; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
    }
    ASSERT_EQ_INT(0, (int)units[abyss].cob_yard_open);
    /* A unit left on a shutting yard is sent off when more is ordered. */
    Economy_Earn(&World_Get()->economy, 1, 100000);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(abyss, archer_def));
    int third = factory_frame_up(abyss);
    ASSERT(third >= 0);
    units = Units_GetActive(&unit_count);
    for (int t = 0; t < 3000 && units[third].under_construction; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
    }
    ASSERT_EQ_INT(1, Units_OrderStop(third));
    for (int t = 0; t < 300; t++) Units_TickEngines();
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(abyss, archer_def));
    ASSERT(factory_frame_up(abyss) >= 0);
    /* A queue given to one still being built trains once it is up. */
    units = Units_GetActive(&unit_count);
    int32_t sx = units[0].world_x + 200, sy = units[0].world_y;
    int second = -1;
    for (int r = 0; r < 40 && second < 0; r++, sx += 32)
        if (Units_IsBuildSiteFree(abyss_def, sx, sy))
            second = Units_BeginBuildingForUnit(0, abyss_def, sx, sy);
    ASSERT(second >= 0);
    ASSERT_EQ_INT(0, Units_FactoryAdd(second, archer_def, 1, 1));
    for (int t = 0; t < 30; t++) Units_TickEngines();
    Unit *up = (Unit *)&Units_GetActive(&unit_count)[second];
    up->health = up->max_health - 1;
    units = Units_GetActive(&unit_count);
    for (int t = 0; t < 3000 && units[second].under_construction; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
    }
    ASSERT_EQ_INT(0, (int)units[second].under_construction);
    ASSERT(factory_frame_up(second) >= 0);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* In-game HUD parity guard.
 *
 * Idle (nothing selected) legacy keeps the sidebar panel, the bottom
 * strip and the crystal ball up and takes every per-unit widget down:
 * name label, both gauges with their backings, rank pip, kill tally
 * (:151133-151166, :152277-152296, :152496-152506). araingame.gui
 * authors those names TWICE (one panel per unit-info group) and ships
 * them with literal placeholder text, so a first-match-only hide left
 * "UnitText" and a spare pair of gauges on screen.
 *
 * With a factory selected the queued count is the build button's own
 * label (:149903-149945), so it must land inside the button's rect.
 *
 * The world is clipped to the play area the dialog leaves free
 * (:150187-150214), otherwise units at the map edge paint over the
 * sidebar. */
/* The status line names a unit's mission the way the original does, in
 * the words of english/translate/unitmissions.tdf: a trebuchet firing at
 * ground reads "Suppressing fire", a patrol "Patrolling", a guard
 * "Guarding". It used to guess from the animation and said "Engaging
 * target" or "Moving" for all three. */
static void status_line(TAK_Platform *platform, char *txt, size_t cap) {
    Timer timer;
    Timer_Init(&timer);
    timer.accumulator = 0.0;
    InGame_Tick(platform, &timer);
    txt[0] = 0;
    HUD_WidgetText("ActionText", txt, cap);
}

static int inspect_find_site(int def_idx, int32_t cx, int32_t cy,
                             int32_t *ox, int32_t *oy);

TEST(hud_idle_frames_selection_and_queue_badges) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);

    /* ── Idle ───────────────────────────────────────────────────── */
    Units_SelectSingle(-1);
    /* The pointer rests on the bottom strip, over no unit or feature. */
    InGame_DebugMouse(1, 300, 470, 0);
    timer.accumulator = 0.0;                 /* draw only, no sim step */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));

    /* Frames stay up. */
    ASSERT_EQ_INT(0, HUD_WidgetHidden("UnitMenu"));
    ASSERT_EQ_INT(0, HUD_WidgetHidden("BottomBar"));
    ASSERT_EQ_INT(0, HUD_WidgetHidden("BottomEnd"));
    ASSERT_EQ_INT(0, HUD_WidgetHidden("CrystalBall"));

    /* Per-unit widgets go down, every copy of each name. The bars stay
     * up, empty, as their backings do in the original. */
    ASSERT_EQ_INT(1, HUD_WidgetHidden("UnitText"));
    ASSERT_EQ_INT(0, HUD_WidgetHidden("HealthBar"));
    ASSERT_EQ_INT(0, HUD_WidgetHidden("ManaBar"));
    ASSERT_EQ_INT(1, HUD_WidgetHidden("Experience"));
    ASSERT_EQ_INT(1, HUD_WidgetHidden("KillCount"));

    /* Authored placeholder strings are cleared, not just covered. */
    char txt[128];
    ASSERT_EQ_INT(1, HUD_WidgetText("UnitText", txt, sizeof(txt)));
    ASSERT_EQ_INT(0, (int)strlen(txt));
    ASSERT_EQ_INT(1, HUD_WidgetText("ActionText", txt, sizeof(txt)));
    ASSERT_EQ_INT(0, (int)strlen(txt));
    /* The help line idles on the mana readout (legacy:152100-152110). */
    ASSERT_EQ_INT(1, HUD_WidgetText("HelpText", txt, sizeof(txt)));
    ASSERT_EQ_INT(0, strncmp(txt, "Mana\n", 5));

    /* Nothing selected means no build buttons. */
    ASSERT_EQ_INT(0, HUD_BuildSlotCount());

    /* The name label sits immediately right of the portrait, and legacy
     * keeps a widget's art inside its own rect, so the two never
     * overlap. Snapshot the label's first columns now (label hidden) so
     * the selected frame below can prove the first glyph reaches them. */
    SDL_Rect r_text, r_image;
    ASSERT_EQ_INT(1, HUD_GetUnitInfoRects(&r_text, &r_image));
    ASSERT(r_image.x + r_image.w <= r_text.x);
    uint32_t idle_strip[HUD_STRIP_W * HUD_STRIP_H];
    ASSERT_EQ_INT(1, hud_sample_strip(r_text.x, r_image.y + 1,idle_strip));

    if (getenv("TAK_HUD_SHOT")) {
        SDL_SetTextureBlendMode(platform.canvas_tex, SDL_BLENDMODE_BLEND);
        SDL_RenderCopy(platform.renderer, platform.canvas_tex, NULL, NULL);
        save_and_check_renderer(&platform, "test_hud_idle.bmp");
    }

    /* ── World clip ─────────────────────────────────────────────── */
    SDL_Rect vp, mm_rect;
    ASSERT_EQ_INT(1, HUD_GetViewportRect(&platform, &vp));
    ASSERT(vp.w > 0 && vp.h > 0);
    ASSERT(vp.w < platform.window_w);        /* sidebar excluded */
    ASSERT(vp.h < platform.window_h);        /* bottom strip excluded */
    ASSERT_EQ_INT(vp.w, world->viewport_w);
    ASSERT_EQ_INT(vp.h, world->viewport_h);
    /* The minimap slot sits in the sidebar column, outside the clip. */
    ASSERT_EQ_INT(1, HUD_GetMinimapRect(&platform, &mm_rect));
    ASSERT(mm_rect.w > 0 && mm_rect.h > 0);
    ASSERT(mm_rect.x >= vp.x + vp.w);
    {
        SDL_Point sidebar_pt = { vp.x + vp.w + 1, vp.y + 1 };
        SDL_Point strip_pt   = { vp.x + 1,        vp.y + vp.h + 1 };
        ASSERT_EQ_INT(SDL_FALSE, SDL_PointInRect(&sidebar_pt, &vp));
        ASSERT_EQ_INT(SDL_FALSE, SDL_PointInRect(&strip_pt,   &vp));
        /* And those points are inside the window, so the frames really
         * do cover pixels the world would otherwise own. */
        ASSERT(sidebar_pt.x < platform.window_w);
        ASSERT(strip_pt.y   < platform.window_h);
    }
    /* One mapping everywhere: at a window that isn't 1:1 with the canvas
     * the play area's far corner maps back to the same dialog corner. */
    {
        int save_w = platform.window_w, save_h = platform.window_h;
        int dlg_w = vp.w, dlg_h = vp.h;   /* window == canvas at 640x480 */
        SDL_Rect wide;
        int cx_back = 0, cy_back = 0;
        platform.window_w = 1280;
        platform.window_h = 720;
        ASSERT_EQ_INT(1, HUD_GetViewportRect(&platform, &wide));
        ASSERT(wide.w > vp.w && wide.h > vp.h);
        ASSERT_EQ_INT(1, TAK_Platform_MapMouseToCanvas(&platform,
                              wide.w, wide.h, &cx_back, &cy_back));
        ASSERT_EQ_INT(dlg_w, cx_back);
        ASSERT_EQ_INT(dlg_h, cy_back);
        platform.window_w = save_w;
        platform.window_h = save_h;
    }

    /* ── Factory selected, two units queued ─────────────────────── */
    int castle_def = Units_FindDefByName("TARCASTL");
    int troop_def  = Units_FindDefByName("TARTROOP");
    ASSERT(castle_def >= 0);
    ASSERT(troop_def >= 0);
    int castle = Units_Spawn(castle_def, 1, 0, cx - 400, cy);
    ASSERT(castle >= 0);
    Economy_AdjustCaps(&world->economy, 1, 100000, 500.0f);
    Economy_Earn(&world->economy, 1, 100000);

    ASSERT_EQ_INT(0, Units_FactoryEnqueue(castle, troop_def));
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(castle, troop_def));
    ASSERT(factory_frame_up(castle) >= 0);
    ASSERT(Units_FactoryQueuedCountForDef(castle, troop_def) >= 2);

    Units_SelectSingle(castle);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));

    ASSERT(HUD_BuildSlotCount() > 0);
    if (getenv("TAK_HUD_SHOT")) {
        SDL_SetTextureBlendMode(platform.canvas_tex, SDL_BLENDMODE_BLEND);
        SDL_RenderCopy(platform.renderer, platform.canvas_tex, NULL, NULL);
        save_and_check_renderer(&platform, "test_hud_factory.bmp");
    }
    int slot = -1;
    for (int i = 0; i < HUD_BuildSlotCount() && slot < 0; i++) {
        SDL_Rect r;
        int def_idx = -1;
        if (HUD_GetBuildSlotDialogRect(i, &r, &def_idx) && def_idx == troop_def)
            slot = i;
    }
    ASSERT(slot >= 0);

    SDL_Rect btn, badge;
    ASSERT_EQ_INT(1, HUD_GetBuildSlotDialogRect(slot, &btn, NULL));
    ASSERT_EQ_INT(1, HUD_GetQueueBadgeDialogRect(slot, &badge));
    ASSERT(badge.w > 0 && badge.h > 0);
    ASSERT(badge.x >= btn.x);
    ASSERT(badge.y >= btn.y);
    ASSERT(badge.x + badge.w <= btn.x + btn.w);
    ASSERT(badge.y + badge.h <= btn.y + btn.h);
    /* Build buttons live in the play area, never under the frames. */
    ASSERT(btn.x + btn.w <= 640 - (640 - 512));
    ASSERT(btn.y + btn.h <= 431);

    /* The per-unit widgets come back up for a selection. */
    ASSERT_EQ_INT(0, HUD_WidgetHidden("UnitText"));
    ASSERT_EQ_INT(0, HUD_WidgetHidden("HealthBar"));
    ASSERT_EQ_INT(1, HUD_WidgetText("UnitText", txt, sizeof(txt)));
    ASSERT(strlen(txt) > 0);

    /* The name's first glyph must actually reach the label's leftmost
     * columns. Everything else painted there (the strip art and the
     * portrait frame) is identical between the two frames, so if the
     * portrait art spilled past its rect and covered the glyph the
     * strip would come back unchanged. */
    {
        uint32_t sel_strip[HUD_STRIP_W * HUD_STRIP_H];
        ASSERT_EQ_INT(1, hud_sample_strip(r_text.x, r_image.y + 1,sel_strip));
        int changed = 0;
        for (int i = 0; i < HUD_STRIP_W * HUD_STRIP_H; i++) {
            if (sel_strip[i] != idle_strip[i]) { changed++; }
        }
        ASSERT(changed > 0);
    }

    /* ── The status line names the order like the original ─────────── */
    int treb_def = Units_FindDefByName("ARATRE");
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(treb_def >= 0 && sword_def >= 0);
    int treb = Units_Spawn(treb_def, 0, 0, cx + 100, cy + 100);
    int sword = Units_Spawn(sword_def, 0, 0, cx - 100, cy + 100);
    ASSERT(treb >= 0 && sword >= 0);
    Units_SelectSingle(sword);
    status_line(&platform, txt, sizeof txt);
    printf("(idle: %s) ", txt);
    ASSERT_EQ_STR("Standby", txt);
    ASSERT(Units_OrderPatrol(sword, cx - 300, cy + 300));
    status_line(&platform, txt, sizeof txt);
    printf("(patrol: %s) ", txt);
    ASSERT_EQ_STR("Patrolling", txt);
    ASSERT(Units_OrderGuard(sword, treb));
    status_line(&platform, txt, sizeof txt);
    printf("(guard: %s) ", txt);
    ASSERT_EQ_STR("Guarding", txt);
    Units_SelectSingle(treb);
    ASSERT(Units_OrderAttackGround(treb, cx + 600, cy + 100));
    status_line(&platform, txt, sizeof txt);
    printf("(attack ground: %s) ", txt);
    ASSERT_EQ_STR("Suppressing fire", txt);

    /* ── An enemy unit inspected in the sidebar ───────────────────── */
    units = Units_GetActive(&unit_count);
    int32_t ax = units[0].world_x, ay = units[0].world_y;
    int foe_def = Units_FindDefByName("VERSWORD");
    ASSERT(foe_def >= 0);
    int32_t ex = -1, ey = -1;
    for (int32_t d = 200; d <= 800 && ex < 0; d += 64) {
        static const int dirs[4][2] = {{1,0},{0,1},{-1,0},{0,-1}};
        for (int k = 0; k < 4 && ex < 0; k++) {
            int32_t x = ax + dirs[k][0] * d, y = ay + dirs[k][1] * d;
            if (Units_IsBuildSiteClear(foe_def, x, y)) { ex = x; ey = y; }
        }
    }
    ASSERT(ex >= 0);
    int foe = Units_Spawn(foe_def, 2, 1, ex, ey);
    ASSERT(foe >= 0);
    Units_SelectSingle(-1);
    ASSERT_EQ_INT(1, Units_SelectForInspect(foe));
    int n_sel = 0;
    const int *sel = Units_GetSelection(&n_sel);
    ASSERT_EQ_INT(1, n_sel);
    ASSERT_EQ_INT(foe, sel[0]);
    ASSERT(Units_GetSelectedDef() == Units_GetDef(foe_def));
    int hp = 0, hp_max = 0;
    Units_GetSelectedHealth(&hp, &hp_max);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(units[foe].health, hp);
    ASSERT(hp_max > 0);
    /* It is not yours, so it offers nothing to build and takes no
     * orders. */
    ASSERT_EQ_INT(0, Units_SelectionHasBuilder());
    Units_CommandMoveSelected(ax, ay);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)units[foe].cmd_kind);
    /* Nor does an enemy keep show its build menu, and an enemy gate
     * cannot be opened from the sidebar: both used to take the order. */
    int keep_def = Units_FindDefByName("VERKEEP");
    int gate_def = Units_FindDefByName("VERNGATE");
    ASSERT(keep_def >= 0);
    ASSERT(gate_def >= 0);
    int32_t kx = 0, ky = 0, gx = 0, gy = 0;
    ASSERT(inspect_find_site(keep_def, ax, ay, &kx, &ky));
    int keep = Units_Spawn(keep_def, 2, 1, kx, ky);
    ASSERT(keep >= 0);
    ASSERT(inspect_find_site(gate_def, ax, ay, &gx, &gy));
    int gate = Units_Spawn(gate_def, 2, 1, gx, gy);
    ASSERT(gate >= 0);
    Units_SelectSingle(-1);
    ASSERT_EQ_INT(1, Units_SelectForInspect(keep));
    timer.accumulator = timer.sim_dt;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(0, HUD_BuildSlotCount());
    /* A foreign unit's panel is its name and health only: its mana gauge
     * stays empty and it has no build menu (reported from play, like the
     * original). */
    ASSERT_EQ_INT(1, HUD_WidgetVisible("HealthBar"));
    ASSERT_EQ_INT(1, HUD_WidgetVisible("ManaBar"));
    ASSERT_EQ_INT(0, HUD_WidgetVisible("BuildMenu"));
    Units_SelectSingle(-1);
    ASSERT_EQ_INT(1, Units_SelectForInspect(gate));
    int gate_state = Units_GateState(gate);
    ASSERT(gate_state >= 0);
    HUD_TriggerCommand(gate_state ? HUD_CMD_DEACTIVATE : HUD_CMD_ACTIVATE);
    ASSERT_EQ_INT(gate_state, Units_GateState(gate));
    Units_ToggleSelectedGate();
    ASSERT_EQ_INT(gate_state, Units_GateState(gate));
    /* Inspection is exclusive: taking one of your own units drops the
     * inspected enemy, and a click on another enemy inspects that one
     * instead of ordering an attack no unit can carry out. */
    units = Units_GetActive(&unit_count);
    int mine = -1;
    for (int i = 0; i < unit_count && mine < 0; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 1)
            mine = i;
    }
    ASSERT(mine >= 0);
    Units_SelectSingle(-1);
    ASSERT_EQ_INT(1, Units_SelectForInspect(foe));
    ASSERT_EQ_INT(0, Units_SelectionOwnedCount());
    Units_SelectToggle(mine);
    sel = Units_GetSelection(&n_sel);
    ASSERT_EQ_INT(1, n_sel);
    ASSERT_EQ_INT(mine, sel[0]);
    Units_SelectSingle(-1);
    ASSERT_EQ_INT(1, Units_SelectForInspect(foe));
    InGame_WorldClick(units[keep].world_x, units[keep].world_y, 0);
    sel = Units_GetSelection(&n_sel);
    ASSERT_EQ_INT(1, n_sel);
    ASSERT_EQ_INT(keep, sel[0]);

    InGame_DebugMouse(0, 0, 0, 0);
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}



/* Long AI-vs-AI run: guard against progressive slowdown from leaked
 * units (e.g. Killed threads that never finish leaving units stuck
 * DYING forever) or unbounded projectile growth. */
TEST(ai_long_run_no_entity_leak) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[0].kind = TAK_SLOT_AI;   /* both sides AI */
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.monarch_expendable = 1;          /* fight to the death */
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    /* 3×4000 ticks keeps suite time sane while still cycling through
     * production, combat, and death cleanup. */
    for (int batch = 0; batch < 3 && !world->skirmish_game_over; batch++) {
        InGame_DebugRunSimTicks(4000);
        int unit_count = 0;
        const Unit *units = Units_GetActive(&unit_count);
        int active = 0, dying = 0;
        for (int i = 0; i < unit_count; i++) {
            if (units[i].alive == UNIT_ALIVE_ACTIVE) active++;
            if (units[i].alive == UNIT_ALIVE_DYING)  dying++;
        }
        int pcount = 0;
        const Projectile *projs = Units_GetProjectiles(&pcount);
        int palive = 0;
        for (int i = 0; i < pcount; i++) if (projs[i].alive) palive++;
        fprintf(stderr, "leakcheck: tick %d active=%d dying=%d "
                "projectiles=%d slots=%d\n",
                (batch + 1) * 4000, active, dying, palive, unit_count);
        /* Units stuck mid-death accumulate forever if Killed threads
         * hang; a handful in flight is normal, dozens is a leak. */
        ASSERT(dying < 40);
        ASSERT(palive < 512);
    }

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Magic/special weapon validation: an ARAPRIES (3 weapons; slot 2 =
 * MAGIC visual kind, mana-costed) switched to its special slot must
 * actually damage an enemy — guards the aim-ready path, slot
 * switching, and the manapershot gate end to end. */
/* Issue #16. An Acolyte's Earthquake authors shakemagnitude 3 and
 * shakeduration 1, and the view shakes where it lands (legacy:250066
 * reads the keys, legacy:244990-244999 starts the shake at impact).
 * The shake is in the draw and nowhere else: the camera is where the
 * player left it on every frame of it. */
/* Issue #266. A swing lands scaled by the attacker's attack scale and
 * the victim's armour scale. The mission scripts set them with
 * SetAttribute (legacy:178579-178588), for the hero a mission is about.
 * Nothing else sets them, so a skirmish unit hits as authored. */
TEST(a_hit_is_scaled_by_attack_and_armour) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    world->cfg.players[1].kind = TAK_SLOT_HUMAN;

    ASSERT_EQ_INT(100, Units_ScaleDamage(100, 100, 100));
    ASSERT_EQ_INT(33, Units_ScaleDamage(100, 300, 100));
    ASSERT_EQ_INT(200, Units_ScaleDamage(200, 100, 100));
    ASSERT_EQ_INT(66, Units_ScaleDamage(200, 300, 100));
    /* Never nothing from something, and nothing stays nothing. */
    ASSERT_EQ_INT(1, Units_ScaleDamage(1, 10000, 1));
    ASSERT_EQ_INT(0, Units_ScaleDamage(200, 100, 0));

    int sword = Units_FindDefByName("ARASWORD");
    ASSERT(sword >= 0);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x, cy = units[0].world_y;
    /* The monarch on the spot would join in against the victims. */
    Units_DebugSetAggro(0, UNIT_AGGRO_PASSIVE);
    /* A mend landing on the tick of the blow would blur the figure. */
    UnitDef *sword_def = (UnitDef *)Units_GetDef(sword);
    const float sword_heal = sword_def->heal_time;
    sword_def->heal_time = 0.0f;

    /* One swing on each of three victims, in turn on the same spot,
     * the attacker set as each needs. The first is the authored
     * figure. */
    int taken[3] = { 0, 0, 0 };
    static const int attack[3] = { 100, 100, 200 };
    static const int armour[3] = { 100, 300, 300 };
    /* Each swing draws the same rolls, so all three land alike. */
    uint32_t rolls = World_RandState();
    for (int k = 0; k < 3; k++) {
        World_SetRandState(rolls);
        int attacker = Units_Spawn(sword, 1, 0, cx - 300, cy + 80);
        int victim = Units_Spawn(sword, 2, 1, cx - 260, cy + 80);
        ASSERT(attacker >= 0 && victim >= 0);
        ASSERT_EQ_INT(100, Units_GetArmorPercent(victim));
        ASSERT_EQ_INT(100, Units_GetAttackPercent(attacker));
        Units_SelectSingle(victim);
        Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
        ASSERT_EQ_INT(1, Units_SetAttackPercent(attacker, attack[k]));
        ASSERT_EQ_INT(1, Units_SetArmorPercent(victim, armour[k]));
        Units_CommandAttackUnit(attacker, victim);
        units = Units_GetActive(&unit_count);
        int hp0 = units[victim].health;
        for (int t = 0; t < 3600 && !taken[k]; t++) {
            Units_TickEngines();
            units = Units_GetActive(&unit_count);
            if (units[victim].health < hp0) taken[k] = hp0 - units[victim].health;
        }
        Units_DebugRemove(attacker);
        Units_DebugRemove(victim);
    }
    sword_def->heal_time = sword_heal;
    printf("(a swing took %d, %d at three armour, %d at double attack) ",
           taken[0], taken[1], taken[2]);
    ASSERT(taken[0] > 0);
    ASSERT_EQ_INT(taken[0] / 3, taken[1]);
    ASSERT_EQ_INT(taken[0] * 2 / 3, taken[2]);

    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

TEST(an_earthquake_shakes_the_view) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int pries_def = Units_FindDefByName("ARAPRIES");
    int dummy_def = Units_FindDefByName("ARASWORD");
    ASSERT(pries_def >= 0 && dummy_def >= 0);
    const UnitDef *pd = Units_GetDef(pries_def);
    int slot = -1;
    for (int w = 0; w < pd->num_weapons && slot < 0; w++)
        if (pd->weapons[w].shake_magnitude > 0) slot = w;
    ASSERT(slot >= 0);
    ASSERT_EQ_INT(3, (int)pd->weapons[slot].shake_magnitude);
    ASSERT(pd->weapons[slot].shake_duration > 0.99f &&
           pd->weapons[slot].shake_duration < 1.01f);
    /* A weapon that authors none has none. */
    const UnitDef *sd = Units_GetDef(dummy_def);
    ASSERT(sd->num_weapons >= 1);
    ASSERT_EQ_INT(0, (int)sd->weapons[0].shake_magnitude);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x, cy = units[0].world_y;
    int caster = Units_Spawn(pries_def, 1, 0, cx - 120, cy + 80);
    fill_mana(caster);
    int dummy = Units_Spawn(dummy_def, 1, 1, cx - 120 + 96, cy + 80);
    ASSERT(caster >= 0 && dummy >= 0);
    Units_SelectSingle(dummy);
    Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
    Units_SetOwner(dummy, 2, 1);
    Economy_AdjustCaps(&world->economy, 1, 100000, 500.0f);
    Economy_Earn(&world->economy, 1, 100000);
    Units_SelectSingle(caster);
    Units_CommandSetWeaponSlotSelected(slot);
    Units_CommandAttackUnit(caster, dummy);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    ASSERT_EQ_INT(0, ViewShake_Active());
    Timer timer;
    Timer_Init(&timer);
    const int32_t cam_x = world->cam_x, cam_y = world->cam_y;
    int shook = 0, shaking_frames = 0;
    for (int frame = 0; frame < 600; frame++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        /* Whatever the draw did, the camera is where it was. */
        ASSERT_EQ_INT(cam_x, world->cam_x);
        ASSERT_EQ_INT(cam_y, world->cam_y);
        if (ViewShake_Active()) { shook = 1; shaking_frames++; }
        else if (shook) break;
    }
    printf("(shook for %d frames) ", shaking_frames);
    ASSERT(shook);
    /* A second of it, give or take the frame it began on, unless a
     * second shot landed on top and stretched it. */
    ASSERT(shaking_frames >= 30);
    ASSERT_EQ_INT(0, ViewShake_Active());

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

#define STORY_SCRATCH_DIR "story_scratch"

/* The player is a setting and the name box on the multiplayer screen
 * shows whatever is remembered, so a case that opens a book under its
 * own name hands the name back on the way out. */
static char story_borrowed_name[32];

static void story_open_as(const char *who) {
    snprintf(story_borrowed_name, sizeof story_borrowed_name, "%s",
             Story_PlayerName());
    Story_SetPlayerName(who);
}

static void story_hand_the_name_back(void) {
    Story_SetPlayerName(story_borrowed_name);
    story_borrowed_name[0] = '\0';
}

/* A mission the install has a clip for is loaded by way of the clip,
 * so "it went to loading" is either the state itself or the clip
 * screen asked to hand over to it. */
static int story_next_is_loading(int next) {
    if (next == GAMESTATE_GAME_LOADING) return 1;
    return next == GAMESTATE_CREDITS &&
           Credits_RequestedState() == GAMESTATE_GAME_LOADING;
}

/* Issue #19. What a player does: wins the first chapter, presses
 * Proceed, and starts the second from the book. The second chapter's
 * clip is asked for and opens, the same way the first one was, because
 * the clip screen spends each request as it plays it (legacy:168662). */
TEST(the_next_chapter_plays_its_clip_after_a_win) {
    if (setup_vfs() != 0) SKIP("no data dir");
    char clip[160];
    if (!Story_MissionClip("takmission02_mt", 0, clip, sizeof(clip)))
        SKIP("this install has no mission clips");
    /* Issue #179. A mission's clips are named after it and nothing else
     * names them: Movies\<stem>.bik before it (legacy:168662) and
     * Movies\Post<stem>.bik after it (legacy:168719). */
    ASSERT_EQ_INT(1, Story_MissionClip("takmission01_mt", 0, clip, sizeof(clip)));
    ASSERT_EQ_STR("Movies/takmission01_mt.bik", clip);
    /* Found whatever case the file on disk is in. */
    ASSERT_EQ_INT(1, Story_MissionClip("TAKMISSION01_MT", 0, clip, sizeof(clip)));
    /* Most missions have nothing after them, and one does. */
    ASSERT_EQ_INT(0, Story_MissionClip("takmission01_mt", 1, clip, sizeof(clip)));
    ASSERT_EQ_INT(1, Story_MissionClip("takmission24_mt", 1, clip, sizeof(clip)));
    ASSERT_EQ_STR("Movies/Posttakmission24_mt.bik", clip);
    ASSERT_EQ_INT(0, Story_MissionClip("no such mission", 0, clip, sizeof(clip)));
    ASSERT_EQ_INT(0, Story_MissionClip("", 0, clip, sizeof(clip)));
    Settings_SetDirectory(STORY_SCRATCH_DIR);
    (void)Paths_SaveDir();
    remove(Settings_FilePath());
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    story_open_as("Garacaius");
    Story_SelectCampaign(0);
    Story_SelectChapter(0);

    /* Chapter one goes by way of its clip, after the kingdom's shield,
     * Movies\<side>.bik for the side Player1 plays (issue #538,
     * legacy:241639-241662). The mission is set up behind the clip. */
    int next = Story_StartMission(&platform, 0);
    ASSERT_EQ_INT(GAMESTATE_CREDITS, next);
    ASSERT_EQ_STR("Movies/ARAMON.bik", Credits_RequestedClip());
    ASSERT_EQ_STR("Movies/takmission01_mt.bik", Credits_RequestedThen());
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, Credits_RequestedState());
    ASSERT_NOT_NULL(World_Get());
    ASSERT_EQ_STR("takmission01_mt", World_Get()->map_name);
    /* And the clip screen opens it and goes where it was told. */
    ASSERT_EQ_INT(0, Credits_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, Credits_ReturnState());
    ASSERT_EQ_STR("", Credits_RequestedThen());
    Credits_Shutdown();
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);

    /* Won, the way the engine records a win, and Proceed. */
    world->skirmish_game_over = 1;
    world->skirmish_local_result = 1;
    world->mission_victory = 1;
    ASSERT_EQ_INT(0, EndScreen_Open(&platform, world));
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, EndScreen_Press("Proceed"));
    EndScreen_Close();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);

    /* The book opens on the second chapter and starts it by its clip. */
    ASSERT_EQ_INT(0, Story_Init(&platform));
    ASSERT_EQ_INT(1, Story_HighWaterChapter());
    ASSERT_EQ_INT(1, Story_SelectedChapter());
    next = Story_StartMission(&platform, Story_SelectedChapter());
    ASSERT_EQ_INT(GAMESTATE_CREDITS, next);
    ASSERT_EQ_STR("Movies/takmission02_mt.bik", Credits_RequestedThen());
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, Credits_RequestedState());
    ASSERT_EQ_INT(0, Credits_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, Credits_ReturnState());
    Credits_Shutdown();
    world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_STR("takmission02_mt", world->map_name);
    World_End(&platform);
    Story_Shutdown();

    /* The second clip plays when the first ends: a tick a frame, so the
     * pair takes the ticks of both shields, 105 and 126 frames. */
    Credits_RequestPair("Movies/ARAMON.bik", "Movies/ZHON.bik", GAMESTATE_CAMPAIGN);
    ASSERT_EQ_INT(0, Credits_Init(&platform));
    int ticks = 0;
    next = GAMESTATE_CREDITS;
    while (next == GAMESTATE_CREDITS && ticks++ < 1000)
        next = Credits_Tick(&platform, 1.0f);
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, next);
    printf("(%d ticks) ", ticks);
    ASSERT(ticks >= 200 && ticks < 300);
    Credits_Shutdown();
    /* A first clip the install lacks leaves the second. */
    Credits_RequestPair("Movies/NOSUCHSIDE.bik", "Movies/ZHON.bik", GAMESTATE_CAMPAIGN);
    ASSERT_EQ_INT(0, Credits_Init(&platform));
    Credits_Shutdown();

    story_hand_the_name_back();
    Settings_SetDirectory(NULL);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A mission names each player's side on its PlayerN line, the first
 * side whose name the line holds (legacy:169026-169095), and the game
 * hands it to that player at the start (legacy:177703-177749). The Iron
 * Plague's third mission puts the player on Creon against Veruna. The
 * Book of Darien's first keeps Aramon against Taros. */
TEST(a_mission_gives_each_player_the_side_its_line_names) {
    if (mount_iron_plague() != 0) SKIP("no game dir");
    if (!install_has_iron_plague_files()) {
        VFS_Shutdown();
        SKIP("install has no Iron Plague");
    }
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }

    int ip_next = Story_StartMissionFile(&platform, "takx03_ph.ota");
    /* The player's side is the shield shown first. */
    char ip_shield[64];
    snprintf(ip_shield, sizeof(ip_shield), "%s", Credits_RequestedClip());
    int has_creon_shield = BinkPlayer_ClipExists("Movies/CREON.bik");
    GameWorld *world = World_Get();
    int creon = world ? world->cfg.players[0].side : -1;
    int veruna = world ? world->cfg.players[1].side : -1;
    World_End(&platform);
    int base_next = Story_StartMissionFile(&platform, "takmission01_mt.ota");
    world = World_Get();
    int aramon = world ? world->cfg.players[0].side : -1;
    int taros = world ? world->cfg.players[1].side : -1;
    World_End(&platform);

    teardown_platform(&platform);
    VFS_Shutdown();
    ASSERT(story_next_is_loading(ip_next));
    ASSERT(story_next_is_loading(base_next));
    ASSERT_EQ_INT(TAK_SIDE_CREON, creon);
    ASSERT_EQ_INT(TAK_SIDE_VERUNA, veruna);
    ASSERT_EQ_INT(TAK_SIDE_ARAMON, aramon);
    ASSERT_EQ_INT(TAK_SIDE_TAROS, taros);
    if (has_creon_shield) ASSERT_EQ_STR("Movies/CREON.bik", ip_shield);
}

/* The campaign list is a scan of camps\*.tdf named through the
 * translate table (legacy:141576, legacy:143362). The blank entry is the
 * only one dropped (legacy:143366-143377), so an Iron Plague install
 * offers all three files it ships. The list is sorted on the shown name,
 * case-insensitively (legacy:261900-261990). */
TEST(story_offers_every_campaign_file_with_the_expansion) {
    /* The base game ships the one book. */
    if (mount_base_game() != 0) SKIP("no game dir");
    int base_count = Story_CampaignCount();
    char first[64] = "";
    if (base_count > 0) snprintf(first, sizeof first, "%s", Story_CampaignName(0));
    VFS_Shutdown();
    ASSERT_EQ_INT(1, base_count);
    ASSERT_EQ_STR("Book of Darien", first);

    if (mount_iron_plague() != 0) SKIP("no game dir");
    if (!install_has_iron_plague_files()) {
        VFS_Shutdown();
        SKIP("install has no Iron Plague");
    }
    int count = Story_CampaignCount();
    char names[3][64], files[3][64];
    int alt = -1;
    for (int i = 0; i < 3; i++) {
        snprintf(names[i], sizeof names[i], "%s",
                 i < count ? Story_CampaignName(i) : "");
        snprintf(files[i], sizeof files[i], "%s",
                 i < count ? Story_CampaignFile(i) : "");
        if (i < count && tak_stricmp(files[i], "ipalt.tdf") == 0) alt = i;
    }
    int alt_present = VFS_FileExists("camps/ipalt.tdf") == 0;

    /* Each book opens on its localised first chapter title. */
    char darien[96] = "", plague[96] = "";
    Story_SelectCampaign(0);
    snprintf(darien, sizeof darien, "%s", Story_ChapterText());
    Story_SelectCampaign(1);
    snprintf(plague, sizeof plague, "%s", Story_ChapterText());

    /* The chapter art frame is the chapter number for Book of Darien and
     * 0x32 above it for The Iron Plague (legacy:144460-144495). */
    Story_SelectCampaign(0);
    Story_UnlockAllChapters();
    Story_SelectChapter(0);
    int darien_first = Story_ChapterImageFrame();
    Story_SelectChapter(5);
    int darien_sixth = Story_ChapterImageFrame();
    Story_SelectCampaign(1);
    Story_UnlockAllChapters();
    Story_SelectChapter(0);
    int plague_first = Story_ChapterImageFrame();
    int plague_last_chapter = Story_ChapterCount() - 1;
    Story_SelectChapter(plague_last_chapter);
    int plague_last = Story_ChapterImageFrame();

    /* Shift held on Play, on The Iron Plague's last chapter, launches the
     * mission that ships with no chapter of its own (legacy:143903-143923). */
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    int plain_next = Story_StartChapter(&platform, 0);
    GameWorld *world = World_Get();
    char plain[96] = "";
    if (world) snprintf(plain, sizeof plain, "%s", world->map_name);
    World_End(&platform);
    int shift_next = Story_StartChapter(&platform, 1);
    world = World_Get();
    char shifted[96] = "";
    if (world) snprintf(shifted, sizeof shifted, "%s", world->map_name);
    World_End(&platform);
    teardown_platform(&platform);
    VFS_Shutdown();

    /* ipalt.tdf is there and no table names it, so it is not offered
     * (D-011). A playtester saw the chooser list it, which retail never
     * does. */
    ASSERT_EQ_INT(2, count);
    ASSERT_EQ_STR("Book of Darien", names[0]);
    ASSERT_EQ_STR("The Iron Plague", names[1]);
    ASSERT_EQ_STR("book of darien.tdf", files[0]);
    ASSERT_EQ_STR("the iron plague.tdf", files[1]);
    ASSERT_EQ_STR("", files[2]);
    ASSERT_EQ_INT(1, alt_present);
    ASSERT_EQ_INT(-1, alt);
    ASSERT_EQ_STR("All Hell Broken Loose", darien);
    ASSERT_EQ_STR("Blood and Gold", plague);
    ASSERT_EQ_INT(1, darien_first);
    ASSERT_EQ_INT(6, darien_sixth);
    ASSERT_EQ_INT(24, plague_last_chapter);
    ASSERT_EQ_INT(0x32, plague_first);
    ASSERT_EQ_INT(0x32 + 24, plague_last);
    ASSERT(story_next_is_loading(plain_next));
    ASSERT(story_next_is_loading(shift_next));
    ASSERT_EQ_STR("takx25_dh", plain);
    ASSERT_EQ_STR("takx26_dh", shifted);
}

/* ChapterText is the localised title, keyed by the campaign's mission
 * name (legacy:144520-144540), not the raw name the .tdf carries. */
/* ── Entry ───────────────────────────────────────────────────────────── */

/* The HelpText strip's own string, the way bs_help_text reads the
 * lobby's. */
static const char *story_help_text(void) {
    const GUIWidget *w = GUIRuntime_WidgetByName(Story_Runtime(), "HelpText");
    return w ? w->display_text : "(no HelpText)";
}

/* The ink box of one named label, for the heading cases below. */
static int story_text_box(const char *name, SDL_Rect *out) {
    GUIRuntime *rt = Story_Runtime();
    for (int i = 0; i < GUIRuntime_NumWidgets(rt); i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        if (w && tak_stricmp(w->name, name) == 0)
            return GUIRuntime_TextDrawRect(rt, i, out);
    }
    return -1;
}

/* A won mission is remembered between runs. The original writes a
 * highwater save under savedgames\<player> and reads it back when the
 * book opens (legacy:153802-153926, legacy:144384-144422). Here it is a
 * line in the settings file, which is the one thing the browser already
 * copies out of the tab (paths.c, web/shell.html restorePrefs). */
TEST(story_progress_outlives_the_run) {
    if (setup_vfs() != 0) SKIP("no data dir");
    Settings_SetDirectory(STORY_SCRATCH_DIR);
    /* SDL makes the preference directory on a desktop and the page
     * makes it in a browser. A scratch one has to be made here, or
     * every write to it is a no-op. */
    (void)Paths_SaveDir();
    remove(Settings_FilePath());

    /* The page turners stop at the furthest chapter reached. A win moves
     * it on, a loss leaves it (legacy:144404-144422). */
    story_open_as("Lokken");
    Story_SelectCampaign(0);
    Story_SelectChapter(0);
    int start_high = Story_HighWaterChapter();
    Story_MissionFinished(0);
    int after_loss = Story_HighWaterChapter();
    int chapter_after_loss = Story_SelectedChapter();
    Story_MissionFinished(1);
    int after_win = Story_HighWaterChapter();
    int chapter_after_win = Story_SelectedChapter();
    story_hand_the_name_back();
    /* A fresh mount rebuilds the book list, the way a new run does. */
    VFS_Shutdown();
    if (setup_vfs() != 0) SKIP("no data dir");

    /* Typing the cheat sets the high water mark to the whole campaign
     * (legacy:144228-144232). */
    story_open_as("Ari");
    Story_SelectCampaign(0);
    Story_SelectChapter(0);
    int locked = Story_HighWaterChapter();
    Story_TypeText("wasab");
    int part_way = Story_HighWaterChapter();
    Story_TypeText("i");
    int unlocked = Story_HighWaterChapter();
    int chapters = Story_ChapterCount();
    story_hand_the_name_back();
    VFS_Shutdown();
    if (setup_vfs() != 0) SKIP("no data dir");

    story_open_as("Elsin");
    Story_SelectCampaign(0);
    Story_SelectChapter(0);
    Story_MissionFinished(1);
    Story_MissionFinished(1);
    int reached = Story_HighWaterChapter();

    char written[8192] = "";
    FILE *fp = fopen(Settings_FilePath(), "r");
    if (fp) {
        size_t n = fread(written, 1, sizeof(written) - 1, fp);
        written[n] = '\0';
        fclose(fp);
    }
    int on_disk = strstr(written, "HighWater.Elsin.book of darien=2") != NULL;
    VFS_Shutdown();

    /* A fresh mount rebuilds the book list, the way a new run does. */
    int reopened = -1, opened_at = -1;
    if (setup_vfs() == 0) {
        reopened = Story_HighWaterChapter();
        opened_at = Story_SelectedChapter();
        VFS_Shutdown();
    }
    story_hand_the_name_back();
    Settings_SetDirectory(NULL);

    ASSERT_EQ_INT(0, start_high);
    ASSERT_EQ_INT(0, after_loss);
    ASSERT_EQ_INT(0, chapter_after_loss);
    ASSERT_EQ_INT(1, after_win);
    ASSERT_EQ_INT(1, chapter_after_win);
    ASSERT_EQ_INT(0, locked);
    ASSERT_EQ_INT(0, part_way);
    ASSERT_EQ_INT(48, chapters);
    ASSERT_EQ_INT(chapters - 1, unlocked);
    if (!on_disk) printf("(settings file holds: %.200s) ", written);
    ASSERT_EQ_INT(2, reached);
    ASSERT_EQ_INT(1, on_disk);
    ASSERT_EQ_INT(2, reopened);
    ASSERT_EQ_INT(2, opened_at);
}

/* The heading is drawn in the book's own decorative font, not the
 * generic one: bod.gui names bodfontdecor.gaf for the drop cap and the
 * numeral (bod.gui:242, bod.gui:265). Its C is 67 by 74 and its 1 is 22
 * by 49, where times new roman is a few pixels of each. */
TEST(story_chapter_heading_uses_the_book_font) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    Settings_SetDirectory(STORY_SCRATCH_DIR);
    (void)Paths_SaveDir();
    remove(Settings_FilePath());
    story_open_as("Thirsha");
    ASSERT_EQ_INT(0, Story_Init(&platform));
    /* The help strip carries the help of whatever the pointer is over and
     * nothing otherwise. bod.gui authors the word Tooltip into it
     * (bod.gui:114-119), placeholder art the original never shows. */
    char help[64] = "";
    snprintf(help, sizeof help, "%s", story_help_text());
    Story_SelectCampaign(0);
    Story_SelectChapter(0);
    Story_Tick(&platform, 1.0f / 60.0f);
    char after_tick[64] = "";
    snprintf(after_tick, sizeof after_tick, "%s", story_help_text());

    SDL_Rect cap = { 0, 0, 0, 0 }, num = { 0, 0, 0, 0 }, word = { 0, 0, 0, 0 };
    int got_cap = story_text_box("C", &cap);
    int got_num = story_text_box("ChapterNumber", &num);
    int got_word = story_text_box("Hapter", &word);

    /* The page turners are greyed out where there is nowhere to turn: the
     * original parks them on frame 0 and puts them on frame 2 when the
     * page exists (legacy:144085-144133). */
    int next_locked = GUIRuntime_DrawnFrame(Story_Runtime(), "NextPage");
    int prev_at_start = GUIRuntime_DrawnFrame(Story_Runtime(), "PreviousPage");
    Story_MissionFinished(1);
    Story_SelectChapter(0);
    Story_Tick(&platform, 1.0f / 60.0f);
    int next_open = GUIRuntime_DrawnFrame(Story_Runtime(), "NextPage");
    Story_SelectChapter(1);
    Story_Tick(&platform, 1.0f / 60.0f);
    int prev_on_two = GUIRuntime_DrawnFrame(Story_Runtime(), "PreviousPage");
    int next_on_two = GUIRuntime_DrawnFrame(Story_Runtime(), "NextPage");

    /* A playtester's report, "campaign": nothing typed showed in Enter
     * Your Name. The field is an edit box the runtime draws no text for,
     * so the chooser draws it. */
    if (install_has_iron_plague_files()) {
        story_hand_the_name_back();
        story_open_as("");
        /* Whatever ran before may have turned typing off. */
        SDL_StopTextInput();
        ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_DebugPress("ChangeUser"));
        ASSERT_EQ_INT(1, Story_ChooserIsOpen());
        ASSERT_EQ_INT(1, SDL_IsTextInputActive());
        snprintf(platform.text_in, sizeof(platform.text_in), "Lokken");
        platform.text_in_len = 6;
        ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_Tick(&platform, 1.0f / 60.0f));
        platform.text_in[0] = 0;
        platform.text_in_len = 0;
        ASSERT_EQ_STR("Lokken", Story_ChooserName());
        /* And it is in the frame: ink in the field over its fill. */
        SDL_Rect field;
        ASSERT_EQ_INT(1, Story_ChooserNameRect(&field));
        SDL_Surface *off = UI_Offscreen();
        ASSERT_NOT_NULL(off);
        uint32_t fill = SDL_MapRGBA(off->format, 16, 12, 8, 255);
        int ink = 0;
        for (int y = field.y; y < field.y + field.h; y++) {
            for (int x = field.x; x < field.x + field.w; x++) {
                uint32_t px = ((uint32_t *)((uint8_t *)off->pixels + y * off->pitch))[x];
                if (px != fill) ink++;
            }
        }
        printf("(%d pixels of ink in the name field) ", ink);
        ASSERT(ink > 30);
        /* Ok keeps the name. */
        ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_DebugPress("OK"));
        ASSERT_EQ_INT(0, Story_ChooserIsOpen());
        ASSERT_EQ_STR("Lokken", Story_PlayerName());
    } else {
        SKIP_MARK("install has no Iron Plague");
    }

    Story_Shutdown();
    story_hand_the_name_back();
    Settings_SetDirectory(NULL);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();

    ASSERT_EQ_STR("", help);
    ASSERT_EQ_STR("", after_tick);
    ASSERT_EQ_INT(0, next_locked);
    ASSERT_EQ_INT(0, prev_at_start);
    ASSERT_EQ_INT(2, next_open);
    ASSERT_EQ_INT(2, prev_on_two);
    ASSERT_EQ_INT(0, next_on_two);
    printf("(C %d,%d %dx%d numeral %d,%d %dx%d HAPTER %d,%d %dx%d) ",
           cap.x, cap.y, cap.w, cap.h, num.x, num.y, num.w, num.h,
           word.x, word.y, word.w, word.h);
    ASSERT_EQ_INT(0, got_cap);
    ASSERT_EQ_INT(0, got_num);
    ASSERT_EQ_INT(0, got_word);
    ASSERT_EQ_INT(67, cap.w);
    ASSERT_EQ_INT(74, cap.h);
    ASSERT_EQ_INT(22, num.w);
    ASSERT_EQ_INT(49, num.h);
    /* HAPTER in bodfontbody: 18+19+14+15+16+17 across, each but the A
     * with a 1 px hotspot gap after it, caps 20 tall. */
    ASSERT_EQ_INT(104, word.w);

    /* And the three land where the .gui puts them. The capital's cell is
     * 97,34 94x97 and carries alignment 9, left and bottom, so its
     * baseline is the bottom of the cell, and the C hangs two rows below
     * that. HAPTER's cell is 162,78 139x25 and carries 1, left and
     * centred, so its 18 tall line sits three rows down. The
     * numeral's cell is 165,72 98x96 and carries 0, centred both ways. */
    ASSERT_EQ_INT(97, cap.x);
    ASSERT_EQ_INT(59, cap.y);
    ASSERT_EQ_INT(162, word.x);
    ASSERT_EQ_INT(82, word.y);
    ASSERT_EQ_INT(203, num.x);
    ASSERT_EQ_INT(109, num.y);
    /* The capital spans the line the word is on, and the numeral sits
     * under the word rather than raised beside it. */
    ASSERT(cap.y <= word.y);
    ASSERT(cap.y + cap.h >= word.y + word.h);
    ASSERT(num.y >= word.y + word.h);
}

/* The Zhon jungle plants and ruins load, read as the original reads
 * them: ZonPSmudge01's value without its ';' runs on over damage, and
 * ZonRuin12's stray ';' joins the damage key, so neither sets it. */
TEST(zhon_plants_and_ruins_resolve) {
    if (setup_vfs() != 0) SKIP("no data dir");
    Features_LoadAll();
    FeatureDef plant, ruin, smudge;
    int ip = Features_FindByName("ZonPlant01");
    int ir = Features_FindByName("ZonRuin12");
    int is = Features_FindByName("ZonPSmudge01");
    if (ip >= 0) plant = *Features_GetByIndex(ip);
    if (ir >= 0) ruin = *Features_GetByIndex(ir);
    if (is >= 0) smudge = *Features_GetByIndex(is);
    Features_FreeAll();
    VFS_Shutdown();

    ASSERT(ip >= 0);
    ASSERT(ir >= 0);
    ASSERT(is >= 0);
    ASSERT_EQ_STR("Zhon", plant.world);
    ASSERT_EQ_INT(7, plant.footprint_x);
    ASSERT_EQ_INT(6, plant.footprint_z);
    ASSERT_EQ_STR("ZonPlant01", plant.seqname);
    ASSERT_EQ_STR("ZonPlant01a", plant.feature_dead);
    ASSERT_EQ_INT(16, ruin.footprint_z);
    ASSERT_EQ_INT(170, ruin.height);
    ASSERT_EQ_STR("ZonRuin12", ruin.seqname);
    ASSERT_EQ_INT(1, ruin.indestructible);
    ASSERT_EQ_INT(0, ruin.damage);
    ASSERT_EQ_INT(1, smudge.indestructible);
    ASSERT_EQ_INT(0, smudge.damage);
}

/* The shipped scenery dies and burns the way its files say: a tree of
 * 1000 plays its ten picture death and leaves the dead tree that still
 * blocks, a second ball leaves the smudge that does not, a wall of
 * 12000 drops a stage and then to rubble, and a burning tree is done
 * when its 62 frame flame is, before its spark (legacy:127838-128116). */
TEST(the_shipped_scenery_dies_and_burns_as_its_files_say) {
    if (setup_vfs() != 0) SKIP("no data dir");
    Features_LoadAll();
    int tree = Features_FindByName("CreTree01");
    int tree_a = Features_FindByName("CreTree01a");
    int smudge = Features_FindByName("CreTreesmudge01");
    int wall = Features_FindByName("AraWall01");
    int wall_a = Features_FindByName("AraWall01a");
    int wall_b = Features_FindByName("AraWall01b");
    int ara = Features_FindByName("AraTree01");
    int ara_a = Features_FindByName("AraTree01a");
    int die = Features_SequenceFrames(ara, 0);
    int burn = Features_SequenceFrames(ara, 1);
    int front = Features_SequenceFrames(ara, 2);
    int back = Features_SequenceFrames(ara, 3);
    int tree_die = Features_SequenceFrames(tree, 0);
    int wall_die = Features_SequenceFrames(wall, 0);

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    int ok = World_BeginLoad(NULL, &cfg, "synthetic", "aramon") == 0;
    GameWorld *w = World_Get();
    int stages[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
    int blocks[4] = { -1, -1, -1, -1 };
    int burnt_after = -1, neighbour_fx = -1;
    if (ok && w && tree >= 0 && wall >= 0 && ara >= 0 && tree_die > 0 && wall_die > 0) {
        w->map_pixels_w = w->map_pixels_h = 64 * 16;
        int t = Features_AddInstance(w, tree, 10, 10, 168, 168, 0, -1);
        int wl = Features_AddInstance(w, wall, 20, 20, 344, 344, 0, -1);
        int a = Features_AddInstance(w, ara, 40, 40, 648, 648, 0, -1);
        int n = Features_AddInstance(w, ara, 42, 40, 680, 648, 0, -1);
        Features_DebugHit(w, t, 2000, 0);
        for (int f = 0; f < tree_die; f++) Features_TickFrame(w);
        stages[0] = w->features[t].global_idx;
        blocks[0] = Features_GetByIndex(stages[0])->blocking;
        Features_DebugHit(w, t, 2000, 0);
        for (int f = 0; f < 200; f++) Features_TickFrame(w);
        stages[1] = w->features[t].global_idx;
        blocks[1] = Features_GetByIndex(stages[1])->blocking;
        for (int i = 0; i < 6; i++) Features_DebugHit(w, wl, 2000, 0);
        for (int f = 0; f < wall_die; f++) Features_TickFrame(w);
        stages[2] = w->features[wl].global_idx;
        blocks[2] = Features_GetByIndex(stages[2])->blocking;
        for (int i = 0; i < 5; i++) Features_DebugHit(w, wl, 2000, 0);
        for (int f = 0; f < 200; f++) Features_TickFrame(w);
        stages[3] = w->features[wl].global_idx;
        blocks[3] = Features_GetByIndex(stages[3])->blocking;
        Features_DebugHit(w, a, 50, 1);
        int f = 0;
        while (f < 400 && w->features[a].global_idx == ara) { Features_TickFrame(w); f++; }
        burnt_after = f;
        stages[4] = w->features[a].global_idx;
        neighbour_fx = w->features[n].fx;
    }
    World_End(NULL);
    Features_FreeAll();
    VFS_Shutdown();

    ASSERT(ok);
    ASSERT(tree >= 0 && tree_a >= 0 && smudge >= 0);
    ASSERT(wall >= 0 && wall_a >= 0 && wall_b >= 0);
    ASSERT(ara >= 0 && ara_a >= 0);
    ASSERT_EQ_INT(20, die);
    ASSERT_EQ_INT(74, burn);
    ASSERT_EQ_INT(60, front);
    ASSERT_EQ_INT(62, back);
    ASSERT_EQ_INT(tree_a, stages[0]);
    ASSERT_EQ_INT(1, blocks[0]);
    ASSERT_EQ_INT(smudge, stages[1]);
    ASSERT_EQ_INT(0, blocks[1]);
    ASSERT_EQ_INT(wall_a, stages[2]);
    ASSERT_EQ_INT(1, blocks[2]);
    ASSERT_EQ_INT(wall_b, stages[3]);
    ASSERT_EQ_INT(0, blocks[3]);
    ASSERT_EQ_INT(62, burnt_after);
    ASSERT_EQ_INT(ara_a, stages[4]);
    ASSERT_EQ_INT(FEATURE_FX_NONE, neighbour_fx);
}

/* A grove of the shipped AraTree01 29 cells across and 15 deep, a tree
 * on every cell or every other, lit along its west edge under the map
 * range's wind. Frames for the fire to reach the east edge, or -1, and
 * how many of the trees burn. */
static void forest_fire_run(int tree, int remastered, int gap, uint32_t seed,
                            int *cross_frames, int *burnt, int *total) {
    *cross_frames = -1;
    *burnt = *total = 0;
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.remastered = remastered;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return;
    GameWorld *w = World_Get();
    if (!w) { World_End(NULL); return; }
    w->map_pixels_w = w->map_pixels_h = 64 * 16;
    World_SeedRand(seed);
    Features_WindBegin(w, 25, 5000);
    int first = w->feature_count;
    for (int z = 0; z <= 14 / gap; z++)
        for (int x = 0; x <= 28 / gap; x++) {
            int cx = 10 + gap * x, cz = 10 + gap * z;
            Features_AddInstance(w, tree, cx, cz, cx * 16 + 8, cz * 16 + 8, 0, -1);
        }
    *total = w->feature_count - first;
    for (int i = first; i < w->feature_count; i++)
        if (w->features[i].tile_x == 10) Features_DebugHit(w, i, 50, 1);
    for (int f = 0; f < 30 * 300; f++) {
        Features_TickFrame(w);
        int east = 0, burning = 0;
        for (int i = first; i < w->feature_count; i++) {
            if (w->features[i].fx == FEATURE_FX_BURNING) burning++;
            if (w->features[i].tile_x == 38 && w->features[i].global_idx != tree) east = 1;
            if (w->features[i].tile_x == 38 && w->features[i].fx == FEATURE_FX_BURNING) east = 1;
        }
        if (east && *cross_frames < 0) *cross_frames = f + 1;
        if (!burning) break;
    }
    for (int i = first; i < w->feature_count; i++)
        if (w->features[i].global_idx != tree) (*burnt)++;
    World_End(NULL);
}

/* Under the remastered rules a fire spreads through the shipped trees,
 * and takes tens of seconds to cross a grove, slower than a walking
 * unit. With the rules off it stops at the trees the flame lit (D-036). */
TEST(a_remastered_forest_fire_crosses_a_grove_in_tens_of_seconds) {
    if (setup_vfs() != 0) SKIP("no data dir");
    Features_LoadAll();
    int tree = Features_FindByName("AraTree01");
    int cross[6], burnt[6], total[2] = { 0, 0 }, plain_cross = 0, plain_burnt = 0, n = 0;
    for (int k = 0; k < 6; k++)
        if (tree >= 0) forest_fire_run(tree, 1, k < 3 ? 2 : 1, 1000u + 77u * (uint32_t)k,
                                       &cross[k], &burnt[k], &total[k < 3 ? 0 : 1]);
    if (tree >= 0) forest_fire_run(tree, 0, 2, 1000u, &plain_cross, &plain_burnt, &n);
    Features_FreeAll();
    VFS_Shutdown();
    ASSERT(tree >= 0);
    printf("[28 cells: %d trees crossed in %d, %d and %d frames, burning %d, %d "
           "and %d, %d trees in %d, %d and %d, burning %d, %d and %d, %d with "
           "the rules off] ", total[0], cross[0], cross[1], cross[2], burnt[0],
           burnt[1], burnt[2], total[1], cross[3], cross[4], cross[5], burnt[3],
           burnt[4], burnt[5], plain_burnt);
    for (int k = 0; k < 6; k++) {
        /* Tens of seconds, and 448 px in that is under 30 px a second. */
        ASSERT(cross[k] >= 30 * 15);
        ASSERT(cross[k] <= 30 * 120);
        ASSERT(burnt[k] * 10 >= total[k < 3 ? 0 : 1] * 8);
    }
    ASSERT_EQ_INT(-1, plain_cross);
    ASSERT_EQ_INT(8, plain_burnt);
}

/* ── Fire on the shipped maps ─────────────────────────────────────── */

/* Every map TNT the install holds, the skirmish maps then the campaign's,
 * each file once. Returns the count and the skirmish share. */
static int all_map_tnts(char (**out)[256], int *skirmish_out) {
    char (*paths)[256] = NULL;
    int npaths = 0, cap = 0;
    TAK_MapEntry *maps = NULL;
    int nmaps = 0;
    if (TAK_Maps_Scan(&maps, &nmaps) == 0) {
        for (int i = 0; i < nmaps; i++) {
            if (npaths == cap) {
                cap = cap ? cap * 2 : 512;
                paths = tak_realloc(paths, (size_t)cap * sizeof(*paths));
            }
            if (TAK_Maps_FindFile(maps[i].key, "tnt", paths[npaths], sizeof(paths[0])) == 0)
                npaths++;
        }
    }
    TAK_Maps_Free(maps);
    int skirmish = npaths;
    static const char *const campaign[] = { "missions/*.tnt", "missions/missions/*.tnt" };
    for (size_t c = 0; c < sizeof(campaign) / sizeof(campaign[0]); c++) {
        char **files = NULL;
        int n = 0;
        if (VFS_ListFiles(campaign[c], &files, &n) != 0) n = 0;
        for (int i = 0; i < n; i++) {
            /* The loose tree and the archive can both list one map. */
            const char *base = strrchr(files[i], '/');
            base = base ? base + 1 : files[i];
            int seen = 0;
            for (int k = skirmish; k < npaths && !seen; k++) {
                const char *b = strrchr(paths[k], '/');
                seen = tak_stricmp(b ? b + 1 : paths[k], base) == 0;
            }
            if (!seen) {
                if (npaths == cap) {
                    cap = cap ? cap * 2 : 512;
                    paths = tak_realloc(paths, (size_t)cap * sizeof(*paths));
                }
                snprintf(paths[npaths++], sizeof(paths[0]), "%s", files[i]);
            }
            tak_free(files[i]);
        }
        tak_free(files);
    }
    *out = paths;
    *skirmish_out = skirmish;
    return npaths;
}

/* A feature a fire can reach: flamable, drawn from a GAF, with a burn. */
static int fire_burnable(int g) {
    const FeatureDef *fd = Features_GetByIndex(g);
    return fd && fd->flamable && !fd->object[0] && Features_SequenceFrames(g, 1) > 0;
}

/* The cells of map `t` that hold a burnable feature's top-left, as a
 * W*H grid of tree numbers or -1, with their cells listed. */
static int fire_trees(const TNTFile *t, int **grid_out, int **xs_out, int **zs_out) {
    int W = t->width_tiles, H = t->height_tiles;
    *grid_out = NULL; *xs_out = *zs_out = NULL;
    if (!t->feature_layer || W <= 0 || H <= 0) return 0;
    int names = t->num_feature_names;
    int8_t *burn = (int8_t *)tak_calloc((size_t)(names > 0 ? names : 1), 1);
    for (int q = 0; q < names; q++)
        burn[q] = (int8_t)(t->feature_names[q] &&
                           fire_burnable(Features_FindByName(t->feature_names[q])));
    int *grid = (int *)tak_malloc((size_t)W * (size_t)H * sizeof(int));
    int n = 0;
    for (int c = 0; c < W * H; c++) {
        uint16_t v = t->feature_layer[c];
        grid[c] = (v < 0xFFF0u && v < (uint16_t)names && burn[v]) ? n++ : -1;
    }
    int *xs = (int *)tak_malloc((size_t)(n ? n : 1) * sizeof(int));
    int *zs = (int *)tak_malloc((size_t)(n ? n : 1) * sizeof(int));
    for (int c = 0; c < W * H; c++)
        if (grid[c] >= 0) { xs[grid[c]] = c % W; zs[grid[c]] = c / W; }
    tak_free(burn);
    *grid_out = grid; *xs_out = xs; *zs_out = zs;
    return n;
}

static int fire_uf_find(int *p, int i) {
    while (p[i] != i) { p[i] = p[p[i]]; i = p[i]; }
    return i;
}

/* Groups of trees each within `reach` cells (the square a spark covers)
 * of another. comp[i] is tree i's group root, the return the largest. */
static int fire_groups(int W, int H, const int *grid, const int *xs, const int *zs,
                       int n, int reach, int *comp, int *size) {
    for (int i = 0; i < n; i++) { comp[i] = i; size[i] = 0; }
    for (int i = 0; i < n; i++)
        for (int dz = -reach; dz <= reach; dz++)
            for (int dx = -reach; dx <= reach; dx++) {
                int x = xs[i] + dx, z = zs[i] + dz;
                if (x < 0 || z < 0 || x >= W || z >= H) continue;
                int j = grid[z * W + x];
                if (j <= i) continue;
                int a = fire_uf_find(comp, i), b = fire_uf_find(comp, j);
                if (a != b) comp[a] = b;
            }
    int best = 0;
    for (int i = 0; i < n; i++) {
        comp[i] = fire_uf_find(comp, i);
        if (++size[comp[i]] > best) best = size[comp[i]];
    }
    return best;
}

/* A map's OTA wind range, the loader's defaults when it names none. */
static void fire_map_wind(const char *tnt_path, int *lo, int *hi) {
    *lo = 100; *hi = 2000;
    char ota[256];
    snprintf(ota, sizeof ota, "%s", tnt_path);
    size_t len = strlen(ota);
    if (len < 4) return;
    int upper = ota[len - 1] == 'T';
    memcpy(ota + len - 3, upper ? "OTA" : "ota", 3);
    TDFFile *t = TDF_Open(ota);
    if (!t) return;
    if (TDF_Load(t) == 0 && TDF_PushSection(t, "GlobalHeader") == 0) {
        *lo = TDF_ReadInt(t, "minwindspeed", 100);
        *hi = TDF_ReadInt(t, "maxwindspeed", 2000);
        TDF_PopSection(t);
    }
    TDF_Close(t);
}

#define FIRE_GAP_MAX 16

/* The gaps between the trees on every shipped map: each burnable tree's
 * nearest burnable neighbour, and the largest group each spark reach
 * from 3 to 8 cells joins. A measuring tool (TAK_FIRE_PROBE). */
TEST(fire_census_of_the_shipped_maps) {
    if (mount_iron_plague() != 0) SKIP("no game dir");
    Features_LoadAll();
    static uint32_t rgba[256];
    char (*paths)[256] = NULL;
    int skirmish = 0;
    int npaths = all_map_tnts(&paths, &skirmish);
    long cheb[FIRE_GAP_MAX + 2] = { 0 }, eucl[FIRE_GAP_MAX + 2] = { 0 };
    long trees_all = 0, in_ten[9] = { 0 }, in_five[9] = { 0 };
    int loaded = 0, with_trees = 0, wind_hist[8] = { 0 }, maps_ten[9] = { 0 };
    for (int m = 0; m < npaths; m++) {
        TNTFile tnt;
        if (TNT_Load(&tnt, paths[m], rgba) != 0) continue;
        loaded++;
        int lo, hi;
        fire_map_wind(paths[m], &lo, &hi);
        wind_hist[hi < 1000 ? 0 : hi < 2000 ? 1 : hi == 2000 ? 2 : hi < 4000 ? 3 : 4]++;
        int *grid, *xs, *zs;
        int n = fire_trees(&tnt, &grid, &xs, &zs);
        int W = tnt.width_tiles, H = tnt.height_tiles;
        if (n > 0) with_trees++;
        trees_all += n;
        int gap_n[FIRE_GAP_MAX + 2] = { 0 };
        for (int i = 0; i < n; i++) {
            int best_c = FIRE_GAP_MAX + 1, best_e2 = 1 << 30;
            for (int d = 1; d <= FIRE_GAP_MAX; d++) {
                for (int dz = -d; dz <= d; dz++)
                    for (int dx = -d; dx <= d; dx++) {
                        if (dx > -d && dx < d && dz > -d && dz < d) continue;
                        int x = xs[i] + dx, z = zs[i] + dz;
                        if (x < 0 || z < 0 || x >= W || z >= H || grid[z * W + x] < 0) continue;
                        if (d < best_c) best_c = d;
                        if (dx * dx + dz * dz < best_e2) best_e2 = dx * dx + dz * dz;
                    }
                if (best_e2 <= d * d) break;
            }
            int e = FIRE_GAP_MAX + 1;
            if (best_e2 < (1 << 30)) {
                e = (int)ceil(sqrt((double)best_e2));
                if (e > FIRE_GAP_MAX) e = FIRE_GAP_MAX + 1;
            }
            cheb[best_c]++;
            eucl[e]++;
            gap_n[best_c]++;
        }
        int median = 0;
        for (int acc = 0; median <= FIRE_GAP_MAX + 1; median++)
            if ((acc += gap_n[median]) * 2 >= n) break;
        int largest[9] = { 0 };
        int *comp = (int *)tak_malloc((size_t)(n ? n : 1) * sizeof(int));
        int *size = (int *)tak_malloc((size_t)(n ? n : 1) * sizeof(int));
        for (int r = 3; r <= 8; r++) {
            largest[r] = fire_groups(W, H, grid, xs, zs, n, r, comp, size);
            maps_ten[r] += largest[r] >= 10;
            for (int i = 0; i < n; i++) {
                if (size[comp[i]] >= 10) in_ten[r]++;
                if (size[comp[i]] >= 5) in_five[r]++;
            }
        }
        const char *base = strrchr(paths[m], '/');
        printf("\n    %-34s %3dx%-3d wind %4d-%-5d trees %5d  median gap %2d  "
               "largest at 3..8: %4d %4d %4d %4d %4d %4d",
               base ? base + 1 : paths[m], W, H, lo, hi, n,
               n ? median : 0, largest[3], largest[4], largest[5], largest[6],
               largest[7], largest[8]);
        tak_free(comp); tak_free(size);
        tak_free(grid); tak_free(xs); tak_free(zs);
        TNT_Close(&tnt);
    }
    int distinct = 0;
    for (int m = 0; m < npaths; m++) {
        const char *b = strrchr(paths[m], '/');
        int seen = 0;
        for (int k = 0; k < m && !seen; k++) {
            const char *c = strrchr(paths[k], '/');
            seen = tak_stricmp(c ? c + 1 : paths[k], b ? b + 1 : paths[m]) == 0;
        }
        distinct += !seen;
    }
    printf("\n    %d maps (%d skirmish, %d distinct names), %d loaded, %d with burnable "
           "trees, %ld trees", npaths, skirmish, distinct, loaded, with_trees, trees_all);
    for (int g = 0; g < Features_GetCount(); g++) {
        if (!fire_burnable(g)) continue;
        const FeatureDef *fd = Features_GetByIndex(g);
        int burnt = Features_FindByName(fd->feature_burnt);
        printf("\n    burnable %-20s chance %3d spark %3d burn %3d front %3d back %3d burnt %s%s",
               fd->name, fd->spread_chance, fd->spark_time, Features_SequenceFrames(g, 1),
               Features_SequenceFrames(g, 2), Features_SequenceFrames(g, 3),
               fd->feature_burnt, burnt >= 0 && fire_burnable(burnt) ? " (burns again)" : "");
    }
    printf("\n    max wind <1000 %d, <2000 %d, =2000 %d, <4000 %d, more %d",
           wind_hist[0], wind_hist[1], wind_hist[2], wind_hist[3], wind_hist[4]);
    printf("\n    nearest burnable neighbour, square cells (gap: trees, cumulative %%):");
    long acc = 0;
    for (int d = 1; d <= FIRE_GAP_MAX + 1; d++) {
        acc += cheb[d];
        printf("\n      %2d%s %6ld %5.1f", d, d > FIRE_GAP_MAX ? "+" : " ", cheb[d],
               trees_all ? 100.0 * (double)acc / (double)trees_all : 0.0);
    }
    printf("\n    nearest burnable neighbour, round cells:");
    acc = 0;
    for (int d = 1; d <= FIRE_GAP_MAX + 1; d++) {
        acc += eucl[d];
        printf("\n      %2d%s %6ld %5.1f", d, d > FIRE_GAP_MAX ? "+" : " ", eucl[d],
               trees_all ? 100.0 * (double)acc / (double)trees_all : 0.0);
    }
    for (int r = 3; r <= 8; r++)
        printf("\n    reach %d: %5.1f%% of trees in a group of 10 or more, %5.1f%% in 5 or more, "
               "%d maps with a group of 10 or more",
               r, trees_all ? 100.0 * (double)in_ten[r] / (double)trees_all : 0.0,
               trees_all ? 100.0 * (double)in_five[r] / (double)trees_all : 0.0, maps_ten[r]);
    printf("\n    ");
    tak_free(paths);
    Features_FreeAll();
    VFS_Shutdown();
    ASSERT(loaded > 0);
}

/* What a probe fire lit: the frame, the cell and the wind of each. */
#define FIRE_PROBE_MAX 16384
typedef struct FireLit { uint32_t frame; int x, z; int32_t wx, wz; } FireLit;
static FireLit g_fire_lit[FIRE_PROBE_MAX];
static int g_fire_lit_n;

static void fire_probe_hook(const struct GameWorld *w, const FeatureEvent *e) {
    if (e->kind != FEATURE_EVENT_BURNING || g_fire_lit_n >= FIRE_PROBE_MAX) return;
    FireLit *l = &g_fire_lit[g_fire_lit_n++];
    l->frame = w->feat_frame;
    l->x = w->features[e->idx].tile_x;
    l->z = w->features[e->idx].tile_z;
    l->wx = w->wind_x;
    l->wz = w->wind_z;
}

typedef struct FireRun {
    int forest, lit, lit_forest;
    int frames_out, f50, f90;
    int peak_frame;          /* most features lit in one frame */
    double down, up;         /* farthest lit along and against the wind, cells */
    double front_px_s;       /* fastest average from the start to a tree 10 cells off */
    double down_px_s, up_px_s; /* mean pace of the trees 3 or more cells down and up wind */
} FireRun;

/* The shipped map at `path` built as the loader builds it, under the
 * remastered rules or not, the wind in the map's range or none. The tree
 * nearest the middle of its largest forest at `reach` is lit and the
 * fire runs until it is out. */
static int fire_run_map(const char *path, int remastered, int wind, uint32_t seed,
                        int reach, FireRun *r) {
    static uint32_t rgba[256];
    memset(r, 0, sizeof *r);
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.remastered = remastered;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return -1;
    GameWorld *w = World_Get();
    if (!w || TNT_Load(&w->tnt, path, rgba) != 0) { World_End(NULL); return -1; }
    World_SeedRand(seed);
    int W = w->tnt.width_tiles, H = w->tnt.height_tiles;
    w->map_pixels_w = W * 16;
    w->map_pixels_h = H * 16;
    const uint16_t *fl = w->tnt.feature_layer;
    int n = 0;
    for (int c = 0; fl && c < W * H; c++) n += fl[c] < 0xFFF0u;
    w->features = (struct MapFeature *)tak_calloc((size_t)(n ? n : 1), sizeof(*w->features));
    for (int c = 0, k = 0; fl && c < W * H; c++) {
        uint16_t v = fl[c];
        if (v >= 0xFFF0u) continue;
        struct MapFeature *f = &w->features[k++];
        int g = v < (uint16_t)w->tnt.num_feature_names && w->tnt.feature_names[v]
                    ? Features_FindByName(w->tnt.feature_names[v]) : -1;
        const FeatureDef *fd = Features_GetByIndex(g);
        int fx = fd && fd->footprint_x > 0 ? fd->footprint_x : 1;
        int fz = fd && fd->footprint_z > 0 ? fd->footprint_z : 1;
        f->feat_id = v;
        f->tile_x = (uint16_t)(c % W);
        f->tile_z = (uint16_t)(c / W);
        f->global_idx = g;
        f->world_x = (int32_t)(c % W) * 16 + fx * 8;
        f->world_y = (int32_t)(c / W) * 16 + fz * 8;
        f->color_idx = -1;
        f->decompose_ticks = -1;
    }
    w->feature_count = n;
    w->feature_cap = n ? n : 1;
    Features_NoteListReplaced();
    Features_MarkChanged(w);
    int lo = 0, hi = 0;
    if (wind) fire_map_wind(path, &lo, &hi);
    Features_WindBegin(w, lo, hi);

    int *grid, *xs, *zs;
    int trees = fire_trees(&w->tnt, &grid, &xs, &zs);
    int *comp = (int *)tak_malloc((size_t)(trees ? trees : 1) * sizeof(int));
    int *size = (int *)tak_malloc((size_t)(trees ? trees : 1) * sizeof(int));
    r->forest = fire_groups(W, H, grid, xs, zs, trees, reach, comp, size);
    int root = -1;
    for (int i = 0; i < trees && root < 0; i++) if (size[comp[i]] == r->forest) root = comp[i];
    double cx = 0, cz = 0;
    for (int i = 0; i < trees; i++) if (comp[i] == root) { cx += xs[i]; cz += zs[i]; }
    if (r->forest) { cx /= r->forest; cz /= r->forest; }
    int start = -1;
    double best = 1e30;
    for (int i = 0; i < trees; i++) {
        if (comp[i] != root) continue;
        double d = (xs[i] - cx) * (xs[i] - cx) + (zs[i] - cz) * (zs[i] - cz);
        if (d < best) { best = d; start = i; }
    }
    int idx = -1;
    for (int i = 0; start >= 0 && i < w->feature_count; i++)
        if (w->features[i].tile_x == xs[start] && w->features[i].tile_z == zs[start]) idx = i;
    g_fire_lit_n = 0;
    Features_SetEventHook(fire_probe_hook);
    if (idx >= 0) Features_DebugHit(w, idx, 50, 1);
    int frame0 = (int)w->feat_frame, down_n = 0, up_n = 0;
    for (int f = 0; f < 30 * 900 && idx >= 0; f++) {
        int before = g_fire_lit_n;
        Features_TickFrame(w);
        if (g_fire_lit_n - before > r->peak_frame) r->peak_frame = g_fire_lit_n - before;
        int burning = 0;
        for (int i = 0; i < w->feature_count && !burning; i++)
            burning = w->features[i].fx == FEATURE_FX_BURNING;
        if (!burning) { r->frames_out = f + 1; break; }
    }
    Features_SetEventHook(NULL);
    r->lit = g_fire_lit_n;
    for (int k = 0; k < g_fire_lit_n; k++) {
        const FireLit *l = &g_fire_lit[k];
        int t = l->x >= 0 && l->x < W && l->z >= 0 && l->z < H ? grid[l->z * W + l->x] : -1;
        if (t >= 0 && comp[t] == root) r->lit_forest++;
        if (r->f50 == 0 && (k + 1) * 2 >= g_fire_lit_n) r->f50 = (int)l->frame - frame0;
        if (r->f90 == 0 && (k + 1) * 10 >= g_fire_lit_n * 9) r->f90 = (int)l->frame - frame0;
        if (start < 0 || l->frame == (uint32_t)frame0) continue;
        double dx = l->x - xs[start], dz = l->z - zs[start];
        double reach_px = sqrt(dx * dx + dz * dz) * 16.0;
        double rate = reach_px * 30.0 / (double)((int)l->frame - frame0);
        if (rate > r->front_px_s && reach_px >= 160.0) r->front_px_s = rate;
        double wl = sqrt((double)l->wx * l->wx + (double)l->wz * l->wz);
        if (wl > 0) {
            double along = (dx * l->wx + dz * l->wz) / wl;
            if (along > r->down) r->down = along;
            if (-along > r->up) r->up = -along;
            double pace = fabs(along) * 16.0 * 30.0 / (double)((int)l->frame - frame0);
            if (along >= 3.0) { r->down_px_s += pace; down_n++; }
            if (along <= -3.0) { r->up_px_s += pace; up_n++; }
        }
    }
    if (down_n) r->down_px_s /= down_n;
    if (up_n) r->up_px_s /= up_n;
    tak_free(comp); tak_free(size);
    tak_free(grid); tak_free(xs); tak_free(zs);
    World_End(NULL);
    return idx >= 0 ? 0 : -1;
}

/* A square of `tree` every `gap` cells 80 cells across, its middle lit
 * under a steady east wind of `speed`. How far east, west, north and
 * south the fire gets in a minute, and the frames each took. */
static void fire_run_square(int tree, int gap, int speed, uint32_t seed, double out[8]) {
    memset(out, 0, 8 * sizeof(double));
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.remastered = 1;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return;
    GameWorld *w = World_Get();
    World_SeedRand(seed);
    w->map_pixels_w = w->map_pixels_h = 128 * 16;
    Features_WindBegin(w, speed, speed + 1);
    Features_DebugSetWind(w, speed, 0x4000);
    w->wind_next_frame = 0xFFFFFF00u;
    int side = 40 / gap, mid = -1;
    for (int z = -side; z <= side; z++)
        for (int x = -side; x <= side; x++) {
            int cx = 64 + gap * x, cz = 64 + gap * z;
            int f = Features_AddInstance(w, tree, cx, cz, cx * 16 + 8, cz * 16 + 8, 0, -1);
            if (x == 0 && z == 0) mid = f;
        }
    g_fire_lit_n = 0;
    Features_SetEventHook(fire_probe_hook);
    if (mid >= 0) Features_DebugHit(w, mid, 50, 1);
    uint32_t f0 = w->feat_frame;
    for (int f = 0; f < 30 * 60; f++) Features_TickFrame(w);
    Features_SetEventHook(NULL);
    for (int q = 0; q < g_fire_lit_n; q++) {
        int dx = g_fire_lit[q].x - 64, dz = g_fire_lit[q].z - 64;
        double t = (double)(g_fire_lit[q].frame - f0);
        if (dx > out[0]) { out[0] = dx; out[1] = t; }
        if (-dx > out[2]) { out[2] = -dx; out[3] = t; }
        if (-dz > out[4]) { out[4] = -dz; out[5] = t; }
        if (dz > out[6]) { out[6] = dz; out[7] = t; }
    }
    World_End(NULL);
}

/* A fire lit in the largest forest of a few shipped maps, with the wind
 * on and off, under the remastered rules and the original's, and in a
 * square of trees under a steady wind. A measuring tool (TAK_FIRE_PROBE)
 * for the numbers in D-036. */
TEST(fire_on_the_shipped_maps) {
    if (mount_iron_plague() != 0) SKIP("no game dir");
    Features_LoadAll();
    static const char *const want[] = { "lake ferrix_jm.tnt", "new hindigal.tnt",
                                        "thorn boscage.tnt", "two castles.tnt",
                                        "riverfork wood.tnt", "black heart jungle.tnt" };
    int seeds = getenv("TAK_FIRE_SEEDS") ? atoi(getenv("TAK_FIRE_SEEDS")) : 5;
    char (*paths)[256] = NULL;
    int skirmish = 0;
    int npaths = all_map_tnts(&paths, &skirmish);
    int ran = 0;
    int tree = Features_FindByName("AraTree01");
    static const int gaps[] = { 1, 2, 5 };
    static const int speeds[] = { 0, 300, 2000 };
    for (int gi = 0; gi < 3 && tree >= 0; gi++)
        for (int si = 0; si < 3; si++) {
            double sum[8] = { 0 };
            for (int k = 0; k < 4; k++) {
                double o[8];
                fire_run_square(tree, gaps[gi], speeds[si], 31u + 17u * (uint32_t)k, o);
                for (int q = 0; q < 8; q++) sum[q] += o[q] / 4.0;
            }
            printf("\n    square gap %d wind %4d: in a minute east %4.1f cells (%4.1f px/s), "
                   "west %4.1f (%4.1f px/s), north %4.1f (%4.1f px/s), south %4.1f (%4.1f px/s)",
                   gaps[gi], speeds[si], sum[0], sum[1] > 0 ? sum[0] * 480.0 / sum[1] : 0.0,
                   sum[2], sum[3] > 0 ? sum[2] * 480.0 / sum[3] : 0.0, sum[4],
                   sum[5] > 0 ? sum[4] * 480.0 / sum[5] : 0.0, sum[6],
                   sum[7] > 0 ? sum[6] * 480.0 / sum[7] : 0.0);
        }
    for (size_t m = 0; m < sizeof(want) / sizeof(want[0]); m++) {
        int p = -1;
        for (int i = 0; i < npaths && p < 0; i++) {
            const char *b = strrchr(paths[i], '/');
            if (tak_stricmp(b ? b + 1 : paths[i], want[m]) == 0) p = i;
        }
        if (p < 0) { printf("\n    %s: not installed", want[m]); continue; }
        for (int mode = 0; mode < 3; mode++) {
            int remastered = mode > 0, wind = mode != 1;
            int nseeds = remastered ? seeds : 1, runs = 0, peak = 0;
            int lit_min = 1 << 30, lit_max = 0, forest = 0;
            double lit = 0, f90 = 0, out = 0, down = 0, up = 0, front = 0;
            double down_pace = 0, up_pace = 0;
            for (int s = 1; s <= nseeds; s++) {
                FireRun r;
                if (fire_run_map(paths[p], remastered, wind, 7919u * (uint32_t)s,
                                 FEATURE_SPARK_REACH, &r) != 0) continue;
                ran++;
                runs++;
                forest = r.forest;
                lit += r.lit_forest;
                if (r.lit_forest < lit_min) lit_min = r.lit_forest;
                if (r.lit_forest > lit_max) lit_max = r.lit_forest;
                f90 += r.f90 / 30.0;
                out += r.frames_out / 30.0;
                down += r.down;
                up += r.up;
                down_pace += r.down_px_s;
                up_pace += r.up_px_s;
                if (r.front_px_s > front) front = r.front_px_s;
                if (r.peak_frame > peak) peak = r.peak_frame;
            }
            if (!runs) continue;
            printf("\n    %-24s %-8s forest %3d: lit %5.1f (%d to %d), 90%% by %5.1f s, out "
                   "after %5.1f s, front up to %4.1f px/s, downwind %4.1f cells at %4.1f px/s, "
                   "upwind %4.1f at %4.1f, peak %d a frame", want[m],
                   !remastered ? "classic" : wind ? "wind" : "calm",
                   forest, lit / runs, lit_min, lit_max, f90 / runs, out / runs, front,
                   down / runs, down_pace / runs, up / runs, up_pace / runs, peak);
        }
    }
    printf("\n    ");
    tak_free(paths);
    Features_FreeAll();
    VFS_Shutdown();
    ASSERT(ran > 0);
}

/* A burning tree draws its burn picture with both flames in the classic
 * view, where an idle one drew only itself (legacy:211228-211240). */
TEST(the_classic_view_draws_a_burning_tree) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    Features_LoadAll();
    int ara = Features_FindByName("AraTree01");
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    int ok = ara >= 0 && World_BeginLoad(&platform, &cfg, "synthetic", "aramon") == 0;
    GameWorld *w = World_Get();
    uint32_t *idle = NULL, *burning = NULL;
    int changed = 0, flames_on = 0;
    if (ok && w) {
        w->map_pixels_w = w->map_pixels_h = 64 * 16;
        w->viewport_w = platform.window_w;
        w->viewport_h = platform.window_h;
        w->cam_x = w->cam_y = 0;
        for (int i = 0; i < 256; i++) w->features_rgba[i] = 0xff808080u;
        int t = Features_AddInstance(w, ara, 10, 10, 168, 168, 0, -1);
        SDL_SetRenderDrawColor(platform.renderer, 0, 0, 0, 255);
        SDL_RenderClear(platform.renderer);
        Units_RenderFeatures(w, &platform);
        idle = probe_read_pixels(&platform);
        Features_DebugHit(w, t, 50, 1);
        for (int f = 0; f < 10; f++) Features_TickFrame(w);
        flames_on = w->features[t].front_on && w->features[t].back_on;
        SDL_RenderClear(platform.renderer);
        Units_RenderFeatures(w, &platform);
        burning = probe_read_pixels(&platform);
        if (idle && burning)
            for (int i = 0; i < platform.window_w * platform.window_h; i++)
                changed += idle[i] != burning[i];
    }
    printf("[%d pixels changed] ", changed);
    free(idle);
    free(burning);
    World_End(&platform);
    Features_FreeAll();
    teardown_platform(&platform);
    VFS_Shutdown();
    ASSERT(ok);
    ASSERT(flames_on);
    ASSERT(changed > 200);
}

/* Every feature a map's name table lists resolves to a definition, on
 * the skirmish maps and the campaign's alike. The Temple of Blood map
 * pack names a zonhand_dead that no shipped file defines. */
TEST(every_feature_a_map_names_resolves) {
    if (setup_vfs() != 0) SKIP("no data dir");
    Features_LoadAll();
    static uint32_t rgba[256];
    char (*paths)[256] = NULL;
    int skirmish = 0;
    int npaths = all_map_tnts(&paths, &skirmish);

    int loaded = 0, names = 0, unresolved = 0, lost = 0;
    for (int m = 0; m < npaths; m++) {
        TNTFile tnt;
        if (TNT_Load(&tnt, paths[m], rgba) != 0) continue;
        loaded++;
        for (int q = 0; q < tnt.num_feature_names; q++) {
            names++;
            if (Features_FindByName(tnt.feature_names[q]) >= 0) continue;
            if (tak_stricmp(tnt.feature_names[q], "zonhand_dead") == 0) continue;
            int placed = 0;
            for (int c = 0; tnt.feature_layer &&
                            c < tnt.width_tiles * tnt.height_tiles; c++) {
                if (tnt.feature_layer[c] == q) placed++;
            }
            if (unresolved++ < 20)
                printf("\n    %s: '%s' x%d", paths[m], tnt.feature_names[q], placed);
            lost += placed;
        }
        TNT_Close(&tnt);
    }
    tak_free(paths);
    Features_FreeAll();
    VFS_Shutdown();

    printf("\n    %d skirmish and %d campaign maps, %d names, %d unresolved, %d placements lost ",
           skirmish, npaths - skirmish, names, unresolved, lost);
    ASSERT(skirmish > 0);
    ASSERT(npaths > skirmish);
    ASSERT_EQ_INT(npaths, loaded);
    ASSERT_EQ_INT(0, unresolved);
    ASSERT_EQ_INT(0, lost);
}

TEST(tech_tree_all_builder_menus_resolve) {
    if (setup_vfs() != 0) SKIP("no data dir");

    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }

    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);

    /* The 25 legacy builder menus (data/canbuild/<name>/). Every one
     * must resolve to a def and yield a non-empty menu whose entries
     * all resolve to loadable defs. This is the tech-tree corpus
     * gate: all four factions' builders and everything they summon. */
    static const char *builders[] = {
        "arabuild", "aracastl", "arakeep", "araking", "arapries",
        "tarcastl", "tardung", "tarhell", "tarnecro", "tarprie2",
        "tarpries", "tartb", "verasy", "vercastl", "verflag",
        "verkeep", "verliege", "verlihr", "vermage", "zonhand",
        "zonhunt", "zonhurt", "zonlord", "zonsham", "zontrain"
    };
    enum { N_BUILDERS = (int)(sizeof(builders) / sizeof(builders[0])) };
    int total_entries = 0;
    for (int i = 0; i < N_BUILDERS; i++) {
        int bdef = Units_FindDefByName(builders[i]);
        if (bdef < 0) printf("(missing def: %s) ", builders[i]);
        ASSERT(bdef >= 0);
        int menu[64];
        int n = Units_GetBuildables(bdef, menu, 64);
        if (n <= 0) printf("(empty menu: %s) ", builders[i]);
        ASSERT(n > 0);
        for (int m = 0; m < n; m++) {
            const UnitDef *pd = Units_GetDef(menu[m]);
            ASSERT_NOT_NULL(pd);
            ASSERT(pd->unitname[0] != '\0');
        }
        total_entries += n;
    }
    printf("(%d menus, %d entries) ", N_BUILDERS, total_entries);

    /* Production spot-check: every builder can actually START one of
     * its menu entries. Factories spawn products in-yard; mobile
     * builders get a widening ring of candidate sites near the start
     * position (start areas are guaranteed buildable terrain). */
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count >= 1);
    int32_t bx = units[0].world_x;
    int32_t by = units[0].world_y;
    for (int i = 0; i < N_BUILDERS; i++) {
        int bdef = Units_FindDefByName(builders[i]);
        int menu[64];
        int n = Units_GetBuildables(bdef, menu, 64);
        int bh = Units_Spawn(bdef, 1, 0,
                             bx + 200 + (i % 5) * 96,
                             by + 200 + (i / 5) * 96);
        ASSERT(bh >= 0);
        int started = -1;
        for (int m = 0; m < n && started < 0; m++) {
            units = Units_GetActive(&unit_count);
            int32_t px = units[bh].world_x;
            int32_t py = units[bh].world_y;
            for (int off = 0; off < 10 && started < 0; off++) {
                int32_t sx = px + 80 + (off % 5) * 64;
                int32_t sy = py + 80 + (off / 5) * 64;
                started = Units_BeginBuildingForUnit(bh, menu[m], sx, sy);
            }
        }
        if (started < 0) {
            /* A yard whose whole menu is naval genuinely cannot start
             * anything inland: the product's depth window gates the
             * build spot (legacy:9363-9373). Tolerate that one case,
             * everything else is a real failure. */
            int all_naval = (n > 0);
            for (int m = 0; m < n && all_naval; m++) {
                const UnitDef *pd = Units_GetDef(menu[m]);
                const MoveClassDef *mc = (pd && pd->movement_class[0])
                    ? TAK_MoveInfo_Find(&World_Get()->moveinfo,
                                        pd->movement_class)
                    : NULL;
                if (!mc || mc->min_water_depth <= 0) all_naval = 0;
            }
            if (all_naval) {
                printf("(naval-only yard on land: %s) ", builders[i]);
                continue;
            }
            printf("(cannot start any entry: %s) ", builders[i]);
        }
        ASSERT(started >= 0);
    }

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── Corpses ──────────────────────────────────────────────────────────
 *
 * A unit that dies leaves the feature its FBI names in `corpse`, on the
 * cells it stood on, once its death script has finished
 * (legacy:227267, 227395-227456). The body is a model feature that a
 * sweep clears, a raiser brings back and time rots away. The helpers
 * below load a map, find clear ground and kill a building there. */

/* A footprint-sized patch of ground with no feature standing in it, a
 * clear stand-off spot to its east, and flat enough to walk. Returns 1
 * and the centre on success. */
static int corpse_find_clear_ground(const GameWorld *world,
                                    int32_t near_x, int32_t near_y,
                                    int half_px, int32_t *out_x,
                                    int32_t *out_y) {
    for (int ring = 2; ring < 14; ring++) {
        for (int dy = -ring; dy <= ring; dy++) {
            for (int dx = -ring; dx <= ring; dx++) {
                if (dx != -ring && dx != ring && dy != -ring && dy != ring)
                    continue;
                int32_t cx = near_x + dx * 64;
                int32_t cy = near_y + dy * 64;
                if (cx < half_px + 64 || cy < half_px + 64) continue;
                if (cx + half_px + 300 >= world->map_pixels_w) continue;
                if (cy + half_px + 64 >= world->map_pixels_h) continue;
                int ok = 1;
                for (int oy = -half_px; oy <= half_px && ok; oy += 16) {
                    for (int ox = -half_px; ox <= half_px && ok; ox += 16) {
                        if (!Terrain_IsWalkable(world, cx + ox, cy + oy, 40))
                            ok = 0;
                    }
                }
                for (int i = 0; i < world->feature_count && ok; i++) {
                    const FeatureDef *fd =
                        Features_GetByIndex(world->features[i].global_idx);
                    int fpx = (fd && fd->footprint_x > 0) ? fd->footprint_x : 1;
                    int fpz = (fd && fd->footprint_z > 0) ? fd->footprint_z : 1;
                    int32_t fx0 = (int32_t)world->features[i].tile_x * 16;
                    int32_t fy0 = (int32_t)world->features[i].tile_z * 16;
                    if (fx0 + fpx * 16 <= cx - half_px - 16) continue;
                    if (fx0 >= cx + half_px + 16) continue;
                    if (fy0 + fpz * 16 <= cy - half_px - 16) continue;
                    if (fy0 >= cy + half_px + 16) continue;
                    ok = 0;
                }
                for (int sx = 0; sx <= 256 && ok; sx += 16) {
                    if (!Terrain_IsWalkable(world, cx + half_px + sx, cy, 40))
                        ok = 0;
                }
                if (!ok) continue;
                *out_x = cx;
                *out_y = cy;
                return 1;
            }
        }
    }
    return 0;
}

static int corpse_instance_at_cell(const GameWorld *world, int cdef,
                                   int cell_x, int cell_z) {
    for (int i = 0; i < world->feature_count; i++) {
        if (world->features[i].global_idx == cdef &&
            (int)world->features[i].tile_x == cell_x &&
            (int)world->features[i].tile_z == cell_z)
            return i;
    }
    return -1;
}

/* Boots two castles and returns 0, or prints the skip reason and
 * returns -1 with nothing to tear down. */
/* 0 when the skirmish is up, 1 when there is no data to run on (a
 * skip), -1 when the load itself failed, which the caller must report
 * as a failure. A failed boot tears down what it brought up. */
static void corpse_teardown(TAK_Platform *platform) {
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* One sim tick as the game loop runs it: the unit engines, then each
 * open side's sight on the loop's 5 Hz stagger (ingame.c). Tests that
 * drive the engines directly need the sight refresh, or an idle unit
 * never sees what stands by it. */
static void tick_with_sight(GameWorld *world, int t) {
    Units_TickEngines();
    if (!world) return;
    uint32_t owners = Units_PlayersWithUnits();
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (world->cfg.players[p - 1].kind == TAK_SLOT_CLOSED &&
            !(owners & (1u << p))) continue;
        if (((unsigned)t + (unsigned)p) % 12u == 0u) Fog_Update(world, p);
    }
}

static int corpse_boot(TAK_Platform *platform) {
    if (setup_vfs() != 0) { SKIP_MARK("no data dir"); return 1; }
    if (setup_platform(platform) != 0) { VFS_Shutdown(); return 1; }
    if (UI_Init() != 0) { corpse_teardown(platform); return -1; }
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    if (World_BeginLoad(platform, &cfg, "two castles", "aramon") != 0 ||
        Loading_Init(platform) != 0) {
        corpse_teardown(platform);
        return -1;
    }
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) { corpse_teardown(platform); return -1; }
    return 0;
}

static void corpse_shutdown(TAK_Platform *platform) {
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* ── Archers against melee ──────────────────────────────────────────
 * Fights on open ground in Two Castles with the shipped units. Both
 * seats are people, so no computer moves anything, and Line of Sight
 * is off. */

#define AD_MAX 16

typedef struct AdSide {
    const char *name;
    int n, cols, spacing;
    int dir;              /* -1 stands west of the gap, +1 east */
    int player;
    int h[AD_MAX];
} AdSide;

typedef struct AdFight {
    int ticks;
    int alive[2], hp[2];
    int blows[2];         /* weapon cycles started */
    int hits[2];          /* blows and arrows that took hit points */
} AdFight;

static int g_ad_tick;

static int ad_boot(TAK_Platform *platform, int crusades) {
    if (setup_vfs() != 0) { SKIP_MARK("no data dir"); return 1; }
    if (setup_platform(platform) != 0) { VFS_Shutdown(); return 1; }
    if (UI_Init() != 0) { corpse_teardown(platform); return -1; }
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    cfg.line_of_sight = 0;
    cfg.crusades_balance = crusades;
    if (World_BeginLoad(platform, &cfg, "two castles", "aramon") != 0 ||
        Loading_Init(platform) != 0) {
        corpse_teardown(platform);
        return -1;
    }
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) { corpse_teardown(platform); return -1; }
    int n = 0;
    Units_GetActive(&n);
    for (int i = 0; i < n; i++) Units_DebugSetAggro(i, UNIT_AGGRO_PASSIVE);
    g_ad_tick = 0;
    return 0;
}

/* Flat walkable ground w by h px, clear of features and 900 px from
 * every unit. */
static int ad_arena(const GameWorld *world, int w_px, int h_px,
                    int32_t *ox, int32_t *oy) {
    int best = 0x7fffffff;
    for (int32_t y = 200 + h_px / 2; y + h_px / 2 + 200 < world->map_pixels_h; y += 64) {
        for (int32_t x = 200 + w_px / 2; x + w_px / 2 + 200 < world->map_pixels_w; x += 64) {
            int n = 0, ok = 1, lo = 100000, hi = -100000;
            const Unit *u = Units_GetActive(&n);
            for (int i = 0; i < n && ok; i++) {
                if (u[i].alive != UNIT_ALIVE_ACTIVE) continue;
                int64_t dx = u[i].world_x - x, dy = u[i].world_y - y;
                if (dx * dx + dy * dy < 900 * 900) ok = 0;
            }
            for (int ty = -h_px / 2; ty <= h_px / 2 && ok; ty += 16) {
                for (int tx = -w_px / 2; tx <= w_px / 2 && ok; tx += 16) {
                    if (!Terrain_IsWalkable(world, x + tx, y + ty, 40)) ok = 0;
                    int h = Terrain_SampleHeight(world, x + tx, y + ty);
                    if (h < lo) lo = h;
                    if (h > hi) hi = h;
                }
            }
            for (int i = 0; i < world->feature_count && ok; i++) {
                const FeatureDef *fd = Features_GetByIndex(world->features[i].global_idx);
                int fx = (fd && fd->footprint_x > 0) ? fd->footprint_x : 1;
                int fz = (fd && fd->footprint_z > 0) ? fd->footprint_z : 1;
                int32_t x0 = (int32_t)world->features[i].tile_x * 16;
                int32_t y0 = (int32_t)world->features[i].tile_z * 16;
                if (x0 + fx * 16 > x - w_px / 2 - 32 && x0 < x + w_px / 2 + 32 &&
                    y0 + fz * 16 > y - h_px / 2 - 32 && y0 < y + h_px / 2 + 32)
                    ok = 0;
            }
            if (ok && hi - lo < best) {
                best = hi - lo;
                *ox = x;
                *oy = y;
                if (best <= 2) return 1;
            }
        }
    }
    return best < 0x7fffffff;
}

/* A block cols deep, its front column front_x px from x, on player's
 * seat. */
static int ad_spawn(AdSide *s, int32_t x, int32_t y, int front_x) {
    int def = Units_FindDefByName(s->name);
    if (def < 0 || s->n > AD_MAX) return -1;
    int rows = (s->n + s->cols - 1) / s->cols;
    for (int k = 0; k < s->n; k++) {
        int c = k % s->cols, r = k / s->cols;
        s->h[k] = Units_Spawn(def, s->player, s->player - 1,
                              x + s->dir * (front_x + c * s->spacing),
                              y - (rows - 1) * s->spacing / 2 + r * s->spacing);
        if (s->h[k] < 0) return -1;
    }
    return 0;
}

static void ad_tick(GameWorld *world, int ticks) {
    for (int t = 0; t < ticks; t++) tick_with_sight(world, g_ad_tick++);
}

/* Each unit of from is ordered at the unit of to nearest it. */
static void ad_order_nearest(const AdSide *from, const AdSide *to) {
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    for (int k = 0; k < from->n; k++) {
        const Unit *a = &u[from->h[k]];
        int best = -1;
        int64_t bd = 0;
        for (int j = 0; j < to->n; j++) {
            const Unit *b = &u[to->h[j]];
            if (b->alive != UNIT_ALIVE_ACTIVE) continue;
            int64_t dx = b->world_x - a->world_x, dy = b->world_y - a->world_y;
            if (best < 0 || dx * dx + dy * dy < bd) { best = to->h[j]; bd = dx * dx + dy * dy; }
        }
        if (best >= 0) Units_OrderAttack(from->h[k], best);
    }
}

static void ad_fight(GameWorld *world, AdSide s[2], int max_ticks, AdFight *f) {
    memset(f, 0, sizeof(*f));
    int32_t prev_hp[2][AD_MAX], prev_cd[2][AD_MAX];
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    for (int side = 0; side < 2; side++)
        for (int k = 0; k < s[side].n; k++) {
            prev_hp[side][k] = u[s[side].h[k]].health;
            prev_cd[side][k] = u[s[side].h[k]].weapon_state[0].cooldown_ticks;
        }
    int t = 0;
    while (t < max_ticks) {
        ad_tick(world, 1);
        t++;
        u = Units_GetActive(&n);
        int live[2] = { 0, 0 };
        for (int side = 0; side < 2; side++) {
            for (int k = 0; k < s[side].n; k++) {
                const Unit *a = &u[s[side].h[k]];
                int alive = a->alive == UNIT_ALIVE_ACTIVE;
                int hp = alive && a->health > 0 ? a->health : 0;
                if (hp < prev_hp[side][k]) f->hits[1 - side]++;
                prev_hp[side][k] = hp;
                if (!alive) continue;
                live[side]++;
                int cd = a->weapon_state[0].cooldown_ticks;
                if (cd > prev_cd[side][k] + 1) f->blows[side]++;
                prev_cd[side][k] = cd;
            }
        }
        if (live[0] == 0 || live[1] == 0) break;
    }
    f->ticks = t;
    u = Units_GetActive(&n);
    for (int side = 0; side < 2; side++)
        for (int k = 0; k < s[side].n; k++) {
            const Unit *a = &u[s[side].h[k]];
            if (a->alive != UNIT_ALIVE_ACTIVE) continue;
            f->alive[side]++;
            f->hp[side] += a->health;
        }
}

/* Two blocks gap px apart, front to front, on the flattest ground
 * that holds them. */
static int ad_place(GameWorld *world, AdSide s[2], int gap, int32_t *cx, int32_t *cy) {
    int rows = 1;
    for (int side = 0; side < 2; side++) {
        int r = (s[side].n + s[side].cols - 1) / s[side].cols;
        if (r > rows) rows = r;
    }
    int depth = s[0].cols * s[0].spacing + s[1].cols * s[1].spacing;
    if (!ad_arena(world, gap + depth + 400, rows * 48 + 400, cx, cy)) return -1;
    if (ad_spawn(&s[0], *cx, *cy, gap / 2) != 0) return -1;
    if (ad_spawn(&s[1], *cx, *cy, gap / 2) != 0) return -1;
    ad_tick(world, 2);
    return 0;
}

static void ad_print(const char *tag, const AdSide s[2], const AdFight *f) {
    printf("[%s: %.1f s, %s %d left %d hp %d blows %d hits, "
           "%s %d left %d hp %d blows %d hits] ", tag, f->ticks / 60.0,
           s[0].name, f->alive[0], f->hp[0], f->blows[0], f->hits[0],
           s[1].name, f->alive[1], f->hp[1], f->blows[1], f->hits[1]);
}

/* A swordsman that has cut down one archer walks on into reach of the
 * next, 40 px behind, rather than parking a cell short of it: the
 * original tests reach on every step (legacy:246390-246428). */
TEST(a_swordsman_closes_on_the_archer_behind_and_wins) {
    TAK_Platform platform;
    int rc = ad_boot(&platform, 0);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    GameWorld *world = World_Get();
    AdSide s[2] = {
        { "ARASWORD", 1, 1, 40, -1, 1, { 0 } },
        { "ARAARCH",  2, 2, 40, +1, 2, { 0 } },
    };
    int32_t cx = 0, cy = 0;
    AdFight f;
    int placed = ad_place(world, s, 260, &cx, &cy);
    if (placed == 0) {
        ad_order_nearest(&s[0], &s[1]);
        ad_order_nearest(&s[1], &s[0]);
        ad_fight(world, s, 90 * 60, &f);
        ad_print("1 against 2 in depth", s, &f);
    }
    corpse_shutdown(&platform);
    ASSERT_EQ_INT(0, placed);
    ASSERT_EQ_INT(0, f.alive[1]);
    ASSERT_EQ_INT(1, f.alive[0]);
    ASSERT(f.hits[0] >= 8);
}

/* An idle swordsman takes on what stands inside its weapon's range, 300
 * px since patch 3, though it sees only 135 (legacy:21113-21118). */
TEST(an_idle_swordsman_looks_as_far_as_its_weapon_reaches) {
    TAK_Platform platform;
    int rc = ad_boot(&platform, 0);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    GameWorld *world = World_Get();
    int32_t cx = 0, cy = 0;
    int sword = -1, far_archer = -1, near_archer = -1;
    int far_target = -2, near_target = -2, range = 0, sight = 0;
    int sdef = Units_FindDefByName("ARASWORD");
    int adef = Units_FindDefByName("ARAARCH");
    if (sdef >= 0 && adef >= 0 && ad_arena(world, 800, 400, &cx, &cy)) {
        range = Units_GetDef(sdef)->weapons[0].range;
        sight = Units_GetDef(sdef)->sight_distance;
        sword = Units_Spawn(sdef, 1, 0, cx - 160, cy);
        far_archer = Units_Spawn(adef, 2, 1, cx + 170, cy);
        if (sword >= 0 && far_archer >= 0) {
            Units_DebugSetAggro(far_archer, UNIT_AGGRO_PASSIVE);
            ad_tick(world, 60);
            int n = 0;
            far_target = Units_GetActive(&n)[sword].target;
            near_archer = Units_Spawn(adef, 2, 1, cx + 90, cy + 40);
            if (near_archer >= 0) {
                Units_DebugSetAggro(near_archer, UNIT_AGGRO_PASSIVE);
                ad_tick(world, 60);
                near_target = Units_GetActive(&n)[sword].target;
            }
        }
    }
    printf("[sight %d, range %d: at 330 px target %d, at 253 px target %d (archer %d)] ",
           sight, range, far_target, near_target, near_archer);
    corpse_shutdown(&platform);
    ASSERT(sword >= 0 && far_archer >= 0 && near_archer >= 0);
    ASSERT_EQ_INT(300, range);
    ASSERT_EQ_INT(-1, far_target);
    ASSERT_EQ_INT(near_archer, near_target);
}

/* An archer against a swordsman who stands still: when its FireWeapon
 * starts, and when its first arrow leaves. With kill_at > 0 the target
 * is killed that many ticks into the draw. */
static int ad_draw(int kill_at, int *draw_tick, int *shot_tick, int *cooldown_after) {
    TAK_Platform platform;
    int rc = ad_boot(&platform, 0);
    if (rc != 0) return rc;
    GameWorld *world = World_Get();
    int32_t cx = 0, cy = 0;
    int adef = Units_FindDefByName("ARAARCH");
    int sdef = Units_FindDefByName("ARASWORD");
    int ok = adef >= 0 && sdef >= 0 && ad_arena(world, 700, 400, &cx, &cy);
    int archer = ok ? Units_Spawn(adef, 1, 0, cx - 150, cy) : -1;
    int sword = ok ? Units_Spawn(sdef, 2, 1, cx + 150, cy) : -1;
    /* A second enemy for the archer to take once the first is gone. */
    int other = (ok && kill_at > 0) ? Units_Spawn(sdef, 2, 1, cx + 150, cy + 120) : -2;
    *draw_tick = *shot_tick = *cooldown_after = -1;
    if (archer >= 0 && sword >= 0 && other != -1) {
        Units_DebugSetAggro(sword, UNIT_AGGRO_PASSIVE);
        if (other >= 0) Units_DebugSetAggro(other, UNIT_AGGRO_PASSIVE);
        ad_tick(world, 2);
        Units_OrderAttack(archer, sword);
        int n = 0, prev_cd = 0;
        for (int t = 0; t < 600 && *shot_tick < 0; t++) {
            ad_tick(world, 1);
            const Unit *u = Units_GetActive(&n);
            int cd = u[archer].weapon_state[0].cooldown_ticks;
            if (*draw_tick < 0 && cd > prev_cd + 1) *draw_tick = t;
            prev_cd = cd;
            if (*draw_tick >= 0 && kill_at > 0 && t == *draw_tick + kill_at)
                Units_DebugKillHandle(sword);
            int pc = 0;
            const Projectile *p = Units_GetProjectiles(&pc);
            for (int i = 0; i < pc; i++)
                if (p[i].alive && p[i].shooter == archer) *shot_tick = t;
            if (*draw_tick >= 0 && t == *draw_tick + 150) {
                *cooldown_after = cd;
                if (kill_at > 0) break;
            }
        }
    } else {
        ok = 0;
    }
    corpse_shutdown(&platform);
    return ok ? 0 : -1;
}

/* A target that dies during the draw takes the arrow with it: the
 * script hears TargetCleared and never releases, and the reload is
 * spent (legacy:233924-233940). The archer takes the second enemy at
 * once, and no arrow flies at it before the reload is over. */
TEST(a_drawn_arrow_is_lost_when_its_target_dies) {
    int draw = -1, shot = -1, cd = -1;
    int rc = ad_draw(30, &draw, &shot, &cd);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    printf("[draw at %d, arrow at %d, reload left %d] ", draw, shot, cd);
    ASSERT(draw >= 0);
    ASSERT_EQ_INT(-1, shot);
    ASSERT(cd > 0);
}

/* A caster pays for a drawn spell when it leaves, not when the draw
 * starts (legacy:249341-249342, legacy:249460-249461), so one whose
 * target dies during the cast keeps its mana. */
static int ad_cast(int kill_at, float *max, float *at_draw, float *later,
                   char *name, size_t name_cap) {
    TAK_Platform platform;
    int rc = ad_boot(&platform, 0);
    if (rc != 0) return rc;
    GameWorld *world = World_Get();
    /* The Mage Archer's first weapon that costs mana. */
    int cdef = Units_FindDefByName("ARABOW");
    const UnitDef *cd = cdef >= 0 ? Units_GetDef(cdef) : NULL;
    int slot = -1;
    for (int w = 0; cd && w < cd->num_weapons && slot < 0; w++)
        if (cd->weapons[w].mana_per_shot > 0) slot = w;
    if (!cd || slot < 0 || !cd->script_launches) cdef = -1;
    int sdef = Units_FindDefByName("ARASWORD");
    int32_t cx = 0, cy = 0;
    int ok = cdef >= 0 && sdef >= 0 && ad_arena(world, 700, 400, &cx, &cy);
    int caster = ok ? Units_Spawn(cdef, 1, 0, cx - 80, cy) : -1;
    int sword = ok ? Units_Spawn(sdef, 2, 1, cx + 80, cy) : -1;
    *max = *at_draw = *later = -1.0f;
    if (cdef >= 0) snprintf(name, name_cap, "%s", Units_GetDef(cdef)->unitname);
    if (caster >= 0 && sword >= 0) {
        Units_DebugSetAggro(sword, UNIT_AGGRO_PASSIVE);
        ad_tick(world, 2);
        int n = 0;
        Units_DebugSetMana(caster, Units_GetActive(&n)[caster].mana_max);
        Units_OrderSetWeaponSlot(caster, slot);
        Units_OrderAttack(caster, sword);
        int prev_cd = 0, draw = -1;
        for (int t = 0; t < 600; t++) {
            ad_tick(world, 1);
            const Unit *u = Units_GetActive(&n);
            int cd = u[caster].weapon_state[slot].cooldown_ticks;
            if (draw < 0 && cd > prev_cd + 1) {
                draw = t;
                *max = u[caster].mana_max;
                *at_draw = u[caster].mana;
            }
            prev_cd = cd;
            if (draw >= 0 && kill_at > 0 && t == draw + kill_at)
                Units_DebugKillHandle(sword);
            if (draw >= 0 && t == draw + 150) {
                *later = u[caster].mana;
                break;
            }
        }
    } else {
        ok = 0;
    }
    corpse_shutdown(&platform);
    return ok ? 0 : -1;
}

TEST(a_caster_pays_for_a_spell_as_it_leaves) {
    float max = 0, at_draw = 0, later = 0;
    char name[32] = "";
    int rc = ad_cast(0, &max, &at_draw, &later, name, sizeof(name));
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    float lost_max = 0, lost_at_draw = 0, lost_later = 0;
    ASSERT_EQ_INT(0, ad_cast(10, &lost_max, &lost_at_draw, &lost_later,
                             name, sizeof(name)));
    printf("[%s mana %.0f: %.0f at the draw, %.0f after the cast, %.0f after "
           "a lost one] ", name, max, at_draw, later, lost_later);
    ASSERT(max > 0.0f);
    ASSERT(at_draw >= max - 1.0f);
    ASSERT(later < max - 1.0f);
    ASSERT(lost_later >= lost_max - 1.0f);
}

/* A blow the target steps out of before it lands strikes nothing, and
 * the swordsman swings again when it catches up rather than landing a
 * held blow on contact (legacy:246456-246468). */
TEST(a_blow_the_target_steps_out_of_is_spent) {
    TAK_Platform platform;
    int rc = ad_boot(&platform, 0);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    GameWorld *world = World_Get();
    int32_t cx = 0, cy = 0;
    int sdef = Units_FindDefByName("ARASWORD");
    int kdef = Units_FindDefByName("ARAKNIGH");
    int ok = sdef >= 0 && kdef >= 0 && ad_arena(world, 700, 400, &cx, &cy);
    int sword = ok ? Units_Spawn(sdef, 1, 0, cx - 24, cy) : -1;
    int knight = ok ? Units_Spawn(kdef, 2, 1, cx + 24, cy) : -1;
    int draw = -1, hp_after_release = -1, hp0 = -1, contact = -1, struck = -1;
    int32_t gap_at_release = -1;
    if (sword >= 0 && knight >= 0) {
        Units_DebugSetAggro(knight, UNIT_AGGRO_PASSIVE);
        ad_tick(world, 2);
        Units_OrderAttack(sword, knight);
        int n = 0, prev_cd = 0;
        for (int t = 0; t < 900 && struck < 0; t++) {
            ad_tick(world, 1);
            const Unit *u = Units_GetActive(&n);
            int cd = u[sword].weapon_state[0].cooldown_ticks;
            if (draw < 0 && cd > prev_cd + 1) {
                draw = t;
                hp0 = u[knight].health;
                Units_OrderMove(knight, cx + 150, cy);
            }
            prev_cd = cd;
            if (draw < 0) continue;
            if (t == draw + 45) {
                hp_after_release = u[knight].health;
                gap_at_release = u[knight].world_x - u[sword].world_x;
            }
            if (t > draw + 45 && contact < 0 && u[knight].velocity == 0 &&
                u[sword].anim_state == UNIT_ANIM_ATTACKING)
                contact = t;
            if (t > draw + 45 && u[knight].health < hp0) struck = t;
        }
    }
    corpse_shutdown(&platform);
    printf("[knight %d px off at the release, hp %d of %d, in reach again at "
           "%d, struck at %d] ", gap_at_release, hp_after_release, hp0,
           contact, struck);
    ASSERT(draw >= 0);
    ASSERT_EQ_INT(hp0, hp_after_release);
    ASSERT(contact > 0 && struck > 0);
    ASSERT(struck - contact >= 20);
}

/* One archer against one swordsman from 420 px: the swordsman wins with
 * about what the original's rules leave him, 1393 of 2500 hp after
 * 17.1 s (reload, damage, speed and the scripted release). */
TEST(an_archer_against_a_swordsman_ends_as_the_originals_rules_give) {
    TAK_Platform platform;
    int rc = ad_boot(&platform, 0);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    GameWorld *world = World_Get();
    AdSide s[2] = {
        { "ARAARCH",  1, 1, 40, -1, 1, { 0 } },
        { "ARASWORD", 1, 1, 40, +1, 2, { 0 } },
    };
    int32_t cx = 0, cy = 0;
    AdFight f;
    int placed = ad_place(world, s, 420, &cx, &cy);
    if (placed == 0) {
        ad_order_nearest(&s[0], &s[1]);
        ad_order_nearest(&s[1], &s[0]);
        ad_fight(world, s, 90 * 60, &f);
        ad_print("1 against 1", s, &f);
    }
    corpse_shutdown(&platform);
    ASSERT_EQ_INT(0, placed);
    ASSERT_EQ_INT(0, f.alive[0]);
    ASSERT_EQ_INT(1, f.alive[1]);
    ASSERT(f.hp[1] >= 1250 && f.hp[1] <= 1520);
    ASSERT(f.ticks >= 60 * 15 && f.ticks <= 60 * 19);
}

/* ── The Harpy's mind control ───────────────────────────────────────
 * docs/notes/2026-09-04-combat-mechanics.md, The shot's flight. */

#define MC_DUEL_TICKS 900
#define MC_DUEL_SLOTS 512

/* Use Crusades Units loads the Crusades balance set, unitscb/ in place
 * of units/ (legacy:162511-162515), with its 3000 hp swordsman. */
TEST(crusades_units_load_the_crusades_balance_set) {
    TAK_Platform platform;
    int rc = ad_boot(&platform, 1);
    if (rc == 1) return;
    ASSERT_EQ_INT(0, rc);
    int sdef = Units_FindDefByName("ARASWORD");
    int hp = sdef >= 0 ? Units_GetDef(sdef)->max_health : -1;
    int crusades_files = VFS_FileExists("unitscb/arasword.fbi") == 0;
    corpse_shutdown(&platform);
    rc = ad_boot(&platform, 0);
    ASSERT_EQ_INT(0, rc);
    sdef = Units_FindDefByName("ARASWORD");
    int std_hp = sdef >= 0 ? Units_GetDef(sdef)->max_health : -1;
    corpse_shutdown(&platform);
    printf("[swordsman %d hp with Crusades units, %d without] ", hp, std_hp);
    if (!crusades_files) { SKIP_MARK("no Crusades unit set"); return; }
    ASSERT_EQ_INT(3000, hp);
    ASSERT_EQ_INT(2500, std_hp);
}

TEST(a_dead_unit_leaves_its_corpse_when_the_death_finishes) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    /* A corpse left alone rots on schedule. */
    {

    int wdef = Units_FindDefByName("ARASWORD");
    ASSERT(wdef >= 0);
    const UnitDef *wd = Units_GetDef(wdef);
    int cdef = Features_FindByName(wd->corpse);
    ASSERT(cdef >= 0);
    const FeatureDef *cd = Features_GetByIndex(cdef);
    /* decomposetime is seconds (legacy:127384-127386): the shipped
     * swordsman's body lies for half a minute, not one second. */
    ASSERT(cd->decompose_time >= 20 * 30);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = 0, cy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 256,
                                    units[0].world_y + 384, 40, &cx, &cy));
    int before = world->feature_count;
    int h = Units_Spawn(wdef, 1, 0, cx, cy);
    ASSERT(h >= 0);
    int fpx = wd->footprint_x > 0 ? wd->footprint_x : 1;
    int fpz = wd->footprint_z > 0 ? wd->footprint_z : 1;
    int cell_x = Occ_TileOf(cx - fpx * 8) + wd->corpse_adjust_x;
    int cell_z = Occ_TileOf(cy - fpz * 8) + wd->corpse_adjust_z;
    ASSERT_EQ_INT(h, Units_DebugKillHandle(h));
    int ci = -1;
    for (int t = 0; t < 600 && ci < 0; t++) {
        Units_TickEngines();
        ci = corpse_instance_at_cell(world, cdef, cell_x, cell_z);
    }
    ASSERT(ci >= 0);
    int32_t fx, fy;
    ASSERT_EQ_INT(0, Features_InstanceCentre(world, ci, &fx, &fy));

    /* The countdown holds the original's frames, one per 30 Hz frame
     * (legacy:128400-128402): twice that many of our ticks. */
    int rot = cd->decompose_time * 2;
    for (int t = 0; t < rot - 1; t++) Units_TickEngines();
    ci = corpse_instance_at_cell(world, cdef, cell_x, cell_z);
    ASSERT(ci >= 0);
    ASSERT_EQ_INT(1, Features_InstanceDecomposeTicks(world, ci));
    ASSERT_EQ_INT(0, Features_InstanceSinkTicks(world, ci));
    ASSERT_EQ_INT(ci, Features_FindReclaimableAt(world, fx, fy));

    /* The frame the countdown ends the body starts sinking and takes no
     * more orders (legacy:128403-128405). */
    Units_TickEngines();
    ci = corpse_instance_at_cell(world, cdef, cell_x, cell_z);
    ASSERT(ci >= 0);
    ASSERT(Features_InstanceSinkTicks(world, ci) > 0);
    ASSERT_EQ_INT(-1, Features_FindReclaimableAt(world, fx, fy));
    ASSERT_EQ_INT(-1, Features_FindResurrectableAt(world, fx, fy));
    ASSERT_EQ_INT(before + 1, world->feature_count);
    /* A raiser sent now gets nowhere. */
    int kdef = Units_FindDefByName("ARAKING");
    int k = Units_Spawn(kdef, 1, 0, cx + 40 + 192, cy);
    ASSERT(k >= 0);
    Units_SelectSingle(k);
    ASSERT_EQ_INT(0, Units_CommandResurrectFeatureSelected(fx, fy));
    ASSERT_EQ_INT(0, Units_CommandReclaimFeatureSelected(fx, fy));

    /* It sinks for the original's 60 frames, then the record goes
     * (legacy:128407-128414). */
    for (int t = 0; t < FEATURE_SINK_TICKS - 2; t++) Units_TickEngines();
    ASSERT(corpse_instance_at_cell(world, cdef, cell_x, cell_z) >= 0);
    Units_TickEngines();
    ASSERT_EQ_INT(-1, corpse_instance_at_cell(world, cdef, cell_x, cell_z));
    ASSERT_EQ_INT(before, world->feature_count);
    ASSERT_EQ_INT(1, Terrain_IsWalkable(world, cx, cy, 255));

    }

    /* A tower's wreck. */

    int wdef = Units_FindDefByName("ARAAT");
    ASSERT(wdef >= 0);
    const UnitDef *wd = Units_GetDef(wdef);
    ASSERT_NOT_NULL(wd);
    ASSERT(wd->corpse[0] != '\0');
    int cdef = Features_FindByName(wd->corpse);
    ASSERT(cdef >= 0);
    const FeatureDef *cd = Features_GetByIndex(cdef);
    ASSERT_NOT_NULL(cd);
    /* A corpse is a model, not a sprite. A building's wreck blocks,
     * never rots and cannot be raised: decomposetime and resurrectable
     * are keys only mobile units' corpses carry (data fact, the
     * corpse TDFs under features/corpses). */
    ASSERT(cd->object[0] != '\0');
    ASSERT(cd->blocking);
    ASSERT_EQ_INT(0, cd->decompose_time);
    ASSERT(cd->reclaimable);
    ASSERT(!cd->resurrectable);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = 0, cy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 256,
                                    units[0].world_y, 40, &cx, &cy));
    int before = world->feature_count;
    int h = Units_Spawn(wdef, 1, 3, cx, cy);
    ASSERT(h >= 0);
    units = Units_GetActive(&unit_count);
    int fpx = wd->footprint_x > 0 ? wd->footprint_x : 1;
    int fpz = wd->footprint_z > 0 ? wd->footprint_z : 1;
    int cell_x = Occ_TileOf(units[h].world_x - fpx * 8) + wd->corpse_adjust_x;
    int cell_z = Occ_TileOf(units[h].world_y - fpz * 8) + wd->corpse_adjust_z;
    float heading = units[h].heading;

    ASSERT_EQ_INT(h, Units_DebugKillHandle(h));
    units = Units_GetActive(&unit_count);
    /* Dying, not dead: the script is running and nothing lies on the
     * ground yet. */
    ASSERT_EQ_INT(UNIT_ALIVE_DYING, units[h].alive);
    ASSERT_EQ_INT(1, units[h].corpse_type);
    ASSERT_EQ_INT(-1, corpse_instance_at_cell(world, cdef, cell_x, cell_z));

    int ci = -1, appeared = -1;
    for (int t = 0; t < 600 && ci < 0; t++) {
        Units_TickEngines();
        ci = corpse_instance_at_cell(world, cdef, cell_x, cell_z);
        if (ci >= 0) appeared = t + 1;
    }
    printf("[%s -> %s cell %d,%d after %d ticks] ",
           wd->unitname, cd->name, cell_x, cell_z, appeared);
    ASSERT(ci >= 0);
    units = Units_GetActive(&unit_count);
    /* The body goes down at the destroy step, the tick the death
     * finishes, never earlier (legacy:227350). */
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, units[h].alive);
    ASSERT_EQ_INT(before + 1, world->feature_count);
    /* It keeps the unit's spot, facing and colours (legacy:128220,
     * 227429), and a wreck with no decomposetime never counts down. */
    ASSERT_EQ_INT(cx, world->features[ci].world_x);
    ASSERT_EQ_INT(cy, world->features[ci].world_y);
    ASSERT_EQ_INT(3, world->features[ci].color_idx);
    int expect_angle = (int)((heading / 6.2831853f) * 65536.0f) & 0xffff;
    int got_angle = world->features[ci].heading;
    ASSERT(abs(got_angle - expect_angle) <= 1);
    ASSERT_EQ_INT(-1, Features_InstanceDecomposeTicks(world, ci));
    ASSERT_EQ_INT(0, Features_InstanceSinkTicks(world, ci));
    /* A blocking corpse takes over the ground it stood on. */
    if (cd->blocking) ASSERT_EQ_INT(0, Terrain_IsWalkable(world, cx, cy, 255));
    /* The sweep cursor sees a wreck; a raiser sees nothing to raise
     * in a fallen building. */
    ASSERT_EQ_INT(ci, Features_FindReclaimableAt(world, cx, cy));
    ASSERT_EQ_INT(-1, Features_FindResurrectableAt(world, cx, cy));

    /* One rendered frame with the wreck in view drives the corpse
     * model pass (a feature with `object` is a 3DO, legacy:211200). */
    world->cam_x = cx - world->viewport_w / 2;
    world->cam_y = cy - world->viewport_h / 2;
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.accumulator = timer.sim_dt;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    InGame_Shutdown();
    ASSERT(corpse_instance_at_cell(world, cdef, cell_x, cell_z) >= 0);
    /* That frame baked the wreck's model. */
    ASSERT(Units_DebugCorpseMeshCount() > 0);
    /* Every piece of it draws: the tower's wreck keeps its body in a
     * piece named AraAt_Dead, which no name rule may hide. */
    ASSERT_EQ_INT(0, Units_DebugCorpseHiddenPieces(cdef));

    /* A monarch leaves no body: its script asks for none
     * (legacy:227142, and the original ARAKING Killed writes 0). */
    int kdef = Units_FindDefByName("ARAKING");
    ASSERT(kdef >= 0);
    int k = Units_Spawn(kdef, 1, 3, cx + 200, cy + 100);
    ASSERT(k >= 0);
    int count_before_king = world->feature_count;
    ASSERT_EQ_INT(k, Units_DebugKillHandle(k));
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(0, units[k].corpse_type);
    for (int t = 0; t < 900 && units[k].alive == UNIT_ALIVE_DYING; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
    }
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, units[k].alive);
    ASSERT(world->feature_count <= count_before_king);

    /* Issue #109. A unit killed mid fight stops fighting the instant it
     * dies. The original raises its dying flag on the lethal hit
     * (legacy:227258), the update returns early for a unit carrying it
     * (legacy:233748), and nothing picks such a unit as a target
     * (legacy:233996). Ours took its killer back as a target, walked
     * after it, and the walk thread it re-armed every tick kept the death
     * from finishing, so the body stood in its colours and swung. */
    {

    int sdef = Units_FindDefByName("ARASWORD");
    ASSERT(sdef >= 0);
    const UnitDef *sd = Units_GetDef(sdef);
    ASSERT_NOT_NULL(sd);
    ASSERT(sd->max_velocity > 0.0f);
    ASSERT(sd->num_weapons >= 1);
    int cdef = Features_FindByName(sd->corpse);
    ASSERT(cdef >= 0);
    /* Out of the sword's reach but inside its sight when the data
     * allows it, so a body that still fought would have to walk, which
     * is the case that never finished dying. Otherwise in reach, which
     * is the case that kept swinging. */
    int32_t range = sd->weapons[0].range;
    int32_t gap = sd->sight_distance > range + 40 ? sd->sight_distance - 20
                                                   : range - 8;
    printf("[sight %d range %d gap %d] ", (int)sd->sight_distance,
           (int)range, (int)gap);
    ASSERT(gap > 24);

    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int32_t cx = 0, cy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 256,
                                    units[0].world_y - 384, 40, &cx, &cy));
    int victim = Units_Spawn(sdef, 1, 3, cx, cy);
    ASSERT(victim >= 0);
    int foe = Units_Spawn(sdef, 2, 5, cx + gap, cy);
    ASSERT(foe >= 0);
    Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderAttack(victim, foe));

    for (int t = 0; t < 30; t++) Units_TickEngines();
    units = Units_GetActive(&n);
    ASSERT_EQ_INT(foe, units[victim].target);
    int foe_hp = units[foe].health;

    ASSERT_EQ_INT(victim, Units_DebugKillHandle(victim));
    units = Units_GetActive(&n);
    ASSERT_EQ_INT(UNIT_ALIVE_DYING, units[victim].alive);
    /* The order dies with the unit. */
    ASSERT_EQ_INT(-1, units[victim].target);
    ASSERT_EQ_INT(UNIT_CMD_NONE, units[victim].cmd_kind);
    int32_t died_x = units[victim].world_x;
    int32_t died_y = units[victim].world_y;
    int feat_before = world->feature_count;

    int ticks = 0;
    while (ticks < 600 && units[victim].alive == UNIT_ALIVE_DYING) {
        Units_TickEngines();
        units = Units_GetActive(&n);
        ticks++;
        /* It never takes its foe back, never takes a step, and never
         * lands a blow. */
        ASSERT_EQ_INT(-1, units[victim].target);
        ASSERT_EQ_INT(UNIT_CMD_NONE, units[victim].cmd_kind);
        ASSERT_EQ_INT(UNIT_ANIM_DYING, units[victim].anim_state);
        ASSERT_EQ_INT(died_x, units[victim].world_x);
        ASSERT_EQ_INT(died_y, units[victim].world_y);
        ASSERT_EQ_INT(foe_hp, units[foe].health);
    }
    printf("[corpse after %d ticks] ", ticks);
    /* The death finishes and a body lies where it fell. */
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, units[victim].alive);
    ASSERT(ticks < 600);
    ASSERT_EQ_INT(feat_before + 1, world->feature_count);

    }

    corpse_shutdown(&platform);
    /* The world and its atlases are gone, so no corpse mesh that
     * points into them may outlive it into the next battle. */
    ASSERT_EQ_INT(0, Units_DebugCorpseMeshCount());
}

static int g_wander_blasts, g_wander_bad, g_wander_def, g_wander_slot;
/* The archer's arrows when it answers are not the shot's. */
static void wander_note_blast(const UnitsBlast *b) {
    if (b->def != g_wander_def || b->slot != g_wander_slot) return;
    g_wander_blasts++;
    if (b->struck != -1) g_wander_bad++;
}

/* The live wandering shot, or NULL. */
static const Projectile *wander_shot(void) {
    int n = 0;
    const Projectile *p = Units_GetProjectiles(&n);
    for (int i = 0; p && i < n; i++)
        if (p[i].alive && p[i].wander) return &p[i];
    return NULL;
}


/* Count near-white pixels inside a screen rect. The whiteout death
 * rasterises the unit's own silhouette as one solid block of the
 * palette's white (legacy:197033-197035), so the measurement is a
 * pixel count, not the presence of a sprite. */
static int probe_count_white(const uint32_t *px, int W, int H,
                             int x0, int y0, int x1, int y1) {
    int n = 0;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            const uint32_t c = px[y * W + x];
            const int r = (int)(c & 0xFFu);
            const int g = (int)((c >> 8) & 0xFFu);
            const int b = (int)((c >> 16) & 0xFFu);
            if (r >= 224 && g >= 224 && b >= 224) n++;
        }
    }
    return n;
}

/* Count pixels inside a screen rect that are brighter in every channel
 * than the same pixel of the live frame by a clear margin. A whiteout
 * that fades is white for a few ticks and brighter for most of them. */
static int probe_count_brighter(const uint32_t *live, const uint32_t *px,
                                int W, int H, int x0, int y0, int x1, int y1) {
    int n = 0;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            const uint32_t a = live[y * W + x], c = px[y * W + x];
            if ((int)(c & 0xFFu) - (int)(a & 0xFFu) < 40) continue;
            if ((int)((c >> 8) & 0xFFu) - (int)((a >> 8) & 0xFFu) < 40) continue;
            if ((int)((c >> 16) & 0xFFu) - (int)((a >> 16) & 0xFFu) < 40) continue;
            n++;
        }
    }
    return n;
}

/* Boot in-game on clear ground with the camera parked on it. Returns
 * the chosen spot; 1 means the data dir is missing. */
static int deathfx_boot(TAK_Platform *platform, GameWorld **out_world,
                        int32_t *out_x, int32_t *out_y) {
    if (setup_vfs() != 0) { printf("SKIP (no data dir) "); return 1; }
    if (setup_platform(platform) != 0) { VFS_Shutdown(); return -1; }
    if (UI_Init() != 0) return -1;
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.line_of_sight = 0;
    cfg.map_revealed = 1;
    if (World_BeginLoad(platform, &cfg, "two castles", "aramon") != 0 ||
        Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) return -1;
    GameWorld *world = World_Get();
    if (!world) return -1;
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    if (unit_count <= 0) return -1;
    if (!corpse_find_clear_ground(world, units[0].world_x + 512,
                                  units[0].world_y, 48, out_x, out_y))
        return -1;
    if (InGame_Init(platform) != 0) return -1;
    Units_SetHealthBarsOn(0);
    Units_SetShadowsOn(0);
    *out_world = world;
    return 0;
}

static void deathfx_shutdown(TAK_Platform *platform) {
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* What the frame actually shows at the moment of death.
 *
 * The reported effect is a white flash on a lodestone, and it is not
 * an explosion sprite: the unit's own model is rasterised solid white
 * and alpha faded out over about a second (legacy:197033-197035,
 * :211265-211295, :236366-236372). So this probe reads the framebuffer
 * over the whole death and measures near-white coverage inside the
 * unit's own projected bounds, frame by frame. It pins three things a
 * spawn-happened assertion cannot: that the flash is there at all,
 * that it dims instead of holding, and that it lasts the full fade
 * rather than one frame. The same measurement over an ordinary
 * building's death has to stay near zero, which is what stops a fix
 * from whiting out everything. */
TEST(render_probe_death_flash) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int32_t cx = 0, cy = 0;
    int boot_rc = deathfx_boot(&platform, &world, &cx, &cy);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);

    const int W = platform.window_w, H = platform.window_h;
    Timer timer;
    Timer_Init(&timer);

    const char *names[2] = { "ARALODE", "ARAAT" };
    int flash_peak[2] = { 0, 0 };
    int flash_first[2] = { 0, 0 };
    int flash_late[2] = { 0, 0 };
    int flash_frames[2] = { 0, 0 };
    int base_white[2] = { 0, 0 };
    int box_area[2] = { 0, 0 };
    int death_ticks[2] = { 0, 0 };

    for (int which = 0; which < 2; which++) {
        int def = Units_FindDefByName(names[which]);
        ASSERT(def >= 0);
        int32_t spot_x = cx + which * 256;
        int h = Units_Spawn(def, 1, 0, spot_x, cy);
        ASSERT(h >= 0);
        for (int f = 0; f < 40; f++) {
            world->cam_x = spot_x - world->viewport_w / 2;
            world->cam_y = cy - world->viewport_h / 2;
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        }
        /* The model's own screen box, through the very transform the
         * frame draws with. Everything is measured inside it. */
        float bmin[2], bmax[2];
        ASSERT_EQ_INT(0, Units_DebugProjectedBounds(h, world, bmin, bmax));
        int x0 = (int)bmin[0] - 4, y0 = (int)bmin[1] - 4;
        int x1 = (int)bmax[0] + 5, y1 = (int)bmax[1] + 5;
        box_area[which] = (x1 - x0) * (y1 - y0);

        uint32_t *live = probe_read_pixels(&platform);
        ASSERT_NOT_NULL(live);
        base_white[which] = probe_count_white(live, W, H, x0, y0, x1, y1);

        ASSERT_EQ_INT(h, Units_DebugKillHandle(h));
        /* Both deaths burst explosions over the body, which are not the
         * whiteout, so they are cleared once seen. */
        int fx_count = 0, bursts = 0;
        ProjectileEffect *fx = (ProjectileEffect *)Units_GetProjectileEffects(&fx_count);
        for (int i = 0; i < fx_count; i++) {
            bursts += fx[i].alive;
            fx[i].alive = 0;
        }
        ASSERT(bursts > 0);
        int unit_count = 0;
        const Unit *units = Units_GetActive(&unit_count);
        int t = 0;
        while (t < 200) {
            world->cam_x = spot_x - world->viewport_w / 2;
            world->cam_y = cy - world->viewport_h / 2;
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
            t++;
            uint32_t *frame = probe_read_pixels(&platform);
            ASSERT_NOT_NULL(frame);
            int white = probe_count_white(frame, W, H, x0, y0, x1, y1);
            int lit = probe_count_brighter(live, frame, W, H, x0, y0, x1, y1);
            free(frame);
            if (t == 1) flash_first[which] = white;
            if (t == 34) flash_late[which] = white;
            if (white > flash_peak[which]) flash_peak[which] = white;
            if (lit > box_area[which] / 5) flash_frames[which]++;
            units = Units_GetActive(&unit_count);
            if (units[h].alive == UNIT_ALIVE_DEAD) break;
        }
        death_ticks[which] = t;
        free(live);
        (void)save_and_check_renderer(&platform,
            which == 0 ? "test_render_probe_death_flash_lodestone.bmp"
                       : "test_render_probe_death_flash_tower.bmp");
        fprintf(stderr, "probe: %s box %dx%d (%d px), white live %d, "
                "tick 1 %d, tick 34 %d, peak %d, lit frames %d, "
                "death %d ticks\n",
                names[which], x1 - x0, y1 - y0, box_area[which],
                base_white[which], flash_first[which], flash_late[which],
                flash_peak[which], flash_frames[which], death_ticks[which]);
    }

    /* The lodestone. A live one is not white, and the first tick of
     * its death covers a large part of its own box. */
    ASSERT(base_white[0] * 20 < box_area[0]);
    ASSERT(flash_first[0] > base_white[0] + box_area[0] / 5);
    /* It fades rather than holding: halfway through the fade the
     * coverage is well down. */
    ASSERT(flash_late[0] * 2 < flash_first[0]);
    /* And it is not one frame long. The fade is 68 of our ticks
     * (legacy:236366-236372, doubled for our 60 Hz), so most of them
     * have to be lit. */
    ASSERT(flash_frames[0] >= UNIT_MAGIC_DEATH_TICKS / 2);
    ASSERT_EQ_INT(UNIT_MAGIC_DEATH_TICKS, death_ticks[0]);

    /* The ordinary building. Its Dying script ends on port 26, so
     * nothing about its death turns it white or lights it up. */
    ASSERT(flash_peak[1] <= base_white[1] + box_area[1] / 20);
    ASSERT_EQ_INT(0, flash_frames[1]);

    deathfx_shutdown(&platform);
}

/* A swordsman beside an enemy strikes it. Walkers block each other
 * since the steering change, so a sword's 30 px has to reach the
 * body and not the centre. Reported with a Taros Black Knight and a
 * Veruna Warrior. */
/* Issue #107. A wall is made carrying the flag that keeps a unit out
 * of every target scan (legacy:39435-39437, legacy:233996), so nothing
 * picks one on its own, and the AI's wave scoring gives it nothing
 * (legacy:20042). An order to attack one is still carried out: the
 * order check lets a wall past the liveness test (legacy:12363). */
TEST(a_wall_is_never_picked_but_falls_when_ordered) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int sword_def = Units_FindDefByName("ARASWORD");
    int wall_def = Units_FindDefByName("ARAWALL");
    ASSERT(sword_def >= 0 && wall_def >= 0);
    const UnitDef *sd = Units_GetDef(sword_def);
    const UnitDef *wd = Units_GetDef(wall_def);
    ASSERT_NOT_NULL(sd);
    ASSERT_NOT_NULL(wd);
    ASSERT_EQ_INT(1, wd->is_feature);
    /* The foe stands inside the sword's sight and the wall closer
     * still, so a scan that took walls would take this one. */
    int32_t far = sd->sight_distance - 30;
    ASSERT(far > 100);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t sx = 0, sy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 256,
                                    units[0].world_y, 160, &sx, &sy));
    int sword = Units_Spawn(sword_def, 1, 0, sx, sy);
    int wall = Units_Spawn(wall_def, 2, 1, sx + 48, sy + 48);
    int foe = Units_Spawn(sword_def, 2, 1, sx + far, sy);
    ASSERT(sword >= 0 && wall >= 0 && foe >= 0);
    Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
    units = Units_GetActive(&unit_count);
    int wall_hp = units[wall].health;
    ASSERT(wall_hp > 0);

    int picked = -1;
    for (int t = 0; t < 180; t++) {
        tick_with_sight(world, t);
        units = Units_GetActive(&unit_count);
        if (units[sword].target >= 0) {
            ASSERT_EQ_INT(foe, (int)units[sword].target);
            picked = units[sword].target;
        }
    }
    ASSERT_EQ_INT(foe, picked);
    ASSERT_EQ_INT(wall_hp, units[wall].health);

    /* Ordered onto the wall, the sword goes and hits it. */
    Units_CommandAttackUnit(sword, wall);
    int t = 0;
    for (; t < 900; t++) {
        tick_with_sight(world, t);
        units = Units_GetActive(&unit_count);
        if (units[wall].health < wall_hp) break;
    }
    printf("[wall hit after %d ticks] ", t);
    ASSERT(units[wall].health < wall_hp);
    ASSERT_EQ_INT(wall, (int)units[sword].target);

    corpse_shutdown(&platform);
}

TEST(swordsman_strikes_an_enemy_standing_beside_it) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(sword_def >= 0);
    /* Each foe stands off and the swordsman walks up to it, so the two
     * end up wherever blocking lets them stand: straight, diagonal,
     * and one left to find its foe on its own. */
    static const char *foes[5] = { "TARBLACK", "VERSWORD", "TARBLACK",
                                   "VERSWORD", "VERSWORD" };
    static const int offs[5][2] = { {128, 0}, {128, 0}, {96, 96},
                                    {96, 96}, {72, 24} };
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t base_x = units[0].world_x + 256, base_y = units[0].world_y;
    for (int f = 0; f < 5; f++) {
        int foe_def = Units_FindDefByName(foes[f]);
        ASSERT(foe_def >= 0);
        int32_t sx = 0, sy = 0;
        ASSERT(corpse_find_clear_ground(world, base_x + f * 480, base_y, 160,
                                        &sx, &sy));
        int sword = Units_Spawn(sword_def, 1, 0, sx, sy);
        int foe = Units_Spawn(foe_def, 2, 1, sx + offs[f][0], sy + offs[f][1]);
        ASSERT(sword >= 0);
        ASSERT(foe >= 0);
        Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
        units = Units_GetActive(&unit_count);
        int hp0 = units[foe].health;
        if (f < 4) Units_CommandAttackUnit(sword, foe);
        int t = 0;
        for (; t < 900; t++) {
            tick_with_sight(world, t);
            units = Units_GetActive(&unit_count);
            if (units[foe].health < hp0) break;
        }
        int64_t gx = (int64_t)units[foe].world_x - units[sword].world_x;
        int64_t gy = (int64_t)units[foe].world_y - units[sword].world_y;
        printf("[%s%s: %d ticks, centres %d px apart, anim %d] ", foes[f],
               f < 4 ? "" : " unordered", t,
               (int)sqrt((double)(gx * gx + gy * gy)),
               (int)units[sword].anim_state);
        ASSERT(units[foe].health < hp0);
        /* The blow is the swordsman's own. */
        ASSERT_EQ_INT(foe, (int)units[sword].target);
    }
    corpse_shutdown(&platform);
}

/* A body waits for a raiser: decomposetime is seconds, so the
 * swordsman's corpse still lies there and can be raised a second
 * before its time runs out. Reported from play: bodies rotted before a
 * raiser could reach them. */
/* A catapult that picked a landed dragon drops it once the dragon
 * takes off: its cannonball cannot hit a flyer (noairweapon,
 * legacy:249578-249586), and only an attack order used to recheck. */
TEST(noair_weapon_drops_a_flyer_that_takes_off) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    int pult_def = Units_FindDefByName("ARAPULT");
    int drag_def = Units_FindDefByName("ARADRAG");
    ASSERT(pult_def >= 0);
    ASSERT(drag_def >= 0);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t px = 0, py = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 320,
                                    units[0].world_y, 120, &px, &py));
    int pult = Units_Spawn(pult_def, 1, 0, px, py);
    int drag = Units_Spawn(drag_def, 2, 1, px + 110, py);
    ASSERT(pult >= 0);
    ASSERT(drag >= 0);
    Units_DebugSetAggro(drag, UNIT_AGGRO_PASSIVE);
    int picked = 0;
    for (int t = 0; t < 600 && !picked; t++) {
        tick_with_sight(world, t);
        units = Units_GetActive(&unit_count);
        picked = units[pult].target == drag;
    }
    ASSERT(picked);
    ASSERT_EQ_INT(0, (int)units[drag].flying);
    Units_CommandMoveUnit(drag, units[drag].world_x + 40, units[drag].world_y);
    int flew = 0;
    for (int t = 0; t < 120 && !flew; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
        flew = units[drag].flying;
    }
    ASSERT(flew);
    for (int t = 0; t < 2; t++) Units_TickEngines();
    units = Units_GetActive(&unit_count);
    /* Still up and still in the catapult's sight, so only the air rule
     * can have dropped it. */
    ASSERT(units[drag].flying);
    int64_t ddx = (int64_t)units[drag].world_x - units[pult].world_x;
    int64_t ddy = (int64_t)units[drag].world_y - units[pult].world_y;
    ASSERT(ddx * ddx + ddy * ddy <= 160 * 160);
    ASSERT(units[pult].target != drag);
    corpse_shutdown(&platform);
}

/* D-026: the Zhon hunter's QueryWeapon piece sits 5 px under her feet,
 * so a shot fired as she lifts off starts under the ground and bursts
 * beside her. She holds fire until she cruises, and the first shot of
 * each weapon ends by her target. */
TEST(a_climbing_flyer_holds_fire_until_it_cruises) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    int hdef = Units_FindDefByName("ZONHUNT");
    int kdef = Units_FindDefByName("VERKNIGH");
    ASSERT(hdef >= 0 && kdef >= 0);
    const UnitDef *hd = Units_GetDef(hdef);
    ASSERT(hd && hd->can_fly && hd->cruise_alt > 0);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int32_t px = 0, py = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 320,
                                    units[0].world_y, 200, &px, &py));
    int h[2], k[2], first[2] = { -1, -1 }, drawn[2] = { 0, 0 };
    for (int i = 0; i < 2; i++) {
        h[i] = Units_Spawn(hdef, 1, 0, px - 80 + i * 160, py + 100);
        k[i] = Units_Spawn(kdef, 2, 1, px - 80 + i * 160, py - 100);
        ASSERT(h[i] >= 0 && k[i] >= 0);
        Units_DebugSetAggro(k[i], UNIT_AGGRO_PASSIVE);
    }
    for (int t = 0; t < 4; t++) Units_TickEngines();
    /* Full mana before every tick, or the caster drops to the spell it
     * can pay for. */
    units = Units_GetActive(&n);
    for (int i = 0; i < 2; i++) {
        Unit *u = (Unit *)&units[h[i]];
        u->mana = u->mana_max;
        ASSERT_EQ_INT(1, Units_OrderSetWeaponSlot(h[i], i));
        ASSERT(Units_OrderAttack(h[i], k[i]));
    }
    int32_t prev[2] = { 0, 0 };
    int ended[2] = { 0, 0 };
    for (int t = 0; t < 900 && (!ended[0] || !ended[1]); t++) {
        for (int i = 0; i < 2; i++) {
            Unit *u = (Unit *)&units[h[i]];
            u->mana = u->mana_max;
            Unit *kn = (Unit *)&units[k[i]];
            kn->health = kn->max_health;
        }
        Units_TickEngines();
        units = Units_GetActive(&n);
        int pc = 0;
        const Projectile *ps = Units_GetProjectiles(&pc);
        for (int i = 0; i < 2; i++) {
            const Unit *u = &units[h[i]];
            ASSERT_EQ_INT(i, u->weapon_slot);
            int32_t cd = u->weapon_state[i].cooldown_ticks;
            if (first[i] < 0 && cd > prev[i]) {
                ASSERT(!u->flying || u->flight_alt >= (float)hd->cruise_alt);
                drawn[i] = 1;
            }
            prev[i] = cd;
            /* The shot leaves when the attack script releases it. */
            if (drawn[i] && first[i] < 0)
                for (int j = 0; j < pc; j++)
                    if (ps[j].shooter == h[i] && ps[j].age_ticks <= 1) first[i] = j;
            /* The first shot ends nearer its target than its shooter. */
            if (first[i] >= 0 && !ended[i] &&
                (ps[first[i]].is_beam || !ps[first[i]].alive)) {
                const Projectile *p = &ps[first[i]];
                int64_t hx = p->world_x - u->world_x, hy = p->world_y - u->world_y;
                int64_t kx = p->world_x - units[k[i]].world_x;
                int64_t ky = p->world_y - units[k[i]].world_y;
                ASSERT(kx * kx + ky * ky < hx * hx + hy * hy);
                ended[i] = 1;
            }
        }
    }
    ASSERT(ended[0] && ended[1]);
    corpse_shutdown(&platform);
}

/* A raise brings a unit back, and a new unit does not have to be at the
 * end of the array: a spawn takes the lowest dead slot, so a body
 * raised after a death can land in the middle. Watching the count go
 * up misses it. Mark which slots hold a live unit, then ask which slot
 * holds one that did not. */
#define RAISE_WATCH_MAX 4096
static unsigned char g_alive_mark[RAISE_WATCH_MAX];

/* Remember which slots hold a live unit. */
static void raise_mark_alive(void) {
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    if (n > RAISE_WATCH_MAX) n = RAISE_WATCH_MAX;
    memset(g_alive_mark, 0, sizeof(g_alive_mark));
    for (int i = 0; i < n; i++) g_alive_mark[i] = u[i].alive ? 1u : 0u;
}

/* The slot a unit arrived in since the mark, or -1. */
static int raise_new_slot(void) {
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    if (n > RAISE_WATCH_MAX) n = RAISE_WATCH_MAX;
    for (int i = 0; i < n; i++) {
        if (u[i].alive && !g_alive_mark[i]) return i;
    }
    return -1;
}

static int raise_until_spawn(int max_ticks) {
    raise_mark_alive();
    for (int t = 0; t < max_ticks; t++) {
        Units_TickEngines();
        int nh = raise_new_slot();
        if (nh >= 0) return nh;
    }
    return -1;
}

/* --- Free self repair --------------------------------------------
 * Every unit and building with a non-zero healtime mends itself, with
 * nothing to pay and no combat or recency gate, on every eighth frame
 * of the original's 30 Hz clock and so every sixteenth of our 60 Hz
 * one (legacy:236281-236286). healtime is build work per second, not
 * hit points per second: the share of maximum health that comes back
 * each second is healtime/buildtime, so a unit left alone is whole
 * again buildtime/healtime seconds later. */

/* How long a def takes to mend itself from nothing, worked out from
 * the two data keys, so the tests pin the formula and not a number. */
static int self_heal_full_ticks(const UnitDef *d) {
    return (int)((d->buildtime / d->heal_time) * 60.0f + 0.5f);
}

static void self_heal_all_passive(void) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    for (int i = 0; i < n; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE)
            Units_DebugSetAggro(i, UNIT_AGGRO_PASSIVE);
    }
}

/* No setter takes hit points, and these tests need an exact wound. */
static void self_heal_set_hp(int handle, int hp) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    Unit *u = (Unit *)&units[handle];   /* test-only mutation */
    u->health = hp;
}

static void self_heal_make_frame(int handle) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    Unit *u = (Unit *)&units[handle];   /* test-only mutation */
    u->under_construction = 1;
}

static void self_heal_run(int ticks) {
    for (int t = 0; t < ticks; t++) Units_TickEngines();
}

static int self_heal_spawn_clear(GameWorld *world, int def_idx,
                                 int32_t near_x, int32_t near_y) {
    int32_t cx = 0, cy = 0;
    if (!corpse_find_clear_ground(world, near_x, near_y, 64, &cx, &cy))
        return -1;
    return Units_Spawn(def_idx, 1, 0, cx, cy);
}

TEST(a_damaged_monarch_heals_itself_in_four_minutes) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int kdef = Units_FindDefByName("ARAKING");
    ASSERT(kdef >= 0);
    const UnitDef *kd = Units_GetDef(kdef);
    ASSERT_NOT_NULL(kd);
    ASSERT(kd->heal_time > 0.0f);
    ASSERT(kd->buildtime > 0.0f);
    /* The shipped monarch is tuned to four minutes, and it is the
     * pairing of both keys that says so: healtime alone is meaningless
     * without the buildtime it is a share of. */
    int full_ticks = self_heal_full_ticks(kd);
    ASSERT_EQ_INT(240 * 60, full_ticks);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int k = self_heal_spawn_clear(world, kdef, units[0].world_x + 320,
                                  units[0].world_y);
    ASSERT(k >= 0);
    self_heal_all_passive();
    units = Units_GetActive(&unit_count);
    int max_hp = units[k].max_health;
    ASSERT(max_hp > 0);

    self_heal_set_hp(k, 1);
    /* Half the health back in half the time: the rate is flat, with no
     * ramp and no combat gate. */
    self_heal_run(full_ticks / 2);
    units = Units_GetActive(&unit_count);
    ASSERT(abs(units[k].health - max_hp / 2) <= 8);
    /* Still short with a few seconds to go, so the pace is pinned from
     * both sides rather than only proven to be fast enough. */
    self_heal_run(full_ticks - 400 - full_ticks / 2);
    units = Units_GetActive(&unit_count);
    ASSERT(units[k].health < max_hp);
    /* One heal period past the deadline, so the assertion does not sit
     * on the exact tick the last of them lands. */
    self_heal_run(400 + 16);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(max_hp, units[k].health);

    corpse_shutdown(&platform);
}

TEST(every_unit_self_heals_not_only_monarchs) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int sdef = Units_FindDefByName("ARASWORD");
    int wdef = Units_FindDefByName("ARAWALL");
    ASSERT(sdef >= 0 && wdef >= 0);
    const UnitDef *sd = Units_GetDef(sdef);
    const UnitDef *wd = Units_GetDef(wdef);
    ASSERT_NOT_NULL(sd);
    ASSERT_NOT_NULL(wd);
    ASSERT(sd->heal_time > 0.0f && wd->heal_time > 0.0f);
    int sword_ticks = self_heal_full_ticks(sd);
    int wall_ticks = self_heal_full_ticks(wd);
    /* A swordsman keeps the monarch's four minutes, a wall has its own
     * shorter number, so the period is per unit and not a constant. */
    ASSERT_EQ_INT(240 * 60, sword_ticks);
    ASSERT_EQ_INT(156 * 60, wall_ticks);
    ASSERT(wall_ticks < sword_ticks);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int32_t ax = units[0].world_x, ay = units[0].world_y;
    int s = self_heal_spawn_clear(world, sdef, ax + 320, ay);
    int w = self_heal_spawn_clear(world, wdef, ax + 320, ay + 320);
    ASSERT(s >= 0 && w >= 0);
    self_heal_all_passive();
    units = Units_GetActive(&unit_count);
    int sword_max = units[s].max_health;
    int wall_max = units[w].max_health;
    ASSERT(sword_max > 0 && wall_max > 0);

    self_heal_set_hp(s, 1);
    self_heal_set_hp(w, 1);
    /* One heal short of the wall's own deadline. */
    self_heal_run(wall_ticks - 16);
    units = Units_GetActive(&unit_count);
    ASSERT(units[w].health < wall_max);
    ASSERT(units[s].health < sword_max);
    self_heal_run(32);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(wall_max, units[w].health);
    ASSERT(units[s].health < sword_max);
    self_heal_run(sword_ticks - wall_ticks);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(sword_max, units[s].health);

    corpse_shutdown(&platform);
}

TEST(a_unit_with_zero_healtime_never_heals) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int ndef = Units_FindDefByName("ARANULL");
    ASSERT(ndef >= 0);
    const UnitDef *nd = Units_GetDef(ndef);
    ASSERT_NOT_NULL(nd);
    /* healtime zero, which is what the gods and this one ship with. */
    ASSERT(nd->heal_time == 0.0f);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int n = self_heal_spawn_clear(world, ndef, units[0].world_x + 320,
                                  units[0].world_y);
    ASSERT(n >= 0);
    self_heal_all_passive();
    units = Units_GetActive(&unit_count);
    int half = units[n].max_health / 2;
    ASSERT(half > 0);
    self_heal_set_hp(n, half);
    self_heal_run(240 * 60);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(half, units[n].health);

    corpse_shutdown(&platform);
}

TEST(self_heal_stops_at_maximum) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int sdef = Units_FindDefByName("ARASWORD");
    ASSERT(sdef >= 0);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int s = self_heal_spawn_clear(world, sdef, units[0].world_x + 320,
                                  units[0].world_y);
    ASSERT(s >= 0);
    self_heal_all_passive();
    units = Units_GetActive(&unit_count);
    int max_hp = units[s].max_health;
    ASSERT(max_hp > 0);

    /* Whole already: many heals later it is still exactly whole. */
    self_heal_set_hp(s, max_hp);
    self_heal_run(600);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(max_hp, units[s].health);

    /* One hit point short, with two heals due, each worth more than
     * that: the surplus is dropped, not carried past the maximum. */
    self_heal_set_hp(s, max_hp - 1);
    self_heal_run(32);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(max_hp, units[s].health);

    corpse_shutdown(&platform);
}

TEST(a_nanoframe_does_not_self_heal) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int bdef = Units_FindDefByName("ARABUILD");
    ASSERT(bdef >= 0);
    const UnitDef *bd = Units_GetDef(bdef);
    ASSERT_NOT_NULL(bd);
    /* The def does self heal once it stands, so what the frame proves
     * is the under-construction gate and nothing else. */
    ASSERT(bd->heal_time > 0.0f);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int b = self_heal_spawn_clear(world, bdef, units[0].world_x + 320,
                                  units[0].world_y);
    ASSERT(b >= 0);
    self_heal_all_passive();
    self_heal_make_frame(b);
    self_heal_set_hp(b, 1);
    /* Inside the abandoned frame's grace, so nothing decays either. */
    self_heal_run(300);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(1, units[b].under_construction);
    ASSERT_EQ_INT(1, units[b].health);

    corpse_shutdown(&platform);
}

/* A raiser beside a fresh body. Spawns the raiser for player 1 and the
 * victim for its own player and colour, kills the victim and ticks until
 * its corpse lies. The raise tests below share it. Returns the corpse
 * instance, or -1. */
typedef struct RaiseScene {
    int     raiser;          /* handle */
    int     victim_def;
    int     cdef;            /* corpse feature def */
    int     cell_x, cell_z;  /* corpse origin cell */
    int     ci;              /* corpse instance */
    int32_t cx, cy;          /* where the victim stood */
    int32_t fx, fy;          /* corpse centre, where a click lands */
} RaiseScene;

static int raise_scene(GameWorld *world, int32_t near_x, int32_t near_y,
                       const char *raiser_name, int raiser_color,
                       const char *victim_name, int victim_player,
                       int victim_color, RaiseScene *s) {
    memset(s, 0, sizeof(*s));
    s->ci = -1;
    int rdef = Units_FindDefByName(raiser_name);
    s->victim_def = Units_FindDefByName(victim_name);
    if (rdef < 0 || s->victim_def < 0) return -1;
    const UnitDef *vd = Units_GetDef(s->victim_def);
    s->cdef = Features_FindByName(vd->corpse);
    if (s->cdef < 0) return -1;
    if (!corpse_find_clear_ground(world, near_x, near_y, 40, &s->cx, &s->cy))
        return -1;
    s->raiser = Units_Spawn(rdef, 1, raiser_color, s->cx + 110, s->cy);
    int h = Units_Spawn(s->victim_def, victim_player, victim_color,
                        s->cx, s->cy);
    if (s->raiser < 0 || h < 0) return -1;
    int fpx = vd->footprint_x > 0 ? vd->footprint_x : 1;
    int fpz = vd->footprint_z > 0 ? vd->footprint_z : 1;
    s->cell_x = Occ_TileOf(s->cx - fpx * 8) + vd->corpse_adjust_x;
    s->cell_z = Occ_TileOf(s->cy - fpz * 8) + vd->corpse_adjust_z;
    if (Units_DebugKillHandle(h) != h) return -1;
    for (int t = 0; t < 600 && s->ci < 0; t++) {
        Units_TickEngines();
        s->ci = corpse_instance_at_cell(world, s->cdef, s->cell_x, s->cell_z);
    }
    if (s->ci < 0) return -1;
    Features_InstanceCentre(world, s->ci, &s->fx, &s->fy);
    return s->ci;
}

TEST(a_monarch_raises_a_corpse_at_a_tenth_of_its_life) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    world->economy.players[0].max_mana = 1000000;
    world->economy.players[0].mana = 100000.0f;

    int wdef = Units_FindDefByName("ARASWORD");
    int kdef = Units_FindDefByName("ARAKING");
    ASSERT(wdef >= 0 && kdef >= 0);
    const UnitDef *wd = Units_GetDef(wdef);
    const UnitDef *kd = Units_GetDef(kdef);
    ASSERT((kd->cap_flags & UNIT_CAP_RESURRECT) != 0);
    ASSERT(kd->worker_time > 0.0f && wd->buildtime > 0.0f);
    int cdef = Features_FindByName(wd->corpse);
    ASSERT(cdef >= 0);
    const FeatureDef *cd = Features_GetByIndex(cdef);
    ASSERT(cd->resurrectable);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = 0, cy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 256,
                                    units[0].world_y, 40, &cx, &cy));
    int before = world->feature_count;
    /* The king stands within reach before the swordsman falls: a body
     * starts to rot decomposetime frames after it lands unless someone
     * is already working on it (legacy:128400, 13143), so a raiser
     * across the field never gets there. */
    int k = Units_Spawn(kdef, 1, 0, cx + 110, cy);
    ASSERT(k >= 0);
    int h = Units_Spawn(wdef, 1, 0, cx, cy);
    ASSERT(h >= 0);
    int fpx = wd->footprint_x > 0 ? wd->footprint_x : 1;
    int fpz = wd->footprint_z > 0 ? wd->footprint_z : 1;
    int cell_x = Occ_TileOf(cx - fpx * 8) + wd->corpse_adjust_x;
    int cell_z = Occ_TileOf(cy - fpz * 8) + wd->corpse_adjust_z;
    ASSERT_EQ_INT(h, Units_DebugKillHandle(h));
    int ci = -1;
    for (int t = 0; t < 600 && ci < 0; t++) {
        Units_TickEngines();
        ci = corpse_instance_at_cell(world, cdef, cell_x, cell_z);
    }
    ASSERT(ci >= 0);
    int32_t fx, fy;
    ASSERT_EQ_INT(0, Features_InstanceCentre(world, ci, &fx, &fy));
    int corpse_angle = world->features[ci].heading;

    units = Units_GetActive(&unit_count);
    raise_mark_alive();
    Units_SelectSingle(k);
    /* The plain sweep click makes the raiser's choice for it
     * (legacy:187142-187175), and the explicit form agrees. */
    ASSERT_EQ_INT(1, Units_CommandReclaimFeatureSelected(fx, fy));
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_CMD_RESURRECT, units[k].cmd_kind);
    ASSERT_EQ_INT(0, units[k].raise_mode);
    ASSERT_EQ_INT(1, Units_CommandResurrectFeatureSelected(fx, fy));
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_CMD_RESURRECT, units[k].cmd_kind);

    /* The work owed: the target's buildtime at the raiser's workertime
     * per 30 Hz frame, three tenths of it for a resurrection, paid one
     * frame per frame (legacy:13076-13087), so twice as many ticks. */
    float frames = wd->buildtime * 0.3f / (kd->worker_time / 30.0f);
    int expect_ticks = (int)((frames * 65536.0f) / 32768.0f);
    int started_at = -1, done_at = -1;
    for (int t = 0; t < expect_ticks * 3 + 6000 && done_at < 0; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
        if (started_at < 0 && units[k].raise_left > 0) started_at = t + 1;
        if (raise_new_slot() >= 0) done_at = t + 1;
    }
    printf("[raise %s: work started %d, done %d, expect %d ticks of work] ",
           wd->unitname, started_at, done_at, expect_ticks);
    ASSERT(started_at > 0);
    ASSERT(done_at > 0);
    /* Not instant: the full work, give or take the tick of rounding. */
    ASSERT(done_at - started_at >= expect_ticks - 1);
    ASSERT(done_at - started_at <= expect_ticks + 2);

    /* What came back: the unit the corpse came from, on the spot, facing
     * the way the body lay, at a tenth of its hit points, for the
     * raiser's player (legacy:13162-13190). The body is gone. */
    int nh = unit_count - 1;
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(wdef, units[nh].def_idx);
    ASSERT_EQ_INT(1, units[nh].player_id);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, units[nh].alive);
    ASSERT_EQ_INT(0, units[nh].under_construction);
    ASSERT_EQ_INT(cx, units[nh].world_x);
    ASSERT_EQ_INT(cy, units[nh].world_y);
    ASSERT_EQ_INT(units[nh].max_health / 10, units[nh].health);
    int back_angle = (int)((units[nh].heading / 6.2831853f) * 65536.0f) & 0xffff;
    ASSERT(abs(back_angle - corpse_angle) <= 1);
    ASSERT_EQ_INT(before, world->feature_count);
    ASSERT_EQ_INT(-1, corpse_instance_at_cell(world, cdef, cell_x, cell_z));
    /* Then the raiser heals it (legacy:13192-13205). */
    ASSERT_EQ_INT(UNIT_CMD_REPAIR, units[k].cmd_kind);
    ASSERT_EQ_INT(nh, units[k].target);
    int hp0 = units[nh].health;
    for (int t = 0; t < 1200 && units[nh].health <= hp0; t++) {
        Units_TickEngines();
        units = Units_GetActive(&unit_count);
    }
    ASSERT(units[nh].health > hp0);

    /* What a raiser brings back fights for him. The body of an enemy's
     * unit comes back under the raiser's player and in the raiser's
     * colour, not its old owner's (legacy:13162), and a body of another
     * side comes back as its own unit type, baked and drawn in the
     * raiser's colour. */
    static const char *const victims[] = { "ARASWORD", "VERSWORD", "TARTROOP" };
    units = Units_GetActive(&unit_count);
    int32_t base_x = units[0].world_x + 256, base_y = units[0].world_y + 480;
    for (int v = 0; v < 3; v++) {
        RaiseScene rs;
        ASSERT(raise_scene(world, base_x + v * 480, base_y, "ARAKING", 0,
                           victims[v], 2, 5, &rs) >= 0);
        /* The body still carries the colour of the side it fell for. */
        ASSERT_EQ_INT(5, world->features[rs.ci].color_idx);
        Units_SelectSingle(rs.raiser);
        ASSERT_EQ_INT(1, Units_CommandReclaimFeatureSelected(rs.fx, rs.fy));
        int bh = raise_until_spawn(6000);
        printf("[%s back as %d] ", victims[v], bh);
        ASSERT(bh >= 0);
        units = Units_GetActive(&unit_count);
        const Unit *nu = &units[bh];
        const Unit *king = &units[rs.raiser];
        ASSERT_EQ_INT(rs.victim_def, nu->def_idx);
        ASSERT_EQ_INT(1, nu->player_id);
        ASSERT_EQ_INT(king->player_id, nu->player_id);
        ASSERT_EQ_INT(king->team_color_idx, nu->team_color_idx);
        ASSERT(!Units_PlayersAreEnemies(1, nu->player_id));
        ASSERT(Units_PlayersAreEnemies(2, nu->player_id));
        /* The ground it stands on is stamped for its new side. */
        ASSERT(nu->occ_on);
        const TAK_OccCell *oc =
            &world->occ[nu->occ_ty * world->occ_w + nu->occ_tx];
        ASSERT_EQ_INT(bh + 1, oc->unit_plus1);
        ASSERT_EQ_INT(1, oc->owner);
        /* It draws: its model is baked in the raiser's colour and
         * projects to a real box on screen. */
        const UnitDef *vd = Units_GetDef(rs.victim_def);
        ASSERT_NOT_NULL(vd->mesh_per_color[king->team_color_idx]);
        float mn[2], mx[2];
        ASSERT_EQ_INT(0, Units_DebugProjectedBounds(bh, world, mn, mx));
        ASSERT(mx[0] > mn[0] && mx[1] > mn[1]);
    }

    /* Animation makes the raiser's animatetype, whatever the body was. A
     * Taros priest (cananimate, animatetype MONGHOUL) over a Veruna body
     * it can animate brings back a ghoul at full health for its own
     * player (legacy:13061-13072, 13189-13198). The priest hovers and
     * cannot sweep, so it takes the raise order, not the sweep. */
    int ghoul = Units_FindDefByName("MONGHOUL");
    ASSERT(ghoul >= 0);
    units = Units_GetActive(&unit_count);
    RaiseScene ps;
    ASSERT(raise_scene(world, units[0].world_x + 256, units[0].world_y - 480,
                       "TARPRIE2", 0, "VERSWORD", 2, 5, &ps) >= 0);
    const FeatureDef *pfd =
        Features_GetByIndex(world->features[ps.ci].global_idx);
    ASSERT_NOT_NULL(pfd);
    ASSERT(pfd->animatable);
    Units_SelectSingle(ps.raiser);
    ASSERT_EQ_INT(1, Units_CommandResurrectFeatureSelected(ps.fx, ps.fy));
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_CMD_RESURRECT, units[ps.raiser].cmd_kind);
    ASSERT_EQ_INT(1, units[ps.raiser].raise_mode);
    int gh = raise_until_spawn(12000);
    printf("[animated as %d] ", gh);
    ASSERT(gh >= 0);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(ghoul, units[gh].def_idx);
    ASSERT_EQ_INT(1, units[gh].player_id);
    ASSERT_EQ_INT(units[ps.raiser].team_color_idx, units[gh].team_color_idx);
    ASSERT_EQ_INT(units[gh].max_health, units[gh].health);
    ASSERT(units[gh].max_health > 0);
    /* The body is spent. */
    ASSERT(corpse_instance_at_cell(world, ps.cdef, ps.cell_x, ps.cell_z) < 0);

    corpse_shutdown(&platform);
}

/* Ticks until a unit appears and returns its handle, or -1. */
/* The revive cursor is the shipped animated cursorrevive art: all 22
 * frames load, each showing for its delay of 10 plus one step before the
 * next. Which cursor shows over a body is in test_orders. */
TEST(the_revive_cursor_plays_its_22_frames) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    HUD_LoadCursors(&platform);
    ASSERT_EQ_INT(1, HUD_CursorFrameCount(HUD_CUR_NORMAL));
    ASSERT_EQ_INT(22, HUD_CursorFrameCount(HUD_CUR_REVIVE));
    ASSERT_EQ_INT(0, HUD_CursorFrameAt(HUD_CUR_REVIVE, 0));
    ASSERT_EQ_INT(0, HUD_CursorFrameAt(HUD_CUR_REVIVE, 11 * 33 - 1));
    ASSERT_EQ_INT(1, HUD_CursorFrameAt(HUD_CUR_REVIVE, 11 * 33));
    ASSERT_EQ_INT(21, HUD_CursorFrameAt(HUD_CUR_REVIVE, 22 * 11 * 33 - 1));
    ASSERT_EQ_INT(0, HUD_CursorFrameAt(HUD_CUR_REVIVE, 22 * 11 * 33));
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Live effects playing a sequence. */
static int count_effects(const char *seq) {
    int n = 0, all = 0;
    (void)Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++) {
        const char *sq = NULL;
        if (Units_GetEffectInfo(i, NULL, &sq, NULL) && sq && strcmp(sq, seq) == 0) all++;
    }
    return all;
}


/* An AI gives the raise order through the same entry points as the
 * player, naming itself as the commanding player. Its king raises a body
 * for player 2 in its own colour, and player 1 cannot order that king. */
TEST(an_ai_player_orders_a_raise_for_itself) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    int kdef = Units_FindDefByName("ARAKING");
    int wdef = Units_FindDefByName("ARASWORD");
    ASSERT(kdef >= 0 && wdef >= 0);
    const UnitDef *wd = Units_GetDef(wdef);
    int cdef = Features_FindByName(wd->corpse);
    ASSERT(cdef >= 0);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    /* Player 1's army stands still, so nothing fights the raiser. */
    for (int i = 0; i < unit_count; i++)
        if (units[i].alive == 1 && units[i].player_id == 1)
            Units_DebugSetAggro(i, UNIT_AGGRO_PASSIVE);
    int32_t cx = 0, cy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 256,
                                    units[0].world_y, 40, &cx, &cy));
    int king = Units_Spawn(kdef, 2, 3, cx + 110, cy);
    int h = Units_Spawn(wdef, 2, 3, cx, cy);
    ASSERT(king >= 0 && h >= 0);
    Units_DebugSetAggro(king, UNIT_AGGRO_PASSIVE);
    int fpx = wd->footprint_x > 0 ? wd->footprint_x : 1;
    int fpz = wd->footprint_z > 0 ? wd->footprint_z : 1;
    int cell_x = Occ_TileOf(cx - fpx * 8) + wd->corpse_adjust_x;
    int cell_z = Occ_TileOf(cy - fpz * 8) + wd->corpse_adjust_z;
    ASSERT_EQ_INT(h, Units_DebugKillHandle(h));
    int ci = -1;
    for (int t = 0; t < 600 && ci < 0; t++) {
        Units_TickEngines();
        ci = corpse_instance_at_cell(world, cdef, cell_x, cell_z);
    }
    ASSERT(ci >= 0);
    int32_t fx = 0, fy = 0;
    Features_InstanceCentre(world, ci, &fx, &fy);

    int hs[1] = { king };
    ASSERT_EQ_INT(0, Units_CommandResurrectFeatureFor(1, hs, 1, fx, fy));
    ASSERT_EQ_INT(1, Units_CommandResurrectFeatureFor(2, hs, 1, fx, fy));
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_CMD_RESURRECT, units[king].cmd_kind);
    int nh = raise_until_spawn(6000);
    printf("[raised for player 2 as %d] ", nh);
    ASSERT(nh >= 0);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(wdef, units[nh].def_idx);
    ASSERT_EQ_INT(2, units[nh].player_id);
    ASSERT_EQ_INT(3, units[nh].team_color_idx);
    corpse_shutdown(&platform);
}

/* The original creates the unit first and takes the body away only when
 * the creation worked, so a raise that cannot create leaves the body on
 * the ground (legacy:13162-13180). Here the unit array is full on the
 * tick the work runs out. */
TEST(a_raise_that_cannot_spawn_leaves_the_body) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    RaiseScene s;
    ASSERT(raise_scene(world, units[0].world_x + 256, units[0].world_y,
                       "ARAKING", 0, "ARASWORD", 2, 5, &s) >= 0);
    Units_SelectSingle(s.raiser);
    ASSERT_EQ_INT(1, Units_CommandReclaimFeatureSelected(s.fx, s.fy));
    /* Work until one tick is left. */
    for (int t = 0; t < 6000; t++) {
        units = Units_GetActive(&unit_count);
        if (units[s.raiser].raise_left > 0 &&
            units[s.raiser].raise_left <= 65536 / 2) break;
        Units_TickEngines();
    }
    units = Units_GetActive(&unit_count);
    ASSERT(units[s.raiser].raise_left > 0);
    ASSERT(units[s.raiser].raise_left <= 65536 / 2);
    /* Fill every free unit slot, far off in a corner, so the raise's
     * creation fails. A seat stops at its own limit first, so it takes
     * several. */
    int wall = Units_FindDefByName("ARASWORD");
    for (int p = 3; p <= TAK_MAX_PLAYERS; p++)
        while (Units_Spawn(wall, p, 1, 64, 64) >= 0) {}
    int full = 0;
    Units_GetActive(&full);
    Units_TickEngines();
    units = Units_GetActive(&unit_count);
    printf("[units %d, after the last work tick %d] ", full, unit_count);
    ASSERT(unit_count <= full);
    ASSERT(corpse_instance_at_cell(world, s.cdef, s.cell_x, s.cell_z) >= 0);
    ASSERT(units[s.raiser].cmd_kind != UNIT_CMD_RESURRECT);
    corpse_shutdown(&platform);
}

/* ── Shadows ──────────────────────────────────────────────────────────
 *
 * The original drops a shadow on the ground under every finished unit
 * that is not a floater and does not carry noshadow, whenever the
 * Shadows video setting is on (legacy:197182-197196). The probes below
 * render one frame with shadows off and one with them on, and look for
 * ground that went darker.
 */

/* A pixel the shadow pass darkened: every channel down, and the drop
 * near the 0.55 the original leaves. */
static int probe_px_darkened(uint32_t lit, uint32_t dark) {
    const int lr = (int)(lit  & 0xFF), lg = (int)((lit  >> 8) & 0xFF),
              lb = (int)((lit >> 16) & 0xFF);
    const int dr = (int)(dark & 0xFF), dg = (int)((dark >> 8) & 0xFF),
              db = (int)((dark >> 16) & 0xFF);
    if (dr > lr || dg > lg || db > lb) return 0;
    const int sum_l = lr + lg + lb, sum_d = dr + dg + db;
    if (sum_l < 30) return 0;                  /* too dark to judge */
    return sum_d * 100 <= sum_l * 65 && sum_d * 100 >= sum_l * 45;
}

/* Darkened pixels inside `box`, with their centre of mass. `lit0` and
 * `lit` are two frames drawn without shadows: a pixel that changed
 * between them animates on its own (construction sparks, a walking
 * unit) and cannot be read as shadow. */
static int probe_darkened_box(const uint32_t *lit0, const uint32_t *lit,
                              const uint32_t *dark,
                              int W, int H, SDL_Rect box,
                              float *out_cx, float *out_cy) {
    int n = 0;
    double sx = 0.0, sy = 0.0;
    for (int y = box.y; y < box.y + box.h; y++) {
        if (y < 0 || y >= H) continue;
        for (int x = box.x; x < box.x + box.w; x++) {
            if (x < 0 || x >= W) continue;
            if (lit0[y * W + x] != lit[y * W + x]) continue;
            if (!probe_px_darkened(lit[y * W + x], dark[y * W + x])) continue;
            n++;
            sx += x;
            sy += y;
        }
    }
    if (out_cx) *out_cx = n ? (float)(sx / n) : 0.0f;
    if (out_cy) *out_cy = n ? (float)(sy / n) : 0.0f;
    return n;
}

static SDL_Rect probe_unit_box(const struct GameWorld *world, const Unit *u,
                               int half_w, int up, int down) {
    const int sx = u->world_x - world->cam_x;
    const int sy = u->world_y - world->cam_y
        - (int)((float)Terrain_SampleHeight(world, u->world_x, u->world_y)
                * Units_GetTanTilt());
    SDL_Rect r = { sx - half_w, sy - up, half_w * 2, up + down };
    return r;
}

/* Boot the shadow probes: one map, no fog, so a feature placed away
 * from the start position still draws. */
static int shadow_boot(TAK_Platform *platform) {
    if (setup_vfs() != 0) { SKIP_MARK("no data dir"); return -1; }
    if (setup_platform(platform) != 0) { VFS_Shutdown(); return -1; }
    if (UI_Init() != 0) return -1;
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.line_of_sight = 0;
    cfg.map_revealed = 1;
    if (World_BeginLoad(platform, &cfg, "two castles", "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    return next == GAMESTATE_IN_GAME ? 0 : -1;
}

TEST(render_probe_unit_shadows) {
    TAK_Platform platform;
    if (shadow_boot(&platform) != 0) return;
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t gx = 0, gy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 420,
                                    units[0].world_y, 112, &gx, &gy));

    /* One of each shape the FBI keys describe: a lodestone casts a
     * silhouette, a swordsman blits its shadow sprite, and a wall carries
     * noshadow but, being a feature once built (isfeature), casts one. */
    int lode_def  = Units_FindDefByName("ARALODE");
    int sword_def = Units_FindDefByName("ARASWORD");
    int wall_def  = Units_FindDefByName("ARAWALL");
    ASSERT(lode_def >= 0 && sword_def >= 0 && wall_def >= 0);
    const UnitDef *ld = Units_GetDef((uint16_t)lode_def);
    const UnitDef *sd = Units_GetDef((uint16_t)sword_def);
    const UnitDef *wd = Units_GetDef((uint16_t)wall_def);
    ASSERT_NOT_NULL(ld); ASSERT_NOT_NULL(sd); ASSERT_NOT_NULL(wd);
    ASSERT(ld->shadow_gaf[0] != '\0' && ld->shadow_art[0] == '\0');
    ASSERT(sd->shadow_gaf[0] != '\0' && sd->shadow_art[0] != '\0');
    ASSERT(wd->no_shadow != 0 && wd->is_feature != 0);

    int lode  = Units_Spawn(lode_def,  1, 0, gx,        gy);
    int sword = Units_Spawn(sword_def, 1, 0, gx + 110,  gy);
    int wall  = Units_Spawn(wall_def,  1, 0, gx + 220,  gy);
    ASSERT(lode >= 0 && sword >= 0 && wall >= 0);

    const int32_t cam_x = gx + 110 - world->viewport_w / 2;
    const int32_t cam_y = gy - world->viewport_h / 2;

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Units_SetHealthBarsOn(0);
    Units_SetShadowsOn(0);
    Timer timer;
    Timer_Init(&timer);
    for (int f = 0; f < 20; f++) {
        world->cam_x = cam_x;
        world->cam_y = cam_y;
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    uint32_t *lit0 = probe_read_pixels(&platform);
    ASSERT_NOT_NULL(lit0);
    (void)save_and_check_renderer(&platform, "test_render_probe_noshadows.bmp");
    world->cam_x = cam_x;
    world->cam_y = cam_y;
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    uint32_t *lit = probe_read_pixels(&platform);
    ASSERT_NOT_NULL(lit);

    /* Same sim state, shadows on. */
    Units_SetShadowsOn(1);
    world->cam_x = cam_x;
    world->cam_y = cam_y;
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    uint32_t *dark = probe_read_pixels(&platform);
    ASSERT_NOT_NULL(dark);
    (void)save_and_check_renderer(&platform, "test_render_probe_shadows.bmp");

    const int W = platform.window_w, H = platform.window_h;
    units = Units_GetActive(&unit_count);
    float lcx = 0.0f, lcy = 0.0f, scx = 0.0f, scy = 0.0f, wcx = 0.0f, wcy = 0.0f;
    SDL_Rect lbox = probe_unit_box(world, &units[lode],  60, 70, 30);
    SDL_Rect sbox = probe_unit_box(world, &units[sword], 40, 50, 30);
    SDL_Rect wbox = probe_unit_box(world, &units[wall],  50, 60, 30);
    int ln = probe_darkened_box(lit0, lit, dark, W, H, lbox, &lcx, &lcy);
    int sn = probe_darkened_box(lit0, lit, dark, W, H, sbox, &scx, &scy);
    int wn = probe_darkened_box(lit0, lit, dark, W, H, wbox, &wcx, &wcy);
    float lo[2], hi[2];
    ASSERT_EQ_INT(0, Units_DebugProjectedBounds(lode, world, lo, hi));
    fprintf(stderr, "probe: lodestone shadow %d px at (%.1f,%.1f), body box "
            "(%.0f,%.0f)-(%.0f,%.0f)\n", ln, (double)lcx, (double)lcy,
            (double)lo[0], (double)lo[1], (double)hi[0], (double)hi[1]);
    fprintf(stderr, "probe: swordsman shadow %d px at (%.1f,%.1f), wall "
            "shadow %d px\n", sn, (double)scx, (double)scy, wn);

    /* A shadow lies to the right of its unit and below the top of it:
     * the projection shifts the anchor 5 px east and drops a piece at
     * height y by y/4 instead of y/2 (legacy:197189, 198005-198021). */
    ASSERT(ln >= 60);
    ASSERT(lcx > (lo[0] + hi[0]) * 0.5f);
    ASSERT(lcy > (lo[1] + hi[1]) * 0.5f);
    ASSERT(sn >= 10);
    ASSERT(wn >= 300);
    free(lit0);
    free(lit);
    free(dark);

    /* A building still going up casts no shadow: the original only
     * shadows a unit once it is finished (legacy:197199). A tower, not a
     * lodestone, which only stands on a sacred site. */
    {
        units = Units_GetActive(&unit_count);
        ASSERT(corpse_find_clear_ground(world, units[0].world_x + 420,
                                        units[0].world_y + 420, 176, &gx, &gy));
        int tower_def = Units_FindDefByName("ARAAT");
        int build_def = Units_FindDefByName("ARABUILD");
        ASSERT(tower_def >= 0 && build_def >= 0);
        int done = Units_Spawn(tower_def, 1, 0, gx - 80, gy);
        ASSERT(done >= 0);
        int builder = Units_Spawn(build_def, 1, 0, gx, gy + 110);
        ASSERT(builder >= 0);
        int site = Units_BeginBuildingForUnit(builder, tower_def, gx + 80, gy);
        ASSERT(site >= 0);
        ASSERT_EQ_INT(1, Units_IsUnderConstruction(site));
        /* Past the halfway mark, where the body starts to draw. */
        Units_SetHealthPercent(site, 80);
        const int32_t bx = gx - world->viewport_w / 2;
        const int32_t by = gy - world->viewport_h / 2;
        Units_SetShadowsOn(0);
        for (int f = 0; f < 6; f++) {
            world->cam_x = bx;
            world->cam_y = by;
            Units_SetHealthPercent(site, 80);
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        }
        uint32_t *b0 = probe_read_pixels(&platform);
        ASSERT_NOT_NULL(b0);
        world->cam_x = bx;
        world->cam_y = by;
        Units_SetHealthPercent(site, 80);
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        uint32_t *b1 = probe_read_pixels(&platform);
        ASSERT_NOT_NULL(b1);
        Units_SetShadowsOn(1);
        world->cam_x = bx;
        world->cam_y = by;
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        uint32_t *b2 = probe_read_pixels(&platform);
        ASSERT_NOT_NULL(b2);
        units = Units_GetActive(&unit_count);
        ASSERT_EQ_INT(1, Units_IsUnderConstruction(site));
        int fin = probe_darkened_box(b0, b1, b2, W, H,
                                     probe_unit_box(world, &units[done], 60, 70, 30),
                                     NULL, NULL);
        int nan = probe_darkened_box(b0, b1, b2, W, H,
                                     probe_unit_box(world, &units[site], 60, 70, 30),
                                     NULL, NULL);
        fprintf(stderr, "probe: finished tower shadow %d px, nanoframe %d px\n",
                fin, nan);
        ASSERT(fin >= 60);
        ASSERT_EQ_INT(0, nan);
        free(b0);
        free(b1);
        free(b2);
    }

    /* A feature draws its shadow sprite: the henge's seqname_shad. */
    {
        int fidx = Features_FindByName("AraHenge01");
        ASSERT(fidx >= 0);
        const FeatureDef *fd = Features_GetByIndex(fidx);
        ASSERT_NOT_NULL(fd);
        ASSERT(fd->seqname_shad[0] != '\0');
        ASSERT(fd->shadtrans != 0);
        units = Units_GetActive(&unit_count);
        ASSERT(corpse_find_clear_ground(world, units[0].world_x + 420,
                                        units[0].world_y - 420, 112, &gx, &gy));
        const int cell_x = (gx / 16) - fd->footprint_x / 2;
        const int cell_z = (gy / 16) - fd->footprint_z / 2;
        int inst = Features_AddInstance(world, fidx, cell_x, cell_z,
                                        cell_x * 16 + fd->footprint_x * 8,
                                        cell_z * 16 + fd->footprint_z * 8, 0, -1);
        ASSERT(inst >= 0);
        const int32_t ax = cell_x * 16 + fd->footprint_x * 8;
        const int32_t ay = cell_z * 16 + fd->footprint_z * 8;
        const int32_t hx = ax - world->viewport_w / 2;
        const int32_t hy = ay - world->viewport_h / 2;
        Units_SetShadowsOn(0);
        for (int f = 0; f < 6; f++) {
            world->cam_x = hx;
            world->cam_y = hy;
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        }
        uint32_t *h0 = probe_read_pixels(&platform);
        ASSERT_NOT_NULL(h0);
        world->cam_x = hx;
        world->cam_y = hy;
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        uint32_t *h1 = probe_read_pixels(&platform);
        ASSERT_NOT_NULL(h1);
        Units_SetShadowsOn(1);
        world->cam_x = hx;
        world->cam_y = hy;
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        uint32_t *h2 = probe_read_pixels(&platform);
        ASSERT_NOT_NULL(h2);
        const int sx = ax - hx;
        const int sy = ay - hy
            - (int)((float)Terrain_SampleHeight(world, ax, ay) * Units_GetTanTilt());
        SDL_Rect box = { sx - 90, sy - 90, 180, 140 };
        float fcx = 0.0f, fcy = 0.0f;
        int fn = probe_darkened_box(h0, h1, h2, W, H, box, &fcx, &fcy);
        fprintf(stderr, "probe: henge shadow %d px at (%.1f,%.1f), anchor (%d,%d)\n",
                fn, (double)fcx, (double)fcy, sx, sy);
        ASSERT(fn >= 60);
        free(h0);
        free(h1);
        free(h2);
    }

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Where a shot's shadow belongs: the shot's own x, and its y lifted by
 * half the terrain height under it rather than by its own height
 * (legacy:246739-246743). */
static void probe_shot_anchor(const GameWorld *world, const Projectile *p,
                              int *out_x, int *out_y) {
    *out_x = p->world_x - world->cam_x;
    *out_y = p->world_y - world->cam_y
           - (int)((float)Terrain_SampleHeight(world, p->world_x, p->world_y)
                   * Units_GetTanTilt());
}

/* A shot lays one shadow on the ground under it when its weapon names
 * both shadowgaf and shadowart, and none when it names neither
 * (legacy:246719-246746, legacy:250152-250158). ARACAN's cannon
 * authors the pair, ARAARCH's bow authors neither. */
TEST(render_probe_projectile_shadow) {
    TAK_Platform platform;
    if (shadow_boot(&platform) != 0) return;
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int32_t gx = 0, gy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 640,
                                    units[0].world_y, 128, &gx, &gy));

    int can_def  = Units_FindDefByName("ARACAN");
    int arch_def = Units_FindDefByName("ARAARCH");
    int prey_def = Units_FindDefByName("ARASWORD");
    ASSERT(can_def >= 0 && arch_def >= 0 && prey_def >= 0);

    /* Cannon and bow each with a mark inside their range, on two lines
     * far enough apart that neither shot crosses the other's patch. */
    int cannon = Units_Spawn(can_def,  1, 0, gx - 150, gy - 110);
    int cmark  = Units_Spawn(prey_def, 2, 3, gx + 150, gy - 110);
    int archer = Units_Spawn(arch_def, 1, 0, gx - 130, gy + 110);
    int amark  = Units_Spawn(prey_def, 2, 3, gx + 120, gy + 110);
    ASSERT(cannon >= 0 && cmark >= 0 && archer >= 0 && amark >= 0);
    Units_SetHealthPercent(cmark, 100);
    Units_SetHealthPercent(amark, 100);
    Units_CommandAttackUnit(cannon, cmark);
    Units_CommandAttackUnit(archer, amark);

    const int32_t cam_x = gx - world->viewport_w / 2;
    const int32_t cam_y = gy - world->viewport_h / 2;

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Units_SetHealthBarsOn(0);
    Timer timer;
    Timer_Init(&timer);

    const int W = platform.window_w, H = platform.window_h;
    int shot_px = -1, arrow_px = -1, shot_sx = 0, shot_sy = 0;
    float shot_cx = 0.0f, shot_cy = 0.0f;
    for (int f = 0; f < 1500 && (shot_px < 0 || arrow_px < 0); f++) {
        world->cam_x = cam_x;
        world->cam_y = cam_y;
        timer.accumulator = timer.sim_dt;
        if (InGame_Tick(&platform, &timer) != GAMESTATE_IN_GAME) break;

        int pc = 0;
        const Projectile *ps = Units_GetProjectiles(&pc);
        int pick = -1, from_cannon = 0, sx = 0, sy = 0;
        for (int i = 0; i < pc && pick < 0; i++) {
            const Projectile *p = &ps[i];
            if (!p->alive || p->is_beam || p->hidden) continue;
            int mine = (p->shooter == cannon);
            if (!mine && p->shooter != archer) continue;
            if (mine ? shot_px >= 0 : arrow_px >= 0) continue;
            /* The shot draws half its height above the ground higher
             * up the screen than its shadow. Take the shell only once
             * that gap clears the box, so the sprite cannot cover the
             * blob it is meant to have laid. */
            if (mine && (p->height
                - (float)Terrain_SampleHeight(world, p->world_x, p->world_y))
                * Units_GetTanTilt() < 8.0f) continue;
            probe_shot_anchor(world, p, &sx, &sy);
            if (sx < 60 || sx > world->viewport_w - 60) continue;
            if (sy < 60 || sy > world->viewport_h - 60) continue;
            /* No unit near enough for its own shadow to fall in the box. */
            int clear = 1, un = 0;
            const Unit *uu = Units_GetActive(&un);
            for (int k = 0; k < un && clear; k++) {
                if (uu[k].alive != UNIT_ALIVE_ACTIVE) continue;
                int ux = uu[k].world_x - world->cam_x;
                int uy = uu[k].world_y - world->cam_y;
                if (abs(ux - sx) < 60 && abs(uy - sy) < 60) clear = 0;
            }
            if (!clear) continue;
            pick = i;
            from_cannon = mine;
        }
        if (pick < 0) continue;

        /* Three renders of one frozen frame: shadows off twice, then
         * on. A pixel that moved between the two off frames animates on
         * its own and cannot be read as shadow. */
        Units_SetShadowsOn(0);
        world->cam_x = cam_x;
        world->cam_y = cam_y;
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        uint32_t *lit0 = probe_read_pixels(&platform);
        world->cam_x = cam_x;
        world->cam_y = cam_y;
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        uint32_t *lit = probe_read_pixels(&platform);
        Units_SetShadowsOn(1);
        world->cam_x = cam_x;
        world->cam_y = cam_y;
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        uint32_t *dark = probe_read_pixels(&platform);
        ASSERT_NOT_NULL(lit0);
        ASSERT_NOT_NULL(lit);
        ASSERT_NOT_NULL(dark);

        /* The three frames are one sim state, so the shot has not moved. */
        int sx2 = 0, sy2 = 0;
        ps = Units_GetProjectiles(&pc);
        probe_shot_anchor(world, &ps[pick], &sx2, &sy2);
        ASSERT_EQ_INT(sx, sx2);
        ASSERT_EQ_INT(sy, sy2);

        /* WeaponShad01 is 5 by 4 with its origin at (2,2), so the blob
         * sits in sy-2..sy+1. The box holds it and nothing above it. */
        SDL_Rect box = { sx - 8, sy - 4, 17, 11 };
        float cx = 0.0f, cy = 0.0f;
        int n = probe_darkened_box(lit0, lit, dark, W, H, box, &cx, &cy);
        free(lit0);
        free(lit);
        free(dark);
        if (from_cannon) {
            shot_px = n;
            shot_cx = cx;
            shot_cy = cy;
            shot_sx = sx;
            shot_sy = sy;
            (void)save_and_check_renderer(
                &platform, "test_render_probe_projectile_shadow.bmp");
        } else {
            arrow_px = n;
        }
    }

    fprintf(stderr, "projectile shadow: cannon %d px at (%.1f,%.1f) for "
            "anchor (%d,%d), arrow %d px\n", shot_px, (double)shot_cx,
            (double)shot_cy, shot_sx, shot_sy, arrow_px);
    /* Both captures have to have happened for the counts to mean
     * anything. */
    ASSERT(shot_px >= 0);
    ASSERT(arrow_px >= 0);
    /* WeaponShad01 is a 5 by 4 blob, so most of it has to land. */
    ASSERT(shot_px >= 6);
    ASSERT(fabsf(shot_cx - (float)shot_sx) <= 6.0f);
    ASSERT(fabsf(shot_cy - (float)shot_sy) <= 6.0f);
    ASSERT_EQ_INT(0, arrow_px);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* -- The Intangible Mass ----------------------------------------------
 *
 * A unit being built draws as its own silhouette filled from the side's
 * build palette, entries 0x20 to 0x9f, at an alpha that rises to full
 * at half built and falls back to nothing at done. The body draws,
 * opaque, only past the halfway mark (legacy:197474-197487). */

typedef struct MassPalette {
    int rgb[128][3];
} MassPalette;

static int mass_palette_load(const char *pcx, MassPalette *out) {
    Palette pal;
    if (Palette_LoadPCX(&pal, pcx) != 0) return -1;
    for (int i = 0; i < 128; i++) {
        const PaletteEntry *e = &pal.entries[0x20 + i];
        out->rgb[i][0] = e->r;
        out->rgb[i][1] = e->g;
        out->rgb[i][2] = e->b;
    }
    return 0;
}

static int mass_on_palette(const MassPalette *p, uint32_t c, int tol) {
    const int r = (int)(c & 0xFFu), g = (int)((c >> 8) & 0xFFu);
    const int b = (int)((c >> 16) & 0xFFu);
    for (int i = 0; i < 128; i++) {
        if (abs(r - p->rgb[i][0]) <= tol && abs(g - p->rgb[i][1]) <= tol &&
            abs(b - p->rgb[i][2]) <= tol) return 1;
    }
    return 0;
}

typedef struct MassStats {
    int changed;      /* pixels of the box that differ from the base */
    int on_palette;   /* of those, how many are a build palette colour */
    double est[3];    /* the colour that blended over the base into them */
    double mean[3];   /* their own mean colour */
} MassStats;

static MassStats mass_measure(const uint32_t *base, const uint32_t *px,
                              int W, int H, SDL_Rect box, int alpha,
                              const MassPalette *pal, int tol) {
    MassStats s;
    memset(&s, 0, sizeof(s));
    for (int y = box.y; y < box.y + box.h; y++) {
        if (y < 0 || y >= H) continue;
        for (int x = box.x; x < box.x + box.w; x++) {
            if (x < 0 || x >= W) continue;
            const uint32_t b = base[y * W + x], c = px[y * W + x];
            if ((b & 0xFFFFFFu) == (c & 0xFFFFFFu)) continue;
            s.changed++;
            if (mass_on_palette(pal, c, tol)) s.on_palette++;
            for (int k = 0; k < 3; k++) {
                const double cv = (double)((c >> (8 * k)) & 0xFFu);
                const double bv = (double)((b >> (8 * k)) & 0xFFu);
                s.mean[k] += cv;
                if (alpha > 0)
                    s.est[k] += (cv - bv * (255 - alpha) / 255.0) * 255.0 / alpha;
            }
        }
    }
    for (int k = 0; k < 3; k++) if (s.changed) s.est[k] /= s.changed;
    for (int k = 0; k < 3; k++) if (s.changed) s.mean[k] /= s.changed;
    return s;
}

/* One frame with no simulation step, which must leave the simulation
 * exactly as it was. */
static uint32_t *mass_frame(TAK_Platform *platform, GameWorld *world,
                            Timer *timer, int32_t cam_x, int32_t cam_y,
                            int *hash_held) {
    world->cam_x = cam_x;
    world->cam_y = cam_y;
    const uint32_t before = TAK_SimHash();
    timer->accumulator = 0.0;
    if (InGame_Tick(platform, timer) != GAMESTATE_IN_GAME) return NULL;
    if (TAK_SimHash() != before) *hash_held = 0;
    return probe_read_pixels(platform);
}

static int mass_close(const double est[3], const double want[3], double tol) {
    for (int k = 0; k < 3; k++) {
        if (est[k] < want[k] - tol || est[k] > want[k] + tol) return 0;
    }
    return 1;
}

/* A feature draws the sprite its seqnameshad names under its own
 * sprite while shadows are on (legacy:211159-211176). */
/* -- Build sparkles ---------------------------------------------------
 *
 * The original hangs an effect on every building being built: a ring
 * of the model's half diagonal, with room for as many sparkles as the
 * ring is wide in pixels, standing on the ground (legacy:198540-198576,
 * legacy:201441-201455), and the ground draws lifted by half its
 * height (legacy:197689). Ours blitted one frame at the unit origin
 * with no lift, so on high ground the sparkles sat well below the
 * body, and their number was one whatever the building. */

/* The lowest and the highest site on the map where site_def can be
 * built with 64 px of clear ground round it. Returns how many were
 * looked at. */
static int sparkle_extreme_sites(const GameWorld *world, int site_def, int step,
                                 int32_t *lo_x, int32_t *lo_y, int *lo_h,
                                 int32_t *hi_x, int32_t *hi_y, int *hi_h) {
    int seen = 0;
    *lo_h = 999; *hi_h = -999;
    for (int32_t cy = 160; cy + 160 < world->map_pixels_h; cy += step) {
        for (int32_t cx = 160; cx + 160 < world->map_pixels_w; cx += step) {
            int ok = 1;
            for (int oy = -64; oy <= 64 && ok; oy += 16)
                for (int ox = -64; ox <= 64 && ok; ox += 16)
                    if (!Terrain_IsWalkable(world, cx + ox, cy + oy, 40)) ok = 0;
            for (int i = 0; i < world->feature_count && ok; i++) {
                const FeatureDef *fd =
                    Features_GetByIndex(world->features[i].global_idx);
                int fpx = (fd && fd->footprint_x > 0) ? fd->footprint_x : 1;
                int fpz = (fd && fd->footprint_z > 0) ? fd->footprint_z : 1;
                int32_t fx0 = (int32_t)world->features[i].tile_x * 16;
                int32_t fy0 = (int32_t)world->features[i].tile_z * 16;
                if (fx0 + fpx * 16 <= cx - 80 || fx0 >= cx + 80) continue;
                if (fy0 + fpz * 16 <= cy - 80 || fy0 >= cy + 80) continue;
                ok = 0;
            }
            if (!ok || !Units_IsBuildSiteClear(site_def, cx, cy)) continue;
            int h = Terrain_SampleHeight(world, cx, cy);
            seen++;
            if (h < *lo_h) { *lo_h = h; *lo_x = cx; *lo_y = cy; }
            if (h > *hi_h) { *hi_h = h; *hi_x = cx; *hi_y = cy; }
        }
    }
    return seen;
}

/* Pixels that changed between two frames inside box, leaving out
 * the pixels inside skip. With the body held still only the sparkles
 * move, and the builder working beside it is skipped. */
static int sparkle_mask_box(const uint32_t *a, const uint32_t *b,
                            int W, int H, SDL_Rect box, SDL_Rect skip,
                            float *out_cx, float *out_cy) {
    int n = 0;
    double sx = 0.0, sy = 0.0;
    for (int y = box.y; y < box.y + box.h; y++) {
        if (y < 0 || y >= H) continue;
        for (int x = box.x; x < box.x + box.w; x++) {
            if (x < 0 || x >= W) continue;
            if (x >= skip.x && x < skip.x + skip.w &&
                y >= skip.y && y < skip.y + skip.h) continue;
            if (a[y * W + x] == b[y * W + x]) continue;
            n++;
            sx += x;
            sy += y;
        }
    }
    if (out_cx) *out_cx = n ? (float)(sx / n) : 0.0f;
    if (out_cy) *out_cy = n ? (float)(sy / n) : 0.0f;
    return n;
}

/* A builder at work on a site. Spawns the builder beside the site,
 * gives it the build, and ticks until it has sparkles going. Returns
 * the site handle, or -1. */
static int sparkle_site(GameWorld *world, int build_def, int site_def,
                        int32_t x, int32_t y, int *out_builder) {
    const UnitDef *sd = Units_GetDef(site_def);
    int32_t off = (sd && sd->footprint_x > 0 ? sd->footprint_x : 1) * 8 + 40;
    int builder = Units_Spawn(build_def, 1, 0, x - off, y);
    if (builder < 0) return -1;
    int site = Units_BeginBuildingForUnit(builder, site_def, x, y);
    if (site < 0) return -1;
    for (int t = 0; t < 600 && Units_DebugBuildSparkles(site) == 0; t++)
        Units_TickEngines();
    *out_builder = builder;
    return site;
}

/* Run one site under the camera: hold the body still and capture two
 * frames far enough apart for the sparkles to have moved. Returns the
 * changed pixel count with their centre in cx/cy. */
static int sparkle_probe_site(TAK_Platform *platform, GameWorld *world,
                              Timer *timer, int site, int builder,
                              SDL_Rect box, float *cx, float *cy) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    const int32_t cam_x = units[site].world_x - world->viewport_w / 2;
    const int32_t cam_y = units[site].world_y - world->viewport_h / 2;
    uint32_t *first = NULL, *second = NULL;
    int changed = -1;
    for (int f = 0; f < 12; f++) {
        world->cam_x = cam_x;
        world->cam_y = cam_y;
        /* The builder keeps working, so the body is held at one
         * height and its construction fade stays put. */
        Units_SetHealthPercent(site, 84);
        timer->accumulator = timer->sim_dt;
        if (InGame_Tick(platform, timer) != GAMESTATE_IN_GAME) goto done;
        if (f == 5) first = probe_read_pixels(platform);
        if (f == 11) second = probe_read_pixels(platform);
    }
    if (!first || !second) goto done;
    units = Units_GetActive(&n);
    {
        SDL_Rect skip = probe_unit_box(world, &units[builder], 40, 80, 24);
        changed = sparkle_mask_box(first, second, platform->window_w,
                                   platform->window_h, box, skip, cx, cy);
    }
done:
    free(first);
    free(second);
    return changed;
}

TEST(a_unit_under_half_built_is_an_intangible_mass) {
    TAK_Platform platform;
    GameWorld *world = NULL;
    int32_t cx = 0, cy = 0;
    int boot_rc = deathfx_boot(&platform, &world, &cx, &cy);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    MassPalette pal;
    ASSERT_EQ_INT(0, mass_palette_load("palettes/arabipal.pcx", &pal));

    int def = Units_FindDefByName("ARAAT");
    ASSERT(def >= 0);
    int h = Units_Spawn(def, 1, 0, cx, cy);
    ASSERT(h >= 0);
    const int32_t cam_x = cx - world->viewport_w / 2;
    const int32_t cam_y = cy - world->viewport_h / 2;
    Timer timer;
    Timer_Init(&timer);
    for (int f = 0; f < 10; f++) {
        world->cam_x = cam_x;
        world->cam_y = cam_y;
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    int n = 0;
    Unit *u = (Unit *)&Units_GetActive(&n)[h];   /* test-only mutation */
    float bmin[2], bmax[2];
    ASSERT_EQ_INT(0, Units_DebugProjectedBounds(h, world, bmin, bmax));
    SDL_Rect box = { (int)bmin[0] - 3, (int)bmin[1] - 3,
                     (int)(bmax[0] - bmin[0]) + 7, (int)(bmax[1] - bmin[1]) + 7 };
    const int area = box.w * box.h;
    const int W = platform.window_w, H = platform.window_h;
    int hash_held = 1;

    uint32_t *done = mass_frame(&platform, world, &timer, cam_x, cam_y, &hash_held);
    u->under_construction = 1;
    u->world_x += 4096;
    uint32_t *none = mass_frame(&platform, world, &timer, cam_x, cam_y, &hash_held);
    u->world_x -= 4096;
    static const int pcts[6] = { 0, 25, 49, 50, 75, 100 };
    uint32_t *at[6];
    int alpha[6];
    for (int i = 0; i < 6; i++) {
        Units_SetHealthPercent(h, pcts[i]);
        const int hp = u->health, max = u->max_health;
        const int lo = hp < max - hp ? hp : max - hp;
        alpha[i] = (int)((int64_t)lo * 510 / max);
        at[i] = mass_frame(&platform, world, &timer, cam_x, cam_y, &hash_held);
        ASSERT_NOT_NULL(at[i]);
    }
    ASSERT_NOT_NULL(done);
    ASSERT_NOT_NULL(none);
    ASSERT_EQ_INT(1, u->under_construction);
    (void)save_and_check_renderer(&platform, "test_render_probe_intangible_mass.bmp");

    MassStats m0 = mass_measure(none, at[0], W, H, box, 255, &pal, 3);
    MassStats m25 = mass_measure(none, at[1], W, H, box, alpha[1], &pal, 3);
    MassStats m49 = mass_measure(none, at[2], W, H, box, alpha[2], &pal, 8);
    MassStats m50 = mass_measure(none, at[3], W, H, box, alpha[3], &pal, 3);
    MassStats m75 = mass_measure(done, at[4], W, H, box, alpha[4], &pal, 3);
    MassStats m100 = mass_measure(done, at[5], W, H, box, 255, &pal, 3);
    MassStats body = mass_measure(none, done, W, H, box, 255, &pal, 3);
    fprintf(stderr, "probe: mass box %d px, body %d, alpha 25/49/50/75 %d/%d/%d/%d, "
            "changed 0/25/49/50/75/100 %d/%d/%d/%d/%d/%d, on palette 49/50 %d/%d, "
            "solid %.0f,%.0f,%.0f, est 25 %.0f,%.0f,%.0f, est 75 %.0f,%.0f,%.0f\n",
            area, body.changed, alpha[1], alpha[2], alpha[3], alpha[4],
            m0.changed, m25.changed, m49.changed, m50.changed, m75.changed,
            m100.changed, m49.on_palette, m50.on_palette,
            m50.mean[0], m50.mean[1], m50.mean[2],
            m25.est[0], m25.est[1], m25.est[2], m75.est[0], m75.est[1], m75.est[2]);

    ASSERT(body.changed * 8 >= area);
    /* Nothing at all when the frame is just placed. */
    ASSERT_EQ_INT(0, m0.changed);
    /* Under half built the silhouette hides the body. The clock is held, so
     * the marble matches the solid frame at half built. */
    ASSERT(m25.changed * 8 >= area);
    ASSERT(mass_close(m25.est, m50.mean, 8.0));
    ASSERT(m49.changed * 8 >= area);
    ASSERT(m49.on_palette * 10 >= m49.changed * 8);
    /* At half built it is solid, every pixel a build palette colour. */
    ASSERT(m50.changed * 8 >= area);
    ASSERT(m50.on_palette * 10 >= m50.changed * 9);
    ASSERT(abs(m50.changed - m25.changed) * 5 <= m50.changed);
    /* Past half built the opaque body is under a mass that fades out. */
    ASSERT(m75.changed * 8 >= area);
    ASSERT(mass_close(m75.est, m50.mean, 8.0));
    /* And at done it is the finished unit. */
    ASSERT_EQ_INT(0, m100.changed);
    /* Drawing reads the simulation and never writes it. */
    ASSERT_EQ_INT(1, hash_held);

    for (int i = 0; i < 6; i++) free(at[i]);
    free(done);
    free(none);

    /* The build sparkles stand on the building at any terrain height,
     * a low site and a high one. */
    {
    int tower_def = Units_FindDefByName("ARAAT");
    int build_def = Units_FindDefByName("ARABUILD");
    ASSERT(tower_def >= 0 && build_def >= 0);

    int32_t lo_x = 0, lo_y = 0, hi_x = 0, hi_y = 0;
    int lo_h = 0, hi_h = 0;
    /* A coarse scan: the lowest and highest clear sites only need to be
     * far enough apart in height. */
    int sites = sparkle_extreme_sites(world, tower_def, 192, &lo_x, &lo_y, &lo_h,
                                      &hi_x, &hi_y, &hi_h);
    printf("[%d sites, low (%d,%d) h=%d, high (%d,%d) h=%d] ", sites,
           (int)lo_x, (int)lo_y, lo_h, (int)hi_x, (int)hi_y, hi_h);
    ASSERT(sites >= 2);
    /* Under about 60 the whole error hides inside the puff. */
    ASSERT(hi_h - lo_h >= 60);

    int lo_builder = -1, hi_builder = -1;
    int lo_site = sparkle_site(world, build_def, tower_def, lo_x, lo_y, &lo_builder);
    int hi_site = sparkle_site(world, build_def, tower_def, hi_x, hi_y, &hi_builder);
    ASSERT(lo_site >= 0 && hi_site >= 0);
    ASSERT(Units_DebugBuildSparkles(lo_site) > 0);
    ASSERT(Units_DebugBuildSparkles(hi_site) > 0);

    Units_SetHealthBarsOn(0);
    Units_SetShadowsOn(0);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    /* The body's screen box: the anchor every other draw path uses,
     * opened up the height of a tower. */
    SDL_Rect lo_box = probe_unit_box(world, &units[lo_site], 80, 150, 26);
    SDL_Rect hi_box = probe_unit_box(world, &units[hi_site], 80, 150, 26);
    /* Widened, to catch an effect that landed outside its building. */
    SDL_Rect lo_scan = { lo_box.x - 60, lo_box.y - 60, lo_box.w + 120,
                         lo_box.h + 280 };
    SDL_Rect hi_scan = { hi_box.x - 60, hi_box.y - 60, hi_box.w + 120,
                         hi_box.h + 280 };
    /* The camera moves between the two sites, so the boxes are taken
     * with the camera on each in turn. */
    world->cam_x = units[lo_site].world_x - world->viewport_w / 2;
    world->cam_y = units[lo_site].world_y - world->viewport_h / 2;
    lo_box = probe_unit_box(world, &units[lo_site], 80, 150, 26);
    lo_scan.x = lo_box.x - 60; lo_scan.y = lo_box.y - 60;
    world->cam_x = units[hi_site].world_x - world->viewport_w / 2;
    world->cam_y = units[hi_site].world_y - world->viewport_h / 2;
    hi_box = probe_unit_box(world, &units[hi_site], 80, 150, 26);
    hi_scan.x = hi_box.x - 60; hi_scan.y = hi_box.y - 60;

    float lcx = 0.0f, lcy = 0.0f, hcx = 0.0f, hcy = 0.0f;
    int ln = sparkle_probe_site(&platform, world, &timer, lo_site, lo_builder,
                                lo_scan, &lcx, &lcy);
    int hn = sparkle_probe_site(&platform, world, &timer, hi_site, hi_builder,
                                hi_scan, &hcx, &hcy);
    printf("[low sparkles %d px at (%.1f,%.1f), body y %d..%d] ",
           ln, (double)lcx, (double)lcy, lo_box.y, lo_box.y + lo_box.h);
    printf("[high sparkles %d px at (%.1f,%.1f), body y %d..%d] ",
           hn, (double)hcx, (double)hcy, hi_box.y, hi_box.y + hi_box.h);

    ASSERT(ln >= 40);
    ASSERT(hn >= 40);
    /* The effect belongs on its building at either height. */
    ASSERT(lcy >= (float)lo_box.y && lcy <= (float)(lo_box.y + lo_box.h));
    ASSERT(hcy >= (float)hi_box.y && hcy <= (float)(hi_box.y + hi_box.h));

    }
    deathfx_shutdown(&platform);
}



/* What the shadow pass costs per frame. Fills the view with units and
 * times the render loop with shadows off and on. The bound is loose:
 * it is here to catch a pass that goes quadratic, not to pin a
 * machine's numbers. */
TEST(perf_probe_shadows) {
    TAK_Platform platform;
    if (shadow_boot(&platform) != 0) return;
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    const int32_t cx = units[0].world_x + 400;
    const int32_t cy = units[0].world_y;
    int spawned = Units_DebugSpawnGrid(64, "ARA", 1, 0, cx, cy, 48);
    ASSERT(spawned > 0);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Units_SetHealthBarsOn(0);
    Timer timer;
    Timer_Init(&timer);
    const double freq = (double)SDL_GetPerformanceFrequency();
    double ms[2] = { 0.0, 0.0 };
    for (int pass = 0; pass < 2; pass++) {
        Units_SetShadowsOn(pass);
        /* Warm the caches for this pass before the clock starts. */
        for (int f = 0; f < 10; f++) {
            world->cam_x = cx - world->viewport_w / 2;
            world->cam_y = cy - world->viewport_h / 2;
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        }
        const Uint64 t0 = SDL_GetPerformanceCounter();
        const int frames = 60;
        for (int f = 0; f < frames; f++) {
            world->cam_x = cx - world->viewport_w / 2;
            world->cam_y = cy - world->viewport_h / 2;
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        }
        ms[pass] = 1000.0 * (double)(SDL_GetPerformanceCounter() - t0)
                 / freq / frames;
    }
    fprintf(stderr, "perf: %d units, %.2f ms/frame without shadows, "
            "%.2f ms/frame with (%+.2f ms)\n",
            spawned, ms[0], ms[1], ms[1] - ms[0]);
    ASSERT(ms[1] <= ms[0] * 3.0 + 5.0);

    InGame_Shutdown();
    corpse_shutdown(&platform);
}

/* ── Occupancy: walls block, gates open ───────────────────────────
 *
 * User report: "i have a gate selected - i can't make it open. also
 * units can walk right through it" and "walls that are buildable units
 * - you can walk right through them". Both come down to structures
 * never imprinting the occupancy layer. */

/* Boot a skirmish on a known map and hand back the live world. */
static int gates_setup_world(TAK_Platform *platform, GameWorld **out_world) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    if (World_BeginLoad(platform, &cfg, "two castles", "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) return -1;
    *out_world = World_Get();
    return *out_world ? 0 : -1;
}

/* Search near (ax, ay) for a site where the def fits on walkable ground
 * and a route already crosses it along the axis (dx, dy). */
static int gates_find_site(GameWorld *world, int def_idx,
                           int32_t ax, int32_t ay,
                           int32_t reach, int32_t dx, int32_t dy,
                           int32_t *out_x, int32_t *out_y) {
    int sword = Units_FindDefByName("ARASWORD");
    if (sword < 0) return -1;
    const UnitDef *sdf = Units_GetDef(sword);
    const MoveClassDef *mc = sdf->movement_class[0]
        ? TAK_MoveInfo_Find(&world->moveinfo, sdf->movement_class) : NULL;
    for (int32_t r = 256; r <= 1600; r += 128) {
        for (int q = 0; q < 8; q++) {
            static const int ring[8][2] = {
                {1,0}, {0,1}, {-1,0}, {0,-1}, {1,1}, {-1,1}, {1,-1}, {-1,-1}
            };
            int32_t px = ax + ring[q][0] * r;
            int32_t py = ay + ring[q][1] * r;
            if (!Units_IsBuildSiteClear(def_idx, px, py)) continue;
            TAK_Path probe;
            if (TAK_PathPlanForMoveClass(world, px - dx * reach,
                                         py - dy * reach,
                                         px + dx * reach, py + dy * reach,
                                         mc, sdf->max_slope, 1, &probe) <= 0) {
                continue;
            }
            *out_x = px;
            *out_y = py;
            return 0;
        }
    }
    return -1;
}

TEST(own_unit_walks_through_its_gate_and_gate_opens) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));

    int gate_def  = Units_FindDefByName("ARANGATE");
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(gate_def >= 0 && sword_def >= 0);
    const UnitDef *gd = Units_GetDef(gate_def);
    /* The FBI fields the occupancy layer needs must have parsed. */
    ASSERT(gd->is_gate != 0);
    ASSERT(gd->onoffable != 0);
    ASSERT_NOT_NULL(gd->yardmap);
    ASSERT_EQ_INT(14, gd->footprint_x);
    ASSERT_EQ_INT(4, gd->footprint_z);
    /* Middle columns are the gateway: blocked closed, free open. */
    ASSERT((gd->yardmap[7] & TAK_OCC_MASK(0)) != 0);
    ASSERT((gd->yardmap[7] & TAK_OCC_MASK(1)) == 0);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int32_t ax = units[0].world_x, ay = units[0].world_y;

    int32_t gx = 0, gy = 0;
    if (gates_find_site(world, gate_def, ax, ay, 160, 0, 1, &gx, &gy) != 0) {
        SKIP_MARK("no flat gate site");
        goto done;
    }
    {
    int gate = Units_Spawn(gate_def, 1, 0, gx, gy);
    ASSERT(gate >= 0);
    /* Closed on spawn, and the gateway cells now block outsiders. */
    ASSERT_EQ_INT(0, Units_GateState(gate));
    ASSERT_NOT_NULL(world->occ);
    ASSERT_EQ_INT(1, Occ_QueryWorld(world, gx, gy, 2, 0));
    ASSERT_EQ_INT(2, Occ_QueryWorld(world, gx, gy, 1, 0));

    int walker = Units_Spawn(sword_def, 1, 0, gx, gy - 160);
    ASSERT(walker >= 0);
    Units_SelectSingle(walker);
    Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
    Units_SelectSingle(-1);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    Units_CommandMoveUnit(walker, gx, gy + 160);

    int opened = 0, yard_opened = 0, crossed = 0, enemy_free = 0;
    for (int i = 0; i < 2400; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        units = Units_GetActive(&unit_count);
        if (Units_GateState(gate) == 1) opened = 1;
        if (units[gate].cob_yard_open) {
            yard_opened = 1;
            /* An open yard frees the gateway for everyone. */
            if (Occ_QueryWorld(world, gx, gy, 2, 0) == 0) enemy_free = 1;
        }
        int64_t dx = (int64_t)units[walker].world_x - gx;
        int64_t dy = (int64_t)units[walker].world_y - (gy + 160);
        if (dx * dx + dy * dy <= (int64_t)96 * 96) { crossed = 1; break; }
        if (getenv("TAK_NAV_TRACE") && (i % 30) == 0) {
            fprintf(stderr, "gate t%4d pos=%d,%d (gate %d,%d) plen=%d pidx=%d "
                    "blk=%d rf=%d v=%.2f pfail=%d yard=%d\n", i,
                    units[walker].world_x, units[walker].world_y, gx, gy,
                    units[walker].path_len, units[walker].path_index,
                    units[walker].blocked_ticks, units[walker].route_flags,
                    units[walker].cur_speed_ppt, units[walker].path_failed,
                    (int)units[gate].cob_yard_open);
            if (i == 0 || i == 690) {
                const MoveClassDef *smc = TAK_MoveInfo_Find(
                    &world->moveinfo, Units_GetDef(sword_def)->movement_class);
                fprintf(stderr, "gate route seg=%d,%d:", units[walker].route_seg_x,
                        units[walker].route_seg_y);
                for (int k = 0; k < units[walker].path_len; k++)
                    fprintf(stderr, " %d,%d", units[walker].path_x[k],
                            units[walker].path_y[k]);
                fprintf(stderr, " | q(gx,gy)=%d q(gx-16)=%d q(gx-48)=%d clear62=%d "
                        "clear63=%d clear60=%d occ=%dx%d\n",
                        Occ_QueryWorld(world, gx, gy, 1, 0),
                        Occ_QueryWorld(world, gx - 16, gy, 1, 0),
                        Occ_QueryWorld(world, gx - 48, gy, 1, 0),
                        TAK_PathClearanceAt(world, smc, 12, Occ_TileOf(gx - 16),
                                            Occ_TileOf(gy - 48)),
                        TAK_PathClearanceAt(world, smc, 12, Occ_TileOf(gx),
                                            Occ_TileOf(gy - 48)),
                        TAK_PathClearanceAt(world, smc, 12, Occ_TileOf(gx - 48),
                                            Occ_TileOf(gy - 48)),
                        world->occ_w, world->occ_h);
            }
        }
    }
    /* Auto-open fired on approach, the script's OpenYard landed, and
     * the unit made it to the far side. */
    ASSERT(opened);
    ASSERT(yard_opened);
    ASSERT(enemy_free);
    ASSERT(crossed);

    /* The order the HUD issues, both ways. */
    Units_SelectSingle(gate);
    Units_SetGateOpen(gate, 1);
    ASSERT_EQ_INT(1, Units_SelectedGateState());
    for (int i = 0; i < 1800 && !units[gate].cob_yard_open; i++) {
        timer.accumulator = timer.sim_dt;
        InGame_Tick(&platform, &timer);
        units = Units_GetActive(&unit_count);
    }
    ASSERT_EQ_INT(1, (int)units[gate].cob_yard_open);
    /* Open: the script's 50 unit MOVE on each door lands on that
     * door's own side of the gateway, into its wall, so the two door
     * origins end 100 px apart (legacy:270790-270815, :198927-198930). */
    {
        float o1[3], c1[3], o2[3], c2[3];
        ASSERT(Units_DebugPieceWorldOffset(gate, "Door1", o1, c1));
        ASSERT(Units_DebugPieceWorldOffset(gate, "Door2", o2, c2));
        float dx = o1[0] - o2[0], dz = o1[2] - o2[2];
        ASSERT(dx * dx + dz * dz > 80.0f * 80.0f);
        ASSERT(dx * dx + dz * dz < 120.0f * 120.0f);
        /* Outward: each slide points the way that door's vertices lie
         * from its origin. Inward, the halves cross in the middle. */
        ASSERT(o1[0] * (c1[0] - o1[0]) + o1[2] * (c1[2] - o1[2]) > 0.0f);
        ASSERT(o2[0] * (c2[0] - o2[0]) + o2[2] * (c2[2] - o2[2]) > 0.0f);
    }
    /* The player's order survives the auto scan while it animates. */
    ASSERT_EQ_INT(1, Units_SelectedGateState());
    Units_ToggleSelectedGate();
    ASSERT_EQ_INT(0, Units_SelectedGateState());
    for (int i = 0; i < 1800 && units[gate].cob_yard_open; i++) {
        timer.accumulator = timer.sim_dt;
        InGame_Tick(&platform, &timer);
        units = Units_GetActive(&unit_count);
    }
    /* Stop clears the yard before close runs (3 s move, 3 s sleep),
     * so let the doors come home before reading them. */
    for (int i = 0; i < 420; i++) {
        timer.accumulator = timer.sim_dt;
        InGame_Tick(&platform, &timer);
    }
    units = Units_GetActive(&unit_count);
    {
        float o1[3], c1[3], o2[3], c2[3];
        ASSERT(Units_DebugPieceWorldOffset(gate, "Door1", o1, c1));
        ASSERT(Units_DebugPieceWorldOffset(gate, "Door2", o2, c2));
        ASSERT(o1[0] * o1[0] + o1[2] * o1[2] < 1.0f);
        ASSERT(o2[0] * o2[0] + o2[2] * o2[2] < 1.0f);
        /* Turns compose z first, then x, then y (legacy:364077-364160).
         * A quarter turn on z and on y stands this door's width on
         * end: its vertex mean rises by the 23 px it sat from the
         * origin. Composed the other way round it stays level. */
        ASSERT(Units_DebugSetPieceRot(gate, "Door1", 0, 16384, 16384));
        ASSERT(Units_DebugPieceWorldOffset(gate, "Door1", o1, c1));
        ASSERT(c1[1] - o1[1] > 15.0f);
        ASSERT(Units_DebugSetPieceRot(gate, "Door1", 0, 0, 0));
    }
    /* The sidebar pair: up for the gate, lit by its state, and the
     * buttons issue the order (legacy:150430-150436, :151449-151470). */
    timer.accumulator = 0.0;
    InGame_Tick(&platform, &timer);
    ASSERT_EQ_INT(0, HUD_WidgetHidden("Active"));
    ASSERT_EQ_INT(0, HUD_WidgetHidden("Inactive"));
    ASSERT_EQ_INT(1, HUD_TriggerCommand(HUD_CMD_ACTIVATE));
    TAK_CmdQueue_Run();   /* the order lands on its tick */
    ASSERT_EQ_INT(1, Units_SelectedGateState());
    ASSERT_EQ_INT(1, HUD_TriggerCommand(HUD_CMD_DEACTIVATE));
    TAK_CmdQueue_Run();
    ASSERT_EQ_INT(0, Units_SelectedGateState());
    Units_SelectSingle(0);   /* the monarch is not onoffable */
    timer.accumulator = 0.0;
    InGame_Tick(&platform, &timer);
    ASSERT_EQ_INT(1, HUD_WidgetHidden("Active"));
    ASSERT_EQ_INT(1, HUD_WidgetHidden("Inactive"));
    Units_SelectSingle(-1);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(0, (int)units[gate].cob_yard_open);
    ASSERT_EQ_INT(1, Occ_QueryWorld(world, gx, gy, 2, 0));

    /* A wall is no gate: `yardmap = o` over a 2x2 footprint is solid in
     * both yard states, and a walker sent into it stops at the face. The
     * gate and its walker go first. */
    Units_DebugRemove(walker);
    Units_DebugRemove(gate);
    int wall_def = Units_FindDefByName("ARAWALL");
    ASSERT(wall_def >= 0);
    const UnitDef *wd = Units_GetDef(wall_def);
    ASSERT_NOT_NULL(wd->yardmap);
    ASSERT_EQ_INT(0, wd->is_gate);
    ASSERT((wd->yardmap[3] & TAK_OCC_MASK(0)) != 0);
    ASSERT((wd->yardmap[3] & TAK_OCC_MASK(1)) != 0);
    int32_t wx = 0, wy = 0;
    if (gates_find_site(world, wall_def, ax, ay, 160, 1, 0, &wx, &wy) != 0) {
        SKIP_MARK("no flat wall site");
    } else {
        /* Five segments stacked into a wall the walker cannot slip past
         * without going around. Each is 2x2 tiles = 32 px. */
        for (int s = -2; s <= 2; s++) {
            ASSERT(Units_Spawn(wall_def, 1, 0, wx, wy + s * 32) >= 0);
        }
        ASSERT_EQ_INT(1, Occ_QueryWorld(world, wx, wy, 1, 0));
        ASSERT_EQ_INT(1, Occ_QueryWorld(world, wx, wy + 32, 1, 0));
        int wwalker = Units_Spawn(sword_def, 1, 0, wx - 160, wy);
        ASSERT(wwalker >= 0);
        Units_SelectSingle(wwalker);
        Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
        Units_SelectSingle(-1);
        /* Ordered straight into the wall: it must stop at the face. */
        Units_CommandMoveUnit(wwalker, wx, wy);
        int inside = 0;
        for (int i = 0; i < 1800; i++) {
            InGame_DebugRunSimTicks(1);
            units = Units_GetActive(&unit_count);
            if (Occ_QueryWorld(world, units[wwalker].world_x,
                               units[wwalker].world_y, 1, wwalker + 1) == 1) {
                inside = 1;
                break;
            }
        }
        ASSERT_EQ_INT(0, inside);
        /* A dead wall stops blocking (legacy:218300-218326). */
        int seg = -1;
        units = Units_GetActive(&unit_count);
        for (int i = 0; i < unit_count; i++) {
            if (units[i].def_idx == (uint16_t)wall_def &&
                units[i].alive == UNIT_ALIVE_ACTIVE) { seg = i; break; }
        }
        ASSERT(seg >= 0);
        int32_t sx = units[seg].world_x, sy = units[seg].world_y;
        ASSERT_EQ_INT(1, Occ_QueryWorld(world, sx, sy, 1, 0));
        Units_DebugKillHandle(seg);
        ASSERT_EQ_INT(0, Occ_QueryWorld(world, sx, sy, 1, 0));
    }
    InGame_Shutdown();
    }
done:
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* User report: "when i build a ship in the water, it can come up on to
 * land". The move class water window (legacy:219155-219157) is the
 * rule; the Taros ghost ship crosses land only because tarship.fbi sets
 * canfly, which is data, not a special case. */
static int water_depth_at(const GameWorld *w, int32_t x, int32_t y) {
    int d = w->water_height - Terrain_SampleHeight(w, x, y);
    return d < 0 ? 0 : d;
}

/* A shot fired by a veteran uses the weapon's veteranmodel. Legacy
 * reads veteranmodel and veteranlevel beside model at parse
 * (legacy:250079-250086) and every projectile spawn that has a model
 * swaps to the veteran one when the shooter's rank is at or past
 * veteranlevel (legacy:246620-246628, legacy:246829-246838,
 * legacy:246897-246906). Nothing here read either key. */
TEST(a_veteran_shooters_shot_uses_the_veteran_model) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    /* Every shipped weapon that authors the pair. */
    static const struct {
        const char *unit;
        const char *model;
        const char *veteran;
    } authored[] = {
        { "VERKNIGH", "verspear",    "verspear_10"    },
        { "ARABUILD", "araham",      "araham10"       },
        { "ARASPY",   "aradag",      "aradag10"       },
        { "ZONLORD",  "zonbolo",     "zonbolo_10"     },
        { "ZONTER",   "zonterspear", "zonterspearvet" },
    };
    for (size_t i = 0; i < sizeof(authored) / sizeof(authored[0]); i++) {
        int d = Units_FindDefByName(authored[i].unit);
        ASSERT(d >= 0);
        const UnitDef *ud = Units_GetDef(d);
        ASSERT_NOT_NULL(ud);
        ASSERT(ud->num_weapons > 0);
        const UnitWeapon *wp = &ud->weapons[0];
        ASSERT_EQ_INT(UNIT_WEAPON_ART_MODEL, wp->art_kind);
        ASSERT_EQ_STR(authored[i].model, wp->art_name);
        ASSERT_EQ_STR(authored[i].veteran, wp->veteran_art_name);
        ASSERT_EQ_INT(10, wp->veteran_level);
    }

    /* A weapon with no veteranmodel leaves the slot empty, and its
     * veteranlevel still defaults to the rank cap. */
    const UnitDef *arch = Units_GetDef(Units_FindDefByName("ARAARCH"));
    ASSERT_NOT_NULL(arch);
    ASSERT_EQ_STR("", arch->weapons[0].veteran_art_name);
    ASSERT_EQ_INT(10, arch->weapons[0].veteran_level);

    /* Three knights on clear ground: a recruit, one rank short of the
     * weapon's veteranlevel, and one at it. */
    int kdef = Units_FindDefByName("VERKNIGH");
    ASSERT(kdef >= 0);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t gx = 0, gy = 0;
    ASSERT(corpse_find_clear_ground(world, units[0].world_x + 320,
                                    units[0].world_y, 160, &gx, &gy));
    int rookie = Units_Spawn(kdef, 1, 0, gx - 96, gy);
    int nearly = Units_Spawn(kdef, 1, 0, gx, gy);
    int vet    = Units_Spawn(kdef, 1, 0, gx + 96, gy);
    ASSERT(rookie >= 0);
    ASSERT(nearly >= 0);
    ASSERT(vet >= 0);
    Units_DebugSetVeteranLevel(nearly, 9);
    Units_DebugSetVeteranLevel(vet, 10);
    ASSERT_EQ_INT(0,  Units_GetVeteranLevel(rookie));
    ASSERT_EQ_INT(9,  Units_GetVeteranLevel(nearly));
    ASSERT_EQ_INT(10, Units_GetVeteranLevel(vet));

    int32_t tx = gx, ty = gy + 200;
    ASSERT_EQ_INT(1, Units_DebugFireGround(rookie, 0, tx, ty));
    ASSERT_EQ_INT(1, Units_DebugFireGround(nearly, 0, tx, ty));
    ASSERT_EQ_INT(1, Units_DebugFireGround(vet, 0, tx, ty));

    const char *shot[3] = { NULL, NULL, NULL };
    const int who[3] = { rookie, nearly, vet };
    int np = 0;
    const Projectile *ps = Units_GetProjectiles(&np);
    for (int i = 0; i < np; i++) {
        if (!ps[i].alive || ps[i].art_kind != UNIT_WEAPON_ART_MODEL) continue;
        for (int k = 0; k < 3; k++) {
            if (ps[i].shooter == who[k])
                shot[k] = Units_ProjectileModelName(ps[i].art_idx);
        }
    }
    for (int k = 0; k < 3; k++) {
        fprintf(stderr, "rank %d shot model '%s'\n",
                Units_GetVeteranLevel(who[k]), shot[k] ? shot[k] : "(none)");
        ASSERT_NOT_NULL(shot[k]);
    }
    ASSERT_EQ_STR("verspear",    shot[0]);
    ASSERT_EQ_STR("verspear",    shot[1]);
    ASSERT_EQ_STR("verspear_10", shot[2]);
    corpse_shutdown(&platform);
}

/* A dragon's breath leaves its head, the piece its QueryWeapon names,
 * not a flat 12 px over the ground under it. A piece whose origin sits
 * at the feet, as TARMAGE's staff, keeps the 12 px. Both views draw the
 * same flame effects, so where the first one starts is where both show it. */
TEST(a_dragons_breath_starts_at_its_firing_piece) {
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    /* Every unit with a fire subtype Line of Sight weapon. */
    static const char *dragons[] = { "ARADRAG", "VERDRAG", "ZONDRAG", "TARDRAG",
                                     "TARKNIGH", "ZONDRAKE", "TARSPOUT", "TARMAGE" };
    int tried = 0;
    for (size_t k = 0; k < sizeof(dragons) / sizeof(dragons[0]); k++) {
        int def = Units_FindDefByName(dragons[k]);
        const UnitDef *d = Units_GetDef(def);
        int slot = -1;
        for (int s = 0; d && s < d->num_weapons && slot < 0; s++)
            if (d->weapons[s].los_kind == 2) slot = s;
        if (slot < 0) continue;
        int unit_count = 0;
        const Unit *units = Units_GetActive(&unit_count);
        int32_t gx = 0, gy = 0;
        ASSERT(corpse_find_clear_ground(world, units[0].world_x + 320,
                                        units[0].world_y, 160, &gx, &gy));
        int h = Units_Spawn(def, 1, 0, gx, gy);
        ASSERT(h >= 0);
        ASSERT_EQ_INT(1, Units_OrderAttackGround(h, gx, gy + d->weapons[slot].range / 2));
        int np = 0;
        const Projectile *ps = NULL;
        int beam = -1;
        for (int t = 0; t < 900 && beam < 0; t++) {
            Units_TickEngines();
            ps = Units_GetProjectiles(&np);
            for (int i = 0; i < np && beam < 0; i++)
                if (ps[i].alive && ps[i].is_beam && ps[i].shooter == h &&
                    ps[i].visual_kind == UNIT_PROJECTILE_VIS_FLAME) beam = i;
        }
        ASSERT(beam >= 0);
        /* The same tick shed the first particle, not yet moved, from the
         * piece as it stands then, a few px on from where it fired. */
        const Projectile *b = &ps[beam];
        const Unit *du = &Units_GetActive(&unit_count)[h];
        int32_t ground = Terrain_SampleHeight(world, b->src_x, b->src_y);
        float off = sqrtf((float)(b->src_x - du->world_x) * (float)(b->src_x - du->world_x) +
                          (float)(b->src_y - du->world_y) * (float)(b->src_y - du->world_y));
        int flame = Units_FindSpriteArt("flame");
        ASSERT(flame >= 0);
        int en = 0;
        const ProjectileEffect *es = Units_GetProjectileEffects(&en);
        const ProjectileEffect *first = NULL;
        for (int i = 0; i < en && !first; i++)
            if (es[i].alive && es[i].sprite_idx == flame && es[i].age_ticks == 0 &&
                abs(es[i].world_x - b->src_x) <= 4 && abs(es[i].world_y - b->src_y) <= 4)
                first = &es[i];
        ASSERT_NOT_NULL(first);
        fprintf(stderr, "%s breath: piece %.1f px out, %.1f up over the ground "
                "under it (flying %.0f), first flame %d up\n", dragons[k], off,
                b->muzzle_height - (float)ground, du->flight_alt,
                first->height - ground);
        ASSERT_EQ_INT(1, b->from_piece);
        /* The piece, or the old 12 px where the piece sits lower. */
        float want = b->muzzle_height > (float)ground + 12.0f
                   ? b->muzzle_height : (float)ground + 12.0f;
        ASSERT(abs((int)want - first->height) <= 4);
        ASSERT(first->height >= ground + 12);
        /* A flyer's head is up with its body, far over the old 12 px. */
        if (du->flight_alt > 0.0f) ASSERT(first->height >= ground + (int)du->flight_alt);
        Units_DebugRemove(h);
        tried++;
    }
    ASSERT_EQ_INT(8, tried);
    corpse_shutdown(&platform);
}

/* Every weapon must resolve to the art the original fires: its own 3DO
 * `model`, its `weaponart` GAF sequence, or a held beam for the
 * lightning/flame Line-of-Sight subtypes. Guards the bug where every
 * projectile drew as the same generic orb. Then the builders' lists and
 * every wandering weapon's run in a battle. */
TEST(weapon_art_resolves_per_weapon) {
    if (setup_vfs() != 0) SKIP("no data dir");
    ASSERT(Units_LoadDefs() > 0);

    static const struct {
        const char *unit;
        int         slot;
        int         kind;
        const char *art;
    } expect[] = {
        /* Aramon rolling siege tower and catapult: cannonball sprites. */
        { "ARATRE",   0, UNIT_WEAPON_ART_SPRITE, "cannbmed"  },
        { "ARAPULT",  0, UNIT_WEAPON_ART_SPRITE, "cannblg"   },
        { "ARACAN",   0, UNIT_WEAPON_ART_SPRITE, "cannbmed"  },
        /* Archer and arrow tower: the araarrow 3DO, not a sprite. */
        { "ARAARCH",  0, UNIT_WEAPON_ART_MODEL,  "araarrow"  },
        { "ARAAT",    0, UNIT_WEAPON_ART_MODEL,  "araarrow"  },
        { "ARAAT",    1, UNIT_WEAPON_ART_MODEL,  "araarrow"  },
        { "ARABOW",   1, UNIT_WEAPON_ART_MODEL,  "araarrow2" },
        /* `model = zonrock.3do` — the extension has to come off. */
        { "ARAKING",  1, UNIT_WEAPON_ART_MODEL,  "zonrock"   },
        /* Elsin's lightning holds a beam instead of flying. */
        { "ARAKING",  0, UNIT_WEAPON_ART_BEAM,   ""          },
        /* Melee carries no projectile art at all. */
        { "ARASWORD", 0, UNIT_WEAPON_ART_NONE,   ""          },
    };
    for (size_t i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
        int def = Units_FindDefByName(expect[i].unit);
        ASSERT(def >= 0);
        char art[32];
        int kind = Units_GetWeaponArtKind(def, expect[i].slot,
                                          art, (int)sizeof(art));
        fprintf(stderr, "art: %s w%d -> kind=%d art='%s'\n",
                expect[i].unit, expect[i].slot + 1, kind, art);
        ASSERT_EQ_INT(expect[i].kind, kind);
        ASSERT_EQ_STR(expect[i].art, art);
    }

    /* The rolling tower and the arrow tower must not share art. */
    char roll_art[32], arch_art[32];
    int roll_def = Units_FindDefByName("ARATRE");
    int arch_def = Units_FindDefByName("ARAAT");
    int roll_kind = Units_GetWeaponArtKind(roll_def, 0, roll_art,
                                           (int)sizeof(roll_art));
    int arch_kind = Units_GetWeaponArtKind(arch_def, 0, arch_art,
                                           (int)sizeof(arch_art));
    ASSERT(roll_kind != arch_kind);
    ASSERT(strcmp(roll_art, arch_art) != 0);

    /* Ballistic weapons arc; Line-of-Sight and Guided ones do not. */
    const UnitDef *tre = Units_GetDef(roll_def);
    ASSERT_NOT_NULL(tre);
    ASSERT_EQ_INT(1, tre->weapons[0].is_gravity);
    ASSERT(tre->weapons[0].gravity_adjust > 4.0f);
    const UnitDef *king = Units_GetDef(Units_FindDefByName("ARAKING"));
    ASSERT_NOT_NULL(king);
    ASSERT_EQ_INT(0, king->weapons[1].is_gravity);
    const UnitDef *at = Units_GetDef(arch_def);
    ASSERT_NOT_NULL(at);
    ASSERT_EQ_INT(1, at->weapons[0].is_gravity);

    /* Cross-check of the gravity constant and of reading weaponvelocity
     * as world px/sec: each authored siege range has to sit inside the
     * ballistic reach v^2/(g * gravityadjustment) that weapon allows,
     * and close under it — these units are tuned to shoot near their
     * limit. A wrong constant or a scaled velocity misses by orders of
     * magnitude, not percent. (A handful of add-on and monster weapons
     * are authored past their own reach; legacy fires those flat and so
     * do we, so they are reported, not asserted.) */
    static const char *siege[] = { "ARATRE", "ARAPULT", "VERPULT", "VERMORT" };
    for (size_t i = 0; i < sizeof(siege) / sizeof(siege[0]); i++) {
        const UnitDef *ud = Units_GetDef(Units_FindDefByName(siege[i]));
        ASSERT_NOT_NULL(ud);
        const UnitWeapon *wp = &ud->weapons[0];
        ASSERT_EQ_INT(1, wp->is_gravity);
        float v = (float)wp->velocity_pps;
        float reach = (v * v) / (112.0f * wp->gravity_adjust);
        fprintf(stderr, "art: %s range %d, ballistic reach %.0f\n",
                siege[i], wp->range, reach);
        ASSERT((float)wp->range <= reach);
        ASSERT((float)wp->range >= reach * 0.5f);
    }
    for (int d = 0; d < Units_GetDefCount(); d++) {
        const UnitDef *ud = Units_GetDef(d);
        for (int w = 0; w < ud->num_weapons; w++) {
            const UnitWeapon *wp = &ud->weapons[w];
            if (!wp->is_gravity || wp->velocity_pps <= 0) continue;
            float v = (float)wp->velocity_pps;
            float reach = (v * v) / (112.0f * wp->gravity_adjust);
            if ((float)wp->range > reach) {
                fprintf(stderr, "art: %s w%d range %d exceeds reach %.0f "
                        "(fires flat)\n", ud->unitname, w + 1, wp->range, reach);
            }
        }
    }

    /* Every builder but a monarch carries builderlimited, so only a
     * monarch helps build a type off its own list (legacy:163099-163100). */
    static const char *const limited[] = {
        "ARABUILD", "ARAPRIES", "TARPRIES", "TARTB", "VERFLAG", "ZONHAND", "ZONSHAM",
    };
    static const char *const monarchs[] = { "ARAKING", "TARNECRO", "VERMAGE", "ZONHUNT" };
    for (size_t i = 0; i < sizeof(limited) / sizeof(limited[0]); i++) {
        const UnitDef *d = Units_GetDef(Units_FindDefByName(limited[i]));
        ASSERT_NOT_NULL(d);
        ASSERT_EQ_INT(1, d->builder_limited);
    }
    for (size_t i = 0; i < sizeof(monarchs) / sizeof(monarchs[0]); i++) {
        const UnitDef *d = Units_GetDef(Units_FindDefByName(monarchs[i]));
        ASSERT_NOT_NULL(d);
        ASSERT_EQ_INT(0, d->builder_limited);
    }
    Units_FreeDefs();
    VFS_Shutdown();

    /* Every weapon the data marks Wandering, the Weather Witch's Tornado
     * and the gods' vortexes and Hurricane, plays its start art, bursts
     * on each frame of its duration as it wanders, plays its end art and
     * is gone, and the archer it was cast at 40 px off is hurt
     * (legacy:249099-249174, 244963-245050). Each picture holds two of
     * the original's frames. */
    TAK_Platform platform;
    int boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    GameWorld *world = World_Get();
    int warch_def = Units_FindDefByName("ARAARCH");
    int found = 0, witch = 0, bad = 0;
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = 0, cy = 0;
    int ground = world && unit_count > 0 && warch_def >= 0 &&
                 corpse_find_clear_ground(world, units[0].world_x + 256,
                                          units[0].world_y, 96, &cx, &cy);
    for (int d = 0; ground && d < Units_GetDefCount(); d++) {
        const UnitDef *ud = Units_GetDef(d);
        for (int s = 0; ud && s < ud->num_weapons; s++) {
            const UnitWeapon *wp = &ud->weapons[s];
            if (!wp->is_wandering) continue;
            found++;
            if (strcmp(ud->unitname, "TARWITCH") == 0) witch = 1;
            int pics[3];
            for (int k = 0; k < 3; k++) pics[k] = Units_SpriteArtPictures(wp->wander_art[k]);
            int caster = Units_Spawn(d, 1, 0, cx, cy);
            int foe = Units_Spawn(warch_def, 2, 1, cx + 40, cy);
            if (caster < 0 || foe < 0) { bad++; continue; }
            Units_DebugSetAggro(caster, UNIT_AGGRO_PASSIVE);
            Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
            for (int t = 0; t < 4; t++) Units_TickEngines();
            units = Units_GetActive(&unit_count);
            int foe_hp = units[foe].health;
            g_wander_blasts = g_wander_bad = 0;
            g_wander_def = d;
            g_wander_slot = s;
            Units_SetBlastHook(wander_note_blast);
            int fired = Units_DebugFireAt(caster, s, foe);
            int frames[5] = { 0, 0, 0, 0, 0 };
            int seen = 0;
            for (int t = 0; fired && t < 3000; t++) {
                Units_TickEngines();
                if (Units_SimTick() & 1u) continue;
                const Projectile *p = wander_shot();
                if (!p) { if (seen) break; continue; }
                seen = 1;
                if (p->wander <= UNIT_WANDER_END) frames[p->wander]++;
            }
            Units_SetBlastHook(NULL);
            units = Units_GetActive(&unit_count);
            int hurt = units[foe].alive != UNIT_ALIVE_ACTIVE || units[foe].health < foe_hp;
            printf("[%s %s: pictures %d/%d/%d, frames %d/%d/%d, %d blasts, hurt %d] ",
                   ud->unitname, wp->name, pics[0], pics[1], pics[2],
                   frames[UNIT_WANDER_START], frames[UNIT_WANDER_LOOP],
                   frames[UNIT_WANDER_END], g_wander_blasts, hurt);
            if (!fired || !seen || wander_shot() || pics[0] <= 0 || pics[1] <= 0 ||
                pics[2] <= 0 || wp->wander_duration <= 0 ||
                frames[UNIT_WANDER_START] != 2 * pics[0] ||
                frames[UNIT_WANDER_LOOP] != wp->wander_duration ||
                frames[UNIT_WANDER_END] != 2 * pics[2] ||
                g_wander_blasts != wp->wander_duration || g_wander_bad != 0 || !hurt)
                bad++;
            Units_DebugRemove(caster);
            if (units[foe].alive != UNIT_ALIVE_DEAD) Units_DebugRemove(foe);
            for (int t = 0; t < 4; t++) Units_TickEngines();
        }
    }
    corpse_shutdown(&platform);
    ASSERT(ground);
    ASSERT(found >= 4);
    ASSERT(witch);
    ASSERT_EQ_INT(0, bad);
}

/* Visual probe: an Aramon rolling siege tower (ARATRE, weaponart
 * cannbmed on a lobbed arc) and an arrow tower (ARAAT, the araarrow
 * 3DO) firing at the same time. Saves a frame with both in flight.
 * Run with: test_ui_screens.exe render_probe_projectile */
TEST(render_probe_projectile_art) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    /* No fog at all: Map Revealed is the option that explores the
     * whole map, Line of Sight off only grants full sight. */
    cfg.line_of_sight = 0;
    cfg.map_revealed = 1;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    int tre_def  = Units_FindDefByName("ARATRE");
    int at_def   = Units_FindDefByName("ARAAT");
    int prey_def = Units_FindDefByName("ARASWORD");
    ASSERT(tre_def >= 0 && at_def >= 0 && prey_def >= 0);

    /* The in-game screen owns the camera and holds it on the monarch,
     * so the scene is laid out around it. Screen Y is lifted by half
     * the terrain height, so everything sits SOUTH of the monarch to
     * stay in frame. ARATRE has minrange 500, so its mark is far
     * off screen so the shot takes the tall slow arc its
     * gravityadjustment of 4.2 produces and climbs visibly while it
     * crosses the frame. */
    int32_t ax = cx, ay = cy;
    int tre   = Units_Spawn(tre_def,  1, 0, ax - 290, ay + 250);
    int mark  = Units_Spawn(prey_def, 2, 3, ax + 1900, ay + 250);
    int tower = Units_Spawn(at_def,   1, 0, ax - 280, ay + 30);
    int quarry= Units_Spawn(prey_def, 2, 3, ax - 60,  ay + 30);
    ASSERT(tre >= 0 && mark >= 0 && tower >= 0 && quarry >= 0);
    Units_SetHealthPercent(mark, 100);
    Units_SetHealthPercent(quarry, 100);
    Units_CommandAttackUnit(tre, mark);
    Units_CommandAttackUnit(tower, quarry);

    world->cam_x = ax - world->viewport_w / 2;
    world->cam_y = ay - world->viewport_h / 2;
    {
        int uc2 = 0;
        const Unit *uu = Units_GetActive(&uc2);
        const int probe[4] = { tre, mark, tower, quarry };
        const char *nm[4] = { "ARATRE", "mark", "ARAAT", "quarry" };
        for (int i = 0; i < 4; i++) {
            if (probe[i] < 0 || probe[i] >= uc2) continue;
            fprintf(stderr, "probe unit %-7s screen=(%d,%d) alive=%d\n",
                    nm[i], uu[probe[i]].world_x - world->cam_x,
                    uu[probe[i]].world_y - world->cam_y,
                    uu[probe[i]].alive);
        }
        fprintf(stderr, "probe viewport %dx%d\n",
                world->viewport_w, world->viewport_h);
    }

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);

    /* Two captures: one with the arrow tower's 3DO in flight, one with
     * the siege tower's cannonball sprite climbing its arc. They rarely
     * overlap (7s reload against 2.5s), so each gets its own frame. */
    int saw_model = 0, saw_sprite = 0, saw_arc = 0;
    for (int frame = 0; frame < 1800; frame++) {
        timer.accumulator = timer.sim_dt;
        next = InGame_Tick(&platform, &timer);
        if (next != GAMESTATE_IN_GAME) break;
        int pc = 0;
        const Projectile *ps = Units_GetProjectiles(&pc);
        int model_now = -1, sprite_now = -1;
        for (int i = 0; i < pc; i++) {
            if (!ps[i].alive || ps[i].is_beam) continue;
            /* Same projection the renderer uses: half the world height
             * comes off screen Y. Skip the first ticks so the shot is
             * clear of its muzzle, and the HUD sidebar. */
            int sx = ps[i].world_x - world->cam_x;
            int sy = ps[i].world_y - world->cam_y
                   - (int)(ps[i].height * 0.5f);
            if (ps[i].age_ticks < 5) continue;
            if (sx < 20 || sx > 500 || sy < 20 || sy > world->viewport_h - 40)
                continue;
            if (ps[i].art_kind == UNIT_WEAPON_ART_MODEL && model_now < 0)
                model_now = i;
            if (ps[i].art_kind == UNIT_WEAPON_ART_SPRITE &&
                ps[i].gravity_ppt2 > 0.0f &&
                ps[i].height > (float)ps[i].src_height + 24.0f) {
                if (sprite_now < 0) sprite_now = i;
                saw_arc = 1;
            }
        }
        if (model_now >= 0 && !saw_model) {
            const Projectile *q = &ps[model_now];
            fprintf(stderr, "  model shot: screen=(%d,%d) h=%.0f (src %d) "
                    "pitch=%.2f\n", q->world_x - world->cam_x,
                    q->world_y - world->cam_y - (int)(q->height * 0.5f),
                    q->height, q->src_height, q->pitch);
            ASSERT_EQ_INT(0, save_and_check_renderer(
                &platform, "test_render_probe_projectile_model.bmp"));
            saw_model = 1;
        }
        if (sprite_now >= 0 && !saw_sprite) {
            const Projectile *q = &ps[sprite_now];
            fprintf(stderr, "  sprite shot: screen=(%d,%d) h=%.0f (src %d) "
                    "pitch=%.2f\n", q->world_x - world->cam_x,
                    q->world_y - world->cam_y - (int)(q->height * 0.5f),
                    q->height, q->src_height, q->pitch);
            ASSERT_EQ_INT(0, save_and_check_renderer(
                &platform, "test_render_probe_projectile_sprite.bmp"));
            saw_sprite = 1;
        }
        if (saw_model && saw_sprite) break;
    }
    fprintf(stderr, "projectile probe: model=%d sprite=%d arc=%d\n",
            saw_model, saw_sprite, saw_arc);
    ASSERT(saw_model);
    ASSERT(saw_sprite);
    /* A lobbed cannonball has to leave the ground. */
    ASSERT(saw_arc);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Elsin (ARAKING) raises his sword inside StartBuilding and returns, so an
 * engine that runs it again replays the raise for ever. His sword arm holds
 * still on one StartBuilding. test_orders counts the other edges. */
TEST(elsin_holds_his_raised_sword_while_he_builds) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 0;
    cfg.players[1].kind = TAK_SLOT_AI;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    Timer timer;
    Timer_Init(&timer);
    timer.accumulator = timer.sim_dt;
    next = InGame_Tick(&platform, &timer);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    /* Pacify hostiles. A builder under fire abandons the order. */
    for (int i = 0; i < unit_count; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id != 1)
            Units_DebugSetAggro(i, UNIT_AGGRO_PASSIVE);
    }

    /* A mobile player-1 builder, the monarch on an aramon start. */
    int builder = -1;
    for (int i = 0; i < unit_count; i++) {
        const UnitDef *ud = Units_GetDef(units[i].def_idx);
        if (units[i].alive != UNIT_ALIVE_ACTIVE) continue;
        if (units[i].player_id != 1 || !ud) continue;
        if (!(ud->cap_flags & UNIT_CAP_BUILDER)) continue;
        if (ud->max_velocity <= 0.0f) continue;
        builder = i;
        break;
    }
    ASSERT(builder >= 0);
    const UnitDef *builder_def = Units_GetDef(units[builder].def_idx);
    ASSERT_NOT_NULL(builder_def);

    int buildables[32];
    int n_buildable = Units_GetBuildables((int)units[builder].def_idx,
                                          buildables, 32);
    ASSERT(n_buildable > 0);
    /* Any structure will do, but not a lodestone: those only stand on a
     * sacred pad and there is none next to the start. */
    int build_def = -1;
    for (int i = 0; i < n_buildable; i++) {
        const UnitDef *bd = Units_GetDef(buildables[i]);
        if (!bd || bd->yardmap_sacred || bd->max_velocity > 0.0f) continue;
        if (build_def < 0) build_def = buildables[i];
        if (strstr(bd->unitname, "LODE") || strstr(bd->unitname, "MANA")) {
            build_def = buildables[i];
            break;
        }
    }
    ASSERT(build_def >= 0);

    static const int offsets[][2] = {
        {  96,   0 }, { -96,   0 }, {   0,  96 }, {   0, -96 },
        { 128,  64 }, {-128,  64 }, { 128, -64 }, {-128, -64 },
        { 192,   0 }, {-192,   0 }, {   0, 192 }, {   0,-192 }
    };
    int frame = -1;
    for (int i = 0; i < (int)(sizeof(offsets) / sizeof(offsets[0])); i++) {
        int32_t bx = units[builder].world_x + offsets[i][0];
        int32_t by = units[builder].world_y + offsets[i][1];
        if (!Units_IsBuildSiteClear(build_def, bx, by)) continue;
        frame = Units_BeginBuildingForUnit(builder, build_def, bx, by);
        if (frame >= 0) break;
    }
    ASSERT(frame >= 0);

    /* Walk to the site, then enter the building state. */
    int building = 0;
    for (int t = 0; t < 2400 && !building; t++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        units = Units_GetActive(&unit_count);
        building = (units[builder].anim_state == UNIT_ANIM_BUILDING);
    }
    ASSERT(building);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(
                         builder, UNIT_SCRIPT_EV_START_BUILDING));
    ASSERT_EQ_INT(0, Units_DebugScriptEventCount(
                         builder, UNIT_SCRIPT_EV_STOP_BUILDING));

    /* Let the raise finish, then hold. */
    for (int t = 0; t < 120; t++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_ANIM_BUILDING, units[builder].anim_state);

    static const char *arm_pieces[] = { "ArmUR", "ArmLR", "HandR", "Sword" };
    int   arm_node[4];
    int32_t arm_rot0[4][3];
    int   arm_found = 0;
    {
        const UnitMesh *bm = builder_def->mesh_per_color[
                                 units[builder].team_color_idx];
        const CobEngine *e = units[builder].cob;
        ASSERT_NOT_NULL(e);
        for (int p = 0; p < 4; p++) {
            arm_node[p] = -1;
            for (int n = 0; bm && n < bm->node_count && n < e->piece_count; n++) {
                if (tak_stricmp(bm->nodes[n].name, arm_pieces[p]) != 0) continue;
                arm_node[p] = n;
                for (int a = 0; a < 3; a++)
                    arm_rot0[p][a] = e->pieces[n].rot[a];
                arm_found++;
                break;
            }
        }
    }
    ASSERT(arm_found > 0);   /* aramon monarch carries the sword arm */

    /* Two hundred ticks of construction. The original runs nothing in
     * here, so every one of those pieces stays where StartBuilding left it. */
    for (int t = 0; t < 200; t++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_ANIM_BUILDING, units[builder].anim_state);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(
                         builder, UNIT_SCRIPT_EV_START_BUILDING));
    ASSERT_EQ_INT(0, Units_DebugScriptEventCount(
                         builder, UNIT_SCRIPT_EV_STOP_BUILDING));
    {
        const CobEngine *e = units[builder].cob;
        ASSERT_NOT_NULL(e);
        for (int p = 0; p < 4; p++) {
            if (arm_node[p] < 0) continue;
            for (int a = 0; a < 3; a++) {
                if (e->pieces[arm_node[p]].rot[a] != arm_rot0[p][a]) {
                    fprintf(stderr,
                        "elsin_sword: %s axis %d moved %d -> %d during build\n",
                        arm_pieces[p], a, arm_rot0[p][a],
                        e->pieces[arm_node[p]].rot[a]);
                }
                ASSERT_EQ_INT(arm_rot0[p][a], e->pieces[arm_node[p]].rot[a]);
            }
        }
    }

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A turret must face the thing it is shooting. Legacy hands AimWeapon
 * the aim heading in the unit's own frame and the turret scripts turn a
 * piece straight to it, so the sign and frame of that argument decide
 * which way the bowmen end up looking. User report: "strongholds and
 * archer towers are facing the wrong way when they are shooting".
 * See docs/notes/2026-09-09-cob-entry-points.md. */
static float wrap_pi(float a) {
    while (a >  3.14159265f) a -= 6.28318531f;
    while (a < -3.14159265f) a += 6.28318531f;
    return a;
}

static void check_turret_faces(TAK_Platform *platform, Timer *timer,
                               const char *tower_name, const char *piece,
                               int32_t cx, int32_t cy,
                               int dir_x, int dir_y, const char *dir_name) {
    int tower_def = Units_FindDefByName(tower_name);
    /* A lodestone for prey: it cannot walk away, so the angle the
     * assertion compares against stays exactly the one we placed. Not a
     * wall, which nothing picks on its own (#107). */
    int prey_def  = Units_FindDefByName("ARALODE");
    ASSERT(tower_def >= 0);
    ASSERT(prey_def >= 0);
    const UnitDef *twd = Units_GetDef(tower_def);
    ASSERT_NOT_NULL(twd);
    ASSERT(twd->num_weapons >= 1);

    int tower = Units_Spawn(tower_def, 1, 0, cx, cy);
    ASSERT(tower >= 0);
    int reach = twd->weapons[0].range / 2;
    if (reach < 64) reach = 64;
    int prey = Units_Spawn(prey_def, 1, 1,
                           cx + dir_x * reach, cy + dir_y * reach);
    ASSERT(prey >= 0);
    Units_SetOwner(prey, 2, 1);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    float want = atan2f((float)(units[prey].world_x - units[tower].world_x),
                        -(float)(units[prey].world_y - units[tower].world_y));
    /* Settle: the slowest turret in the set swings at about 20 deg/s. */
    int acquired = 0;
    float got = 0.0f, err = 0.0f;
    for (int i = 0; i < 1800; i++) {
        timer->accumulator = timer->sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(platform, timer));
        units = Units_GetActive(&unit_count);
        if (units[tower].target == prey) acquired = 1;
        if (!acquired || units[prey].alive != UNIT_ALIVE_ACTIVE) continue;
        if (!Units_DebugPieceWorldHeading(tower, piece, &got)) continue;
        err = wrap_pi(got - want);
        if (err < 0.35f && err > -0.35f) break;
    }
    ASSERT(acquired);
    /* Hold: a turret sweeping past the target would drift straight back
     * out again, so require it still be on target a second later. */
    for (int i = 0; i < 60; i++) {
        timer->accumulator = timer->sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(platform, timer));
    }
    ASSERT(Units_DebugPieceWorldHeading(tower, piece, &got));
    err = wrap_pi(got - want);
    fprintf(stderr, "turret: %s piece %s target %s want=%.1f got=%.1f "
            "err=%.1f deg\n", tower_name, piece, dir_name,
            want * 57.2957795f, got * 57.2957795f, err * 57.2957795f);
    /* Thirty degrees of slack. Facing away would land near 180. */
    ASSERT(err < 0.52f && err > -0.52f);
}

/* Attack-ground: the same turn toward the clicked point, no prey. */
static void check_turret_faces_ground(TAK_Platform *platform, Timer *timer,
                                      const char *tower_name, const char *piece,
                                      int32_t cx, int32_t cy,
                                      int dir_x, int dir_y, const char *dir_name) {
    int tower_def = Units_FindDefByName(tower_name);
    ASSERT(tower_def >= 0);
    const UnitDef *twd = Units_GetDef(tower_def);
    ASSERT_NOT_NULL(twd);
    int tower = Units_Spawn(tower_def, 1, 0, cx, cy);
    ASSERT(tower >= 0);
    int reach = twd->weapons[0].range / 2;
    if (reach < 64) reach = 64;
    int32_t gx = cx + dir_x * reach, gy = cy + dir_y * reach;
    Units_SelectSingle(tower);
    Units_CommandAttackGroundSelected(gx, gy);
    Units_SelectSingle(-1);
    float want = atan2f((float)(gx - cx), -(float)(gy - cy));
    float got = 0.0f, err = 3.14f;
    for (int i = 0; i < 1800; i++) {
        timer->accumulator = timer->sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(platform, timer));
        if (!Units_DebugPieceWorldHeading(tower, piece, &got)) continue;
        err = wrap_pi(got - want);
        if (err < 0.35f && err > -0.35f) break;
    }
    for (int i = 0; i < 60; i++) {
        timer->accumulator = timer->sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(platform, timer));
    }
    ASSERT(Units_DebugPieceWorldHeading(tower, piece, &got));
    err = wrap_pi(got - want);
    fprintf(stderr, "turret: %s piece %s ground %s want=%.1f got=%.1f "
            "err=%.1f deg\n", tower_name, piece, dir_name,
            want * 57.2957795f, got * 57.2957795f, err * 57.2957795f);
    ASSERT(err < 0.52f && err > -0.52f);
    Units_SelectSingle(tower);
    Units_CommandStopSelected();
    Units_SelectSingle(-1);
}

TEST(tower_aim_faces_target) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.line_of_sight = 0;
    cfg.map_revealed = 1;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_NOT_NULL(World_Get());

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;

    /* East is +x, which is heading +pi/2 under (sin h, -cos h). */
    check_turret_faces(&platform, &timer, "ARAAT", "Hip1",
                       cx + 600, cy + 600, 1, 0, "east");
    check_turret_faces(&platform, &timer, "ARASSH", "turret",
                       cx + 600, cy - 600, 1, 0, "east");
    check_turret_faces(&platform, &timer, "ARAAT", "Hip1",
                       cx - 600, cy + 600, 0, 1, "south");
    /* The user's report: attack-ground left the stronghold looking
     * straight ahead while the shot landed to the side (#22). */
    check_turret_faces_ground(&platform, &timer, "ARASSH", "turret",
                              cx - 600, cy - 600, 1, 0, "east");
    check_turret_faces_ground(&platform, &timer, "ARAAT", "Hip1",
                              cx + 900, cy, 0, 1, "south");

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}


/* A flyer over water on Two Castles. The original lands one only where
 * every footprint corner stands at or above sea level
 * (legacy:220103-220109, legacy:220164-220166), hunts for dry ground
 * within 240 px, and else circles where it stopped (legacy:24331-24381). */
static int fw_lowest_corner(const GameWorld *w, int32_t x, int32_t y, int fx, int fz) {
    int tx = (x - fx * 8 + 8) >> 4, tz = (y - fz * 8 + 8) >> 4;
    const TNTFile *t = &w->tnt;
    int low = 255;
    for (int z = tz; z <= tz + fz; z++)
        for (int c = tx; c <= tx + fx; c++) {
            if (c < 0 || z < 0 || c >= t->height_w || z >= t->height_h) return -1;
            int h = t->heightmap[z * t->height_w + c];
            if (h < low) low = h;
        }
    return low;
}

/* Every corner within r px of (x, y) under sea level. */
static int fw_all_wet(const GameWorld *w, int32_t x, int32_t y, int32_t r) {
    const TNTFile *t = &w->tnt;
    for (int32_t py = y - r; py <= y + r; py += 16)
        for (int32_t px = x - r; px <= x + r; px += 16) {
            int c = px >> 4, z = py >> 4;
            if (px < 0 || py < 0 || c >= t->height_w || z >= t->height_h) return 0;
            if (t->heightmap[z * t->height_w + c] >= w->water_height) return 0;
        }
    return 1;
}

/* The corner farthest from dry ground and from the map's edge, by steps
 * of 16 px in any of eight directions. Returns that distance in px. */
static int32_t fw_open_middle(const GameWorld *w, int32_t *ox, int32_t *oy) {
    const TNTFile *t = &w->tnt;
    int cw = t->height_w, ch = t->height_h;
    int *d = (int *)malloc(sizeof(int) * (size_t)cw * (size_t)ch);
    if (!d) return -1;
    for (int z = 0; z < ch; z++)
        for (int x = 0; x < cw; x++) {
            int e = x < z ? x : z;
            if (cw - 1 - x < e) e = cw - 1 - x;
            if (ch - 1 - z < e) e = ch - 1 - z;
            d[z * cw + x] = t->heightmap[z * cw + x] >= w->water_height ? 0 : e;
        }
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < cw * ch; k++) {
            int i = pass ? cw * ch - 1 - k : k, x = i % cw, z = i / cw;
            for (int dz = -1; dz <= 1; dz++)
                for (int dx = -1; dx <= 1; dx++) {
                    int nx = x + dx, nz = z + dz;
                    if (nx < 0 || nz < 0 || nx >= cw || nz >= ch) continue;
                    if (d[nz * cw + nx] + 1 < d[i]) d[i] = d[nz * cw + nx] + 1;
                }
        }
    int best = 0, at = 0;
    for (int i = 0; i < cw * ch; i++)
        if (d[i] > best) { best = d[i]; at = i; }
    free(d);
    *ox = (at % cw) * 16;
    *oy = (at / cw) * 16;
    return best * 16;
}

typedef struct FwSea {
    GameWorld *world;
    int drag, drag_def;
    int32_t open_x, open_y;     /* the open water's middle */
    int32_t open_clear;         /* how far dry ground is from it */
    int32_t shore_x, shore_y;   /* wet under it, dry within 128 px */
    Timer timer;
} FwSea;

static void fw_tick(TAK_Platform *p, FwSea *s, int n) {
    for (int i = 0; i < n; i++) {
        s->timer.accumulator = s->timer.sim_dt;
        InGame_Tick(p, &s->timer);
    }
}

/* Two Castles with a passive Aramon dragon on dry ground. */
static int fw_setup(TAK_Platform *platform, FwSea *s) {
    memset(s, 0, sizeof(*s));
    if (gates_setup_world(platform, &s->world) != 0) return -1;
    GameWorld *w = s->world;
    if (w->water_height <= 0) return -1;
    s->drag_def = Units_FindDefByName("ARADRAG");
    if (s->drag_def < 0) return -1;
    const UnitDef *dd = Units_GetDef(s->drag_def);
    int32_t half = dd->footprint_x * 8;
    s->open_x = s->open_y = s->shore_x = s->shore_y = -1;
    s->open_clear = fw_open_middle(w, &s->open_x, &s->open_y);
    for (int32_t y = 256; y < w->map_pixels_h - 256; y += 32)
        for (int32_t x = 256; x < w->map_pixels_w - 256; x += 32) {
            if (s->shore_x < 0 && fw_all_wet(w, x, y, half + 16) &&
                !fw_all_wet(w, x, y, half + 128)) {
                s->shore_x = x;
                s->shore_y = y;
            }
        }
    if (s->open_clear < half + 240 + 16 || s->shore_x < 0) return -1;
    /* Start on dry ground near the open sea. */
    int32_t lx = -1, ly = -1;
    for (int32_t r = 128; r < 4000 && lx < 0; r += 64)
        for (int k = 0; k < 16 && lx < 0; k++) {
            float a = (float)k * 6.2831853f / 16.0f;
            int32_t x = s->open_x + (int32_t)((float)r * cosf(a));
            int32_t y = s->open_y + (int32_t)((float)r * sinf(a));
            if (x < 64 || y < 64 || x > w->map_pixels_w - 64 ||
                y > w->map_pixels_h - 64) continue;
            if (fw_lowest_corner(w, x, y, dd->footprint_x, dd->footprint_z) >
                w->water_height && Units_IsBuildSiteClear(s->drag_def, x, y)) {
                lx = x;
                ly = y;
            }
        }
    if (lx < 0) return -1;
    s->drag = Units_Spawn(s->drag_def, 1, 0, lx, ly);
    if (s->drag < 0) return -1;
    Units_DebugSetAggro(s->drag, UNIT_AGGRO_PASSIVE);
    if (InGame_Init(platform) != 0) return -1;
    Timer_Init(&s->timer);
    fw_tick(platform, s, 5);
    return 0;
}

static void fw_teardown(TAK_Platform *platform) {
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* What a flyer must never do near water: stand or be drawn under the
 * sea, or come down with a corner of its footprint under it. */
typedef struct FwaTally {
    int under_sea, drawn_under, wet_landed;
} FwaTally;

static void fwa_watch(GameWorld *w, int h, const UnitDef *d, FwaTally *t) {
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    if (h < 0 || h >= n) return;
    const Unit *v = &u[h];
    int sea = w->water_height;
    int g = Terrain_SampleHeight(w, v->world_x, v->world_y);
    if (Units_DebugStandHeight(h) < (float)sea) t->under_sea++;
    if ((float)g + Units_DrawnAlt(w, v) < (float)sea) t->drawn_under++;
    if (!v->flying &&
        (g < sea || fw_lowest_corner(w, v->world_x, v->world_y, d->footprint_x,
                                     d->footprint_z) < sea))
        t->wet_landed++;
}

static void fwa_run(FwSea *s, int h, const UnitDef *d, FwaTally *t, int ticks) {
    for (int i = 0; i < ticks; i++) {
        InGame_DebugRunSimTicks(1);
        fwa_watch(s->world, h, d, t);
    }
}

/* Sent past (x, y) and stopped within 48 px of it at its cruise height. */
static int fwa_stop_over(FwSea *s, int h, const UnitDef *d, FwaTally *t,
                         int32_t x, int32_t y) {
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    float vx = (float)(x - u[h].world_x), vy = (float)(y - u[h].world_y);
    float vl = sqrtf(vx * vx + vy * vy);
    if (vl < 1.0f) vl = 1.0f;
    Units_OrderMove(h, x + (int32_t)(vx / vl * 112.0f), y + (int32_t)(vy / vl * 112.0f));
    for (int i = 0; i < 9000; i++) {
        InGame_DebugRunSimTicks(1);
        fwa_watch(s->world, h, d, t);
        u = Units_GetActive(&n);
        int64_t dx = u[h].world_x - x, dy = u[h].world_y - y;
        int up = u[h].flying && u[h].flight_alt >= (float)d->cruise_alt;
        if (up && dx * dx + dy * dy <= 48 * 48) {
            Units_OrderStop(h);
            return 1;
        }
    }
    return 0;
}

/* Every unit with canfly on Two Castles, left idle over the open sea,
 * stopped by the shore, stopped over the shallows and stopped after a
 * patrol over the sea, lands only on dry ground and never stands or is
 * drawn under the water. */
TEST(every_flyer_kind_keeps_off_the_water) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    FwSea s;
    ASSERT_EQ_INT(0, fw_setup(&platform, &s));
    GameWorld *w = s.world;
    int sea = w->water_height;
    Units_DebugRemove(s.drag);
    /* No computer, so nothing ends the battle under the sweep. */
    for (int p = 1; p < TAK_MAX_PLAYERS; p++)
        if (w->cfg.players[p].kind == TAK_SLOT_AI) w->cfg.players[p].kind = TAK_SLOT_HUMAN;
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    for (int k = 0; k < n; k++)
        if (u[k].alive && u[k].player_id != 1) Units_DebugSetAggro(k, UNIT_AGGRO_PASSIVE);
    /* Shallows: no more than 12 under the sea for 24 px round. */
    int32_t sh_x = -1, sh_y = -1;
    const TNTFile *tt = &w->tnt;
    for (int32_t y = 256; y < w->map_pixels_h - 256 && sh_x < 0; y += 16)
        for (int32_t x = 256; x < w->map_pixels_w - 256 && sh_x < 0; x += 16) {
            int ok = 1;
            for (int32_t py = y - 24; py <= y + 24 && ok; py += 16)
                for (int32_t px = x - 24; px <= x + 24 && ok; px += 16) {
                    int hh = tt->heightmap[(py >> 4) * tt->height_w + (px >> 4)];
                    if (hh >= sea || hh < sea - 12) ok = 0;
                }
            if (ok) { sh_x = x; sh_y = y; }
        }
    ASSERT(sh_x >= 0);
    int kinds = 0, bad = 0;
    for (int di = 0; di < Units_GetDefCount(); di++) {
        const UnitDef *d = Units_GetDef(di);
        if (!d || !d->can_fly) continue;
        int32_t lx = -1, ly = -1;
        for (int32_t r = 128; r < 4000 && lx < 0; r += 64)
            for (int k = 0; k < 16 && lx < 0; k++) {
                float a = (float)k * 6.2831853f / 16.0f;
                int32_t x = s.open_x + (int32_t)((float)r * cosf(a));
                int32_t y = s.open_y + (int32_t)((float)r * sinf(a));
                if (x < 128 || y < 128 || x > w->map_pixels_w - 128 ||
                    y > w->map_pixels_h - 128) continue;
                if (fw_lowest_corner(w, x, y, d->footprint_x + 1, d->footprint_z + 1) > sea &&
                    Units_IsBuildSiteFree(di, x, y)) { lx = x; ly = y; }
            }
        int h = lx >= 0 ? Units_Spawn(di, 1, 0, lx, ly) : -1;
        if (h < 0) { printf("[%s not placed] ", d->unitname); bad++; continue; }
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
        FwaTally t;
        memset(&t, 0, sizeof(t));
        int reached = fwa_stop_over(&s, h, d, &t, s.open_x, s.open_y);
        fwa_run(&s, h, d, &t, 1500);
        reached &= fwa_stop_over(&s, h, d, &t, s.shore_x, s.shore_y);
        fwa_run(&s, h, d, &t, 3600);
        reached &= fwa_stop_over(&s, h, d, &t, sh_x, sh_y);
        fwa_run(&s, h, d, &t, 2400);
        Units_OrderMove(h, s.open_x - 160, s.open_y);
        fwa_run(&s, h, d, &t, 1200);
        Units_OrderPatrol(h, s.open_x + 160, s.open_y);
        fwa_run(&s, h, d, &t, 900);
        Units_OrderStop(h);
        fwa_run(&s, h, d, &t, 1500);
        u = Units_GetActive(&n);
        int alive = u[h].alive == UNIT_ALIVE_ACTIVE;
        int landings = Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING);
        if (!reached || !alive || t.under_sea || t.drawn_under ||
            t.wet_landed) {
            printf("[%s reached %d alive %d under %d drawn under %d down "
                   "wet %d] ", d->unitname, reached, alive, t.under_sea,
                   t.drawn_under, t.wet_landed);
            bad++;
        }
        if (landings == 0) {
            printf("[%s never landed] ", d->unitname);
            bad++;
        }
        kinds++;
        Units_DebugRemove(h);
        InGame_DebugRunSimTicks(2);
    }
    printf("(%d kinds with canfly, %d at fault) ", kinds, bad);
    ASSERT(kinds >= 20);
    ASSERT_EQ_INT(0, bad);
    fw_teardown(&platform);
}

/* A caster's own mana (#14): the reserve starts full, every mana-costing
 * shot draws from it (legacy:17214, legacy:245908), it refills by
 * manarechargerate per second (legacy:8709), and an empty reserve holds
 * fire until it has enough again. The player's pool is untouched. */
TEST(caster_reserve_recharges_and_gates_shots) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int32_t ax = units[0].world_x, ay = units[0].world_y;

    int mage_def = Units_FindDefByName("VERMAGE");
    int prey_def = Units_FindDefByName("ARASWORD");
    ASSERT(mage_def >= 0 && prey_def >= 0);
    const UnitDef *md = Units_GetDef(mage_def);
    ASSERT(md->max_mana > 0);
    ASSERT(md->mana_recharge_per_sec > 0.0f);
    ASSERT(md->num_weapons >= 1);
    /* The costed weapon is not always the first slot. */
    int slot = -1;
    for (int w = 0; w < md->num_weapons && slot < 0; w++)
        if (md->weapons[w].mana_per_shot > 0) slot = w;
    ASSERT(slot >= 0);
    int cost = md->weapons[slot].mana_per_shot;

    int mage = Units_Spawn(mage_def, 1, 0, ax + 300, ay);
    ASSERT(mage >= 0);
    Units_SelectSingle(mage);
    Units_CommandSetWeaponSlotSelected(slot);
    Units_SelectSingle(-1);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    for (int i = 0; i < 3; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    float cur = 0.0f, max = 0.0f;
    ASSERT_EQ_INT(1, Units_GetMana(mage, &cur, &max));
    ASSERT_EQ_INT(md->max_mana, (int)max);
    /* Three ticks of recharge from empty. */
    ASSERT(cur < md->mana_recharge_per_sec * 3.0f / 60.0f + 0.5f);
    fill_mana(mage);
    ASSERT_EQ_INT(1, Units_GetMana(mage, &cur, &max));
    ASSERT_EQ_INT(md->max_mana, (int)(cur + 0.5f));

    /* Empty it: the mage cannot fire, and the reserve only climbs.
     * The prey's seat is not played for this case: a lone swordsman
     * beside a mage and a monarch is outmatched, and a seat that is
     * thinking calls it home out of the mage's range (A-007). */
    world->cfg.players[1].kind = TAK_SLOT_HUMAN;
    int prey = Units_Spawn(prey_def, 2, 1, ax + 300 + 120, ay);
    ASSERT(prey >= 0);
    int32_t pool_before = Economy_GetMana(&world->economy, 1);
    Units_DebugSetMana(mage, 0.0f);
    float last = 0.0f;
    for (int i = 0; i < 300; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        ASSERT_EQ_INT(1, Units_GetMana(mage, &cur, &max));
        ASSERT(cur >= last);
        last = cur;
    }
    float expect = md->mana_recharge_per_sec * 5.0f;   /* 300 ticks */
    ASSERT(cur > expect - 3.0f && cur < expect + 3.0f);

    /* Full again: a shot lands and the reserve pays for it. The
     * empty reserve dropped the mage to its free Primary, and a
     * refill does not undo that, so pick the costed slot again. The
     * free Primary may have felled the first swordsman, so a second
     * one stands in reach. */
    int prey2 = Units_Spawn(prey_def, 2, 1, ax + 300 + 120, ay + 32);
    ASSERT(prey2 >= 0);
    Units_DebugSetMana(mage, max);
    ASSERT_EQ_INT(1, Units_OrderSetWeaponSlot(mage, slot));
    int fired = 0;
    for (int i = 0; i < 900 && !fired; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        ASSERT_EQ_INT(1, Units_GetMana(mage, &cur, &max));
        if (cur < max - (float)cost * 0.5f) fired = 1;
    }
    ASSERT(fired);
    ASSERT(cur <= max - (float)cost + 2.0f);
    /* The sidebar gauges: the mage's own reserve after the shot, and
     * the crystal ball at the player's pool fraction. */
    Units_SelectSingle(mage);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    float g_hp = 0.0f, g_mana = 0.0f, g_pool = 0.0f;
    HUD_GetGaugeFractions(&g_hp, &g_mana, &g_pool);
    ASSERT(g_mana > 0.0f && g_mana < 1.0f);
    ASSERT(g_mana < cur / max + 0.02f && g_mana > cur / max - 0.02f);
    {
        int hp = 0, hp_max = 1;
        Units_GetSelectedHealth(&hp, &hp_max);
        float want_hp = hp_max > 0 ? (float)hp / (float)hp_max : 0.0f;
        ASSERT(g_hp < want_hp + 0.02f && g_hp > want_hp - 0.02f);
    }
    {
        int32_t pool = Economy_GetMana(&world->economy, 1);
        int32_t pool_max = Economy_GetMaxMana(&world->economy, 1);
        ASSERT(pool_max > 0);
        float want = (float)pool / (float)pool_max;
        ASSERT(g_pool < want + 0.02f && g_pool > want - 0.02f);
    }
    Units_SelectSingle(-1);
    /* The player's pool never paid; regen alone moved it up. */
    ASSERT(Economy_GetMana(&world->economy, 1) >= pool_before);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Issue #234. A caster short of mana for the slot it has selected drops
 * to the next slot down that it can pay for and fires that one. The
 * original walks the same way down from the current slot and commits
 * the switch to the unit (legacy:245905-245913, legacy:233957-233975),
 * so the magic button row follows on its own (legacy:151820-151900).
 * The Acolyte is the plainest of the shipped casters: three spells at
 * 250, 600 and 750 mana out of a reserve of 1000. */
TEST(caster_short_of_mana_drops_to_a_spell_it_can_pay_for) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));

    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT(n > 0);
    int32_t ax = units[0].world_x, ay = units[0].world_y;

    int pri_def = Units_FindDefByName("ARAPRIES");
    int prey_def = Units_FindDefByName("ARASWORD");
    ASSERT(pri_def >= 0 && prey_def >= 0);
    const UnitDef *pd = Units_GetDef(pri_def);
    ASSERT_NOT_NULL(pd);
    ASSERT_EQ_INT(3, pd->num_weapons);
    ASSERT(pd->cap_flags & UNIT_CAP_W_SWITCH);
    int c0 = (int)pd->weapons[0].mana_per_shot;
    int c1 = (int)pd->weapons[1].mana_per_shot;
    int c2 = (int)pd->weapons[2].mana_per_shot;
    ASSERT(c0 > 0 && c0 < c1 && c1 < c2);
    ASSERT(pd->max_mana >= c2);

    int priest = Units_Spawn(pri_def, 1, 0, ax + 300, ay);
    ASSERT(priest >= 0);
    fill_mana(priest);
    ASSERT_EQ_INT(1, Units_OrderSetWeaponSlot(priest, 2));
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    /* The first tick fills the reserve, which covers every spell. */
    timer.accumulator = timer.sim_dt;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(2, (int)Units_GetActive(&n)[priest].weapon_slot);

    /* Enough for the second spell and not the third: one step down. */
    Units_DebugSetMana(priest, (float)c1);
    timer.accumulator = timer.sim_dt;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(1, (int)Units_GetActive(&n)[priest].weapon_slot);

    /* The button row shows the slot that is really armed, the dearer
     * one greyed out. */
    Units_SelectSingle(priest);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(1, Units_GetSelectedWeaponSlot());
    ASSERT_EQ_INT(2, HUD_WeaponButtonState(0));
    ASSERT_EQ_INT(1, HUD_WeaponButtonState(1));
    ASSERT_EQ_INT(0, HUD_WeaponButtonState(2));
    Units_SelectSingle(-1);

    /* Enough for the cheapest only: the walk passes the middle spell
     * as well and stops at the Primary. */
    ASSERT_EQ_INT(1, Units_OrderSetWeaponSlot(priest, 2));
    Units_DebugSetMana(priest, (float)c0);
    timer.accumulator = timer.sim_dt;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(0, (int)Units_GetActive(&n)[priest].weapon_slot);

    /* What was reported: with the dearest spell selected and only
     * enough mana for the cheapest, the Acolyte stood there. It throws
     * the spell it can pay for instead, once the walk down's switch
     * reload has run out. The reserve paying c0 is the cast. */
    int prey = Units_Spawn(prey_def, 2, 1, ax + 500, ay);
    ASSERT(prey >= 0);
    ASSERT_EQ_INT(1, Units_OrderSetWeaponSlot(priest, 2));
    ASSERT_EQ_INT(1, Units_OrderAttack(priest, prey));
    Units_DebugSetMana(priest, (float)c0);
    float mana = Units_GetActive(&n)[priest].mana;
    int wait = 0, cast = -1;
    for (int i = 0; i < 900 && cast < 0; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        units = Units_GetActive(&n);
        if (i == 0) wait = units[priest].weapon_state[0].cooldown_ticks;
        if (units[priest].mana < mana - (float)c0 / 2.0f) cast = i;
        mana = units[priest].mana;
    }
    printf("(cast %d ticks after the order, %d of reload left) ", cast, wait);
    ASSERT(wait > 0);
    ASSERT(cast >= wait);
    ASSERT_EQ_INT(0, (int)Units_GetActive(&n)[priest].weapon_slot);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Probes for two reports: a war galley in the water never attacks a
 * unit on the shore (#35), and Elsin will not attack a Veruna Enclave,
 * a 5x14 structure (#42). Both print where they stall. */
static void probe_attack_state(const char *tag, int h, int target) {
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    fprintf(stderr, "%s: attacker anim=%d cmd=%d target=%d pos=%d,%d hp=%d "
            "path_len=%d idx=%d failed=%d pending=%d stall=%d blocked=%d "
            "speed=%.2f replan_cd=%d goal=%d,%d next=%d,%d cd=%d "
            "target_hp=%d target_pos=%d,%d heading=%.2f sub=%.2f,%.2f side=%d\n",
            tag, u[h].anim_state, u[h].cmd_kind, u[h].target, u[h].world_x,
            u[h].world_y, u[h].health, u[h].path_len, u[h].path_index,
            u[h].path_failed, u[h].path_pending, u[h].wp_stall,
            u[h].blocked_ticks, u[h].cur_speed_ppt, u[h].path_replan_cd,
            u[h].path_goal_x, u[h].path_goal_y,
            (u[h].path_index < u[h].path_len) ? u[h].path_x[u[h].path_index] : -1,
            (u[h].path_index < u[h].path_len) ? u[h].path_y[u[h].path_index] : -1,
            u[h].weapon_state[0].cooldown_ticks,
            (target >= 0 && target < n) ? u[target].health : -1,
            (target >= 0 && target < n) ? u[target].world_x : 0,
            (target >= 0 && target < n) ? u[target].world_y : 0,
            u[h].heading, u[h].subpixel_x, u[h].subpixel_y, (int)u[h].route_flags);
    if (tag[0] == '+') return;
    for (int j = 0; j < n; j++) {
        if (j == h || u[j].alive != UNIT_ALIVE_ACTIVE) continue;
        int64_t dx = u[j].world_x - u[h].world_x, dy = u[j].world_y - u[h].world_y;
        if (dx * dx + dy * dy > 500 * 500) continue;
        const UnitDef *d = Units_GetDef(u[j].def_idx);
        fprintf(stderr, "   near: %d %s P%d at %d,%d hp=%d uc=%d\n", j,
                d ? d->unitname : "?", u[j].player_id, u[j].world_x,
                u[j].world_y, u[j].health, u[j].under_construction);
    }
}

TEST(monarch_attacks_large_structure) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));
    world->cfg.line_of_sight = 1;

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int king = 0;
    int32_t ax = units[0].world_x, ay = units[0].world_y;
    int keep_def = Units_FindDefByName("VERKEEP");
    ASSERT(keep_def >= 0);
    /* Site the enclave a little east of the king on clear ground. */
    int32_t kx = -1, ky = -1;
    /* Well outside the king's sight, so the order targets a structure
     * the player knows about but cannot see right now. */
    for (int32_t d = 900; d <= 1800 && kx < 0; d += 64) {
        static const int dirs[4][2] = {{1,0},{0,1},{-1,0},{0,-1}};
        for (int k = 0; k < 4 && kx < 0; k++) {
            int32_t x = ax + dirs[k][0] * d, y = ay + dirs[k][1] * d;
            if (Units_IsBuildSiteClear(keep_def, x, y)) { kx = x; ky = y; }
        }
    }
    ASSERT(kx >= 0);
    int keep = Units_Spawn(keep_def, 2, 1, kx, ky);
    ASSERT(keep >= 0);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    Units_SelectSingle(king);
    Units_CommandAttackUnit(king, keep);
    Units_SelectSingle(-1);
    units = Units_GetActive(&unit_count);
    int hp0 = units[keep].health;
    int hurt = 0;
    for (int i = 0; i < 3000 && !hurt; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        units = Units_GetActive(&unit_count);
        hurt = units[keep].health < hp0;
        if (i % 600 == 599) probe_attack_state("king", king, keep);
        if (i >= 1200 && i < 1230 && i % 3 == 0) probe_attack_state("+king", king, keep);
    }
    if (!hurt) probe_attack_state("king final", king, keep);
    ASSERT(hurt);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Clicking an enemy shows it in the sidebar: portrait, name and how
 * much health is left, and no orders (#49). */
/* The first clear site for a def on rings around a point. */
static int inspect_find_site(int def_idx, int32_t cx, int32_t cy,
                             int32_t *ox, int32_t *oy) {
    static const int dirs[8][2] = {{1,0},{0,1},{-1,0},{0,-1},
                                   {1,1},{-1,1},{1,-1},{-1,-1}};
    for (int32_t d = 192; d <= 896; d += 32) {
        for (int k = 0; k < 8; k++) {
            int32_t x = cx + dirs[k][0] * d, y = cy + dirs[k][1] * d;
            if (Units_IsBuildSiteClear(def_idx, x, y)) {
                *ox = x; *oy = y; return 1;
            }
        }
    }
    return 0;
}

/* The doors run the original's button states: rest 2, the enter clip
 * 5, the hover clip 6 held on its last frame while the cursor stays,
 * the leave clip 7, then rest (legacy:148022-148076). */
/* A shipped binary has no compiled-in game folder: the menu doors, the
 * credits reel and the loading arch take their clips from the folder
 * resolved at run time, and hold up without one. */
TEST(main_menu_credits_door_holds_up_without_its_clips) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    /* No Movies folder here, so no door opens a clip, and the Credits
     * snort is drawn by its clip and by nothing else. */
    Paths_SetGameDir(Paths_PrefDir());
    if (MainMenu_Init(&platform) != 0) {
        SKIP_MARK("no menu assets");
        Paths_SetGameDir(NULL);
        UI_Shutdown(); teardown_platform(&platform); VFS_Shutdown();
        return;
    }
    ASSERT_EQ_INT(-1, MainMenu_DebugCharacterState(MENU_CREDITS_DOOR));
    const float dt = 1.0f / 60.0f;
    MainMenu_DebugForceHover(MENU_CREDITS_DOOR);
    for (int i = 0; i < 40; i++)
        ASSERT_EQ_INT(GAMESTATE_MENU, MainMenu_Tick(&platform, dt));
    MainMenu_DebugForceHover(-2);
    MainMenu_Shutdown();
    /* Nor does the credits screen, nor the arch's. */
    ASSERT(Credits_Init(&platform) != 0);
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    ASSERT_EQ_INT(0, Loading_DebugClip(NULL, NULL));
    Loading_Shutdown();

    /* The resolved folder has them. */
    Paths_SetGameDir(NULL);
    if (Credits_Init(&platform) == 0) {
        ASSERT_EQ_INT(GAMESTATE_CREDITS, Credits_Tick(&platform, 1.0f / 60.0f));
        ASSERT_EQ_INT(GAMESTATE_MENU, Credits_ReturnState());
        Credits_Shutdown();
    } else {
        SKIP_MARK("no Credits.bik");
    }
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int frame = -1, count = 0;
    if (Loading_DebugClip(&frame, &count)) {
        ASSERT_EQ_INT(0, frame);
        ASSERT(count > 1);
    } else {
        SKIP_MARK("no Loadscreen.bik");
    }
    Loading_Shutdown();

    /* A requested clip plays, one frame a tick however long the tick, so
     * a 255 frame reel takes about that many ticks, then moves on to the
     * state it was asked for, and the next opening is the plain reel. */
    Credits_Request("Movies/logo.bik", GAMESTATE_CAMPAIGN);
    if (Credits_Init(&platform) == 0) {
        ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Credits_ReturnState());
        int next = GAMESTATE_CREDITS, ticks = 0;
        while (next == GAMESTATE_CREDITS && ticks++ < 2000)
            next = Credits_Tick(&platform, 1.0f);
        ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, next);
        ASSERT(ticks >= 200);
        Credits_Shutdown();
        if (Credits_Init(&platform) == 0) {
            ASSERT_EQ_INT(GAMESTATE_MENU, Credits_ReturnState());
            Credits_Shutdown();
        }
    } else {
        SKIP_MARK("no logo.bik");
    }

    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Open the menu on the machine door's clips, or clean up and say why
 * not. */
static int open_menu_with_door_clips(TAK_Platform *platform) {
    if (setup_vfs() != 0) { SKIP_MARK("no data dir"); return -1; }
    if (setup_platform(platform) != 0) { VFS_Shutdown(); return -1; }
    if (UI_Init() != 0) {
        SKIP_MARK("no ui");
        teardown_platform(platform); VFS_Shutdown();
        return -1;
    }
    if (MainMenu_Init(platform) != 0) {
        SKIP_MARK("no menu assets");
        UI_Shutdown(); teardown_platform(platform); VFS_Shutdown();
        return -1;
    }
    if (MainMenu_DebugCharacterState(0) < 0) {
        SKIP_MARK("no door clips");
        MainMenu_Shutdown(); UI_Shutdown(); teardown_platform(platform);
        VFS_Shutdown();
        return -1;
    }
    return 0;
}

static void close_menu_with_door_clips(TAK_Platform *platform) {
    MainMenu_DebugForceHover(-2);
    MainMenu_Shutdown();
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* A door walks the original's states: rest on its still, the enter clip
 * at its own 30 fps, the hover clip looping, the leave clip, and back.
 * Its clips are opened when the menu opens and never again. */
TEST(main_menu_doors_follow_original_states) {
    TAK_Platform platform;
    int before = BinkPlayer_OpenCount();
    if (open_menu_with_door_clips(&platform) != 0) return;
    int after_init = BinkPlayer_OpenCount();
    /* Four files a door, four doors. */
    ASSERT(after_init - before <= 16);
    const float dt = 1.0f / 60.0f;
    ASSERT_EQ_INT(2, MainMenu_DebugCharacterState(0));
    /* A door with clips is drawn from a clip in every state. At rest that
     * is clip 4's still, which the original's resting doors match to the
     * pixel. The sheet is a larger render and sat 2 to 3 px off. */
    MainMenu_Tick(&platform, dt);
    ASSERT_EQ_INT(2, MainMenu_DebugCharacterState(0));
    ASSERT_EQ_INT(1, MainMenu_DebugCharacterDrawsClip(0));

    /* The enter clip runs at its own 30 fps under 60 Hz ticks, and a long
     * frame moves it one frame on, never several. */
    MainMenu_DebugForceHover(0);
    MainMenu_Tick(&platform, dt);
    ASSERT_EQ_INT(5, MainMenu_DebugCharacterState(0));
    ASSERT_EQ_INT(0, MainMenu_DebugCharacterFrame(0));
    int last = 0;
    for (int i = 0; i < 40; i++) {
        MainMenu_Tick(&platform, dt);
        int frame = MainMenu_DebugCharacterFrame(0);
        ASSERT(frame == last || frame == last + 1);
        last = frame;
    }
    /* Forty sixtieths: twenty frames of a 30 fps clip. */
    ASSERT_EQ_INT(20, last);
    MainMenu_Tick(&platform, 0.1f);
    ASSERT_EQ_INT(21, MainMenu_DebugCharacterFrame(0));
    ASSERT_EQ_INT(5, MainMenu_DebugCharacterState(0));
    int ticks = 0;
    while (MainMenu_DebugCharacterState(0) == 5 && ticks++ < 900)
        MainMenu_Tick(&platform, dt);
    /* machine5.bik is 41 frames at 30 fps: the hand-over waits for the
     * twenty left, forty ticks. */
    ASSERT(ticks > 30);
    ASSERT_EQ_INT(6, MainMenu_DebugCharacterState(0));
    ASSERT_EQ_INT(1, MainMenu_DebugCharacterDrawsClip(0));

    /* The hover clip loops while the cursor stays: the decoder wraps a
     * clip nobody stops (legacy:35341), and machine6.bik is forty frames
     * of the machine idling, not a still. */
    int top = 0, wrapped = 0;
    for (int i = 0; i < 400; i++) {
        MainMenu_Tick(&platform, dt);
        int frame = MainMenu_DebugCharacterFrame(0);
        if (frame > top) top = frame;
        if (top > 0 && frame == 0) wrapped = 1;
    }
    ASSERT(top > 1);
    ASSERT(wrapped);
    ASSERT_EQ_INT(6, MainMenu_DebugCharacterState(0));

    MainMenu_DebugForceHover(-1);
    MainMenu_Tick(&platform, dt);
    ASSERT_EQ_INT(7, MainMenu_DebugCharacterState(0));
    ticks = 0;
    while (MainMenu_DebugCharacterState(0) == 7 && ticks++ < 900)
        MainMenu_Tick(&platform, dt);
    ASSERT(ticks > 30);
    ASSERT_EQ_INT(2, MainMenu_DebugCharacterState(0));
    ASSERT_EQ_INT(1, MainMenu_DebugCharacterDrawsClip(0));
    /* Still under the cursor after the leave clip: no fresh crossing,
     * so the door rests until the cursor comes back. */
    MainMenu_DebugForceHover(0);
    MainMenu_Tick(&platform, dt);
    ASSERT_EQ_INT(5, MainMenu_DebugCharacterState(0));

    /* A cursor that comes back while the leave clip is still playing
     * opens the door again. The crossing happens in state 7, where it
     * cannot be acted on, so rest has to answer the cursor being there. */
    ticks = 0;
    while (MainMenu_DebugCharacterState(0) != 6 && ticks++ < 900)
        MainMenu_Tick(&platform, dt);
    ASSERT_EQ_INT(6, MainMenu_DebugCharacterState(0));
    MainMenu_DebugForceHover(-1);
    MainMenu_Tick(&platform, dt);
    ASSERT_EQ_INT(7, MainMenu_DebugCharacterState(0));
    MainMenu_DebugForceHover(0);
    MainMenu_Tick(&platform, dt);
    ASSERT_EQ_INT(7, MainMenu_DebugCharacterState(0));   /* it plays out */
    ticks = 0;
    while (MainMenu_DebugCharacterState(0) == 7 && ticks++ < 900)
        MainMenu_Tick(&platform, dt);
    ticks = 0;
    while (MainMenu_DebugCharacterState(0) == 2 && ticks++ < 5)
        MainMenu_Tick(&platform, dt);
    ASSERT_EQ_INT(5, MainMenu_DebugCharacterState(0));

    /* Three more crossings open nothing. */
    for (int crossing = 0; crossing < 3; crossing++) {
        MainMenu_DebugForceHover(0);
        ticks = 0;
        while (MainMenu_DebugCharacterState(0) != 6 && ticks++ < 900)
            MainMenu_Tick(&platform, dt);
        ASSERT_EQ_INT(6, MainMenu_DebugCharacterState(0));
        MainMenu_DebugForceHover(-1);
        ticks = 0;
        while (MainMenu_DebugCharacterState(0) != 2 && ticks++ < 900)
            MainMenu_Tick(&platform, dt);
        ASSERT_EQ_INT(2, MainMenu_DebugCharacterState(0));
    }
    ASSERT_EQ_INT(after_init, BinkPlayer_OpenCount());
    close_menu_with_door_clips(&platform);
}

/* The sweep button sends a builder to clear what the pointer is on.
 * Issue #220: picking the broom and clicking a feature did nothing. */
TEST(the_sweep_button_sends_a_builder_to_clear_a_map_feature) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg,
                                     "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    GameWorld *w = World_Get();
    ASSERT_NOT_NULL(w);
    w->economy.players[0].regen_per_sec = 0.0f;
    w->economy.players[0].max_mana = 1000000;
    w->economy.players[0].mana = 0.0f;

    int bdef = Units_FindDefByName("ARABUILD");
    ASSERT(bdef >= 0);
    const UnitDef *bd = Units_GetDef(bdef);
    ASSERT((bd->cap_flags & UNIT_CAP_RECLAIM) != 0);

    /* A small reclaimable thing with mana in it, on flat ground, with
     * somewhere for the builder to stand beside it. */
    int feat = -1;
    int32_t fx = 0, fy = 0, stand_x = 0, stand_y = 0;
    for (int i = 0; i < w->feature_count && feat < 0; i++) {
        const FeatureDef *fd = Features_GetByIndex(w->features[i].global_idx);
        if (!fd || !fd->reclaimable || fd->energy <= 0.0f) continue;
        if (fd->footprint_x != 1 || fd->footprint_z != 1) continue;
        int32_t cx, cy;
        if (Features_InstanceCentre(w, i, &cx, &cy) != 0) continue;
        int ok = 1;
        for (int d = 0; d < 4 && ok; d++) {
            static const int off[4][2] = { {96,0}, {-96,0}, {0,96}, {0,-96} };
            if (!Terrain_IsWalkable(w, cx + off[d][0], cy + off[d][1], 40))
                ok = 0;
        }
        if (!ok) continue;
        feat = i; fx = cx; fy = cy; stand_x = cx + 96; stand_y = cy;
    }
    if (feat < 0) {
        InGame_Shutdown(); Loading_Shutdown(); World_End(&platform);
        UI_Shutdown(); teardown_platform(&platform); VFS_Shutdown();
        SKIP("no clear reclaimable feature on the map");
    }
    const FeatureDef *fd = Features_GetByIndex(w->features[feat].global_idx);
    int bh = Units_Spawn(bdef, 1, 0, stand_x, stand_y);
    ASSERT(bh >= 0);
    Units_SelectSingle(bh);

    /* The pointer is read flat off the screen, so the thing is
     * pointed at where it is drawn. */
    int32_t sy = fy - (int32_t)((float)Terrain_SampleHeight(w, fx, fy)
                                * Units_GetTanTilt());
    ASSERT_EQ_INT(HUD_CMD_CLEAR, InGame_CommandCursorAt(HUD_CMD_CLEAR, fx, sy));

    /* The broom is armed the way a player arms it, off the sidebar. */
    Timer timer;
    Timer_Init(&timer);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    SDL_Rect btn;
    /* Patrol arms off the same sidebar first (issue #34), then is dropped. */
    ASSERT_EQ_INT(1, HUD_GetActionButtonRect(HUD_CMD_PATROL, &btn));
    int px2 = btn.x + btn.w / 2, py2 = btn.y + btn.h / 2;
    ASSERT_EQ_INT(1, HUD_HitTest(px2, py2, &platform));
    ASSERT_EQ_INT(1, HUD_HandleSidebarClick(px2, py2, &platform));
    ASSERT_EQ_INT(HUD_CMD_PATROL, HUD_GetCommandMode());
    HUD_ClearCommandMode();
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    ASSERT_EQ_INT(1, HUD_GetActionButtonRect(HUD_CMD_CLEAR, &btn));
    int bx2 = btn.x + btn.w / 2, by2 = btn.y + btn.h / 2;
    ASSERT_EQ_INT(1, HUD_HitTest(bx2, by2, &platform));
    ASSERT_EQ_INT(1, HUD_HandleSidebarClick(bx2, by2, &platform));
    printf("(armed %d) ", HUD_GetCommandMode());
    ASSERT_EQ_INT(HUD_CMD_CLEAR, HUD_GetCommandMode());
    InGame_WorldClick(fx, sy, 0);
    TAK_CmdQueue_Run();
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    printf("(%s cmd=%d) ", fd->name, (int)units[bh].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_RECLAIM, (int)units[bh].cmd_kind);

    /* And it goes and clears it, and the mana comes back. The shipped
     * Death01 flashes once from the tick it is gone (D-044). */
    int gone = 0;
    ASSERT_EQ_INT(0, count_effects("Death01"));
    for (int tk = 0; tk < 20000 && !gone; tk++) {
        Units_TickEngines();
        int32_t nx, ny;
        gone = (feat >= w->feature_count) ||
               Features_InstanceCentre(w, feat, &nx, &ny) != 0 ||
               nx != fx || ny != fy;
        ASSERT_EQ_INT(gone ? 1 : 0, count_effects("Death01"));
    }
    int32_t back = Economy_GetMana(&w->economy, 1);
    printf("(cleared=%d mana=%d of %d) ", gone, back, (int)fd->energy);
    ASSERT(gone);
    ASSERT(back > 0);

    /* On the feature's spot and ground, played once through. */
    int effect = -1, first_frame = -1, effect_count = 0;
    const ProjectileEffect *effects = Units_GetProjectileEffects(&effect_count);
    for (int i = 0; i < effect_count; i++) {
        const char *seq = NULL;
        int frame = -1;
        if (!Units_GetEffectInfo(i, NULL, &seq, &frame) ||
            strcmp(seq, "Death01") != 0) continue;
        effect = i;
        first_frame = frame;
        ASSERT_EQ_INT(fx, effects[i].world_x);
        ASSERT_EQ_INT(fy, effects[i].world_y);
        ASSERT_EQ_INT(Terrain_SampleHeight(w, fx, fy), effects[i].height);
        ASSERT_EQ_INT(0, effects[i].loops);
    }
    ASSERT(effect >= 0);
    for (int t = 0; t < 8; t++) Units_TickEngines();
    int next_frame = -1;
    ASSERT(Units_GetEffectInfo(effect, NULL, NULL, &next_frame));
    ASSERT(next_frame > first_frame);
    for (int t = 0; t < 120; t++) Units_TickEngines();
    ASSERT_EQ_INT(0, count_effects("Death01"));

    /* The same sweep, on a building. The original resolves a sweep on
     * the map cell and never on a live unit, so this is the deviation
     * recorded as D-015: the broom clears a building you own the way it
     * clears a tree, and the mana comes back. */
    Units_DebugRemove(bh);
    w->economy.players[0].mana = 0.0f;
    /* Something of ours to sweep: the cheapest structure this builder
     * puts up, so the work is short and the payback easy to read. */
    int menu[64];
    int n = Units_GetBuildables(bdef, menu, 64);
    ASSERT(n > 0);
    int sdef = -1;
    for (int m = 0; m < n; m++) {
        const UnitDef *sd = Units_GetDef(menu[m]);
        if (!sd || sd->max_velocity > 0.0f) continue;
        if (sd->build_cost <= 0 || sd->yardmap_sacred) continue;
        if (sd->max_mana > 0 || sd->mogrium_storage > 0) continue;
        if (sdef < 0 || sd->build_cost < Units_GetDef(sdef)->build_cost)
            sdef = menu[m];
    }
    if (sdef < 0) {
        InGame_Shutdown(); Loading_Shutdown(); World_End(&platform);
        UI_Shutdown(); teardown_platform(&platform); VFS_Shutdown();
        SKIP("no plain structure in the builder menu");
    }
    const UnitDef *sd = Units_GetDef(sdef);

    /* Open ground with room for the building and somewhere beside it
     * for the builder to stand. */
    int have = 0;
    for (int y = 256; y < w->map_pixels_h - 256 && !have; y += 128) {
        for (int x = 256; x < w->map_pixels_w - 384; x += 128) {
            if (!Terrain_IsWalkable(w, x, y, 255)) continue;
            if (!Units_IsBuildSiteClear(sdef, x + 192, y)) continue;
            stand_x = x; stand_y = y; have = 1; break;
        }
    }
    if (!have) {
        InGame_Shutdown(); Loading_Shutdown(); World_End(&platform);
        UI_Shutdown(); teardown_platform(&platform); VFS_Shutdown();
        SKIP("no clear build site on the map");
    }
    bh = Units_Spawn(bdef, 1, 0, stand_x, stand_y);
    ASSERT(bh >= 0);
    int32_t tx = stand_x + 192, ty = stand_y;
    Units_SnapBuildSite(sdef, &tx, &ty);
    int th = Units_Spawn(sdef, 1, 0, tx, ty);
    ASSERT(th >= 0);

    /* Nobody else gets a say in how this ends. */
    int uc = 0;
    units = Units_GetActive(&uc);
    for (int i = 0; i < uc; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id != 1)
            Units_DebugSetAggro(i, UNIT_AGGRO_PASSIVE);
    }

    /* The broom is armed the way a player arms it, off the sidebar. */
    Units_SelectSingle(bh);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(1, HUD_GetActionButtonRect(HUD_CMD_CLEAR, &btn));
    bx2 = btn.x + btn.w / 2;
    by2 = btn.y + btn.h / 2;
    ASSERT_EQ_INT(1, HUD_HitTest(bx2, by2, &platform));
    ASSERT_EQ_INT(1, HUD_HandleSidebarClick(bx2, by2, &platform));
    ASSERT_EQ_INT(HUD_CMD_CLEAR, HUD_GetCommandMode());

    /* The building is pointed at where it is drawn. */
    units = Units_GetActive(&uc);
    int32_t cx = units[th].world_x;
    int32_t cy = units[th].world_y
               - (int32_t)((float)Terrain_SampleHeight(w, units[th].world_x,
                                                       units[th].world_y)
                           * Units_GetTanTilt());
    ASSERT_EQ_INT(th, Units_PickAt(cx, cy, 48));
    ASSERT_EQ_INT(HUD_CMD_CLEAR, InGame_CommandCursorAt(HUD_CMD_CLEAR, cx, cy));
    InGame_WorldClick(cx, cy, 0);
    TAK_CmdQueue_Run();
    units = Units_GetActive(&uc);
    printf("(%s cmd=%d target=%d) ", sd->unitname,
           (int)units[bh].cmd_kind, (int)units[bh].target);
    ASSERT_EQ_INT(UNIT_CMD_RECLAIM, (int)units[bh].cmd_kind);
    ASSERT_EQ_INT(th, (int)units[bh].target);

    /* And it goes and clears it, and the mana comes back. */
    gone = 0;
    for (int tk = 0; tk < 40000 && !gone; tk++) {
        Units_TickEngines();
        w->economy.players[0].regen_per_sec = 0.0f;
        units = Units_GetActive(&uc);
        gone = units[th].alive != UNIT_ALIVE_ACTIVE;
    }
    back = Economy_GetMana(&w->economy, 1);
    printf("(cleared=%d mana=%d of %d) ", gone, back, sd->build_cost);
    ASSERT(gone);
    ASSERT(back > 0);


    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* The browser mounts each clip under its lower cased name and an
 * install spells them in capitals, so the lookup tries the case both
 * ways. An empty file stands in for the clip: only the open is asked. */
TEST(bink_clip_lookup_forgives_the_names_case) {
#ifndef TAK_HAVE_FFMPEG
    SKIP("no decoder");
#endif
    char root[600], sub[700], file[800];
    snprintf(root, sizeof root, "%sclipcase", Paths_PrefDir());
    snprintf(sub, sizeof sub, "%s/Movies", root);
    snprintf(file, sizeof file, "%s/logo.bik", sub);
#ifdef _WIN32
    _mkdir(root); _mkdir(sub);
#else
    mkdir(root, 0755); mkdir(sub, 0755);
#endif
    FILE *fp = fopen(file, "wb");
    ASSERT_NOT_NULL(fp);
    fclose(fp);
    Paths_SetGameDir(root);
    ASSERT_EQ_INT(1, BinkPlayer_ClipExists("Movies/logo.bik"));
    ASSERT_EQ_INT(1, BinkPlayer_ClipExists("Movies/LOGO.BIK"));
    ASSERT_EQ_INT(1, BinkPlayer_ClipExists("Movies/Logo.bik"));
    ASSERT_EQ_INT(0, BinkPlayer_ClipExists("Movies/intro.bik"));
    Paths_SetGameDir(NULL);
    remove(file);
#ifdef _WIN32
    _rmdir(sub); _rmdir(root);
#else
    rmdir(sub); rmdir(root);
#endif
}

/* A request names the clip and where to go after it, and is spent by
 * the entry that plays it: the Credits door keeps playing the credits. */
/* A reel's soundtrack goes to the mixer with the picture. Every reel
 * under Movies carries one and the door clips under Gui carry none.
 * The sound is read ahead of the picture, so there is a lead in hand
 * before the first frame shows, and it is taken as the reel plays. */
TEST(a_reel_plays_its_soundtrack) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    ASSERT_EQ_INT(0, TAK_Sound_Init());

    BinkPlayer *reel = BinkPlayer_OpenClip("Movies/takmission01_mt.bik");
    if (!reel) {
        SKIP_MARK("no mission clips");
        TAK_Sound_Shutdown(); UI_Shutdown(); teardown_platform(&platform); VFS_Shutdown();
        return;
    }
    ASSERT_EQ_INT(1, BinkPlayer_HasAudio(reel));
    int lead = BinkPlayer_AudioQueued(reel);
    printf("(%d frames of sound in hand at the first picture) ", lead);
    ASSERT(lead > 4000);
    /* Over half a second of the reel, and the mixer has taken some of
     * the sound and the picture has moved on. The reel is stepped by
     * count as well as by the clock, so a machine busy with other tests
     * still steps it far enough. */
    Uint32 t0 = SDL_GetTicks();
    for (int steps = 0; steps < 36 || SDL_GetTicks() - t0 < 600; steps++) {
        BinkPlayer_Advance(reel, 1.0 / 60.0);
        SDL_Delay(16);
    }
    ASSERT(BinkPlayer_CurrentFrame(reel) > 4);
    int64_t played = BinkPlayer_AudioPlayed(reel);
    printf("(%lld played) ", (long long)played);
    ASSERT(played > 4000);
    /* And it is kept ahead of the picture as it goes. */
    ASSERT(BinkPlayer_AudioQueued(reel) > 2000);
    /* A rewind starts the sound over with the picture. */
    BinkPlayer_Rewind(reel);
    ASSERT_EQ_INT(0, BinkPlayer_CurrentFrame(reel));
    ASSERT(BinkPlayer_AudioQueued(reel) > 0);
    BinkPlayer_Close(reel);

    /* A door clip has no soundtrack and says so. */
    BinkPlayer *door = BinkPlayer_OpenClip("Movies/Gui/knight4.bik");
    ASSERT_NOT_NULL(door);
    if (door) {
        ASSERT_EQ_INT(0, BinkPlayer_HasAudio(door));
        ASSERT_EQ_INT(0, BinkPlayer_AudioQueued(door));
        BinkPlayer_Close(door);
    }

    /* A rewind decodes the first frame again after the decoder has been
     * flushed, and the pixels are the ones the open produced. */
    BinkPlayer *bp = BinkPlayer_OpenClip("Movies/Gui/machine5.bik");
    ASSERT_NOT_NULL(bp);
    if (bp) {
        int w = BinkPlayer_GetWidth(bp), h = BinkPlayer_GetHeight(bp);
        ASSERT(w > 0 && h > 0);
        size_t bytes = (size_t)w * h * 4;
        uint32_t *first = (uint32_t *)malloc(bytes);
        ASSERT_NOT_NULL(first);
        memcpy(first, BinkPlayer_GetPixels(bp), bytes);
        for (int i = 0; i < 30; i++) ASSERT_EQ_INT(1, BinkPlayer_NextFrame(bp));
        ASSERT(memcmp(first, BinkPlayer_GetPixels(bp), bytes) != 0);
        BinkPlayer_Rewind(bp);
        ASSERT_EQ_INT(0, BinkPlayer_CurrentFrame(bp));
        ASSERT_EQ_INT(0, memcmp(first, BinkPlayer_GetPixels(bp), bytes));
        free(first);
        BinkPlayer_Close(bp);
    }

    /* With the sound turned off a reel plays without one, as before. */
    TAK_Sound_SetEnabled(0);
    reel = BinkPlayer_OpenClip("Movies/takmission01_mt.bik");
    ASSERT_NOT_NULL(reel);
    ASSERT_EQ_INT(0, BinkPlayer_HasAudio(reel));
    ASSERT_EQ_INT(1, BinkPlayer_NextFrame(reel));
    BinkPlayer_Close(reel);
    TAK_Sound_SetEnabled(1);

    TAK_Sound_Shutdown();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}


/* Find a clear site near (ax, ay) for a def. Returns 0 when nothing
 * within a few hundred pixels will take it. */
static int batch2_find_site(int def_idx, int32_t ax, int32_t ay,
                            int32_t *out_x, int32_t *out_y) {
    static const int dirs[8][2] = {
        { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
        { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 }
    };
    for (int32_t d = 96; d <= 640; d += 32) {
        for (int k = 0; k < 8; k++) {
            int32_t x = ax + dirs[k][0] * d, y = ay + dirs[k][1] * d;
            if (Units_IsBuildSiteClear(def_idx, x, y)) {
                *out_x = x; *out_y = y; return 1;
            }
        }
    }
    return 0;
}

/* Transports: where a ship unloads from, the pickup and drop effects,
 * and the drag pickup. The owner's report: a ship "positions itself
 * juuust right" before it unloads, load and unload should look like
 * the original, and a drag after picking Load should take every unit
 * in the box. Notes: docs/notes/2026-09-11-transport-load-unload.md. */

static void tr_teardown(TAK_Platform *platform) {
    HUD_ClearCommandMode();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* Two castles with a carrier stranded 160 px east of the first unit and
 * ARASWORD riders at the given offsets from it, everything passive.
 * 0 ready, 1 skip (a def or a slot missing), -1 failure. */
static int tr_castles(TAK_Platform *platform, GameWorld **world,
                      Timer *timer, const char *carrier_name, int n,
                      const int32_t (*off)[2], int *carrier, int *riders,
                      int32_t *cx, int32_t *cy) {
    if (gates_setup_world(platform, world) != 0) return -1;
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (count <= 0) return -1;
    *cx = units[0].world_x + 160;
    *cy = units[0].world_y;
    int cdef = Units_FindDefByName(carrier_name);
    int rdef = Units_FindDefByName("ARASWORD");
    if (cdef < 0 || rdef < 0) return 1;
    *carrier = Units_Spawn(cdef, 1, 0, *cx, *cy);
    if (*carrier < 0) return 1;
    for (int i = 0; i < n; i++) {
        riders[i] = Units_Spawn(rdef, 1, 0, *cx + off[i][0], *cy + off[i][1]);
        if (riders[i] < 0) return 1;
    }
    tr_passive_all();
    if (InGame_Init(platform) != 0) return -1;
    Timer_Init(timer);
    return 0;
}

/* A box round where the given units are drawn, pad px each way. */
static void tr_box(const GameWorld *w, const int *h, int n, int pad,
                   int32_t box[4]) {
    int count = 0;
    const Unit *u = Units_GetActive(&count);
    box[0] = box[1] = INT32_MAX;
    box[2] = box[3] = INT32_MIN;
    for (int i = 0; i < n; i++) {
        int32_t x = u[h[i]].world_x, y = tr_drawn_y(w, &u[h[i]]);
        if (x - pad < box[0]) box[0] = x - pad;
        if (y - pad < box[1]) box[1] = y - pad;
        if (x + pad > box[2]) box[2] = x + pad;
        if (y + pad > box[3]) box[3] = y + pad;
    }
}

/* A live effect of the named art within 2 px of (x, y). */
static int tr_effect_near(const char *file, int32_t x, int32_t y) {
    int n = 0;
    const ProjectileEffect *fx = Units_GetProjectileEffects(&n);
    for (int i = 0; i < n; i++) {
        const char *f = NULL;
        if (!Units_GetEffectInfo(i, &f, NULL, NULL) || strcmp(f, file) != 0)
            continue;
        if (abs(fx[i].world_x - x) <= 2 && abs(fx[i].world_y - y) <= 2)
            return 1;
    }
    return 0;
}

static int tr_athri_world(TAK_Platform *platform, GameWorld **out_world) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "Athri Cay", sizeof(cfg.map_name) - 1);
    if (World_BeginLoad(platform, &cfg, "Athri Cay", "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(platform, 1.0f / 60.0f);
    if (next != GAMESTATE_IN_GAME) return -1;
    *out_world = World_Get();
    return *out_world ? 0 : -1;
}

/* Open water a war galley can float in, 64 px around. */
static int tr_deep(const GameWorld *w, int32_t x, int32_t y) {
    if (x < 96 || y < 96 || x >= w->map_pixels_w - 96 ||
        y >= w->map_pixels_h - 96) return 0;
    for (int oy = -2; oy <= 2; oy++)
        for (int ox = -2; ox <= 2; ox++)
            if (water_depth_at(w, x + ox * 16, y + oy * 16) < 25) return 0;
    return 1;
}

/* Hulls come from the shipped 3DOs (docs/notes/pathing.md, Ship hulls)
 * and nothing else has one. A real fleet sent onto one point of open sea
 * ends with no hull on another (M-012). */
TEST(ship_hulls_come_from_their_models) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, tr_athri_world(&platform, &world));
    static const struct { const char *name; int fore, aft, half; } hulls[] = {
        { "ARAWAR", 75, 75, 25 },   { "VERMAN", 100, 76, 34 },
        { "VERTRE", 70, 75, 79 },   { "VERSCOUT", 51, 62, 41 },
        { "ZONKRAK", 79, 56, 39 },  { "TARCSHIP", 59, 75, 51 },
        { "CREIRON", 73, 73, 15 },  { "ARATRANS", 94, 77, 54 },
    };
    int found = 0;
    for (size_t i = 0; i < sizeof hulls / sizeof hulls[0]; i++) {
        int def = Units_FindDefByName(hulls[i].name);
        if (def < 0) continue;
        found++;
        int fore = 0, aft = 0, half = 0;
        ASSERT_EQ_INT(1, Units_DefHull(def, &fore, &aft, &half));
        ASSERT_EQ_INT(hulls[i].fore, fore);
        ASSERT_EQ_INT(hulls[i].aft, aft);
        ASSERT_EQ_INT(hulls[i].half, half);
    }
    ASSERT(found >= 5);
    static const char *not_ships[] = { "ARAKNIGH", "VERMER", "TARSHIP", "ARAGOD" };
    for (size_t i = 0; i < sizeof not_ships / sizeof not_ships[0]; i++) {
        int def = Units_FindDefByName(not_ships[i]);
        if (def >= 0) ASSERT_EQ_INT(0, Units_DefHull(def, NULL, NULL, NULL));
    }

    /* Open sea 800 px across. */
    int32_t cx = -1, cy = -1;
    for (int32_t y = 448; y < world->map_pixels_h - 448 && cx < 0; y += 64) {
        for (int32_t x = 448; x < world->map_pixels_w - 448; x += 64) {
            int ok = 1;
            for (int32_t oy = -384; oy <= 384 && ok; oy += 64)
                for (int32_t ox = -384; ox <= 384 && ok; ox += 64)
                    if (!tr_deep(world, x + ox, y + oy)) ok = 0;
            if (ok) { cx = x; cy = y; break; }
        }
    }
    if (cx < 0) { SKIP_MARK("no open sea"); goto done; }
    {
        static const char *fleet[6] = { "ARAWAR", "VERMAN", "VERTRE",
                                        "VERSCOUT", "ZONKRAK", "ARAWAR" };
        int h[6];
        for (int i = 0; i < 6; i++) {
            float a = (float)i * 1.0471976f;
            h[i] = Units_Spawn(Units_FindDefByName(fleet[i]), 1, 0,
                               cx + (int32_t)(300.0f * cosf(a)),
                               cy + (int32_t)(300.0f * sinf(a)));
            ASSERT(h[i] >= 0);
            Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
        }
        for (int i = 0; i < 6; i++) Units_OrderMove(h[i], cx, cy);
        for (int t = 0; t < 3600; t++) Units_TickEngines();
        float worst = 0.0f;
        int64_t far2 = 0;
        int count = 0;
        const Unit *units = Units_GetActive(&count);
        for (int i = 0; i < 6; i++) {
            int64_t dx = units[h[i]].world_x - cx, dy = units[h[i]].world_y - cy;
            if (dx * dx + dy * dy > far2) far2 = dx * dx + dy * dy;
            for (int j = i + 1; j < 6; j++) {
                float o = Units_DebugHullOverlap(h[i], h[j]);
                if (o > worst) worst = o;
            }
        }
        printf("(worst overlap %.1f px, farthest %.0f px) ", (double)worst,
               (double)sqrtf((float)far2));
        ASSERT(worst <= 2.0f);
        ASSERT(far2 <= (int64_t)400 * 400);
    }
    /* A Sea Fort floats at its waterline and launches ship after ship
     * from its pad, which lies off its centre. */
    {
        int fort_def = Units_FindDefByName("VERASY");
        if (fort_def < 0) goto done;
        int32_t fx = -1, fy = -1;
        for (int32_t y = 640; y < world->map_pixels_h - 768 && fx < 0; y += 64)
            for (int32_t x = 640; x < world->map_pixels_w - 640; x += 64) {
                int32_t sx = x, sy = y;
                Units_SnapBuildSiteFacing(fort_def, 0, &sx, &sy);
                if ((int64_t)(sx - cx) * (sx - cx) + (int64_t)(sy - cy) * (sy - cy) <
                        (int64_t)1600 * 1600 ||
                    !Units_IsBuildSiteFreeFacing(fort_def, sx, sy, 0))
                    continue;
                fx = sx; fy = sy;
                break;
            }
        if (fx < 0) { SKIP_MARK("no sea fort site"); goto done; }
        int count = 0;
        Units_GetActive(&count);
        const int first = count;
        int fort = Units_Spawn(fort_def, 1, 0, fx, fy);
        ASSERT(fort >= first);
        const Unit *units = Units_GetActive(&count);
        int ground = Terrain_SampleHeight(world, fx, fy);
        ASSERT(ground < world->water_height - 1);
        ASSERT_EQ_INT(world->water_height - 1,
                      ground + (int)Units_DrawnAlt(world, &units[fort]));
        static const char *queue[4] = { "VERMAN", "VERSCOUT", "VERSCOUT", "VERSCOUT" };
        for (int i = 0; i < 4; i++)
            ASSERT_EQ_INT(0, Units_FactoryAdd(fort, Units_FindDefByName(queue[i]), 1, 0));
        int built = 0, t = 0;
        for (; t < 18000 && built < 4; t++) {
            Units_TickEngines();
            units = Units_GetActive(&count);
            built = 0;
            for (int i = first; i < count; i++)
                if (i != fort && units[i].alive == UNIT_ALIVE_ACTIVE &&
                    !units[i].under_construction)
                    built++;
        }
        printf("(sea fort launched %d of 4 in %d ticks) ", built, t);
        ASSERT_EQ_INT(4, built);
    }
done:
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

static void sfx_dump_events(const char *why);

/* A galley takes two riders and sets them down. Each rider stays in
 * view through a 15 frame hold after the swirl and only then goes aboard
 * (legacy:14449-14473). Off again one unit at a time: each is held 15
 * frames after its swirl and set down on exactly the chosen point, the
 * next 17 frames or more later (legacy:14554, :14598, :182119-182200).
 * The drop plays the mindspin on the point and the swirl on the ship as
 * the hold starts (legacy:14559-14561), the unit set down steps aside so
 * the next can land (legacy:14602-14629, :13858-13868), and each rider's
 * load and unload sound plays once, at priority 4 (legacy:14461, :14559). */
TEST(unload_sets_riders_down_one_at_a_time) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    Timer timer;
    static const int32_t off[2][2] = { { 48, 0 }, { -48, 0 } };
    int carrier = -1, riders[2] = { -1, -1 };
    int32_t cx = 0, cy = 0;
    int rc = tr_castles(&platform, &world, &timer, "ARAWAR", 2, off,
                        &carrier, riders, &cx, &cy);
    ASSERT(rc >= 0);
    if (rc > 0) { SKIP_MARK("no room"); goto done; }
    {
    GameSound_DebugClear();
    GameSound_DebugRecord(1);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int32_t rx = units[riders[0]].world_x, ry = units[riders[0]].world_y;
    Units_SelectSingle(carrier);
    Units_CommandLoadSelected(riders[0], 0);
    Units_SelectSingle(-1);
    int aboard = -1;
    for (int i = 0; i < 200 && aboard < 0; i++) {
        ASSERT(tr_step(&platform, &timer));
        units = Units_GetActive(&n);
        if (units[riders[0]].alive == UNIT_ALIVE_TRANSPORTED) {
            aboard = i;
            break;
        }
        ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)units[riders[0]].alive);
        ASSERT_EQ_INT(rx, units[riders[0]].world_x);
        ASSERT_EQ_INT(ry, units[riders[0]].world_y);
    }
    ASSERT(aboard >= 29);
    ASSERT(aboard <= 60);
    if (!tr_load(&platform, &timer, carrier, riders[1])) {
        SKIP_MARK("load failed"); goto done;
    }
    units = Units_GetActive(&n);
    int32_t px = 0, py = 0;
    if (!tr_find_drop(units[riders[0]].def_idx, cx, cy, 128, 220, &px, &py)) {
        SKIP_MARK("no drop point"); goto done;
    }
    int sounds0 = Units_DebugTransportSoundCount(1);
    Units_SelectSingle(carrier);
    Units_CommandUnloadSelected(px, py);
    Units_SelectSingle(-1);
    int at[2] = { -1, -1 }, kind[2] = { -1, -1 }, sounds_at[2] = { 0, 0 };
    int32_t ox[2] = { 0, 0 }, oy[2] = { 0, 0 }, mx[2] = { 0, 0 }, my[2] = { 0, 0 };
    int spin = 0, swirl = 0;
    for (int i = 0; i < 900 && (at[0] < 0 || at[1] < 0); i++) {
        ASSERT(tr_step(&platform, &timer));
        units = Units_GetActive(&n);
        if (tr_effect_near("mindspin", px, py)) spin = 1;
        if (tr_effect_near("transportfx", units[carrier].world_x,
                           units[carrier].world_y)) swirl = 1;
        for (int r = 0; r < 2; r++) {
            if (at[r] >= 0 || units[riders[r]].alive != UNIT_ALIVE_ACTIVE)
                continue;
            at[r] = i;
            ox[r] = units[riders[r]].world_x;
            oy[r] = units[riders[r]].world_y;
            kind[r] = (int)units[riders[r]].cmd_kind;
            mx[r] = units[riders[r]].cmd_x;
            my[r] = units[riders[r]].cmd_y;
            sounds_at[r] = Units_DebugTransportSoundCount(1);
        }
    }
    ASSERT(at[0] >= 0 && at[1] >= 0);
    int first = at[0] < at[1] ? at[0] : at[1];
    int second = at[0] < at[1] ? at[1] : at[0];
    ASSERT(first >= 30);
    ASSERT(second - first >= 30);
    for (int r = 0; r < 2; r++) {
        ASSERT(abs(ox[r] - px) <= 1);
        ASSERT(abs(oy[r] - py) <= 1);
    }
    ASSERT(spin);
    ASSERT(swirl);
    /* Each one down steps aside so the next can land, and each one's
     * unload sound has played by the time it is down. */
    int f0 = at[0] < at[1] ? 0 : 1;
    for (int r = 0; r < 2; r++) {
        ASSERT_EQ_INT(UNIT_CMD_MOVE, kind[r]);
        int64_t dx = mx[r] - px, dy = my[r] - py;
        ASSERT(dx * dx + dy * dy >= 32 * 32);
        ASSERT(dx * dx + dy * dy <= 600 * 600);
    }
    ASSERT(sounds_at[f0] >= sounds0 + 1);
    ASSERT_EQ_INT(sounds0 + 2, sounds_at[1 - f0]);
    /* A second play for either rider would have landed by now. */
    for (int i = 0; i < 60; i++) ASSERT(tr_step(&platform, &timer));
    ASSERT_EQ_INT(sounds0 + 2, Units_DebugTransportSoundCount(1));
    int loads = GameSound_DebugCountPrefix("LOAD");
    int unloads = GameSound_DebugCountPrefix("UNLOAD");
    if (loads != 2 || unloads != 2) sfx_dump_events("transport");
    ASSERT_EQ_INT(2, loads);
    ASSERT_EQ_INT(2, unloads);
    for (int i = 0; i < GameSound_DebugCount(); i++) {
        const GameSoundEvent *ev = GameSound_DebugEvent(i);
        if (tak_stricmp(ev->name, "LOAD") != 0 &&
            tak_stricmp(ev->name, "UNLOAD") != 0) continue;
        if (ev->priority != 4) sfx_dump_events("transport priority");
        ASSERT_EQ_INT(4, ev->priority);
    }
    }
done:
    GameSound_DebugRecord(0);
    GameSound_DebugClear();
    tr_teardown(&platform);
}

/* A structure on the point: the retry that lets movers through still
 * fails, so the order ends with the cargo aboard (legacy:14569-14574,
 * :218806-218811). */
TEST(unload_onto_a_building_is_refused) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    Timer timer;
    static const int32_t off[1][2] = { { 48, 0 } };
    int carrier = -1, riders[1] = { -1 };
    int32_t cx = 0, cy = 0;
    int rc = tr_castles(&platform, &world, &timer, "ARAWAR", 1, off,
                        &carrier, riders, &cx, &cy);
    ASSERT(rc >= 0);
    if (rc > 0) { SKIP_MARK("no room"); goto done; }
    {
    int tower_def = Units_FindDefByName("ARAAT");
    ASSERT(tower_def >= 0);
    static const int dir[8][2] = {
        {1,0}, {0,1}, {-1,0}, {0,-1}, {1,1}, {-1,1}, {1,-1}, {-1,-1}
    };
    int32_t tx = 0, ty = 0;
    int found = 0;
    for (int r = 112; r <= 224 && !found; r += 16) {
        for (int k = 0; k < 8 && !found; k++) {
            tx = cx + dir[k][0] * r;
            ty = cy + dir[k][1] * r;
            found = Units_IsBuildSiteClear(tower_def, tx, ty);
        }
    }
    if (!found) { SKIP_MARK("no tower site"); goto done; }
    int tower = Units_Spawn(tower_def, 1, 0, tx, ty);
    ASSERT(tower >= 0);
    tr_passive_all();
    if (!tr_load(&platform, &timer, carrier, riders[0])) {
        SKIP_MARK("load failed"); goto done;
    }
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    ASSERT_EQ_INT(0, (int)units[tower].under_construction);
    Units_SelectSingle(carrier);
    Units_CommandUnloadSelected(units[tower].world_x, units[tower].world_y);
    Units_SelectSingle(-1);
    for (int i = 0; i < 120; i++) ASSERT(tr_step(&platform, &timer));
    units = Units_GetActive(&n);
    ASSERT_EQ_INT(UNIT_ALIVE_TRANSPORTED, (int)units[riders[0]].alive);
    ASSERT_EQ_INT(1, (int)units[carrier].cargo_count);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)units[carrier].cmd_kind);
    }
done:
    tr_teardown(&platform);
}

/* No room is held for queued pickups: every unit that fits on its own
 * is queued, and those that no longer fit once the hold is full give up
 * where they stand (legacy:10519, :14391-14394). */
TEST(drag_load_leaves_riders_that_do_not_fit) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    Timer timer;
    static const int32_t off[6][2] = {
        { 64, -24 }, { 104, -24 }, { 144, -24 },
        { 64,  24 }, { 104,  24 }, { 144,  24 }
    };
    int carrier = -1, riders[6] = { -1, -1, -1, -1, -1, -1 };
    int32_t cx = 0, cy = 0;
    int rc = tr_castles(&platform, &world, &timer, "VERSCOUT", 6, off,
                        &carrier, riders, &cx, &cy);
    ASSERT(rc >= 0);
    if (rc > 0) { SKIP_MARK("no VERSCOUT or no room"); goto done; }
    {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int cap = Units_GetDef(units[carrier].def_idx)->transport_capacity;
    if (cap < 1 || cap > 4) { SKIP_MARK("capacity %d", cap); goto done; }
    int m = cap + 2;
    Units_SelectSingle(carrier);
    HUD_SetCommandMode(HUD_CMD_LOAD);
    int32_t box[4];
    tr_box(world, riders, m, 20, box);
    InGame_WorldDrag(box[0], box[1], box[2], box[3], 0);
    TAK_CmdQueue_Run();
    int16_t q[UNIT_LOAD_QUEUE_CAP_TEST];
    ASSERT_EQ_INT(m, Units_GetLoadQueue(carrier, q, UNIT_LOAD_QUEUE_CAP_TEST));
    for (int i = 0; i < 2400; i++) {
        ASSERT(tr_step(&platform, &timer));
        units = Units_GetActive(&n);
        if (units[carrier].cmd_kind != UNIT_CMD_LOAD) break;
    }
    ASSERT_EQ_INT(cap, (int)units[carrier].cargo_count);
    for (int r = 0; r < m; r++) {
        if (r < cap) {
            ASSERT_EQ_INT(UNIT_ALIVE_TRANSPORTED, (int)units[riders[r]].alive);
        } else {
            ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)units[riders[r]].alive);
            ASSERT_EQ_INT(UNIT_CMD_NONE, (int)units[riders[r]].cmd_kind);
            ASSERT_EQ_INT(-1, (int)units[riders[r]].carried_by);
        }
    }
    ASSERT_EQ_INT(0, Units_GetLoadQueue(carrier, q, UNIT_LOAD_QUEUE_CAP_TEST));
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)units[carrier].cmd_kind);
    }
done:
    tr_teardown(&platform);
}

/* Shift appends to the pickup list without repeating a unit already on
 * it and keeps Load armed. A plain drag replaces the list
 * (legacy:181670-181671, :181726-181735, :243768-243771). */
TEST(shift_drag_in_load_mode_appends_and_keeps_the_mode) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    Timer timer;
    static const int32_t off[3][2] = { { 64, 0 }, { 104, 0 }, { 144, 0 } };
    int carrier = -1, riders[3] = { -1, -1, -1 };
    int32_t cx = 0, cy = 0;
    int rc = tr_castles(&platform, &world, &timer, "ARAWAR", 3, off,
                        &carrier, riders, &cx, &cy);
    ASSERT(rc >= 0);
    if (rc > 0) { SKIP_MARK("no room"); goto done; }
    {
    int16_t q[UNIT_LOAD_QUEUE_CAP_TEST];
    int32_t box[4];
    Units_SelectSingle(carrier);
    HUD_SetCommandMode(HUD_CMD_LOAD);
    tr_box(world, &riders[0], 1, 12, box);
    InGame_WorldDrag(box[0], box[1], box[2], box[3], 0);
    TAK_CmdQueue_Run();
    ASSERT_EQ_INT(1, Units_GetLoadQueue(carrier, q, UNIT_LOAD_QUEUE_CAP_TEST));
    ASSERT_EQ_INT(riders[0], q[0]);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());

    HUD_SetCommandMode(HUD_CMD_LOAD);
    tr_box(world, &riders[0], 2, 12, box);
    InGame_WorldDrag(box[0], box[1], box[2], box[3], 1);
    TAK_CmdQueue_Run();
    ASSERT_EQ_INT(2, Units_GetLoadQueue(carrier, q, UNIT_LOAD_QUEUE_CAP_TEST));
    ASSERT_EQ_INT(riders[0], q[0]);
    ASSERT_EQ_INT(riders[1], q[1]);
    ASSERT_EQ_INT(HUD_CMD_LOAD, HUD_GetCommandMode());

    tr_box(world, &riders[2], 1, 12, box);
    InGame_WorldDrag(box[0], box[1], box[2], box[3], 0);
    TAK_CmdQueue_Run();
    ASSERT_EQ_INT(1, Units_GetLoadQueue(carrier, q, UNIT_LOAD_QUEUE_CAP_TEST));
    ASSERT_EQ_INT(riders[2], q[0]);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    }
done:
    tr_teardown(&platform);
}

/* Load armed without exactly one transport selected: the drag is an
 * ordinary box select (legacy:186096-186128, :243594-243615). */
TEST(drag_in_load_mode_without_a_single_transport_box_selects) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    Timer timer;
    static const int32_t off[3][2] = { { 64, 0 }, { 104, 0 }, { 144, 0 } };
    int carrier = -1, riders[3] = { -1, -1, -1 };
    int32_t cx = 0, cy = 0;
    int rc = tr_castles(&platform, &world, &timer, "ARAWAR", 3, off,
                        &carrier, riders, &cx, &cy);
    ASSERT(rc >= 0);
    if (rc > 0) { SKIP_MARK("no room"); goto done; }
    {
    int second = Units_Spawn(Units_FindDefByName("ARAWAR"), 1, 0, cx, cy + 128);
    ASSERT(second >= 0);
    Units_SelectSingle(carrier);
    Units_SelectAdd(second);
    HUD_SetCommandMode(HUD_CMD_LOAD);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    /* A box select tests where units stand and the pickup where they are
     * drawn, so this box takes in both. */
    int32_t box[4];
    tr_box(world, riders, 3, 20, box);
    for (int r = 0; r < 3; r++) {
        int32_t y = units[riders[r]].world_y;
        if (y - 20 < box[1]) box[1] = y - 20;
        if (y + 20 > box[3]) box[3] = y + 20;
    }
    InGame_WorldDrag(box[0], box[1], box[2], box[3], 0);
    TAK_CmdQueue_Run();
    int nsel = 0;
    const int *sel = Units_GetSelection(&nsel);
    ASSERT_EQ_INT(3, nsel);
    units = Units_GetActive(&n);
    for (int r = 0; r < 3; r++) {
        int in = 0;
        for (int s = 0; s < nsel; s++) if (sel[s] == riders[r]) in = 1;
        ASSERT(in);
        ASSERT(units[riders[r]].cmd_kind != UNIT_CMD_BOARD);
    }
    int16_t q[UNIT_LOAD_QUEUE_CAP_TEST];
    ASSERT_EQ_INT(0, Units_GetLoadQueue(carrier, q, UNIT_LOAD_QUEUE_CAP_TEST));
    ASSERT_EQ_INT(0, Units_GetLoadQueue(second, q, UNIT_LOAD_QUEUE_CAP_TEST));
    }
done:
    tr_teardown(&platform);
}

/* A click with Shift queues behind the pickups already listed, and in
 * Load mode keeps the mode (legacy:238520, :243644-243646). */
TEST(click_load_with_shift_queues_behind_the_current_pickup) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    Timer timer;
    static const int32_t off[3][2] = { { 64, 0 }, { 104, 0 }, { 144, 0 } };
    int carrier = -1, riders[3] = { -1, -1, -1 };
    int32_t cx = 0, cy = 0;
    int rc = tr_castles(&platform, &world, &timer, "ARAWAR", 3, off,
                        &carrier, riders, &cx, &cy);
    ASSERT(rc >= 0);
    if (rc > 0) { SKIP_MARK("no room"); goto done; }
    {
    int16_t q[UNIT_LOAD_QUEUE_CAP_TEST];
    Units_SelectSingle(carrier);
    Units_CommandLoadSelected(riders[0], 0);
    Units_CommandLoadSelected(riders[1], 1);
    ASSERT_EQ_INT(2, Units_GetLoadQueue(carrier, q, UNIT_LOAD_QUEUE_CAP_TEST));
    ASSERT_EQ_INT(riders[0], q[0]);
    ASSERT_EQ_INT(riders[1], q[1]);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    HUD_SetCommandMode(HUD_CMD_LOAD);
    InGame_WorldClick(units[riders[2]].world_x,
                      tr_drawn_y(world, &units[riders[2]]), 1);
    TAK_CmdQueue_Run();
    ASSERT_EQ_INT(3, Units_GetLoadQueue(carrier, q, UNIT_LOAD_QUEUE_CAP_TEST));
    ASSERT_EQ_INT(riders[2], q[2]);
    ASSERT_EQ_INT(HUD_CMD_LOAD, HUD_GetCommandMode());
    HUD_ClearCommandMode();
    for (int i = 0; i < 900 && units[carrier].cargo_count < 3; i++) {
        ASSERT(tr_step(&platform, &timer));
        units = Units_GetActive(&n);
    }
    for (int r = 0; r < 3; r++)
        ASSERT_EQ_INT(UNIT_ALIVE_TRANSPORTED, (int)units[riders[r]].alive);
    }
done:
    tr_teardown(&platform);
}

/* Radar blip size, from the first blip shape the corner radar uses. */
#define MINIMAP_TEST_DOT_PX 4

static SDL_Surface *minimap_shoot(TAK_Platform *platform) {
    SDL_Surface *shot = SDL_CreateRGBSurfaceWithFormat(
        0, platform->window_w, platform->window_h, 32, SDL_PIXELFORMAT_RGBA32);
    if (!shot) return NULL;
    if (SDL_RenderReadPixels(platform->renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                             shot->pixels, shot->pitch) != 0) {
        SDL_FreeSurface(shot);
        return NULL;
    }
    return shot;
}

static uint32_t minimap_px(SDL_Surface *s, int x, int y) {
    const uint8_t *row = (const uint8_t *)s->pixels + (size_t)y * s->pitch;
    uint8_t r = 0, g = 0, b = 0, a = 0;
    SDL_GetRGBA(((const uint32_t *)row)[x], s->format, &r, &g, &b, &a);
    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16);
}

/* Every pixel of the dot carries this team colour. */
static int minimap_dot_is(SDL_Surface *s, SDL_Rect d, uint32_t rgba) {
    uint32_t want = rgba & 0x00FFFFFFu;
    for (int y = d.y; y < d.y + d.h; y++)
        for (int x = d.x; x < d.x + d.w; x++)
            if (minimap_px(s, x, y) != want) return 0;
    return 1;
}

/* Some pixel of the dot is bright enough that dimming it shows. */
static int minimap_dot_bright(SDL_Surface *s, SDL_Rect d) {
    for (int y = d.y; y < d.y + d.h; y++)
        for (int x = d.x; x < d.x + d.w; x++) {
            uint32_t p = minimap_px(s, x, y);
            if ((p & 0xFFu) >= 16u || ((p >> 8) & 0xFFu) >= 16u ||
                ((p >> 16) & 0xFFu) >= 16u) return 1;
        }
    return 0;
}

/* Nothing in the dot moved since the baseline shot. */
static int minimap_dot_unchanged(SDL_Surface *s, SDL_Surface *base, SDL_Rect d) {
    for (int y = d.y; y < d.y + d.h; y++)
        for (int x = d.x; x < d.x + d.w; x++)
            if (minimap_px(s, x, y) != minimap_px(base, x, y)) return 0;
    return 1;
}

/* A world spot whose whole dot, plus a two-pixel margin, lands on
 * untouched black in the baseline. That keeps it clear of the view box
 * and of the dots the map's own starting units already draw. */
static int minimap_find_spot(TAK_Platform *platform, const GameWorld *world,
                             SDL_Surface *base, const SDL_Rect *taken,
                             int n_taken, int32_t *out_x, int32_t *out_y) {
    for (int gy = 1; gy < 16; gy++) {
        for (int gx = 1; gx < 16; gx++) {
            int32_t wx = (int32_t)((int64_t)world->map_pixels_w * gx / 16);
            int32_t wy = (int32_t)((int64_t)world->map_pixels_h * gy / 16);
            SDL_Rect dot;
            if (!Minimap_DebugDotRect(platform, wx, wy, &dot)) continue;
            if (dot.w != MINIMAP_TEST_DOT_PX || dot.h != MINIMAP_TEST_DOT_PX)
                continue;
            int ok = 1;
            for (int y = dot.y - 2; y < dot.y + dot.h + 2 && ok; y++) {
                for (int x = dot.x - 2; x < dot.x + dot.w + 2 && ok; x++) {
                    if (x < 0 || y < 0 || x >= base->w || y >= base->h) ok = 0;
                    else if (minimap_px(base, x, y) != 0) ok = 0;
                }
            }
            for (int i = 0; i < n_taken && ok; i++) {
                SDL_Rect a = taken[i];
                a.x -= 4; a.y -= 4; a.w += 8; a.h += 8;
                if (SDL_HasIntersection(&a, &dot)) ok = 0;
            }
            if (!ok) continue;
            *out_x = wx;
            *out_y = wy;
            return 1;
        }
    }
    return 0;
}

/* The setup screen, the room, the end screen and the unit art all use
 * the ten authored colours in frame order. The minimap has to agree. */
TEST(minimap_draws_a_dot_per_visible_unit_in_its_setup_colour) {
    for (int i = 0; i < TAK_PLAYER_COLOR_COUNT; i++) {
        const TakPlayerColor *c = BattleConfig_PlayerColor(i);
        uint32_t want = (uint32_t)c->r | ((uint32_t)c->g << 8) |
                        ((uint32_t)c->b << 16) | (0xFFu << 24);
        uint32_t got = Units_GetTeamColorRGBA(i);
        if (got != want) {
            printf("[%d %s want %08x got %08x] ", i, c->name,
                   (unsigned)want, (unsigned)got);
        }
        ASSERT_EQ_INT(1, got == want);
    }
}

/* Most of the pixels around (x, y) are what `ok` says. A unit's dot
 * may sit on a few of them. */
static int fog_px_mostly(SDL_Surface *shot, SDL_Surface *base, int x, int y,
                         int (*ok)(uint32_t got, uint32_t was)) {
    int good = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            if (ok(minimap_px(shot, x + dx, y + dy), minimap_px(base, x + dx, y + dy)))
                good++;
    return good >= 7;
}
static int px_sum(uint32_t p) { return (int)(p & 255) + (int)((p >> 8) & 255) + (int)((p >> 16) & 255); }
static int fog_black(uint32_t got, uint32_t was) { (void)was; return got == 0; }
static int fog_shaded(uint32_t got, uint32_t was) {
    return px_sum(was) < 30 || (px_sum(got) < px_sum(was) && px_sum(got) > 0);
}
static int fog_clear(uint32_t got, uint32_t was) { return got == was; }


/* With Line of Sight off the original draws whatever stands on ground
 * the player explored earlier and nothing on ground never explored. Its
 * one gate reads the explored map in that mode (legacy:206877-206884)
 * and the current sight map with the option on (legacy:206887-206892),
 * and the pick list is the draw list (legacy:237319-237321). */
TEST(los_off_draws_what_stands_on_explored_ground) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));
    ASSERT(world->fog_w > 0 && world->fog_h > 0 && world->fog_cell_px > 0);
    const size_t cells = (size_t)world->fog_w * (size_t)world->fog_h;

    /* Line of Sight off, and only what the player's units see from
     * here on counts as explored. */
    world->cfg.line_of_sight = 0;
    memset(world->fog_layers[1], TAK_FOG_UNEXPLORED, cells);
    Fog_Update(world, 1);

    /* Two spots nobody has seen yet, far apart. */
    int32_t ax = -1, ay = -1, bx = -1, by = -1;
    for (int gy = 1; gy < 8 && bx < 0; gy++) {
        for (int gx = 1; gx < 8 && bx < 0; gx++) {
            int32_t x = (int32_t)((int64_t)world->map_pixels_w * gx / 8);
            int32_t y = (int32_t)((int64_t)world->map_pixels_h * gy / 8);
            if (Fog_StateAt(world, x, y) != TAK_FOG_UNEXPLORED) continue;
            if (ax < 0) { ax = x; ay = y; continue; }
            if (abs(x - ax) + abs(y - ay) < 800) continue;
            bx = x;
            by = y;
        }
    }
    ASSERT(ax >= 0 && bx >= 0);

    /* A scout of the player's sees the first spot and dies there, so
     * that ground was explored earlier and is out of sight now. */
    int sword = Units_FindDefByName("ARASWORD");
    ASSERT(sword >= 0);
    int scout = Units_Spawn(sword, 1, 0, ax, ay);
    ASSERT(scout >= 0);
    Fog_Update(world, 1);
    ASSERT_EQ_INT(TAK_FOG_VISIBLE, Fog_StateAt(world, ax, ay));
    ASSERT_EQ_INT(scout, Units_DebugKillHandle(scout));
    Fog_Update(world, 1);
    ASSERT_EQ_INT(TAK_FOG_EXPLORED, Fog_StateAt(world, ax, ay));
    ASSERT_EQ_INT(TAK_FOG_UNEXPLORED, Fog_StateAt(world, bx, by));

    int foe_a = Units_Spawn(sword, 2, 1, ax, ay);
    int foe_b = Units_Spawn(sword, 2, 1, bx, by);
    ASSERT(foe_a >= 0 && foe_b >= 0);
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    ASSERT_EQ_INT(1, Units_IsVisibleToLocalPlayer(&u[foe_a]));
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(&u[foe_b]));

    /* What draws can be clicked and nothing else can. */
    ASSERT_EQ_INT(foe_a, Units_PickAt(ax, tr_drawn_y(world, &u[foe_a]), 8));
    ASSERT(Units_PickAt(bx, tr_drawn_y(world, &u[foe_b]), 8) != foe_b);

    /* With Line of Sight on the enemy on explored ground out of sight
     * stays hidden, as it always did. */
    world->cfg.line_of_sight = 1;
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(&u[foe_a]));
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(&u[foe_b]));

    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* The minimap with Line of Sight off: ground never explored is black,
 * explored ground shows the map undimmed, and an enemy blip shows on
 * explored ground only. The original's terrain pass blacks a cell whose
 * explored bit is clear whatever the option says, its sight map is full
 * in that mode (legacy:208407-208418, legacy:167211-167219), and blips
 * take the drawing's gate (legacy:208684-208701). */
TEST(los_off_minimap_blacks_only_unexplored_ground) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(0, Minimap_Init(&platform));

    /* The radar's fog, never seen, seen and in sight, is one draw however
     * much of the map is dark, where it was a fill per cell: thousands of
     * draws a frame before a player has explored anything. The main
     * view's fog is one draw too. */
    {
    ASSERT(world->fog_w > 6 && world->fog_h > 2 && world->fog_cell_px > 0);
    world->cfg.line_of_sight = 1;
    Fog_Update(world, 1);
    size_t cells = (size_t)world->fog_w * (size_t)world->fog_h;
    uint8_t *layer = world->fog_layers[Fog_Viewer()];
    ASSERT_NOT_NULL(layer);

    memset(layer, TAK_FOG_VISIBLE, cells);
    Minimap_Draw(&platform);
    SDL_Surface *base = minimap_shoot(&platform);
    ASSERT(base != NULL);

    /* Thirds across: never seen, seen, in sight. */
    int third = world->fog_w / 3;
    for (int fy = 0; fy < world->fog_h; fy++)
        for (int fx = 0; fx < world->fog_w; fx++)
            layer[fy * world->fog_w + fx] = fx < third ? TAK_FOG_UNEXPLORED
                                          : fx < 2 * third ? TAK_FOG_EXPLORED
                                          : TAK_FOG_VISIBLE;
    uint32_t d0 = Minimap_DebugFogDraws();
    Minimap_Draw(&platform);
    uint32_t radar_draws = Minimap_DebugFogDraws() - d0;
    SDL_Surface *shot = minimap_shoot(&platform);
    ASSERT(shot != NULL);
    SDL_Rect map;
    ASSERT_EQ_INT(1, Minimap_DebugMapRect(&platform, &map));
    int y = map.y + map.h / 2;
    int x_dark = map.x + (third / 2) * world->fog_cell_px * map.w / world->map_pixels_w;
    int x_seen = map.x + (third + third / 2) * world->fog_cell_px * map.w / world->map_pixels_w;
    int x_lit = map.x + (2 * third + third / 2) * world->fog_cell_px * map.w / world->map_pixels_w;
    printf("(radar fog took %u draw(s)) ", (unsigned)radar_draws);
    ASSERT_EQ_INT(1, fog_px_mostly(shot, base, x_dark, y, fog_black));
    ASSERT_EQ_INT(1, fog_px_mostly(shot, base, x_seen, y, fog_shaded));
    ASSERT_EQ_INT(1, fog_px_mostly(shot, base, x_lit, y, fog_clear));
    ASSERT_EQ_INT(1, (int)radar_draws);
    SDL_FreeSurface(shot);
    SDL_FreeSurface(base);

    /* The view: all dark is still one draw, and it is black. */
    memset(layer, TAK_FOG_UNEXPLORED, cells);
    uint32_t v0 = Fog_DebugOverlayDraws();
    Fog_RenderOverlay(world, &platform);
    uint32_t view_draws = Fog_DebugOverlayDraws() - v0;
    SDL_Surface *view = minimap_shoot(&platform);
    ASSERT(view != NULL);
    int vx = world->viewport_w / 2, vy = world->viewport_h / 2;
    printf("(view fog took %u draw(s)) ", (unsigned)view_draws);
    ASSERT_EQ_INT(0, (int)minimap_px(view, vx, vy));
    ASSERT_EQ_INT(1, (int)view_draws);
    SDL_FreeSurface(view);

    }

    /* A dot per visible unit: the player's own always, an enemy once its
     * ground is seen, in its owner's colour. */
    {

    /* Drive the fog by hand the way test_fog.c does: one pass off the
     * live units, then blank every cell so only ground revealed here
     * counts as seen. */
    ASSERT(world->fog_w > 0 && world->fog_h > 0 && world->fog_cell_px > 0);
    world->cfg.line_of_sight = 1;
    Fog_Update(world, 1);
    memset(world->fog_layers[1], TAK_FOG_UNEXPLORED,
           (size_t)world->fog_w * (size_t)world->fog_h);

    Minimap_Draw(&platform);
    SDL_Surface *base = minimap_shoot(&platform);
    ASSERT(base != NULL);

    /* Three clear spots: the local player's unit, an enemy the player
     * will get to see, and an enemy that stays in the dark. */
    SDL_Rect dot[3];
    int32_t sx[3], sy[3];
    for (int i = 0; i < 3; i++) {
        ASSERT_EQ_INT(1, minimap_find_spot(&platform, world, base, dot, i,
                                           &sx[i], &sy[i]));
        ASSERT_EQ_INT(1, Minimap_DebugDotRect(&platform, sx[i], sy[i], &dot[i]));
    }

    int sword = Units_FindDefByName("ARASWORD");
    ASSERT(sword >= 0);
    int spawned[3];
    spawned[0] = Units_Spawn(sword, 1, 0, sx[0], sy[0]);
    spawned[1] = Units_Spawn(sword, 2, 1, sx[1], sy[1]);
    spawned[2] = Units_Spawn(sword, 2, 1, sx[2], sy[2]);
    for (int i = 0; i < 3; i++) ASSERT(spawned[i] >= 0);

    uint32_t own_rgba = Units_GetTeamColorRGBA(0);
    uint32_t foe_rgba = Units_GetTeamColorRGBA(1);
    ASSERT(own_rgba != foe_rgba);

    /* Nothing is revealed yet: the player's own unit draws anyway, both
     * enemies leave their pixels exactly as they were. */
    Minimap_Draw(&platform);
    SDL_Surface *shot = minimap_shoot(&platform);
    ASSERT(shot != NULL);
    ASSERT_EQ_INT(1, minimap_dot_is(shot, dot[0], own_rgba));
    ASSERT_EQ_INT(1, minimap_dot_unchanged(shot, base, dot[1]));
    ASSERT_EQ_INT(1, minimap_dot_unchanged(shot, base, dot[2]));
    SDL_FreeSurface(shot);

    /* Reveal the ground under the first enemy and nothing else. */
    world->fog_layers[1][(sy[1] / world->fog_cell_px) * world->fog_w +
                         (sx[1] / world->fog_cell_px)] = TAK_FOG_VISIBLE;
    ASSERT_EQ_INT(1, Fog_IsVisible(world, sx[1], sy[1]));
    ASSERT_EQ_INT(0, Fog_IsVisible(world, sx[2], sy[2]));

    /* The seen enemy draws in its own owner's colour, not the
     * viewer's, and the one still in the dark is untouched. */
    Minimap_Draw(&platform);
    shot = minimap_shoot(&platform);
    ASSERT(shot != NULL);
    ASSERT_EQ_INT(1, minimap_dot_is(shot, dot[0], own_rgba));
    ASSERT_EQ_INT(1, minimap_dot_is(shot, dot[1], foe_rgba));
    ASSERT_EQ_INT(1, minimap_dot_unchanged(shot, base, dot[2]));
    SDL_FreeSurface(shot);
    SDL_FreeSurface(base);
    for (int i = 0; i < 3; i++) Units_DebugRemove(spawned[i]);
    }

    ASSERT(world->fog_w > 0 && world->fog_h > 0 && world->fog_cell_px > 0);
    const size_t cells = (size_t)world->fog_w * (size_t)world->fog_h;
    const int fc = world->fog_cell_px;

    /* Nothing seen: the black baseline the spots come from. */
    world->cfg.line_of_sight = 1;
    memset(world->fog_layers[1], TAK_FOG_UNEXPLORED, cells);
    Minimap_Draw(&platform);
    SDL_Surface *base = minimap_shoot(&platform);
    ASSERT(base != NULL);

    SDL_Rect dot[2];
    int32_t sx[2], sy[2];
    for (int i = 0; i < 2; i++) {
        ASSERT_EQ_INT(1, minimap_find_spot(&platform, world, base, dot, i,
                                           &sx[i], &sy[i]));
        ASSERT_EQ_INT(1, Minimap_DebugDotRect(&platform, sx[i], sy[i], &dot[i]));
    }

    /* Light a block around the first spot and nothing else. That shot
     * is what explored ground has to look like with the option off. */
    const int fx = sx[0] / fc, fy = sy[0] / fc;
    for (int y = fy - 3; y <= fy + 3; y++) {
        for (int x = fx - 3; x <= fx + 3; x++) {
            if (x < 0 || y < 0 || x >= world->fog_w || y >= world->fog_h)
                continue;
            world->fog_layers[1][y * world->fog_w + x] = TAK_FOG_VISIBLE;
        }
    }
    Minimap_Draw(&platform);
    SDL_Surface *lit = minimap_shoot(&platform);
    ASSERT(lit != NULL);
    /* The spot has terrain bright enough to show or to lose. */
    ASSERT_EQ_INT(1, minimap_dot_bright(lit, dot[0]));
    ASSERT_EQ_INT(1, minimap_dot_is(lit, dot[1], 0));

    for (int y = fy - 3; y <= fy + 3; y++) {
        for (int x = fx - 3; x <= fx + 3; x++) {
            if (x < 0 || y < 0 || x >= world->fog_w || y >= world->fog_h)
                continue;
            world->fog_layers[1][y * world->fog_w + x] = TAK_FOG_EXPLORED;
        }
    }

    /* With the option on, explored ground out of sight is dimmed. */
    Minimap_Draw(&platform);
    SDL_Surface *shot = minimap_shoot(&platform);
    ASSERT(shot != NULL);
    ASSERT_EQ_INT(0, minimap_dot_unchanged(shot, lit, dot[0]));
    SDL_FreeSurface(shot);

    /* With it off the same ground reads as the map, and ground never
     * explored is still black. */
    world->cfg.line_of_sight = 0;
    Minimap_Draw(&platform);
    shot = minimap_shoot(&platform);
    ASSERT(shot != NULL);
    ASSERT_EQ_INT(1, minimap_dot_unchanged(shot, lit, dot[0]));
    ASSERT_EQ_INT(1, minimap_dot_is(shot, dot[1], 0));
    SDL_FreeSurface(shot);

    /* An enemy on each spot: the one on explored ground gets a blip in
     * its owner's colour, the one on ground never explored gets none. */
    int sword = Units_FindDefByName("ARASWORD");
    ASSERT(sword >= 0);
    ASSERT(Units_Spawn(sword, 2, 1, sx[0], sy[0]) >= 0);
    ASSERT(Units_Spawn(sword, 2, 1, sx[1], sy[1]) >= 0);
    uint32_t foe_rgba = Units_GetTeamColorRGBA(1);
    Minimap_Draw(&platform);
    shot = minimap_shoot(&platform);
    ASSERT(shot != NULL);
    ASSERT_EQ_INT(1, minimap_dot_is(shot, dot[0], foe_rgba));
    ASSERT_EQ_INT(1, minimap_dot_is(shot, dot[1], 0));
    SDL_FreeSurface(shot);

    /* With the option back on neither enemy draws, as before. */
    world->cfg.line_of_sight = 1;
    Minimap_Draw(&platform);
    shot = minimap_shoot(&platform);
    ASSERT(shot != NULL);
    ASSERT_EQ_INT(0, minimap_dot_is(shot, dot[0], foe_rgba));
    ASSERT_EQ_INT(1, minimap_dot_is(shot, dot[1], 0));
    SDL_FreeSurface(shot);
    SDL_FreeSurface(lit);
    SDL_FreeSurface(base);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}


/* The placement preview holds the pose of the finished building. The
 * barracks' Create turns its build pad by a half turn minus the unit's
 * orientation, so a preview whose script saw no orientation drew the
 * pad at the back (the report behind this test). The preview now
 * answers Create the way a finished building would, and every kind of
 * structure is checked against a unit of that kind. */
TEST(building_previews_hold_the_finished_pose) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int32_t ax = units[0].world_x, ay = units[0].world_y;
    int keep_def = Units_FindDefByName("ARAKEEP");
    ASSERT(keep_def >= 0);
    int32_t kx = 0, ky = 0;
    ASSERT(batch2_find_site(keep_def, ax, ay, &kx, &ky));
    int keep = Units_Spawn(keep_def, 1, 0, kx, ky);
    ASSERT(keep >= 0);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    for (int i = 0; i < 10; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    int32_t lrot[3], lpos[3], grot[3], gpos[3];
    ASSERT_EQ_INT(1, Units_DebugPieceState(keep, "buildpad", lrot, lpos));
    ASSERT_EQ_INT(1, Units_DebugGhostPieceState(keep_def, 0, "buildpad", grot, gpos));
    /* Both face the way the building was placed: no turn at all. */
    ASSERT_EQ_INT(0, lrot[1]);
    ASSERT_EQ_INT(lrot[1], grot[1]);
    char why[160];
    Units_DebugKillHandle(keep);

    /* Every kind of structure with a script, placed and compared. */
    int checked = 0, wrong = 0;
    for (int d = 0; d < Units_GetDefCount(); d++) {
        const UnitDef *def = Units_GetDef(d);
        if (!def || def->max_velocity > 0.0f || !def->cob_script) continue;
        if (def->footprint_x <= 0 || def->footprint_z <= 0) continue;
        if (Cob_FindScript(def->cob_script, "Create") < 0) continue;
        int h = Units_Spawn(d, 1, 0, kx, ky);
        if (h < 0) continue;
        for (int i = 0; i < 6; i++) {
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        }
        /* Two samples half a second apart tell the pieces the unit
         * animates on its own from the ones that hold a pose. */
        int np = Units_DebugPieceCount(h);
        int32_t *rot0 = (int32_t *)malloc(sizeof(int32_t) * 3 * (size_t)(np > 0 ? np : 1));
        int32_t *pos0 = (int32_t *)malloc(sizeof(int32_t) * 3 * (size_t)(np > 0 ? np : 1));
        ASSERT_NOT_NULL(rot0);
        ASSERT_NOT_NULL(pos0);
        Units_DebugSnapshotPieces(h, rot0, pos0, np);
        for (int i = 0; i < 30; i++) {
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        }
        int r = Units_DebugGhostMatchesUnit(h, rot0, pos0, why, sizeof(why));
        free(rot0);
        free(pos0);
        if (r == 0) { wrong++; printf("[%s] ", why); }
        if (r >= 0) checked++;
        Units_DebugKillHandle(h);
        for (int i = 0; i < 2; i++) {
            timer.accumulator = timer.sim_dt;
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        }
    }
    printf("(%d kinds) ", checked);
    ASSERT(checked >= 20);
    ASSERT_EQ_INT(0, wrong);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ---- Arrow tower crew render probe (#32) -------------------------
 *
 * ARAAT carries its two archers as pieces of the tower model itself:
 * Hip1 and hip2 head two subtrees of torso, arms, bow and head that
 * hang off the same root as the masonry piece Base. The archers wear
 * the owner's colour and the masonry does not, so a colour test picks
 * them out of everything else on the tower. */
static SDL_Surface *crew_shoot(TAK_Platform *platform) {
    SDL_Surface *shot = SDL_CreateRGBSurfaceWithFormat(
        0, platform->window_w, platform->window_h, 32, SDL_PIXELFORMAT_RGBA32);
    if (!shot) return NULL;
    if (SDL_RenderReadPixels(platform->renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                             shot->pixels, shot->pitch) != 0) {
        SDL_FreeSurface(shot);
        return NULL;
    }
    return shot;
}

/* Pixel count and widest row of the owner's colour inside a rect. Team
 * colour zero is a saturated blue, and masonry, timber, sand and grass
 * all sit well away from it, so "blue clearly ahead of red and green"
 * finds the archers' surcoats and nothing else. */
typedef struct CrewMark { int pixels; int width; } CrewMark;

static void crew_clip(SDL_Surface *s, SDL_Rect *box) {
    if (box->x < 0) { box->w += box->x; box->x = 0; }
    if (box->y < 0) { box->h += box->y; box->y = 0; }
    if (box->x + box->w > s->w) box->w = s->w - box->x;
    if (box->y + box->h > s->h) box->h = s->h - box->y;
    if (box->w < 0) box->w = 0;
    if (box->h < 0) box->h = 0;
}

static CrewMark crew_measure(SDL_Surface *s, SDL_Rect box) {
    CrewMark m = { 0, 0 };
    crew_clip(s, &box);
    for (int y = box.y; y < box.y + box.h; y++) {
        const uint8_t *row = (const uint8_t *)s->pixels + (size_t)y * s->pitch;
        int lo = -1, hi = -1;
        for (int x = box.x; x < box.x + box.w; x++) {
            uint8_t r = 0, g = 0, b = 0, a = 0;
            SDL_GetRGBA(((const uint32_t *)row)[x], s->format, &r, &g, &b, &a);
            if (b < 100 || b < r + 40 || b < g + 40) continue;
            m.pixels++;
            if (lo < 0) lo = x;
            hi = x;
        }
        if (lo >= 0 && hi - lo + 1 > m.width) m.width = hi - lo + 1;
    }
    return m;
}

/* How many pixels of a rect differ between two shots. */
static int crew_rect_diff(SDL_Surface *a, SDL_Surface *b, SDL_Rect box) {
    int diff = 0;
    crew_clip(a, &box);
    for (int y = box.y; y < box.y + box.h; y++) {
        const uint32_t *ra = (const uint32_t *)
            ((const uint8_t *)a->pixels + (size_t)y * a->pitch);
        const uint32_t *rb = (const uint32_t *)
            ((const uint8_t *)b->pixels + (size_t)y * b->pitch);
        for (int x = box.x; x < box.x + box.w; x++)
            if (ra[x] != rb[x]) diff++;
    }
    return diff;
}

/* A corpse is drawn by the ordinary model rule (legacy:211200-211226),
 * so the higher surface wins each pixel (legacy:265317). A wrecked keep
 * holds its broken beams and rubble above the stubs of its walls. Drawn
 * batch by batch instead, as corpses were, the stone face painted over
 * all of it and the wreck read as one flat block. The probe renders the
 * ground, then the wreck on it, and looks only at the pixels the wreck
 * changed, so the dirt and cobbles around it never count. */
static int wreck_is_timber(uint8_t r, uint8_t g, uint8_t b) {
    return r >= g && g > b && r - b >= 28 && r >= 50 && r <= 220;
}

static int wreck_is_stone(uint8_t r, uint8_t g, uint8_t b) {
    uint8_t hi = r, lo = r;
    if (g > hi) hi = g;
    if (b > hi) hi = b;
    if (g < lo) lo = g;
    if (b < lo) lo = b;
    return hi - lo <= 16 && hi >= 25 && hi <= 170;
}

/* The rest of #32: "archers are not rendering properly in the
 * tower". Two Aramon arrow towers on sand, and each archer came out
 * as a blue sliver a pixel or two wide while the masonry and the ramp
 * drew cleanly.
 *
 * The original rasterises a model node by node in reverse table order
 * (legacy:197658, legacy:197944) and lets a per pixel height key
 * buffer settle who survives where two pieces cover one pixel: the
 * pixel is written only when the incoming key is above the stored one
 * (legacy:265317). None of that depends on which texture a face
 * carries.
 *
 * Ours bakes a model into per texture batches, and the path that
 * coalesces several units of one kind into one draw run used to order
 * whole batches by depth rather than ordering the triangles. The
 * masonry batch then landed on top of the archer batches and buried
 * the crew. A lone tower takes the single unit path and looks right,
 * so the fault showed only once a player had two towers on screen.
 *
 * The probe pins the camera on a tower, shoots it alone, then spawns a
 * second tower of the same owner at the same depth so the two share a
 * coalesced run, and shoots again. The crew has to keep its footprint,
 * and the whole tower has to draw the way it did on its own. */
TEST(a_towers_crew_draws_the_same_beside_a_second_tower) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT(unit_count > 0);
    int32_t ax = units[0].world_x, ay = units[0].world_y;
    int tdef = Units_FindDefByName("ARAAT");
    ASSERT(tdef >= 0);
    int32_t tx = 0, ty = 0;
    ASSERT(batch2_find_site(tdef, ax, ay, &tx, &ty));
    int tower = Units_Spawn(tdef, 1, 0, tx, ty);
    ASSERT(tower >= 0);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    for (int i = 0; i < 10; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }

    /* Camera on the tower, then a frame drawn with it there. */
    SDL_Rect play;
    ASSERT_EQ_INT(1, HUD_GetViewportRect(&platform, &play));
    {
        int32_t cx = tx - (play.x + play.w / 2);
        int32_t cy = ty - (play.y + play.h / 2);
        int32_t max_x = world->map_pixels_w - world->viewport_w;
        int32_t max_y = world->map_pixels_h - world->viewport_h;
        if (cx < 0) cx = 0; else if (cx > max_x) cx = max_x;
        if (cy < 0) cy = 0; else if (cy > max_y) cy = max_y;
        world->cam_x = cx;
        world->cam_y = cy;
    }
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(1, Units_DebugDrawRunSize(tower));

    /* The tower's own projected box, grown a little so nothing along
     * its edge escapes the comparison. */
    float bmin[2], bmax[2];
    ASSERT_EQ_INT(0, Units_DebugProjectedBounds(tower, world, bmin, bmax));
    SDL_Rect box;
    box.x = (int)bmin[0] - 4;
    box.y = (int)bmin[1] - 4;
    box.w = (int)(bmax[0] - bmin[0]) + 9;
    box.h = (int)(bmax[1] - bmin[1]) + 9;
    ASSERT(box.w > 16 && box.h > 16);

    SDL_Surface *alone = crew_shoot(&platform);
    ASSERT_NOT_NULL(alone);
    CrewMark solo = crew_measure(alone, box);
    printf("[alone crew px=%d w=%d box=%dx%d] ",
           solo.pixels, solo.width, box.w, box.h);
    /* Two archers in surcoats, not two slivers. */
    ASSERT(solo.pixels >= 60);
    ASSERT(solo.width  >= 8);

    /* A second tower of the same owner at the same depth. The draw
     * order sorts by world y, so an equal y puts the two next to each
     * other in one coalesced run. Far enough along x never to overlap. */
    int32_t bx = 0;
    int placed = 0;
    for (int32_t d = 192; d <= 768 && !placed; d += 32) {
        if (Units_IsBuildSiteClear(tdef, tx + d, ty)) { bx = tx + d; placed = 1; }
        else if (Units_IsBuildSiteClear(tdef, tx - d, ty)) { bx = tx - d; placed = 1; }
    }
    ASSERT(placed);
    int twin = Units_Spawn(tdef, 1, 0, bx, ty);
    ASSERT(twin >= 0);
    for (int i = 0; i < 4; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    /* Both towers really did share one run. */
    ASSERT_EQ_INT(2, Units_DebugDrawRunSize(tower));
    ASSERT_EQ_INT(2, Units_DebugDrawRunSize(twin));

    SDL_Surface *paired = crew_shoot(&platform);
    ASSERT_NOT_NULL(paired);
    CrewMark duo = crew_measure(paired, box);
    int diff = crew_rect_diff(alone, paired, box);
    printf("[paired crew px=%d w=%d diff=%d] ", duo.pixels, duo.width, diff);
    /* The crew is still a crew. */
    ASSERT(duo.pixels >= 60);
    ASSERT(duo.width  >= 8);
    /* And the tower draws exactly as it did on its own. */
    ASSERT_EQ_INT(solo.pixels, duo.pixels);
    ASSERT_EQ_INT(solo.width,  duo.width);
    ASSERT_EQ_INT(0, diff);
    SDL_FreeSurface(paired);

    SDL_FreeSurface(alone);

    /* A twin posed apart, turned or a door open, still shares the run and
     * takes an order of its own: each draws as it does with the other
     * taken off the map. */
    Units_SetHeading(twin, 1.0f);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(2, Units_DebugDrawRunSize(tower));
    SDL_Surface *posed = crew_shoot(&platform);
    ASSERT_NOT_NULL(posed);
    const int pair_h[2] = { tower, twin };
    for (int k = 0; k < 2; k++) {
        float lo[2], hi[2];
        ASSERT_EQ_INT(0, Units_DebugProjectedBounds(pair_h[k], world, lo, hi));
        SDL_Rect kb = { (int)lo[0] - 2, (int)lo[1] - 2,
                        (int)(hi[0] - lo[0]) + 5, (int)(hi[1] - lo[1]) + 5 };
        Unit *other = (Unit *)&Units_GetActive(&unit_count)[pair_h[1 - k]];
        int32_t keep_y = other->world_y;
        other->world_y += 3000;
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        SDL_Surface *solo_k = crew_shoot(&platform);
        other->world_y = keep_y;
        ASSERT_NOT_NULL(solo_k);
        int dk = crew_rect_diff(solo_k, posed, kb);
        printf("[posed apart %d: diff %d] ", k, dk);
        ASSERT_EQ_INT(0, dk);
        SDL_FreeSurface(solo_k);
    }
    SDL_FreeSurface(posed);
    Units_DebugRemove(twin);
    Units_DebugRemove(tower);

    /* The same per pixel order on a wrecked keep: its timbers show over
     * its walls. */
    {
    /* Ground cleared for a whole keep, so placing the wreck removes no
     * tree or rock that would change pixels of its own. */
    int keep_def = Units_FindDefByName("ARAKEEP");
    ASSERT(keep_def >= 0);
    int32_t sx = 0, sy = 0;
    ASSERT(batch2_find_site(keep_def, ax, ay,
                            &sx, &sy));
    /* The corpse pass skips unexplored ground. */
    ASSERT(Fog_StateAt(world, sx, sy) != TAK_FOG_UNEXPLORED);
    int wreck = Features_FindByName("arakeep_dead");
    ASSERT(wreck >= 0);

    for (int i = 0; i < 4; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    {
        int32_t cx = sx - (play.x + play.w / 2);
        int32_t cy = sy - (play.y + play.h / 2);
        int32_t max_x = world->map_pixels_w - world->viewport_w;
        int32_t max_y = world->map_pixels_h - world->viewport_h;
        if (cx < 0) cx = 0; else if (cx > max_x) cx = max_x;
        if (cy < 0) cy = 0; else if (cy > max_y) cy = max_y;
        world->cam_x = cx;
        world->cam_y = cy;
    }

    /* The ground alone, then the wreck on it. No sim tick runs between
     * the two frames, so the wreck is the only thing that changes. */
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    SDL_Surface *bare = crew_shoot(&platform);
    ASSERT_NOT_NULL(bare);
    int f = Features_AddInstance(world, wreck, sx / 16, sy / 16, sx, sy, 0, 0);
    ASSERT(f >= 0);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    SDL_Surface *shot = crew_shoot(&platform);
    ASSERT_NOT_NULL(shot);

    SDL_Rect box;
    box.x = (int)(sx - world->cam_x) - 120;
    box.y = (int)(sy - world->cam_y) - 200;
    box.w = 240;
    box.h = 280;
    crew_clip(shot, &box);
    int covered = 0, timber = 0, stone = 0;
    for (int y = box.y; y < box.y + box.h; y++) {
        const uint32_t *ra = (const uint32_t *)
            ((const uint8_t *)bare->pixels + (size_t)y * bare->pitch);
        const uint32_t *rb = (const uint32_t *)
            ((const uint8_t *)shot->pixels + (size_t)y * shot->pitch);
        for (int x = box.x; x < box.x + box.w; x++) {
            if (ra[x] == rb[x]) continue;
            uint8_t r = 0, g = 0, b = 0, a = 0;
            SDL_GetRGBA(rb[x], shot->format, &r, &g, &b, &a);
            covered++;
            timber += wreck_is_timber(r, g, b);
            stone  += wreck_is_stone(r, g, b);
        }
    }
    printf("[wreck px=%d timber=%d%% stone=%d%%] ", covered,
           covered ? timber * 100 / covered : 0,
           covered ? stone * 100 / covered : 0);
    /* The wreck drew at all. */
    ASSERT(covered >= 1500);
    /* Its beams show, and stone no longer covers most of it. */
    ASSERT(timber * 100 >= covered * 4);
    ASSERT(stone * 100 <= covered * 50);

    SDL_FreeSurface(shot);
    SDL_FreeSurface(bare);
    Features_RemoveInstance(world, f);
    }

    /* A veteran stronghold swaps its crew's arms and wheel for the
     * gilded pieces (StatusControl hides ArmLR and shows ArmLR5 once the
     * rank passes four). ArmLR5 is a child of ArmLR, and hiding a piece
     * must not hide its children (legacy:306415 hides one piece), or the
     * crew vanishes the moment the tower earns its rank (#32). Shown is
     * not seen, so the crew is measured in the frame, beside a second
     * stronghold drawn in the same run. */
    {
    int tower_def = Units_FindDefByName("ARASSH");
    ASSERT(tower_def >= 0);
    int32_t tx = 0, ty = 0;
    ASSERT(batch2_find_site(tower_def, ax, ay, &tx, &ty));
    int tower = Units_Spawn(tower_def, 1, 0, tx, ty);
    ASSERT(tower >= 0);
    for (int i = 0; i < 5; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    /* Fresh: the plain arm draws, the gilded one is hidden by Create. */
    ASSERT_EQ_INT(0, Units_DebugPieceHidden(tower, "ArmLR"));
    ASSERT_EQ_INT(1, Units_DebugPieceHidden(tower, "ArmLR5"));

    /* Rank five: StatusControl polls once a second. */
    Units_DebugSetVeteranLevel(tower, 5);
    for (int i = 0; i < 150; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    ASSERT_EQ_INT(1, Units_DebugPieceHidden(tower, "ArmLR"));
    ASSERT_EQ_INT(0, Units_DebugPieceHidden(tower, "ArmLR5"));
    ASSERT_EQ_INT(0, Units_DebugPieceHidden(tower, "HandR"));

    /* Rank ten: the cannon swaps too. */
    Units_DebugSetVeteranLevel(tower, 10);
    for (int i = 0; i < 150; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    ASSERT_EQ_INT(1, Units_DebugPieceHidden(tower, "Cannon"));
    ASSERT_EQ_INT(0, Units_DebugPieceHidden(tower, "Cannon10"));

    /* Shown is not the same as seen. Put the camera on the tower and
     * count the crew in the frame, first on its own and then with a
     * second stronghold of the same owner drawn in the same run. */
    {
        int32_t cx = tx - (play.x + play.w / 2);
        int32_t cy = ty - (play.y + play.h / 2);
        int32_t max_x = world->map_pixels_w - world->viewport_w;
        int32_t max_y = world->map_pixels_h - world->viewport_h;
        if (cx < 0) cx = 0; else if (cx > max_x) cx = max_x;
        if (cy < 0) cy = 0; else if (cy > max_y) cy = max_y;
        world->cam_x = cx;
        world->cam_y = cy;
    }
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    float bmin[2], bmax[2];
    ASSERT_EQ_INT(0, Units_DebugProjectedBounds(tower, world, bmin, bmax));
    SDL_Rect box;
    box.x = (int)bmin[0] - 4;
    box.y = (int)bmin[1] - 4;
    box.w = (int)(bmax[0] - bmin[0]) + 9;
    box.h = (int)(bmax[1] - bmin[1]) + 9;
    SDL_Surface *alone = crew_shoot(&platform);
    ASSERT_NOT_NULL(alone);
    CrewMark solo = crew_measure(alone, box);
    printf("[gilded crew px=%d w=%d] ", solo.pixels, solo.width);
    ASSERT(solo.pixels >= 40);
    ASSERT(solo.width  >= 6);

    int32_t sx2 = 0;
    int placed = 0;
    for (int32_t d = 192; d <= 768 && !placed; d += 32) {
        if (Units_IsBuildSiteClear(tower_def, tx + d, ty)) { sx2 = tx + d; placed = 1; }
        else if (Units_IsBuildSiteClear(tower_def, tx - d, ty)) { sx2 = tx - d; placed = 1; }
    }
    ASSERT(placed);
    ASSERT(Units_Spawn(tower_def, 1, 0, sx2, ty) >= 0);
    /* No sim tick between the two pictures, so the crew holds its pose. */
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(2, Units_DebugDrawRunSize(tower));
    SDL_Surface *paired = crew_shoot(&platform);
    ASSERT_NOT_NULL(paired);
    CrewMark duo = crew_measure(paired, box);
    printf("[paired px=%d w=%d] ", duo.pixels, duo.width);
    ASSERT(duo.pixels >= 40);
    ASSERT(duo.width  >= 6);
    ASSERT_EQ_INT(solo.pixels, duo.pixels);
    ASSERT_EQ_INT(solo.width,  duo.width);
    SDL_FreeSurface(paired);
    SDL_FreeSurface(alone);

    }

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── Battle end: the original's rule and its screens (issue #17) ───── */

static int end_load_skirmish(TAK_Platform *platform, const BattleConfig *cfg,
                             GameWorld **out_world) {
    if (World_BeginLoad(platform, cfg, cfg->map_name, "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) return -1;
    *out_world = World_Get();
    return *out_world ? 0 : -1;
}

/* The player's live monarch, by the FBI commander flag. */
static int end_find_monarch(int player_id) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    for (int i = 0; i < n; i++) {
        const UnitDef *d = Units_GetDef(units[i].def_idx);
        if (!d || !d->commander) continue;
        if (units[i].player_id != player_id) continue;
        if (units[i].alive != UNIT_ALIVE_ACTIVE) continue;
        return i;
    }
    return -1;
}

static int end_units_left(int player_id) {
    int n = 0, left = 0;
    const Unit *units = Units_GetActive(&n);
    for (int i = 0; i < n; i++) {
        if (units[i].player_id == player_id && units[i].alive != UNIT_ALIVE_DEAD) left++;
    }
    return left;
}

/* Whole frames of 30 ticks until the verdict fires or the limit runs out. */
static int end_run_frames(TAK_Platform *platform, GameWorld *world, Timer *timer,
                          int max_frames) {
    for (int f = 0; f < max_frames; f++) {
        if (world->skirmish_game_over) return f;
        timer->accumulator = timer->sim_dt * 30.0;
        if (InGame_Tick(platform, timer) != GAMESTATE_IN_GAME) return -1;
    }
    return world->skirmish_game_over ? max_frames : -1;
}

/* Message list lines naming player `p` fallen. */
static int fallen_lines_for(int p) {
    int n = 0;
    for (int i = 0; i < Chat_Count(); i++)
        if (Chat_EntryType(i) == CHAT_TYPE_MINE && Chat_EntryOwner(i) == p) n++;
    return n;
}

static void end_expect_row(int slot, const char *column, int value);

/* Beaten with two computers at war, the player watches them fight on, and
 * when one is left the battle stops without a second end (D-034), then
 * the defeat statistics and Proceed. */
TEST(skirmish_lost_battle_plays_on_between_the_computers) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    /* The authored defeat dialog: rows for eight players, two buttons
     * with their sounds, the accelerator string on the root. */
    GUIDialog d;
    ASSERT_EQ_INT(0, GUIDialog_Load(&d, "data/guis/defeat.gui"));
    ASSERT_EQ_STR("#Enter#Proceed#Esc#MainMenu", d.root.tooltip);
    const GUIWidget *w = GUIDialog_FindByName(&d, "MainMenu");
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_STR("cancel.wav", w->sound);
    ASSERT_EQ_STR("Main Menu", w->tooltip);
    w = GUIDialog_FindByName(&d, "Proceed");
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_STR("ok.wav", w->sound);
    w = GUIDialog_FindByName(&d, "Static1");
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_STR("Player", w->display_text);
    ASSERT_EQ_INT(1, w->text_align);
    w = GUIDialog_FindByName(&d, "Static2");
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_STR("Units", w->display_text);
    ASSERT_EQ_INT(0, w->text_align);
    w = GUIDialog_FindByName(&d, "Static0");
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_STR("Defeat", w->display_text);
    int rows = 0;
    for (int i = 0; i < d.num_children; i++) {
        if (tak_stricmp(d.children[i].name, "PlayerName") == 0) rows++;
    }
    ASSERT_EQ_INT(8, rows);
    GUIDialog_Free(&d);

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "Angvir's Maze", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 0;
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.players[2].kind = TAK_SLOT_AI;
    cfg.players[2].side = TAK_SIDE_VERUNA;
    cfg.players[2].team = 3;
    cfg.players[2].color = 2;
    strncpy(cfg.players[2].name, "Sasha", sizeof(cfg.players[2].name) - 1);
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));
    ASSERT(Units_PlayersAreEnemies(2, 3));
    ASSERT_EQ_INT(0, world->mission.placement_count);
    ASSERT(world->num_start_positions >= 3);
    int local_monarch = end_find_monarch(1);
    ASSERT(local_monarch >= 0);
    ASSERT(end_find_monarch(2) >= 0);
    ASSERT(end_find_monarch(3) >= 0);
    /* A second unit of the local player, to see the army go with the
     * monarch. */
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(sword_def >= 0);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int sword = Units_Spawn(sword_def, 1, cfg.players[0].color,
                            units[local_monarch].world_x + 48,
                            units[local_monarch].world_y);
    ASSERT(sword >= 0);
    ASSERT_EQ_INT(2, world->stats[1].units_built);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;

    /* Nothing to play on while the battle runs. */
    ASSERT_EQ_INT(0, InGame_PlayOn());
    ASSERT_EQ_INT(local_monarch, Units_DebugKillHandle(local_monarch));
    /* The report behind #17: with two opponents left standing, the local
     * player's monarch fell and nothing happened. The original ends the
     * local player's game the moment their side is gone, whoever is still
     * fighting (legacy:240018-240028), and Monarch Expendable off makes
     * the monarch's death take the whole army with it (legacy:227174). */
    units = Units_GetActive(&n);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, units[sword].alive);
    ASSERT_EQ_INT(1, world->stats[1].eliminated);
    ASSERT_EQ_INT(1, world->stats[1].losses);
    ASSERT(end_run_frames(&platform, world, &timer, 20) >= 0);
    ASSERT_EQ_INT(1, world->skirmish_game_over);
    ASSERT_EQ_INT(-1, world->skirmish_local_result);
    ASSERT_EQ_STR("Defeat", world->skirmish_end_reason);
    ASSERT(end_units_left(2) > 0);
    ASSERT(end_units_left(3) > 0);
    /* The player is named fallen at once, before anyone has built. */
    ASSERT_EQ_INT(1, fallen_lines_for(1));
    int end_tick = world->skirmish_end_tick;
    int winner = world->skirmish_winner_team;
    int built2 = world->stats[2].units_built, built3 = world->stats[3].units_built;

    /* Past the Defeat banner the battle plays on by itself for the player
     * to watch, the fog lifted, and the statistics wait. */
    GameSound_DebugRecord(1);
    GameSound_DebugClear();
    InGame_DebugRunSimTicks(200);
    ASSERT_EQ_INT(1, InGame_PlayingOn());
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    ASSERT_EQ_INT(0, world->skirmish_stats_open);
    ASSERT_EQ_INT(1, Fog_SeesAll());
    ASSERT_EQ_INT(1, InGame_PlayOn());
    int from = world->skirmish_elapsed_ticks;
    InGame_DebugRunSimTicks(60 * 90);
    ASSERT_EQ_INT(from + 60 * 90, world->skirmish_elapsed_ticks);
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    ASSERT(world->stats[2].units_built > built2);
    ASSERT(world->stats[3].units_built > built3);
    ASSERT_EQ_INT(-1, world->skirmish_local_result);
    ASSERT_EQ_STR("Defeat", world->skirmish_end_reason);

    /* One computer left: the battle stops where it stands, quietly, but
     * for the line that names the fallen one and its cue. */
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("#fallen"));
    Units_KillAllOf(3);
    for (int t = 0; t < 40 && !world->skirmish_game_over; t++) InGame_DebugRunSimTicks(30);
    ASSERT_EQ_INT(1, world->skirmish_game_over);
    ASSERT_EQ_INT(1, fallen_lines_for(3));
    ASSERT_EQ_INT(1, GameSound_DebugCountPrefix("#fallen"));
    ASSERT_EQ_INT(0, InGame_PlayingOn());
    ASSERT_EQ_INT(0, InGame_PlayOn());
    ASSERT_EQ_INT(end_tick, world->skirmish_end_tick);
    ASSERT_EQ_INT(winner, world->skirmish_winner_team);
    ASSERT_EQ_INT(-1, world->skirmish_local_result);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("Victory Condition"));
    int stopped = world->skirmish_elapsed_ticks;
    InGame_DebugRunSimTicks(240);
    ASSERT_EQ_INT(stopped, world->skirmish_elapsed_ticks);
    ASSERT_EQ_INT(1, world->skirmish_stats_open);
    GameSound_DebugRecord(0);

    /* The defeat statistics in the shipped dialog, and Proceed leading
     * back to the skirmish battle room with its sound. */
    for (int f = 0; f < 8 && !EndScreen_IsOpen(); f++) {
        timer.accumulator = timer.sim_dt * 30.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    ASSERT_EQ_INT(1, EndScreen_IsOpen());
    ASSERT_EQ_STR("data/guis/defeat.gui", EndScreen_DialogPath());
    ASSERT_EQ_INT(1, EndScreen_RowShown(0));
    ASSERT_EQ_INT(1, EndScreen_RowShown(1));
    end_expect_row(0, "Losses", 1);
    end_expect_row(0, "Kills", 0);
    ASSERT_EQ_INT(0, save_and_check_canvas("test_end_screen_defeat.bmp"));
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, EndScreen_Press("Proceed"));
    ASSERT_EQ_STR("ok.wav", EndScreen_LastSound());
    timer.accumulator = timer.sim_dt;
    ASSERT_EQ_INT(GAMESTATE_BATTLE_SETUP, InGame_Tick(&platform, &timer));

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* What a match client queued: the hash it reported for each hash tick,
 * the snapshot pieces it sent up, and any snapshot answer. */
#define SR_HASHES 64
typedef struct SnapRun {
    uint32_t hash[SR_HASHES];
    uint8_t *snap;
    uint32_t snap_len, snap_tick;
    int      results, refusals;
} SnapRun;

static void sr_drain(TAK_NetClient *c, SnapRun *sr) {
    uint8_t out[TAK_NET_FRAME_MAX];
    size_t got;
    while ((got = TAK_NetClient_TakeMessage(c, out, sizeof out)) > 0) {
        TAK_NetFrame f;
        if (TAK_Net_Split(out, got, &f) != 0) continue;
        TAK_MsgAck a;
        TAK_MsgSnapData d;
        TAK_MsgSnapResult r;
        if (f.type == TAK_MSG_ACK && TAK_Msg_AckDecode(&a, f.payload, f.payload_len) == 0 &&
            a.hash_tick != TAK_NET_NO_HASH && a.hash_tick % 60 == 0 && a.hash_tick > 0 &&
            a.hash_tick / 60 <= SR_HASHES)
            sr->hash[a.hash_tick / 60 - 1] = (uint32_t)a.state_hash;
        if (f.type == TAK_MSG_SNAP_DATA &&
            TAK_Msg_SnapDataDecode(&d, f.payload, f.payload_len) == 0 && d.total) {
            if (!sr->snap) sr->snap = (uint8_t *)tak_malloc(d.total);
            if (sr->snap && d.offset == sr->snap_len) {
                memcpy(sr->snap + d.offset, d.data, d.len);
                sr->snap_len += d.len;
                sr->snap_tick = d.tick;
            }
        }
        if (f.type == TAK_MSG_SNAP_RESULT &&
            TAK_Msg_SnapResultDecode(&r, f.payload, f.payload_len) == 0) {
            sr->results++;
            if (!r.ok) sr->refusals++;
        }
    }
}

/* Run a match's ticks to `tick`, taking turns as the queue needs them. */
static void sr_run_to(TAK_NetClient *c, SnapRun *sr, uint32_t tick) {
    while (TAK_CmdQueue_Tick() < tick) {
        if (!TAK_Match_CanAdvance() && TAK_Match_Pump() == 0) break;
        InGame_DebugRunSimTicks(1);
        (void)TAK_NetClient_SnapshotPump(c, 1u << 20);
        if (c->out_len > sizeof c->out / 4) sr_drain(c, sr);
    }
    sr_drain(c, sr);
}

/* Turns from `first` up to `end`, all empty but `order_turn`, where the
 * first seat's monarch is sent somewhere. */
static void sr_turns(TAK_NetClient *c, uint32_t first, uint32_t end,
                     uint32_t order_turn, uint32_t monarch_id, uint64_t now) {
    uint8_t msg[TAK_NET_FRAME_MAX];
    TAK_MsgTurn turn;
    for (uint32_t t = first; t < end;) {
        memset(&turn, 0, sizeof turn);
        turn.turn = t;
        uint8_t body[256];
        size_t blen = 0;
        if (t == order_turn) {
            TAK_GameCommand cmd;
            memset(&cmd, 0, sizeof cmd);
            cmd.type = TAK_CMD_MOVE;
            cmd.unit_count = 1;
            cmd.unit_ids[0] = monarch_id;
            cmd.target_x = 40 * 16;
            cmd.target_y = 40 * 16;
            /* Queued, so an order given twice is not the same as once. */
            cmd.arg = TAK_CMD_ARG_QUEUE;
            (void)TAK_CommandSerialize(&cmd, body, sizeof body, &blen);
            turn.empty_run = 1;
            turn.entry_count = 1;
            turn.entry[0].seat = 0;
            turn.entry[0].count = 1;
            turn.entry[0].cmd[0].data = body;
            turn.entry[0].cmd[0].len = (uint16_t)blen;
            t++;
        } else {
            uint32_t stop = (order_turn > t && order_turn < end) ? order_turn : end;
            turn.empty_run = (uint16_t)(stop - t);
            t = stop;
        }
        size_t n = TAK_Msg_TurnEncode(&turn, msg, sizeof msg);
        (void)TAK_NetClient_OnMessage(c, msg, n, now);
    }
}

/* A match world saved as a snapshot on a hashed tick, and a world rebuilt
 * from it through the client's own resync path, report the same hashes
 * for every tick after it: what the relay sends a parted world is the
 * world itself, computer opponents and all. */
TEST(a_match_world_rebuilt_from_a_snapshot_plays_on_alike) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "Angvir's Maze", sizeof(cfg.map_name) - 1);
    cfg.players[1].kind = TAK_SLOT_AI;
    cfg.players[1].side = TAK_SIDE_VERUNA;
    cfg.players[1].team = 2;
    cfg.players[2].kind = TAK_SLOT_AI;
    cfg.players[2].side = TAK_SIDE_TAROS;
    cfg.players[2].team = 3;
    cfg.players[2].color = 2;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, cfg.map_name, "aramon"));
    Obj3D_SetGameFolderModels(0);   /* as a match world reads them */
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    ASSERT_NOT_NULL(c);
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 21);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1000));
    n = pl_encode_start(msg, sizeof msg, 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, pl_run_loading(&platform, 900));
    TAK_MsgGo go;
    go.first_turn = 0;
    n = TAK_Msg_GoEncode(&go, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1200));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, pl_run_loading(&platform, 8));
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    int monarch = end_find_monarch(1);
    ASSERT(monarch >= 0);
    int unit_n = 0;
    uint32_t monarch_id = Units_GetActive(&unit_n)[monarch].stable_id;
    /* Forty seconds of play, and an order in a turn the snapshot's queue
     * already holds. */
    sr_turns(c, 0, 1200, 810, monarch_id, 1300);

    /* The relay asks, and the world goes on a hashed tick, with the two
     * computers' archers and knights in a fight across the middle. */
    static SnapRun sent, played, rebuilt;
    memset(&sent, 0, sizeof sent);
    sr_run_to(c, &sent, 1800);
    int arch = Units_FindDefByName("ARAARCH"), knight = Units_FindDefByName("TARTROOP");
    ASSERT(arch >= 0 && knight >= 0);
    int mid = World_Get()->map_pixels_w / 2, mid_y = World_Get()->map_pixels_h / 2;
    for (int i = 0; i < 8; i++) {
        ASSERT(Units_Spawn(arch, 2, 1, mid - 160 + (i % 4) * 24, mid_y + (i / 4) * 24) >= 0);
        ASSERT(Units_Spawn(knight, 3, 2, mid + 120 + (i % 4) * 24, mid_y + (i / 4) * 24) >= 0);
    }
    sr_run_to(c, &sent, 2340);
    c->snap_asked = 77;
    sr_run_to(c, &sent, 2400);
    for (int i = 0; i < 64 && c->snap_out; i++) {
        (void)TAK_NetClient_SnapshotPump(c, 1u << 20);
        sr_drain(c, &sent);
    }
    int live = 0;
    const Unit *at_snap = Units_GetActive(&unit_n);
    for (int i = 0; i < unit_n; i++) live += at_snap[i].alive == UNIT_ALIVE_ACTIVE;
    int32_t was_x = at_snap[monarch].world_x, was_y = at_snap[monarch].world_y;
    printf("(snapshot of tick %u, %u bytes, %d units) ", (unsigned)sent.snap_tick,
           (unsigned)sent.snap_len, live);
    ASSERT_EQ_INT(2400, (int)sent.snap_tick);
    ASSERT(sent.snap_len > 1000);
    memset(&played, 0, sizeof played);
    sr_run_to(c, &played, 3600);
    /* The order after the snapshot moved the monarch. */
    const Unit *after = Units_GetActive(&unit_n);
    ASSERT(after[monarch].world_x != was_x || after[monarch].world_y != was_y);

    /* It comes back down to this client as to a parted one, then the GO
     * for its turn. */
    for (uint32_t off = 0; off < sent.snap_len; off += TAK_NET_SNAP_CHUNK) {
        TAK_MsgSnapData d;
        d.snap_id = 5;
        d.tick = sent.snap_tick;
        d.total = sent.snap_len;
        d.offset = off;
        uint32_t left = sent.snap_len - off;
        d.len = (uint16_t)(left < TAK_NET_SNAP_CHUNK ? left : TAK_NET_SNAP_CHUNK);
        d.data = sent.snap + off;
        n = TAK_Msg_SnapDataEncode(&d, msg, sizeof msg);
        ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 2000));
    }
    memset(&rebuilt, 0, sizeof rebuilt);
    NetSession_Tick(2000);
    sr_drain(c, &rebuilt);
    ASSERT_EQ_INT(1, rebuilt.results);
    ASSERT_EQ_INT(0, rebuilt.refusals);
    ASSERT_EQ_INT(1, NetSession_SnapshotPending());
    go.first_turn = 800;
    n = TAK_Msg_GoEncode(&go, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 2100));
    ASSERT_EQ_INT(1, c->resync);

    /* As main.c does it: the match goes on, so it is ended, not left. */
    TAK_Match_End();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    ASSERT_EQ_INT(0, MP_RebuildMatchWorld(&platform));
    ASSERT_EQ_INT(1, MP_RebuiltFromSnapshot());
    ASSERT_EQ_INT(0, Obj3D_GameFolderModels());
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, pl_run_loading(&platform, 900));
    ASSERT_EQ_INT(2400, (int)TAK_CmdQueue_Tick());
    /* The orders the snapshot's queue held come again with the turns. */
    ASSERT_EQ_INT(0, TAK_CmdQueue_Pending());
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    sr_turns(c, 800, 1200, 810, monarch_id, 2200);
    sr_run_to(c, &rebuilt, 3600);
    ASSERT_EQ_INT(0, rebuilt.refusals);
    for (int k = 2460 / 60 - 1; k < 3600 / 60; k++) {
        ASSERT(played.hash[k] != 0);
        ASSERT_EQ_INT((int)played.hash[k], (int)rebuilt.hash[k]);
    }

    tak_free(sent.snap);
    TAK_Match_End();
    NetSession_Disconnect();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    Settings_SetStr("RejoinMatch", "");
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Units of a kind a player has standing, by unit name. */
static int sm_count(int player, const char *name) {
    int def = Units_FindDefByName(name), n = 0, c = 0;
    const Unit *u = Units_GetActive(&n);
    for (int i = 0; i < n; i++)
        c += u[i].player_id == player && u[i].def_idx == def &&
             u[i].alive == UNIT_ALIVE_ACTIVE;
    return c;
}

/* King of the Hill in a match, built from START_GAME as a client builds
 * it: each seat starts with its start's units from the map's .crt and
 * no monarch, a rule sends a swordsman to its base every few seconds,
 * a world rebuilt from a snapshot part way through plays on with the
 * same hashes, the rules' timers included, and the other player's
 * machine computes the same battle. */
TEST(a_scripted_map_plays_its_script_in_a_match_and_through_a_snapshot) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    ASSERT_NOT_NULL(c);
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 21);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1000));
    TAK_MsgStartGame sg;
    memset(&sg, 0, sizeof sg);
    sg.match_id = 12;
    sg.seed = 777;
    sg.your_seat = 0;
    sg.turn_ticks = 3;
    snprintf(sg.map_name, sizeof sg.map_name, "King of the Hill");
    sg.options = TAK_ROOMOPT_LINE_OF_SIGHT | TAK_ROOMOPT_MAP_SCRIPT;
    sg.slot[0].kind = TAK_NSLOT_HUMAN;
    sg.slot[0].side = TAK_SIDE_ARAMON;
    sg.slot[0].team = 1;
    sg.slot[1].kind = TAK_NSLOT_HUMAN;
    sg.slot[1].side = TAK_SIDE_ARAMON;
    sg.slot[1].team = 2;
    sg.slot[1].colour = 1;
    sg.slot[2].kind = TAK_NSLOT_COMPUTER;
    sg.slot[2].side = TAK_SIDE_ARAMON;
    sg.slot[2].team = 3;
    sg.slot[2].colour = 2;
    n = TAK_Msg_StartGameEncode(&sg, msg, sizeof msg);
    ASSERT(n > 0);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1100));
    ASSERT_EQ_INT(0, MP_BeginMatchWorld(&platform, &c->start));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, pl_run_loading(&platform, 900));
    TAK_MsgGo go;
    go.first_turn = 0;
    n = TAK_Msg_GoEncode(&go, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 1200));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, pl_run_loading(&platform, 8));
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    /* Not a campaign mission: its units are the script's, so the
     * computer seats play as in any match. */
    ASSERT_EQ_INT(0, World_Get()->mission.objective_count);
    ASSERT_EQ_INT(0, World_Get()->mission.placement_count);
    /* The start's army, and no monarch: the script replaces the spawn. */
    for (int p = 1; p <= 2; p++) {
        if (end_find_monarch(p) >= 0) printf("(seat %d has a monarch) ", p);
        ASSERT(end_find_monarch(p) < 0);
        ASSERT_EQ_INT(4, sm_count(p, "ARAARCH"));
        ASSERT_EQ_INT(2, sm_count(p, "ARABROAD"));
        ASSERT_EQ_INT(2, sm_count(p, "ARAAT"));
        ASSERT_EQ_INT(1, sm_count(p, "NPCFLAG"));
        ASSERT_EQ_INT(0, sm_count(p, "ARASWORD"));
    }
    /* The second start's flag stands at ten times its hit points. */
    {
        int flag = Units_FindDefByName("NPCFLAG"), un = 0;
        const Unit *u = Units_GetActive(&un);
        for (int i = 0; i < un; i++)
            if (u[i].def_idx == flag && u[i].player_id == 2)
                ASSERT_EQ_INT(10 * u[i].max_health, u[i].health);
    }
    int32_t timer = 0;
    ASSERT_EQ_INT(0, MapScenario_DebugTimer(1, 1, &timer));
    ASSERT_EQ_INT(3, timer);

    /* A swordsman for each seat by its fourth second, in its base. */
    sr_turns(c, 0, 1200, UINT32_MAX, 0, 1300);
    static SnapRun sent, played, rebuilt;
    memset(&sent, 0, sizeof sent);
    sr_run_to(c, &sent, 300);
    ASSERT_EQ_INT(1, sm_count(1, "ARASWORD"));
    ASSERT_EQ_INT(1, sm_count(2, "ARASWORD"));
    {
        int sword = Units_FindDefByName("ARASWORD"), un = 0;
        const Unit *u = Units_GetActive(&un);
        for (int i = 0; i < un; i++) {
            if (u[i].def_idx != sword || u[i].player_id != 1) continue;
            int cx = u[i].world_x / 16, cz = u[i].world_y / 16;
            if (cx < 13 || cx > 19 || cz < 103 || cz > 109)
                printf("(seat 1's swordsman at cell %d,%d) ", cx, cz);
            ASSERT(cx >= 13 && cx <= 19 && cz >= 103 && cz <= 109);
        }
    }

    /* A snapshot taken between two of its rule's seconds. */
    sr_run_to(c, &sent, 600);
    c->snap_asked = 78;
    sr_run_to(c, &sent, 660);
    for (int i = 0; i < 64 && c->snap_out; i++) {
        (void)TAK_NetClient_SnapshotPump(c, 1u << 20);
        sr_drain(c, &sent);
    }
    ASSERT_EQ_INT(660, (int)sent.snap_tick);
    memset(&played, 0, sizeof played);
    sr_run_to(c, &played, 1800);
    int swords1 = sm_count(1, "ARASWORD");
    ASSERT(swords1 >= 4);
    ASSERT_EQ_INT(0, MapScenario_DebugTimer(1, 1, &timer));
    int32_t timer_played = timer;

    for (uint32_t off = 0; off < sent.snap_len; off += TAK_NET_SNAP_CHUNK) {
        TAK_MsgSnapData d;
        d.snap_id = 6;
        d.tick = sent.snap_tick;
        d.total = sent.snap_len;
        d.offset = off;
        uint32_t left = sent.snap_len - off;
        d.len = (uint16_t)(left < TAK_NET_SNAP_CHUNK ? left : TAK_NET_SNAP_CHUNK);
        d.data = sent.snap + off;
        n = TAK_Msg_SnapDataEncode(&d, msg, sizeof msg);
        ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 2000));
    }
    memset(&rebuilt, 0, sizeof rebuilt);
    NetSession_Tick(2000);
    sr_drain(c, &rebuilt);
    ASSERT_EQ_INT(1, rebuilt.results);
    ASSERT_EQ_INT(0, rebuilt.refusals);
    go.first_turn = 220;
    n = TAK_Msg_GoEncode(&go, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 2100));
    TAK_Match_End();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    ASSERT_EQ_INT(0, MapScenario_Active());
    ASSERT_EQ_INT(0, MP_RebuildMatchWorld(&platform));
    ASSERT_EQ_INT(1, MP_RebuiltFromSnapshot());
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, pl_run_loading(&platform, 900));
    ASSERT_EQ_INT(660, (int)TAK_CmdQueue_Tick());
    ASSERT_EQ_INT(1, MapScenario_Active());
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    sr_turns(c, 220, 1200, UINT32_MAX, 0, 2200);
    sr_run_to(c, &rebuilt, 1800);
    ASSERT_EQ_INT(0, rebuilt.refusals);
    for (int k = 720 / 60 - 1; k < 1800 / 60; k++) {
        ASSERT(played.hash[k] != 0);
        ASSERT_EQ_INT((int)played.hash[k], (int)rebuilt.hash[k]);
    }
    ASSERT_EQ_INT(swords1, sm_count(1, "ARASWORD"));
    ASSERT_EQ_INT(0, MapScenario_DebugTimer(1, 1, &timer));
    ASSERT_EQ_INT(timer_played, timer);

    /* The second seat's machine, from the same START_GAME. */
    TAK_Match_End();
    NetSession_Disconnect();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    NetSession_BeginWithoutLink("Other");
    c = NetSession_Client();
    ASSERT_NOT_NULL(c);
    n = sg_encode_welcome(msg, sizeof msg, 22);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 3000));
    sg.your_seat = 1;
    n = TAK_Msg_StartGameEncode(&sg, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 3100));
    ASSERT_EQ_INT(0, MP_BeginMatchWorld(&platform, &c->start));
    ASSERT_EQ_INT(2, Units_LocalPlayer());
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, pl_run_loading(&platform, 900));
    go.first_turn = 0;
    n = TAK_Msg_GoEncode(&go, msg, sizeof msg);
    ASSERT_EQ_INT(0, TAK_NetClient_OnMessage(c, msg, n, 3200));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, pl_run_loading(&platform, 8));
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    sr_turns(c, 0, 1200, UINT32_MAX, 0, 3300);
    static SnapRun other;
    memset(&other, 0, sizeof other);
    sr_run_to(c, &other, 1800);
    for (int k = 0; k < 1800 / 60; k++) {
        uint32_t want = played.hash[k] ? played.hash[k] : sent.hash[k];
        ASSERT(want != 0);
        ASSERT_EQ_INT((int)want, (int)other.hash[k]);
    }

    tak_free(sent.snap);
    TAK_Match_End();
    NetSession_Disconnect();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    Settings_SetStr("RejoinMatch", "");
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A beaten seat's match played as frames, the monarch falling at one
 * second. look_around presses Tab, scrolls and clicks as a watcher does.
 * Fills hash[k] with the hash it reported for tick 60 * (k + 1) and
 * says whether it gave its seat up to watch. */
#define BW_HASHES 16
/* What the plain run sees of the beaten seat once its hashes are in. */
typedef struct BwWatch {
    int eliminated, left, local_result, game_over, fallen, sees_all;
    int ran, ran_over, tab1_sees_all, tab1_local, tab2_local, submit, unsent;
    int live, foes;
} BwWatch;

static int beaten_watch_run(TAK_Platform *platform, int look_around,
                            uint32_t hash[BW_HASHES], int *resigned,
                            BwWatch *watch) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "Angvir's Maze", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 0;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    cfg.players[2].kind = TAK_SLOT_AI;
    cfg.players[2].side = TAK_SIDE_VERUNA;
    cfg.players[2].team = 3;
    cfg.players[2].color = 2;
    if (World_BeginLoad(platform, &cfg, cfg.map_name, "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    NetSession_BeginWithoutLink("Player");
    TAK_NetClient *c = NetSession_Client();
    uint8_t msg[TAK_NET_FRAME_MAX];
    size_t n = sg_encode_welcome(msg, sizeof msg, 21);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1000);
    n = pl_encode_start(msg, sizeof msg, 0);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1100);
    if (pl_run_loading(platform, 900) != GAMESTATE_GAME_LOADING) return -1;
    TAK_MsgGo go;
    go.first_turn = 0;
    n = TAK_Msg_GoEncode(&go, msg, sizeof msg);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1200);
    if (pl_run_loading(platform, 8) != GAMESTATE_IN_GAME) return -1;
    if (InGame_Init(platform) != 0) return -1;

    TAK_MsgTurn turn;
    memset(&turn, 0, sizeof turn);
    turn.empty_run = 40;
    n = TAK_Msg_TurnEncode(&turn, msg, sizeof msg);
    (void)TAK_NetClient_OnMessage(c, msg, n, 1300);
    uint32_t next_turn = 40;
    (void)TAK_Match_Pump();
    InGame_DebugRunSimTicks(60);
    int monarch = end_find_monarch(1);
    if (monarch < 0 || Units_DebugKillHandle(monarch) != monarch) return -1;

    memset(hash, 0, BW_HASHES * sizeof hash[0]);
    *resigned = 0;
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 6;
    for (int frame = 0; frame < 220 && TAK_CmdQueue_Tick() < 60u * BW_HASHES; frame++) {
        turn.turn = next_turn;
        turn.empty_run = 2;
        next_turn += 2;
        n = TAK_Msg_TurnEncode(&turn, msg, sizeof msg);
        (void)TAK_NetClient_OnMessage(c, msg, n, 1400 + (uint64_t)frame * 100);
        if (look_around) {
            InGame_DebugMouse(1, 40 + (frame * 37) % 560, 30 + (frame * 23) % 400,
                              frame % 7 == 0 ? SDL_BUTTON_LMASK : 0);
            if (frame % 9 == 0) InGame_DebugKeyFrame(SDL_SCANCODE_TAB, NULL);
            else if (frame % 9 == 3) InGame_DebugKeyFrame(SDL_SCANCODE_RIGHT, NULL);
            else if (frame % 9 == 6) InGame_DebugKeyFrame(SDL_SCANCODE_DOWN, NULL);
            else InGame_DebugKeyFrame(0, NULL);
        }
        timer.accumulator = timer.sim_dt * 6.0;
        (void)InGame_Tick(platform, &timer);
        uint8_t out[TAK_NET_FRAME_MAX];
        size_t got;
        while ((got = TAK_NetClient_TakeMessage(c, out, sizeof out)) > 0) {
            TAK_NetFrame f;
            if (TAK_Net_Split(out, got, &f) != 0) continue;
            TAK_MsgAck a;
            TAK_MsgRoomEdit e;
            if (f.type == TAK_MSG_ACK && TAK_Msg_AckDecode(&a, f.payload, f.payload_len) == 0 &&
                a.hash_tick != TAK_NET_NO_HASH && a.hash_tick % 60 == 0 && a.hash_tick > 0 &&
                a.hash_tick / 60 <= BW_HASHES)
                hash[a.hash_tick / 60 - 1] = (uint32_t)a.state_hash;
            if (f.type == TAK_MSG_ROOM_EDIT &&
                TAK_Msg_RoomEditDecode(&e, f.payload, f.payload_len) == 0 &&
                e.field == TAK_EDIT_WATCH)
                (*resigned)++;
        }
    }
    InGame_DebugMouse(0, 0, 0, 0);
    int reached = (int)TAK_CmdQueue_Tick();
    if (watch) {
        /* Its army went as in a skirmish, and the battle runs on for it on
         * the server's turns, over the whole map with no fog. Tab walks
         * the players' views as for a watcher, and the seat sends no
         * further order. */
        GameWorld *world = World_Get();
        int unit_count = 0;
        const Unit *units = Units_GetActive(&unit_count);
        watch->left = 0;
        for (int i = 0; i < unit_count; i++)
            if (units[i].player_id == 1 && units[i].alive == UNIT_ALIVE_ACTIVE) watch->left++;
        watch->eliminated = world->stats[1].eliminated;
        watch->live = TAK_Match_IsLive();
        watch->foes = Units_PlayersAreEnemies(2, 3);
        watch->local_result = world->skirmish_local_result;
        watch->game_over = world->skirmish_game_over;
        watch->fallen = fallen_lines_for(1);
        watch->sees_all = Fog_SeesAll();
        turn.turn = next_turn;
        turn.empty_run = 100;
        n = TAK_Msg_TurnEncode(&turn, msg, sizeof msg);
        (void)TAK_NetClient_OnMessage(c, msg, n, 90000);
        (void)TAK_Match_Pump();
        int from = world->skirmish_elapsed_ticks;
        InGame_DebugRunSimTicks(240);
        watch->ran = world->skirmish_elapsed_ticks - from;
        watch->ran_over = world->skirmish_game_over;
        InGame_DebugKeyFrame(SDL_SCANCODE_TAB, NULL);
        InGame_DebugKeyFrame(0, NULL);
        watch->tab1_sees_all = Fog_SeesAll();
        watch->tab1_local = Units_LocalPlayer();
        InGame_DebugKeyFrame(SDL_SCANCODE_TAB, NULL);
        InGame_DebugKeyFrame(0, NULL);
        watch->tab2_local = Units_LocalPlayer();
        TAK_GameCommand cmd;
        memset(&cmd, 0, sizeof cmd);
        cmd.type = TAK_CMD_STOP;
        watch->submit = TAK_Match_SubmitLocal(&cmd);
        watch->unsent = (int)TAK_Match_Unsent();
    }
    TAK_Match_End();
    NetSession_Disconnect();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    Settings_SetStr("RejoinMatch", "");
    return reached;
}

/* What a beaten seat does while it watches is the view's alone: Tab,
 * the camera and the mouse leave the battle where the plain run left
 * it, hash for hash, and the seat is given up to watch once. The plain
 * run then checks what the beaten seat sees as it watches. */
TEST(a_beaten_seat_looking_around_keeps_the_battles_hash) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    uint32_t plain[BW_HASHES], looked[BW_HASHES];
    int resigned_plain = 0, resigned_looked = 0;
    BwWatch watch;
    memset(&watch, 0, sizeof watch);
    watch.eliminated = -1;
    int reached_plain = beaten_watch_run(&platform, 0, plain, &resigned_plain, &watch);
    int reached_looked = beaten_watch_run(&platform, 1, looked, &resigned_looked, NULL);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
    printf("(ticks %d and %d) ", reached_plain, reached_looked);
    ASSERT(reached_plain >= 60 * BW_HASHES);
    ASSERT(reached_looked >= 60 * BW_HASHES);
    for (int k = 0; k < BW_HASHES; k++) {
        ASSERT(plain[k] != 0);
        ASSERT_EQ_INT((int)plain[k], (int)looked[k]);
    }
    ASSERT_EQ_INT(1, resigned_plain);
    ASSERT_EQ_INT(1, resigned_looked);
    /* A seat beaten in a match stays to watch the rest of it. */
    ASSERT_EQ_INT(1, watch.live);
    ASSERT_EQ_INT(1, watch.foes);
    ASSERT_EQ_INT(1, watch.eliminated);
    ASSERT_EQ_INT(0, watch.left);
    ASSERT_EQ_INT(-1, watch.local_result);
    ASSERT_EQ_INT(0, watch.game_over);
    ASSERT_EQ_INT(1, watch.fallen);
    ASSERT_EQ_INT(1, watch.sees_all);
    ASSERT_EQ_INT(240, watch.ran);
    ASSERT_EQ_INT(0, watch.ran_over);
    /* Tab looks through the first seat's eyes, then the next. */
    ASSERT_EQ_INT(0, watch.tab1_sees_all);
    ASSERT_EQ_INT(1, watch.tab1_local);
    ASSERT_EQ_INT(2, watch.tab2_local);
    /* And it gives no order, whoever's view it looks through. */
    ASSERT_EQ_INT(-1, watch.submit);
    ASSERT_EQ_INT(0, watch.unsent);
}

/* Monarch Expendable on: the original keeps a player in the battle
 * while any unit of theirs remains, a lone lodestone included, because
 * the verdict reads the live-unit count the unit records maintain
 * (legacy:226969, legacy:227378, legacy:240018). Defeat comes with the
 * last unit. */
TEST(skirmish_expendable_player_stands_until_the_last_unit) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 1;
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));

    int local_monarch = end_find_monarch(1);
    ASSERT(local_monarch >= 0);
    int lode_def = Units_FindDefByName("ARALODE");
    ASSERT(lode_def >= 0);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int lode = Units_Spawn(lode_def, 1, cfg.players[0].color,
                           units[local_monarch].world_x + 96,
                           units[local_monarch].world_y + 96);
    ASSERT(lode >= 0);
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    ASSERT_EQ_INT(local_monarch, Units_DebugKillHandle(local_monarch));
    ASSERT_EQ_INT(0, world->stats[1].eliminated);
    InGame_DebugRunSimTicks(240);
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    units = Units_GetActive(&n);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, units[lode].alive);

    ASSERT_EQ_INT(lode, Units_DebugKillHandle(lode));
    for (int t = 0; t < 40 && !world->skirmish_game_over; t++) {
        InGame_DebugRunSimTicks(30);
    }
    ASSERT_EQ_INT(1, world->skirmish_game_over);
    ASSERT_EQ_INT(-1, world->skirmish_local_result);
    ASSERT_EQ_STR("Defeat", world->skirmish_end_reason);
    ASSERT_EQ_INT(0, end_units_left(1));

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Destroying a frame that is still being built earns the killer and
 * its player nothing: no rank, no tally, no kill and no score. A
 * finished kill still does (legacy:227307-227326). */
TEST(an_unfinished_kill_earns_nothing) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 0;
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));
    int hero = end_find_monarch(1);
    ASSERT(hero >= 0);
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    int tower_def = Units_FindDefByName("ARAAT");
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(tower_def >= 0);
    ASSERT(sword_def >= 0);
    int32_t sx = 0, sy = 0;
    ASSERT(corpse_find_clear_ground(world, u[hero].world_x + 320,
                                    u[hero].world_y, 200, &sx, &sy));
    int frame = Units_BeginBuildingForUnit(hero, tower_def, sx, sy);
    ASSERT(frame >= 0);
    u = Units_GetActive(&n);
    ASSERT_EQ_INT(1, (int)u[frame].under_construction);
    int killer = Units_Spawn(sword_def, 2, cfg.players[1].color, sx + 56, sy);
    ASSERT(killer >= 0);
    int kills0 = world->stats[2].kills;
    int score0 = world->stats[2].score;
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);

    Units_CommandAttackUnit(killer, frame);
    int unfinished = 1;
    for (int i = 0; i < 900; i++) {
        u = Units_GetActive(&n);
        if (u[frame].alive != UNIT_ALIVE_ACTIVE) break;
        unfinished = u[frame].under_construction;
        timer.accumulator = timer.sim_dt;
        InGame_Tick(&platform, &timer);
    }
    u = Units_GetActive(&n);
    ASSERT(u[frame].alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(1, unfinished);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, u[killer].alive);
    ASSERT_EQ_INT(0, (int)u[killer].kills);
    ASSERT_EQ_INT(0, (int)u[killer].experience_pts);
    ASSERT_EQ_INT(kills0, world->stats[2].kills);
    ASSERT_EQ_INT(score0, world->stats[2].score);

    /* The same killer finishing a built unit is credited. */
    int prey = Units_Spawn(sword_def, 1, 0, u[killer].world_x + 48,
                           u[killer].world_y);
    ASSERT(prey >= 0);
    Units_DebugSetAggro(prey, UNIT_AGGRO_PASSIVE);
    Units_SetHealthPercent(prey, 1);
    Units_CommandAttackUnit(killer, prey);
    for (int i = 0; i < 900; i++) {
        u = Units_GetActive(&n);
        if (u[prey].alive != UNIT_ALIVE_ACTIVE) break;
        timer.accumulator = timer.sim_dt;
        InGame_Tick(&platform, &timer);
    }
    u = Units_GetActive(&n);
    ASSERT(u[prey].alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(1, (int)u[killer].kills);
    ASSERT(u[killer].experience_pts > 0);
    ASSERT_EQ_INT(kills0 + 1, world->stats[2].kills);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A closed slot can still own units, as the campaign's third to eighth
 * armies do. Their side's sight must be refreshed, or an idle unit of
 * theirs never picks a target (legacy:20511-20545). */
TEST(idle_units_of_a_closed_slot_see_their_foes) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(1, cfg.line_of_sight);
    ASSERT_EQ_INT((int)TAK_SLOT_CLOSED, (int)cfg.players[2].kind);
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(sword_def >= 0);
    int32_t sx = 0, sy = 0;
    ASSERT(corpse_find_clear_ground(world, u[0].world_x + 640, u[0].world_y,
                                    200, &sx, &sy));
    int foe = Units_Spawn(sword_def, 1, 0, sx, sy);
    int third = Units_Spawn(sword_def, 3, 2, sx + 56, sy);
    ASSERT(foe >= 0);
    ASSERT(third >= 0);
    Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(third, UNIT_AGGRO_OFFENSIVE);
    ASSERT(Units_PlayersWithUnits() & (1u << 3));
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    int took = 0;
    for (int i = 0; i < 240 && !took; i++) {
        timer.accumulator = timer.sim_dt;
        InGame_Tick(&platform, &timer);
        u = Units_GetActive(&n);
        took = u[third].target >= 0 && u[third].target < n &&
               u[u[third].target].player_id == 1;
    }
    ASSERT(took);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A simulation guard for the Line of Sight off drawing. An idle unit
 * takes a foe whatever its side's explored map says, since the original
 * fills the sight map in that mode (legacy:167211-167219) and the idle
 * search reads only that. With the option on the same foe on ground the
 * side has not seen is left alone. */
TEST(los_off_idle_search_ignores_the_explored_map) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(1, cfg.line_of_sight);
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(sword_def >= 0);
    int32_t sx = 0, sy = 0;
    ASSERT(corpse_find_clear_ground(world, u[0].world_x + 640, u[0].world_y,
                                    200, &sx, &sy));
    int foe = Units_Spawn(sword_def, 1, 0, sx, sy);
    int hunter = Units_Spawn(sword_def, 3, 2, sx + 56, sy);
    ASSERT(foe >= 0);
    ASSERT(hunter >= 0);
    Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(hunter, UNIT_AGGRO_OFFENSIVE);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    const size_t cells = (size_t)world->fog_w * (size_t)world->fog_h;

    /* The hunter's side is kept blind: its map is wiped before every
     * tick, so the foe's ground is never seen or explored. */
    int took = 0;
    for (int i = 0; i < 120 && !took; i++) {
        memset(world->fog_layers[3], TAK_FOG_UNEXPLORED, cells);
        timer.accumulator = timer.sim_dt;
        InGame_Tick(&platform, &timer);
        u = Units_GetActive(&n);
        took = u[hunter].target >= 0 && u[hunter].target < n &&
               u[u[hunter].target].player_id == 1;
    }
    ASSERT_EQ_INT(0, took);

    world->cfg.line_of_sight = 0;
    for (int i = 0; i < 240 && !took; i++) {
        memset(world->fog_layers[3], TAK_FOG_UNEXPLORED, cells);
        timer.accumulator = timer.sim_dt;
        InGame_Tick(&platform, &timer);
        u = Units_GetActive(&n);
        took = u[hunter].target >= 0 && u[hunter].target < n &&
               u[u[hunter].target].player_id == 1;
    }
    ASSERT(took);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}


/* A unit's own kills show in the sidebar for your units, hidden at
 * zero (legacy:152496-152506). Reported from play: no kill count. */
/* In the in-game sidebar a static fits its art to its cell. The 64x41
 * unit portrait frame belongs in its 48x36 UnitImage cell and each gauge
 * in its 97x2 cell. Drawing every widget's art at its own size spread the
 * portrait frame over the unit's name and gauges. Reported from the
 * browser with a barracks selected. */
TEST(hud_static_art_fits_its_cell) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));
    int hero = end_find_monarch(1);
    ASSERT(hero >= 0);
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    int keep_def = Units_FindDefByName("ARAKEEP");
    ASSERT(keep_def >= 0);
    int keep = Units_Spawn(keep_def, 1, cfg.players[0].color,
                           u[hero].world_x + 200, u[hero].world_y);
    ASSERT(keep >= 0);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    Units_SelectSingle(keep);
    timer.accumulator = 0.0;
    InGame_Tick(&platform, &timer);

    GUIRuntime *rt = HUD_DebugRuntime();
    ASSERT_NOT_NULL(rt);
    int checked = 0, portrait = 0;
    int count = GUIRuntime_NumWidgets(rt);
    for (int i = 0; i < count; i++) {
        const GUIWidget *w = GUIRuntime_WidgetAt(rt, i);
        SDL_Rect r;
        if (!w || w->type != GUI_WT_LABEL) continue;
        if (w->rect.w <= 0 || w->rect.h <= 0) continue;
        if (GUIRuntime_WidgetDrawRect(rt, i, &r) != 0) continue;
        if (r.w != w->rect.w || r.h != w->rect.h)
            printf("(%s art %dx%d in a %dx%d cell) ", w->name,
                   r.w, r.h, w->rect.w, w->rect.h);
        ASSERT_EQ_INT(w->rect.w, r.w);
        ASSERT_EQ_INT(w->rect.h, r.h);
        checked++;
        if (strcmp(w->name, "UnitImage") == 0) portrait = 1;
    }
    ASSERT(portrait);
    ASSERT(checked >= 3);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Issue #112. The three magic buttons are radio buttons, one per
 * weapon slot, and a click anywhere on one makes that slot the current
 * weapon at once (legacy:151481-151530, legacy:153147-153180). The
 * third was bound to a targeting cursor instead, so a click on it
 * armed a world click and never selected the weapon. */
TEST(hud_magic_buttons_select_their_weapon_anywhere_on_the_art) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));
    int hero = end_find_monarch(1);
    ASSERT(hero >= 0);
    int n = 0;
    const Unit *u = Units_GetActive(&n);
    const UnitDef *hd = Units_GetDef(u[hero].def_idx);
    ASSERT_NOT_NULL(hd);
    ASSERT_EQ_INT(3, hd->num_weapons);
    ASSERT(hd->cap_flags & UNIT_CAP_W_SWITCH);
    /* A caster's reserve is set up on its first tick. */
    Units_TickEngines();
    float mana = 0.0f, mana_max = 0.0f;
    ASSERT_EQ_INT(1, Units_GetMana(hero, &mana, &mana_max));
    ASSERT(mana_max >= (float)hd->weapons[2].mana_per_shot);
    Units_DebugSetMana(hero, mana_max);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    Units_SelectSingle(hero);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));

    GUIRuntime *rt = HUD_DebugRuntime();
    ASSERT_NOT_NULL(rt);
    static const char *const names[3] = {
        "PrimaryWeapon", "SecondaryWeapon", "SpecialWeapon"
    };
    static const int modes[3] = {
        HUD_CMD_W_PRIMARY, HUD_CMD_W_SECONDARY, HUD_CMD_W_SET_SPEC
    };
    for (int i = 2; i >= 0; i--) {
        const GUIWidget *w = GUIRuntime_WidgetByName(rt, names[i]);
        ASSERT_NOT_NULL(w);
        /* The sensitive rect is the drawn art, nothing beside it. */
        SDL_Rect art = TAK_Platform_CanvasRectToWindow(&platform, w->rect);
        SDL_Rect btn;
        ASSERT_EQ_INT(1, HUD_GetActionButtonRect(modes[i], &btn));
        ASSERT_EQ_INT(art.x, btn.x);
        ASSERT_EQ_INT(art.y, btn.y);
        ASSERT_EQ_INT(art.w, btn.w);
        ASSERT_EQ_INT(art.h, btn.h);
        const int px[5] = { art.x + 1, art.x + art.w - 2, art.x + 1,
                            art.x + art.w - 2, art.x + art.w / 2 };
        const int py[5] = { art.y + 1, art.y + 1, art.y + art.h - 2,
                            art.y + art.h - 2, art.y + art.h / 2 };
        for (int k = 0; k < 5; k++) {
            /* Start on another slot so every click proves itself. */
            ASSERT_EQ_INT(1, Units_OrderSetWeaponSlot(hero, (i + 1) % 3));
            ASSERT_EQ_INT(1, HUD_HandleSidebarClick(px[k], py[k], &platform));
            TAK_CmdQueue_Run();
            ASSERT_EQ_INT(i, Units_GetSelectedWeaponSlot());
            /* No cursor is armed: the button is the whole order. */
            ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
        }
        timer.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
        for (int j = 0; j < 3; j++)
            ASSERT_EQ_INT(j == i ? 1 : 2, HUD_WeaponButtonState(j));
    }

    /* A magic the unit cannot pay for is drawn disabled and its button
     * takes no click (legacy:151820-151900, legacy:329637-329640). The
     * first magic is free and the third is not. */
    ASSERT_EQ_INT(0, (int)hd->weapons[0].mana_per_shot);
    ASSERT(hd->weapons[2].mana_per_shot > 0);
    ASSERT_EQ_INT(0, Units_GetSelectedWeaponSlot());
    Units_DebugSetMana(hero, 0.0f);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(1, HUD_WeaponButtonState(0));
    ASSERT_EQ_INT(0, HUD_WeaponButtonState(2));
    SDL_Rect btn;
    ASSERT_EQ_INT(1, HUD_GetActionButtonRect(HUD_CMD_W_SET_SPEC, &btn));
    int cx = btn.x + btn.w / 2, cy = btn.y + btn.h / 2;
    /* The click lands on the sidebar and does nothing. */
    ASSERT_EQ_INT(1, HUD_HandleSidebarClick(cx, cy, &platform));
    TAK_CmdQueue_Run();
    ASSERT_EQ_INT(0, Units_GetSelectedWeaponSlot());
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    /* With the mana there it wakes. */
    Units_DebugSetMana(hero, mana_max);
    timer.accumulator = 0.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(2, HUD_WeaponButtonState(2));
    ASSERT_EQ_INT(1, HUD_HandleSidebarClick(cx, cy, &platform));
    TAK_CmdQueue_Run();
    ASSERT_EQ_INT(2, Units_GetSelectedWeaponSlot());

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Cursor textures belong to the renderer that made them. A second
 * renderer in one process gets its own set. */
TEST(hud_cursors_belong_to_the_renderer_that_made_them) {
    TAK_Platform first;
    int boot_rc = corpse_boot(&first);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    ASSERT_EQ_INT(0, InGame_Init(&first));
    ASSERT_EQ_INT(1, HUD_CursorFrameCount(HUD_CUR_NORMAL));
    ASSERT_EQ_INT((int)first.renderer_gen, (int)HUD_DebugCursorGen());
    uint32_t first_gen = first.renderer_gen;
    InGame_Shutdown();
    corpse_shutdown(&first);

    TAK_Platform platform;
    boot_rc = corpse_boot(&platform);
    if (boot_rc == 1) return;
    ASSERT_EQ_INT(0, boot_rc);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    ASSERT((int)platform.renderer_gen != (int)first_gen);
    ASSERT_EQ_INT((int)platform.renderer_gen, (int)HUD_DebugCursorGen());
    ASSERT_EQ_INT(1, HUD_DrawCursorById(&platform, HUD_CUR_NORMAL, 20, 20));
    ASSERT_EQ_INT(20, HUD_CursorFrameCount(HUD_CMD_PATROL));
    ASSERT_EQ_INT(1, HUD_DrawCursorById(&platform, HUD_CMD_PATROL, 80, 80));
    InGame_Shutdown();
    corpse_shutdown(&platform);
}

/* The rank shield in the bottom panel: level times three over the cap
 * of ten picks bronze, silver or gold, nothing below level 4, for any
 * unit but a noveteran monarch (legacy:152439-152450,
 * legacy:232939-232941). It sits on the portrait's corner and shows. */
TEST(hud_rank_shield_follows_the_units_rank) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));
    int hero = end_find_monarch(1);
    ASSERT(hero >= 0);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(sword_def >= 0);
    int mine = Units_Spawn(sword_def, 1, cfg.players[0].color,
                           units[hero].world_x + 64, units[hero].world_y);
    int theirs = Units_Spawn(sword_def, 2, cfg.players[1].color,
                             units[hero].world_x + 128, units[hero].world_y);
    ASSERT(mine >= 0);
    ASSERT(theirs >= 0);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);

    static const int ranks[]  = { 0, 3, 4, 6, 7, 9, 10 };
    static const int frames[] = { -1, -1, 0, 0, 1, 1, 2 };
    Units_SelectSingle(mine);
    SDL_Surface *canvas = UI_Offscreen();
    uint32_t *bare = (uint32_t *)malloc((size_t)canvas->w * (size_t)canvas->h * 4u);
    ASSERT_NOT_NULL(bare);
    for (int i = 0; i < (int)(sizeof(ranks) / sizeof(ranks[0])); i++) {
        Units_DebugSetVeteranLevel(mine, ranks[i]);
        ASSERT_EQ_INT(ranks[i], Units_GetVeteranLevel(mine));
        timer.accumulator = 0.0;
        InGame_Tick(&platform, &timer);
        if (frames[i] < 0) {
            ASSERT_EQ_INT(1, HUD_WidgetHidden("Experience"));
            for (int y = 0; y < canvas->h; y++)
                memcpy(bare + (size_t)y * canvas->w,
                       (const uint8_t *)canvas->pixels + (size_t)y * canvas->pitch,
                       (size_t)canvas->w * 4u);
        } else {
            ASSERT_EQ_INT(0, HUD_WidgetHidden("Experience"));
            ASSERT_EQ_INT(frames[i], HUD_WidgetFrame("Experience"));
            /* The shield shows on the portrait's corner, not under it. */
            const GUIWidget *pic = GUIRuntime_WidgetByName(HUD_DebugRuntime(), "UnitImage");
            ASSERT_NOT_NULL(pic);
            int diff = 0;
            for (int y = pic->rect.y; y < pic->rect.y + pic->rect.h && y < canvas->h; y++) {
                const uint32_t *row = (const uint32_t *)((const uint8_t *)canvas->pixels +
                                                         (size_t)y * canvas->pitch);
                for (int x = pic->rect.x; x < pic->rect.x + pic->rect.w && x < canvas->w; x++)
                    diff += row[x] != bare[y * canvas->w + x];
            }
            ASSERT(diff > 40);
        }
    }
    free(bare);

    /* The monarch is noveteran and never ranks, whatever its XP. */
    const UnitDef *kd = Units_GetDef(units[hero].def_idx);
    ASSERT_NOT_NULL(kd);
    ASSERT_EQ_INT(1, kd->noveteran);
    Units_DebugSetVeteranLevel(hero, 5);
    ASSERT_EQ_INT(0, Units_GetVeteranLevel(hero));
    Units_SelectSingle(hero);
    timer.accumulator = 0.0;
    InGame_Tick(&platform, &timer);
    ASSERT_EQ_INT(1, HUD_WidgetHidden("Experience"));

    Units_DebugSetVeteranLevel(theirs, 5);
    Units_SelectSingle(theirs);
    timer.accumulator = 0.0;
    InGame_Tick(&platform, &timer);
    ASSERT_EQ_INT(0, HUD_WidgetHidden("Experience"));
    ASSERT_EQ_INT(0, HUD_WidgetFrame("Experience"));

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Where a cannoneer's first shell starts and where it goes off under an
 * attack-ground order. */
typedef struct ShellTrace {
    int     seen, hit;
    float   first_dist;    /* px from the shooter, first tick in flight */
    float   first_up;      /* height over the ground under it then */
    int32_t hit_x, hit_y;
    float   hit_h;
} ShellTrace;

static float trace_dist(int32_t ax, int32_t ay, int32_t bx, int32_t by) {
    float dx = (float)(ax - bx), dy = (float)(ay - by);
    return sqrtf(dx * dx + dy * dy);
}

static void trace_cannoneer_ground_shot(TAK_Platform *platform,
                                        int32_t sx, int32_t sy,
                                        int32_t gx, int32_t gy,
                                        ShellTrace *tr) {
    memset(tr, 0, sizeof(*tr));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    int def = Units_FindDefByName("ARACAN");
    ASSERT(def >= 0);
    int can = Units_Spawn(def, 1, 0, sx, sy);
    ASSERT(can >= 0);
    Units_SelectSingle(can);
    Units_CommandAttackGroundSelected(gx, gy);
    Units_SelectSingle(-1);
    Timer timer;
    Timer_Init(&timer);
    int slot = -1;
    int32_t last_x = 0, last_y = 0;
    for (int i = 0; i < 1200 && !tr->hit; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(platform, &timer));
        int np = 0;
        const Projectile *ps = Units_GetProjectiles(&np);
        if (slot < 0) {
            for (int k = 0; k < np; k++) {
                if (!ps[k].alive || ps[k].is_beam || ps[k].shooter != can)
                    continue;
                slot = k;
                tr->seen = 1;
                tr->first_dist = trace_dist(ps[k].world_x, ps[k].world_y,
                                            sx, sy);
                tr->first_up = ps[k].height - (float)Terrain_SampleHeight(
                    world, ps[k].world_x, ps[k].world_y);
                last_x = ps[k].world_x;
                last_y = ps[k].world_y;
                break;
            }
            continue;
        }
        if (slot < np && ps[slot].alive) {
            last_x = ps[slot].world_x;
            last_y = ps[slot].world_y;
            continue;
        }
        /* Gone this tick. Its impact effect marks the spot. */
        int ne = 0;
        const ProjectileEffect *fx = Units_GetProjectileEffects(&ne);
        int64_t best = -1;
        for (int k = 0; k < ne; k++) {
            if (!fx[k].alive || fx[k].age_ticks != 0) continue;
            int64_t ex = fx[k].world_x - last_x, ey = fx[k].world_y - last_y;
            int64_t d2 = ex * ex + ey * ey;
            if (best >= 0 && d2 >= best) continue;
            best = d2;
            tr->hit_x = fx[k].world_x;
            tr->hit_y = fx[k].world_y;
            tr->hit_h = (float)fx[k].height;
        }
        if (best < 0) {
            tr->hit_x = last_x;
            tr->hit_y = last_y;
            tr->hit_h = -1.0f;
        }
        tr->hit = 1;
    }
    fprintf(stderr, "shell from %d,%d at %d,%d: first %.1f px out %.1f up, "
            "off at %d,%d h=%.1f (%.1f px from the shooter, %.1f from the "
            "aim)\n", sx, sy, gx, gy, tr->first_dist, tr->first_up,
            tr->hit_x, tr->hit_y, tr->hit_h,
            trace_dist(tr->hit_x, tr->hit_y, sx, sy),
            trace_dist(tr->hit_x, tr->hit_y, gx, gy));
    Units_DebugRemove(can);
}

/* A shell leaves the piece QueryWeapon names, which on ARACAN stands
 * clear of the hull and well above the dirt (legacy:246594-246598,
 * :185941-185948). */
#define SHELL_FIRST_DIST_MIN 40.0f
#define SHELL_FIRST_UP_MIN   10.0f

/* A cannoneer's shell leaves the muzzle and, on flat ground and uphill,
 * comes down on the aim point inside the cannon's areaofeffect. On a
 * plateau shooting at low ground behind the lip, the original solves
 * the low arc on the line from the muzzle (legacy:249230-249245,
 * :246535-246562) and tests the shell against the lowest corner of its
 * cell on every step (legacy:245463-245470), so the shell digs into the
 * plateau well short of the aim point. */
TEST(cannoneer_downhill_shell_lands_where_the_original_does) {
    if (setup_vfs() != 0) { printf("SKIP (no data dir) "); return; }
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, gates_setup_world(&platform, &world));
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    ShellTrace tr;

    ASSERT_EQ_INT(200, Terrain_SampleHeight(world, 2544, 680));
    ASSERT_EQ_INT(200, Terrain_SampleHeight(world, 2864, 680));
    trace_cannoneer_ground_shot(&platform, 2544, 680, 2864, 680, &tr);
    if (_tf_current_failed) goto done;
    ASSERT(tr.seen);
    ASSERT(tr.first_dist >= SHELL_FIRST_DIST_MIN);
    ASSERT(tr.first_up >= SHELL_FIRST_UP_MIN);
    ASSERT(tr.hit);
    ASSERT(trace_dist(tr.hit_x, tr.hit_y, 2864, 680) <= 90.0f);

    ASSERT_EQ_INT(200, Terrain_SampleHeight(world, 840, 3368));
    ASSERT(Terrain_SampleHeight(world, 1160, 3368) >= 240);
    trace_cannoneer_ground_shot(&platform, 840, 3368, 1160, 3368, &tr);
    if (_tf_current_failed) goto done;
    ASSERT(tr.seen);
    ASSERT(tr.first_dist >= SHELL_FIRST_DIST_MIN);
    ASSERT(tr.first_up >= SHELL_FIRST_UP_MIN);
    ASSERT(tr.hit);
    ASSERT(trace_dist(tr.hit_x, tr.hit_y, 1160, 3368) <= 90.0f);

    ASSERT_EQ_INT(200, Terrain_SampleHeight(world, 1052, 4636));
    ASSERT_EQ_INT(80, Terrain_SampleHeight(world, 1372, 4636));
    trace_cannoneer_ground_shot(&platform, 1052, 4636, 1372, 4636, &tr);
    if (_tf_current_failed) goto done;
    ASSERT(tr.seen);
    ASSERT(tr.first_dist >= SHELL_FIRST_DIST_MIN);
    ASSERT(tr.first_up >= SHELL_FIRST_UP_MIN);
    ASSERT(tr.hit);
    {
        float out = trace_dist(tr.hit_x, tr.hit_y, 1052, 4636);
        ASSERT(out >= 60.0f && out <= 105.0f);
        ASSERT(Terrain_SampleHeight(world, tr.hit_x, tr.hit_y) >= 195);
        ASSERT(trace_dist(tr.hit_x, tr.hit_y, 1372, 4636) > 200.0f);
    }
done:
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

static void end_expect_row(int slot, const char *column, int value) {
    char shown[32], want[32];
    ASSERT_EQ_INT(0, EndScreen_RowText(slot, column, shown, sizeof(shown)));
    snprintf(want, sizeof(want), "%d", value);
    ASSERT_EQ_STR(want, shown);
}

/* A won duel: the kill, the tallies, the banner, then the authored
 * victory dialog for the local side with the numbers the game kept,
 * and Main Menu leaving with its own sound. */
/* A Creon victory opens victorycre.gui with the CreTeam badge. Both hang
 * off the side's prefix in sidedata (legacy:153773, legacy:153975), so
 * in the tree's own layout a loose base sidedata must not hide Iron
 * Plague's SIDE7. */
/* The record behind a remastered end screen: the first blood with its
 * damage and its champion, a spell, a troop trained by kind, the enemy
 * monarch slain and its kingdom fallen, the mana totals and a sample
 * every 5 s. */
TEST(the_battle_record_keeps_what_an_end_screen_tells) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 0;
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));
    const BattleRecord *rec = &world->record;
    ASSERT_EQ_INT(0, rec->samples);
    ASSERT_EQ_INT(0, rec->event_count);

    int local_monarch = end_find_monarch(1);
    int ai_monarch = end_find_monarch(2);
    ASSERT(local_monarch >= 0 && ai_monarch >= 0);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int32_t cx = units[local_monarch].world_x, cy = units[local_monarch].world_y;
    int king_def = units[local_monarch].def_idx;
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(sword_def >= 0);

    /* First blood: the monarch fells a sword at 1% health. */
    int prey = Units_Spawn(sword_def, 2, cfg.players[1].color, cx + 40, cy);
    ASSERT(prey >= 0);
    Units_SetHealthPercent(prey, 1);
    units = Units_GetActive(&n);
    int prey_hp = units[prey].health;
    ASSERT(prey_hp > 0);
    Units_CommandAttackUnit(local_monarch, prey);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    for (int f = 0; f < 200; f++) {
        units = Units_GetActive(&n);
        if (units[prey].alive != UNIT_ALIVE_ACTIVE) break;
        timer.accumulator = timer.sim_dt * 30.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    units = Units_GetActive(&n);
    ASSERT(units[prey].alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(1, world->stats[1].kills);
    /* What the sword had left when the blow fell, after it mended a
     * little, and no more. */
    ASSERT(rec->players[1].damage_dealt >= prey_hp);
    ASSERT(rec->players[1].damage_dealt <= Units_GetDef(sword_def)->max_health / 10);
    ASSERT_EQ_INT(rec->players[1].damage_dealt, rec->players[2].damage_taken);
    ASSERT(rec->event_count >= 1);
    ASSERT_EQ_INT(BATTLE_EVENT_FIRST_BLOOD, rec->events[0].kind);
    ASSERT_EQ_INT(1, rec->events[0].player);
    ASSERT_EQ_INT(2, rec->events[0].other);
    ASSERT_EQ_INT(king_def, rec->events[0].def);
    ASSERT_EQ_INT(sword_def, rec->events[0].other_def);
    ASSERT(rec->events[0].tick > 0);
    ASSERT_EQ_INT(units[local_monarch].stable_id, rec->players[1].best_id);
    ASSERT_EQ_INT(king_def, rec->players[1].best_def);
    ASSERT_EQ_INT(1, rec->players[1].best_kills);
    ASSERT_EQ_INT(Units_GetDef(sword_def)->kill_xp_value, rec->players[1].best_xp);
    ASSERT_EQ_INT(300, rec->every);
    ASSERT(rec->samples >= 1);
    /* The monarch stands in the army but is worth nothing: no one buys it. */
    ASSERT_EQ_INT(1, BattleRecord_SeriesRow(1, BATTLE_SERIES_ARMY)[0]);
    ASSERT_EQ_INT(0, BattleRecord_SeriesRow(1, BATTLE_SERIES_WORTH)[0]);

    /* A spell: the monarch's second weapon costs 200 mana a shot. */
    ASSERT(Units_GetDef(king_def)->weapons[1].mana_per_shot > 0);
    int mark = Units_Spawn(sword_def, 2, cfg.players[1].color, cx + 60, cy + 40);
    ASSERT(mark >= 0);
    ASSERT_EQ_INT(0, rec->players[1].spells_cast);
    ASSERT_EQ_INT(1, Units_DebugFireAt(local_monarch, 1, mark));
    ASSERT_EQ_INT(1, rec->players[1].spells_cast);

    /* A castle placed whole is not raised. The troop it trains is
     * trained, and counted by its kind. */
    int castle_def = Units_FindDefByName("TARCASTL");
    int troop_def = Units_FindDefByName("TARTROOP");
    ASSERT(castle_def >= 0 && troop_def >= 0);
    int castle = Units_Spawn(castle_def, 1, 0, cx - 400, cy);
    ASSERT(castle >= 0);
    Economy_AdjustCaps(&world->economy, 1, 100000, 500.0f);
    Economy_Earn(&world->economy, 1, 100000);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(castle, troop_def));
    int troop = factory_frame_up(castle);
    ASSERT(troop >= 0);
    units = Units_GetActive(&n);
    for (int f = 0; f < 400; f++) {
        units = Units_GetActive(&n);
        if (!units[troop].under_construction) break;
        timer.accumulator = timer.sim_dt * 30.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    units = Units_GetActive(&n);
    ASSERT_EQ_INT(0, (int)units[troop].under_construction);
    ASSERT_EQ_INT(1, rec->players[1].units_trained);
    ASSERT_EQ_INT(0, rec->players[1].buildings_raised);
    ASSERT_EQ_INT(1, rec->players[1].kind_count);
    ASSERT_EQ_INT(troop_def, rec->players[1].kinds[0].def);
    ASSERT_EQ_INT(1, rec->players[1].kinds[0].count);

    /* The mana the pool took in and paid out. */
    ASSERT(world->economy.players[0].earned_total > 0.0);
    ASSERT(world->economy.players[0].spent_total > 0.0);

    /* A sample every 5 s, the kills and the totals among them. The
     * next one sees the troop. */
    int before = rec->samples;
    for (int f = 0; f < 20 && rec->samples == before; f++) {
        timer.accumulator = timer.sim_dt * 30.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    int k = rec->samples;
    ASSERT_EQ_INT(before + 1, k);
    ASSERT(k >= 2);
    ASSERT(world->skirmish_elapsed_ticks >= (k - 1) * rec->every);
    ASSERT(world->skirmish_elapsed_ticks < k * rec->every);
    ASSERT(BattleRecord_SeriesRow(1, BATTLE_SERIES_KILLS)[k - 1] >= 1);
    ASSERT(BattleRecord_SeriesRow(1, BATTLE_SERIES_KILLS)[k - 1] <= world->stats[1].kills);
    ASSERT(BattleRecord_SeriesRow(1, BATTLE_SERIES_GATHERED)[k - 1] > 0);
    ASSERT(BattleRecord_SeriesRow(1, BATTLE_SERIES_ARMY)[k - 1] >= 2);
    ASSERT(BattleRecord_SeriesRow(1, BATTLE_SERIES_WORTH)[k - 1] >=
           Units_GetDef(troop_def)->build_cost);
    ASSERT(BattleRecord_SeriesRow(2, BATTLE_SERIES_ARMY)[0] >= 1);
    int32_t now[BATTLE_SERIES_COUNT];
    BattleRecord_SampleNow(world, 1, now);
    ASSERT_EQ_INT(world->stats[1].kills, now[BATTLE_SERIES_KILLS]);
    ASSERT_EQ_INT(world->stats[1].units_built, now[BATTLE_SERIES_BUILT]);

    /* The enemy monarch falls to a sword of ours: slain, and its
     * kingdom fallen with its army. */
    units = Units_GetActive(&n);
    int ax = units[ai_monarch].world_x, ay = units[ai_monarch].world_y;
    int blade = Units_Spawn(sword_def, 1, cfg.players[0].color, ax + 40, ay);
    ASSERT(blade >= 0);
    Units_SetHealthPercent(ai_monarch, 1);
    ASSERT_EQ_INT(1, Units_DebugFireAt(blade, 0, ai_monarch));
    ASSERT(end_run_frames(&platform, world, &timer, 20) >= 0);
    ASSERT_EQ_INT(1, world->skirmish_local_result);
    int slain = -1, fell = -1;
    for (int i = 0; i < rec->event_count; i++) {
        if (rec->events[i].kind == BATTLE_EVENT_MONARCH_SLAIN) slain = i;
        if (rec->events[i].kind == BATTLE_EVENT_FELL) fell = i;
    }
    ASSERT(slain >= 0 && fell > slain);
    ASSERT_EQ_INT(2, rec->events[slain].player);
    ASSERT_EQ_INT(1, rec->events[slain].other);
    ASSERT_EQ_INT(sword_def, rec->events[slain].other_def);
    ASSERT_EQ_INT(2, rec->events[fell].player);
    ASSERT(rec->events[fell].tick >= rec->events[slain].tick);
    ASSERT(rec->events[fell].tick - rec->events[slain].tick <= 60);
    ASSERT_EQ_INT(rec->events[fell].tick, rec->players[2].fell_tick);
    ASSERT_EQ_INT(0, rec->players[1].fell_tick);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
}

TEST(end_screen_shows_victory_dialog_with_the_tallies) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.monarch_expendable = 0;
    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, end_load_skirmish(&platform, &cfg, &world));

    int local_monarch = end_find_monarch(1);
    int ai_monarch = end_find_monarch(2);
    ASSERT(local_monarch >= 0 && ai_monarch >= 0);
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int sword_def = Units_FindDefByName("ARASWORD");
    ASSERT(sword_def >= 0);
    int prey = Units_Spawn(sword_def, 2, cfg.players[1].color,
                           units[local_monarch].world_x + 40,
                           units[local_monarch].world_y);
    ASSERT(prey >= 0);
    Units_SetHealthPercent(prey, 1);
    Units_CommandAttackUnit(local_monarch, prey);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;

    for (int f = 0; f < 200; f++) {
        units = Units_GetActive(&n);
        if (units[prey].alive != UNIT_ALIVE_ACTIVE) break;
        timer.accumulator = timer.sim_dt * 30.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    units = Units_GetActive(&n);
    ASSERT(units[prey].alive != UNIT_ALIVE_ACTIVE);
    ASSERT_EQ_INT(1, world->stats[1].kills);
    ASSERT_EQ_INT(Units_GetDef(sword_def)->kill_xp_value, world->stats[1].score);
    ASSERT_EQ_INT(1, world->stats[2].losses);
    ASSERT_EQ_INT(0, world->skirmish_game_over);

    /* The enemy monarch falls: their army goes and the banner comes up
     * while the battle keeps running, then the screen. */
    ASSERT_EQ_INT(ai_monarch, Units_DebugKillHandle(ai_monarch));
    ASSERT(end_run_frames(&platform, world, &timer, 20) >= 0);
    ASSERT_EQ_INT(1, world->skirmish_local_result);
    ASSERT_EQ_STR("Victory", world->skirmish_end_reason);
    ASSERT_EQ_INT(0, world->skirmish_stats_open);
    ASSERT_EQ_INT(0, EndScreen_IsOpen());
    for (int f = 0; f < 8 && !world->skirmish_stats_open; f++) {
        timer.accumulator = timer.sim_dt * 30.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    ASSERT_EQ_INT(1, world->skirmish_stats_open);
    ASSERT(world->skirmish_elapsed_ticks - world->skirmish_end_tick >= 180);
    ASSERT(world->skirmish_elapsed_ticks - world->skirmish_end_tick < 210);
    ASSERT_EQ_INT(1, EndScreen_IsOpen());
    ASSERT_EQ_STR("data/guis/victoryara.gui", EndScreen_DialogPath());

    /* One row per player that built something, the numbers the game
     * kept, and the time as hh:mm:ss. */
    ASSERT_EQ_INT(1, EndScreen_RowShown(0));
    ASSERT_EQ_INT(1, EndScreen_RowShown(1));
    ASSERT_EQ_INT(0, EndScreen_RowShown(2));
    char text[32];
    ASSERT_EQ_INT(0, EndScreen_RowText(0, "PlayerName", text, sizeof(text)));
    ASSERT_EQ_STR(cfg.players[0].name, text);
    ASSERT_EQ_INT(1, world->stats[1].units_built);
    end_expect_row(0, "UnitsBuilt", world->stats[1].units_built);
    end_expect_row(0, "Kills", 1);
    end_expect_row(0, "Losses", 0);
    end_expect_row(0, "Score", Units_GetDef(sword_def)->kill_xp_value);
    ASSERT(world->stats[2].units_built >= 2);
    end_expect_row(1, "UnitsBuilt", world->stats[2].units_built);
    end_expect_row(1, "Kills", world->stats[2].kills);
    ASSERT(world->stats[2].losses >= 2);
    end_expect_row(1, "Losses", world->stats[2].losses);
    end_expect_row(1, "Score", world->stats[2].score);
    {
        int secs = world->stats[1].last_alive_tick / 60;
        char want[32];
        ASSERT(world->stats[1].last_alive_tick >= world->skirmish_end_tick);
        ASSERT(world->stats[2].last_alive_tick <= world->skirmish_end_tick);
        snprintf(want, sizeof(want), "%02d:%02d:%02d",
                 secs / 3600, (secs % 3600) / 60, secs % 60);
        ASSERT_EQ_INT(0, EndScreen_RowText(0, "Time", text, sizeof(text)));
        ASSERT_EQ_STR(want, text);
    }
    ASSERT_EQ_STR("Skirmish Battle Room", EndScreen_ButtonHelp("Proceed"));
    ASSERT_EQ_STR("Main Menu", EndScreen_ButtonHelp("MainMenu"));
    ASSERT_EQ_INT(0, save_and_check_canvas("test_end_screen_victory.bmp"));

    /* Main Menu: the authored cancel sound, then the menu. */
    ASSERT_EQ_INT(GAMESTATE_MENU, EndScreen_Press("MainMenu"));
    ASSERT_EQ_STR("cancel.wav", EndScreen_LastSound());
    timer.accumulator = timer.sim_dt;
    ASSERT_EQ_INT(GAMESTATE_MENU, InGame_Tick(&platform, &timer));

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* Every live unit that belongs to one player, or to every player but
 * that one, struck down at once. */
static int verdict_kill_units(int player_id, int others) {
    int n = 0, killed = 0;
    const Unit *units = Units_GetActive(&n);
    for (int i = 0; i < n; i++) {
        int mine;
        units = Units_GetActive(&n);
        if (units[i].alive != UNIT_ALIVE_ACTIVE) continue;
        mine = units[i].player_id == player_id;
        if (others ? mine : !mine) continue;
        Units_DebugKillHandle(i);
        killed++;
    }
    return killed;
}

/* Load one campaign mission and start the battle. */
static int verdict_load_mission(TAK_Platform *platform, const char *name,
                                GameWorld **out_world) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, name, sizeof(cfg.map_name) - 1);
    if (end_load_skirmish(platform, &cfg, out_world) != 0) return -1;
    if (InGame_Init(platform) != 0) return -1;
    /* Past the briefing the mission opens under. */
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    return 0;
}

/* takmission12_mt names DestroyAllUnits and AllUnitsKilled. The first
 * wins it, and the verdict screen's Proceed goes back to the Book of
 * Deeds (legacy:154085-154096). */
TEST(end_screen_takes_a_won_mission_to_the_book_of_deeds) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, verdict_load_mission(&platform, "takmission12_mt", &world));
    ASSERT_EQ_INT(1, world->mission.victory_count);
    ASSERT_EQ_INT(1, world->mission.defeat_count);

    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;

    /* Both armies stand and the battle runs on. */
    timer.accumulator = timer.sim_dt * 2.0;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    ASSERT_EQ_INT(0, world->mission_victory);
    ASSERT_EQ_INT(0, world->mission_defeat);

    /* Every enemy falls. The player's own army is still on the map, so
     * the defeat condition is not met and the mission is won. */
    ASSERT(verdict_kill_units(1, 1) > 0);
    ASSERT(end_run_frames(&platform, world, &timer, 40) >= 0);
    ASSERT_EQ_INT(1, world->mission_victory);
    ASSERT_EQ_INT(0, world->mission_defeat);
    ASSERT_EQ_INT(1, world->skirmish_local_result);
    ASSERT_EQ_STR("Victory", world->skirmish_end_reason);
    /* The condition that carried it is recorded and announced once. */
    ASSERT_EQ_INT(1, world->mission_cond_met[0]);
    ASSERT_EQ_INT(1, world->mission_cond_celebrated[0]);
    ASSERT_EQ_INT(1, world->mission_objectives_satisfied);

    /* The banner holds, then the verdict screen takes over. */
    ASSERT_EQ_INT(0, world->skirmish_stats_open);
    for (int f = 0; f < 12 && !world->skirmish_stats_open; f++) {
        timer.accumulator = timer.sim_dt * 30.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    ASSERT_EQ_INT(1, world->skirmish_stats_open);
    ASSERT_EQ_INT(1, EndScreen_IsOpen());
    ASSERT(tak_strnicmp(EndScreen_DialogPath(), "data/guis/victory", 17) == 0);

    /* Proceed leaves for the story, not the skirmish battle room. */
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, EndScreen_Press("Proceed"));
    ASSERT_EQ_STR("ok.wav", EndScreen_LastSound());
    timer.accumulator = timer.sim_dt;
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, InGame_Tick(&platform, &timer));
    EndScreen_Close();

    /* Issue #179. The clip after a mission is named after the mission
     * (legacy:168719), and the last of Aramon's is the one the install
     * has, Movies\Posttakmission24_mt.bik. Won under that name, Proceed
     * goes to the clip and the clip goes on to the book. Lost, there is
     * no clip to go by way of. */
    char clip[160];
    if (Story_MissionClip("takmission24_mt", 1, clip, sizeof(clip))) {
        snprintf(world->map_name, sizeof(world->map_name), "%s", "takmission24_mt");
        ASSERT_EQ_INT(0, EndScreen_Open(&platform, world));
        ASSERT_EQ_INT(GAMESTATE_CREDITS, EndScreen_Press("Proceed"));
        ASSERT_EQ_STR("Movies/Posttakmission24_mt.bik", Credits_RequestedClip());
        ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Credits_RequestedState());
        world->skirmish_local_result = -1;
        ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, EndScreen_Press("Proceed"));
        EndScreen_Close();
    } else {
        SKIP_MARK("this install has no mission clips");
    }

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* The same mission lost: AllUnitsKilled is the defeat condition, so the
 * player's army dying ends it with defeat.gui (legacy:239677,
 * legacy:153765). */
TEST(end_screen_shows_defeat_when_a_missions_army_dies) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    GameWorld *world = NULL;
    ASSERT_EQ_INT(0, verdict_load_mission(&platform, "takmission12_mt", &world));
    /* Twenty seconds of battle first, for the Time row. */
    InGame_DebugRunSimTicks(20 * 60);

    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;

    ASSERT(verdict_kill_units(1, 0) > 0);
    ASSERT(end_run_frames(&platform, world, &timer, 40) >= 0);
    ASSERT_EQ_INT(0, world->mission_victory);
    ASSERT_EQ_INT(1, world->mission_defeat);
    ASSERT_EQ_INT(-1, world->skirmish_local_result);
    ASSERT_EQ_STR("Defeat", world->skirmish_end_reason);

    for (int f = 0; f < 12 && !world->skirmish_stats_open; f++) {
        timer.accumulator = timer.sim_dt * 30.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    ASSERT_EQ_INT(1, EndScreen_IsOpen());
    ASSERT_EQ_STR("data/guis/defeat.gui", EndScreen_DialogPath());
    /* A playtester's report, #274: a mission's end screen showed its Time
     * as 00:00:00. The original stamps every player still standing on
     * every tick of any battle (legacy:206617-206620), and Time is that
     * stamp: the last tick the army stood, twenty seconds and a little more. */
    ASSERT_EQ_INT(1, EndScreen_RowShown(0));
    char shown[32] = "";
    ASSERT_EQ_INT(0, EndScreen_RowText(0, "Time", shown, sizeof(shown)));
    printf("(Time %s) ", shown);
    int secs = world->stats[1].last_alive_tick / 60;
    ASSERT(secs >= 20 && secs < 30);
    char want[32];
    snprintf(want, sizeof(want), "00:00:%02d", secs);
    ASSERT_EQ_STR(want, shown);
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, EndScreen_Press("Proceed"));

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* ── Sound triggers ──────────────────────────────────────────────────
 *
 * These drive real scenarios through the simulation and read back the
 * sound layer's debug recorder, so they run without an audio device.
 * The recorder keeps the wav name, the viewport volume and pan, the
 * priority and whether the wav resolved through the VFS. */

static int sfx_load_skirmish(TAK_Platform *platform, BattleConfig *cfg,
                             int line_of_sight) {
    BattleConfig_SetDefaults(cfg);
    strncpy(cfg->map_name, "two castles", sizeof(cfg->map_name) - 1);
    cfg->line_of_sight = line_of_sight;
    /* Callers that ask for the option off want no fog at all, which is
     * Map Revealed. Line of Sight off only grants full sight. */
    cfg->map_revealed = !line_of_sight;
    if (World_BeginLoad(platform, cfg, "two castles", "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) return -1;
    SoundClass_LoadAll();
    GameSound_Init();
    GameSound_DebugRecord(1);
    GameSound_DebugClear();
    return 0;
}

static void sfx_teardown(TAK_Platform *platform) {
    GameSound_DebugRecord(0);
    GameSound_DebugClear();
    GameSound_Shutdown();
    SoundClass_FreeAll();
    Cob_DebugForceRand(COB_FORCE_RAND_OFF);
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

static void sfx_run_frames(TAK_Platform *platform, Timer *timer, int frames) {
    for (int i = 0; i < frames; i++) {
        timer->accumulator = timer->sim_dt;
        InGame_Tick(platform, timer);
        /* Nothing presents here, so flush what the frame queued. With
         * line of sight on the minimap queues a rect per fogged cell and
         * a long run would grow SDL's command queue past 2 GB. */
        SDL_RenderFlush(platform->renderer);
    }
}

/* What the recorder holds, for a failing assertion to explain itself. */
static void sfx_dump_events(const char *why) {
    printf("(%s: %d events", why, GameSound_DebugCount());
    for (int i = 0; i < GameSound_DebugCount(); i++) {
        const GameSoundEvent *ev = GameSound_DebugEvent(i);
        printf(" %s/v%d/p%d", ev->name, ev->volume, ev->priority);
    }
    printf(") ");
}

/* Put the camera over a world point so a sound there sits inside the
 * viewport and plays at full volume. */
static void sfx_look_at(GameWorld *world, int32_t x, int32_t y) {
    world->cam_x = x - world->viewport_w / 2;
    world->cam_y = y - world->viewport_h / 2;
}

/* The watch tower's arrows: bare ground takes the first material block
 * of the arrow class, a swordsman takes the flesh variants, because
 * the material is the bodytype of whatever was struck (legacy:245012).
 * Then a knight's death cry and the alarms, all with line of sight on. */
TEST(sound_arrow_material_follows_bodytype) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, sfx_load_skirmish(&platform, &cfg, 1));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    int tower_def = Units_FindDefByName("ARAAT");
    int prey_def  = Units_FindDefByName("ARAARCH");   /* an archer, bodytype flesh */
    ASSERT(tower_def >= 0);
    ASSERT(prey_def >= 0);
    ASSERT_EQ_STR("flesh", Units_GetDef(prey_def)->bodytype);
    /* Well away from the monarch, whose own sight would light the
     * far landing cell. */
    int32_t tx = cx + 700, ty = cy + 700;
    int tower = Units_Spawn(tower_def, 1, 0, tx, ty);
    ASSERT(tower >= 0);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    sfx_look_at(world, tx, ty);

    /* A fight the player cannot see is silent (legacy:221160-221176):
     * a tower of player 2 shoots an archer of player 3 far from any
     * unit of ours. The tower picks only a target its side can see
     * (legacy:20511-20545), so the archer stands where no rise in the
     * ground hides it from the tower. */
    int32_t map_w = world->fog_w * 32, map_h = world->fog_h * 32;
    int32_t hx = map_w / 2, hy = map_h / 2;
    if (abs(hx - cx) < 900 && abs(hy - cy) < 900) { hx = map_w / 4; hy = map_h / 4; }
    ASSERT(abs(hx - cx) >= 900 || abs(hy - cy) >= 900);
    static const int8_t dirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    int32_t px = 0, py = 0;
    int clear = 0;
    for (int d = 0; d < 4 && !clear; d++) {
        px = hx + dirs[d][0] * 150;
        py = hy + dirs[d][1] * 150;
        int top = Terrain_SampleHeight(world, hx, hy);
        if (Terrain_SampleHeight(world, px, py) > top)
            top = Terrain_SampleHeight(world, px, py);
        clear = 1;
        for (int s = 16; s < 150 && clear; s += 16) {
            if (Terrain_SampleHeight(world, hx + dirs[d][0] * s,
                                     hy + dirs[d][1] * s) > top + 8) clear = 0;
        }
    }
    ASSERT(clear);
    int hidden_tower = Units_Spawn(tower_def, 1, 1, hx, hy);
    int hidden_prey  = Units_Spawn(prey_def, 1, 2, px, py);
    ASSERT(hidden_tower >= 0);
    ASSERT(hidden_prey >= 0);
    Units_SelectSingle(hidden_prey);
    Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
    Units_SelectSingle(-1);
    Units_SetOwner(hidden_tower, 2, 1);
    Units_SetOwner(hidden_prey, 3, 2);
    units = Units_GetActive(&unit_count);
    int hidden_hp0 = units[hidden_prey].health;
    /* Each side's map is redrawn on a twelve tick stagger. After that
     * the tower's side sees the archer and ours does not. */
    sfx_run_frames(&platform, &timer, 24);
    ASSERT(Fog_IsVisibleForPlayer(world, 2, px, py));
    ASSERT_EQ_INT(0, Fog_IsVisible(world, px, py));
    for (int i = 0; i < 900; i++) {
        sfx_run_frames(&platform, &timer, 1);
        units = Units_GetActive(&unit_count);
        if (units[hidden_prey].health < hidden_hp0) break;
    }
    ASSERT(units[hidden_prey].health < hidden_hp0);
    ASSERT_EQ_INT(0, Fog_IsVisible(world, px, py));
    if (GameSound_DebugCountPrefix("AHIT") != 0) sfx_dump_events("hidden fight");
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("AHIT"));

    /* Ground shot inside sight, with nothing around to take the arrow. */
    GameSound_DebugClear();
    Units_SelectSingle(tower);
    Units_CommandAttackGroundSelected(tx + 150, ty);
    Units_SelectSingle(-1);
    for (int i = 0; i < 600 && GameSound_DebugFindPrefix("AHITGRND") < 0; i++) {
        sfx_run_frames(&platform, &timer, 1);
    }
    int ground = GameSound_DebugFindPrefix("AHITGRND");
    if (ground < 0) sfx_dump_events("no arrow ground impact");
    ASSERT(ground >= 0);
    ASSERT_EQ_INT(4, GameSound_DebugEvent(ground)->priority);
    ASSERT_EQ_INT(1, GameSound_DebugEvent(ground)->loaded);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("AHITFL"));

    /* Now an archer to shoot at, once the standing ground order is off. */
    Units_SelectSingle(tower);
    Units_CommandStopSelected();
    Units_SelectSingle(-1);
    GameSound_DebugClear();
    int prey = Units_Spawn(prey_def, 1, 1, tx + 180, ty);
    ASSERT(prey >= 0);
    Units_SelectSingle(prey);
    Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
    Units_SelectSingle(-1);
    Units_SetOwner(prey, 2, 1);
    units = Units_GetActive(&unit_count);
    int hp0 = units[prey].health;
    for (int i = 0; i < 900; i++) {
        sfx_run_frames(&platform, &timer, 1);
        units = Units_GetActive(&unit_count);
        if (units[prey].health < hp0) break;
    }
    ASSERT(units[prey].health < hp0);
    int flesh = GameSound_DebugFindPrefix("AHITFL");
    ASSERT(flesh >= 0);
    ASSERT_EQ_INT(1, GameSound_DebugEvent(flesh)->loaded);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("AHITGRND"));
    /* Clear the field for the death cry and the alarms. */
    Units_DebugRemove(tower);
    Units_DebugRemove(hidden_tower);
    Units_DebugRemove(hidden_prey);
    Units_DebugRemove(prey);
    sfx_run_frames(&platform, &timer, 120);

    /* A killed unit runs Dying as well as Killed (legacy:227250-227256),
     * and Dying is where the death cry lives, one roll in four for the
     * knight. Dying never ran, the script host refused a dying unit, and
     * RAND always answered the midpoint. */
    int knight_def = Units_FindDefByName("ARAKNIGH");
    ASSERT(knight_def >= 0);
    int ka = Units_Spawn(knight_def, 1, 0, cx + 120, cy + 120);
    int kb = Units_Spawn(knight_def, 1, 0, cx + 200, cy + 120);
    ASSERT(ka >= 0);
    ASSERT(kb >= 0);
    sfx_look_at(world, cx + 120, cy + 120);
    GameSound_DebugClear();
    /* The roll lands on 1: the cry plays, positioned, at priority 4. */
    Cob_DebugForceRand(COB_FORCE_RAND_LOW);
    ASSERT_EQ_INT(ka, Units_DebugKillHandle(ka));
    sfx_run_frames(&platform, &timer, 12);
    int cry = GameSound_DebugFindPrefix("ARAKNIGHDIE");
    ASSERT(cry >= 0);
    const GameSoundEvent *ev = GameSound_DebugEvent(cry);
    ASSERT_EQ_INT(1, ev->positional);
    ASSERT_EQ_INT(4, ev->priority);
    ASSERT_EQ_INT(0x7f, ev->volume);
    ASSERT_EQ_INT(1, ev->loaded);
    /* The roll lands on 4: the script stays quiet. */
    GameSound_DebugClear();
    Cob_DebugForceRand(COB_FORCE_RAND_HIGH);
    ASSERT_EQ_INT(kb, Units_DebugKillHandle(kb));
    sfx_run_frames(&platform, &timer, 12);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("ARAKNIGHDIE"));
    Cob_DebugForceRand(COB_FORCE_RAND_OFF);
    sfx_run_frames(&platform, &timer, 120);

    /* A unit of the player hit by someone else raises its side's alarm
     * from sidedata, once per underattack_delay, only while it is off
     * screen, selected or not. The monarch raises AlarmMon on its own
     * timer (legacy:15223-15234, issue #535). */
    GameSound_DebugClear();
    units = Units_GetActive(&unit_count);
    int monarch = 0;
    for (int i = 0; i < unit_count; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 1 &&
            Units_GetDef(units[i].def_idx)->commander) {
            monarch = i;
            break;
        }
    }
    int32_t mx = units[monarch].world_x;
    int32_t my = units[monarch].world_y;
    /* An enemy tower with my knight in reach, far from the monarch. */
    int foe_tower = Units_Spawn(tower_def, 1, 1, mx + 700, my + 700);
    int knight = Units_Spawn(knight_def, 1, 0, mx + 700 + 160, my + 700);
    ASSERT(foe_tower >= 0);
    ASSERT(knight >= 0);
    Units_SelectSingle(knight);
    Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
    Units_SelectSingle(-1);
    Units_SetOwner(foe_tower, 2, 1);
    units = Units_GetActive(&unit_count);
    const int32_t kx = units[knight].world_x, ky = units[knight].world_y;
    hp0 = units[knight].health;
    int hits = 0;
    /* In view and not selected: the player sees the fight, no alarm. */
    for (int i = 0; i < 1200 && hits < 1; i++) {
        sfx_look_at(world, kx, ky);
        sfx_run_frames(&platform, &timer, 1);
        units = Units_GetActive(&unit_count);
        if (units[knight].health < hp0) { hits++; hp0 = units[knight].health; }
    }
    ASSERT_EQ_INT(1, hits);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("AlarmAra"));
    /* Out of view and selected: the alarm. */
    Units_SelectSingle(knight);
    hits = 0;
    for (int i = 0; i < 1200 && hits < 2; i++) {
        sfx_look_at(world, mx, my);
        sfx_run_frames(&platform, &timer, 1);
        units = Units_GetActive(&unit_count);
        if (units[knight].health < hp0) { hits++; hp0 = units[knight].health; }
    }
    ASSERT_EQ_INT(2, hits);
    Units_SelectSingle(-1);
    /* Two hits inside the thirty second window: one alarm. */
    ASSERT_EQ_INT(1, GameSound_DebugCountPrefix("AlarmAra"));
    ev = GameSound_DebugEvent(GameSound_DebugFindPrefix("AlarmAra"));
    ASSERT_EQ_INT(0, ev->positional);
    ASSERT_EQ_INT(0x7f, ev->volume);
    ASSERT_EQ_INT(1, ev->loaded);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("AlarmMon"));
    /* The monarch under fire: AlarmMon, and only once inside fifteen
     * seconds. */
    GameSound_DebugClear();
    int tower2 = Units_Spawn(tower_def, 1, 1, mx + 160, my);
    ASSERT(tower2 >= 0);
    Units_SetOwner(tower2, 2, 1);
    units = Units_GetActive(&unit_count);
    hp0 = units[monarch].health;
    hits = 0;
    for (int i = 0; i < 600 && hits < 2; i++) {
        sfx_run_frames(&platform, &timer, 1);
        units = Units_GetActive(&unit_count);
        if (units[monarch].health < hp0) { hits++; hp0 = units[monarch].health; }
    }
    ASSERT(hits >= 1);
    ASSERT_EQ_INT(1, GameSound_DebugCountPrefix("AlarmMon"));
    ASSERT_EQ_INT(1, GameSound_DebugEvent(GameSound_DebugFindPrefix("AlarmMon"))->loaded);

    sfx_teardown(&platform);
}

/* Interface cues: a unit's select and order voices, a sidebar button
 * plays the wav its .gui widget names at 0x55 (legacy:332867), a
 * standing fire order confirms itself, a
 * placement click answers oktobuild or notoktobuild
 * (legacy:243684-243688), and squads have their own two cues
 * (legacy:122211, legacy:122226). */
TEST(sound_interface_cues) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, sfx_load_skirmish(&platform, &cfg, 1));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;
    int knight_def = Units_FindDefByName("ARAKNIGH");
    ASSERT(knight_def >= 0);
    int k = Units_Spawn(knight_def, 1, 0, cx + 300, cy + 300);
    ASSERT(k >= 0);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);

    /* Selecting and ordering a unit voices its sound class, flat and at
     * full volume (legacy:221569-221630): the class table picks the wav.
     * A shift-click adds to the selection without a word
     * (legacy:237940-237950). */
    sfx_run_frames(&platform, &timer, 1);
    Units_SelectSingle(-1);
    GameSound_DebugClear();
    units = Units_GetActive(&unit_count);
    int32_t kx = units[k].world_x, ky = units[k].world_y;
    /* Clicks land where the unit is drawn, lifted by the terrain. */
    int32_t ky_drawn = ky - (int32_t)((float)Terrain_SampleHeight(world, kx, ky)
                                      * Units_GetTanTilt());
    /* Click the knight: the select pool is TONEARA or ARAKNIGHSEL3. */
    InGame_WorldClick(kx, ky_drawn, 0);
    int n_sel = 0;
    const int *sel = Units_GetSelection(&n_sel);
    if (n_sel != 1) printf("(knight at %d,%d alive=%d) ", kx, ky, units[k].alive);
    ASSERT_EQ_INT(1, n_sel);
    ASSERT_EQ_INT(k, sel[0]);
    ASSERT_EQ_INT(1, GameSound_DebugCount());
    const GameSoundEvent *ev = GameSound_DebugEvent(0);
    ASSERT(GameSound_DebugFindPrefix("TONEARA") == 0 ||
           GameSound_DebugFindPrefix("ARAKNIGHSEL") == 0);
    ASSERT_EQ_INT(0, ev->positional);
    ASSERT_EQ_INT(0x7f, ev->volume);
    ASSERT_EQ_INT(0x40, ev->pan);
    ASSERT_EQ_INT(7, ev->priority);
    ASSERT_EQ_INT(1, ev->loaded);
    /* Open ground: a move order, voiced from the move pool. */
    GameSound_DebugClear();
    InGame_WorldClick(cx + 300, cy + 500, 0);
    TAK_CmdQueue_Run();
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, units[k].cmd_kind);
    ASSERT_EQ_INT(1, GameSound_DebugCount());
    ASSERT(GameSound_DebugFindPrefix("TONEARA") == 0 ||
           GameSound_DebugFindPrefix("ARAKNIGHMOV") == 0);
    ASSERT_EQ_INT(0, GameSound_DebugEvent(0)->positional);
    /* Shift-click toggles it out of the selection in silence. */
    GameSound_DebugClear();
    InGame_WorldClick(kx, ky_drawn, 1);
    ASSERT_EQ_INT(0, GameSound_DebugCount());

    Units_SelectSingle(k);
    sfx_run_frames(&platform, &timer, 2);

    ASSERT_EQ_STR("attack.wav", HUD_WidgetSound("ATTACK"));
    int bx = 0, by = 0;
    ASSERT_EQ_INT(1, HUD_ActionSlotCenter(HUD_CMD_ATTACK, &bx, &by));
    GameSound_DebugClear();
    ASSERT_EQ_INT(1, HUD_HandleSidebarClick(bx, by, &platform));
    int click = GameSound_DebugFindPrefix("attack.wav");
    ASSERT(click >= 0);
    ASSERT_EQ_INT(0x55, GameSound_DebugEvent(click)->volume);
    ASSERT_EQ_INT(4, GameSound_DebugEvent(click)->priority);
    ASSERT_EQ_INT(1, GameSound_DebugEvent(click)->loaded);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("MenuButton"));
    HUD_ClearCommandMode();

    ASSERT_EQ_INT(1, HUD_ActionSlotCenter(HUD_CMD_AGGRO_OFF, &bx, &by));
    GameSound_DebugClear();
    ASSERT_EQ_INT(1, HUD_HandleSidebarClick(bx, by, &platform));
    ASSERT(GameSound_DebugFindPrefix("setfireorders") >= 0);

    /* A watch tower is on the monarch's build menu. Find clear ground
     * for it near the start. */
    int tower_def = Units_FindDefByName("ARAAT");
    ASSERT(tower_def >= 0);
    int32_t site_x = 0, site_y = 0, site_ok = 0;
    for (int r = 96; r <= 480 && !site_ok; r += 32) {
        for (int dir = 0; dir < 8 && !site_ok; dir++) {
            int32_t sx = cx + ((dir & 1) ? r : -r) * ((dir & 4) ? 1 : 0)
                       + ((dir & 4) ? 0 : ((dir & 1) ? r : -r));
            int32_t sy = cy + ((dir & 2) ? r : -r);
            Units_SnapBuildSite(tower_def, &sx, &sy);
            if (Units_IsBuildSiteClear(tower_def, sx, sy)) {
                site_x = sx; site_y = sy; site_ok = 1;
            }
        }
    }
    ASSERT(site_ok);

    /* The monarch places it on top of itself: refused. The click is
     * where the ground is drawn, lifted by its height. */
    int32_t cy_drawn = cy - (int32_t)((float)Terrain_SampleHeight(world, cx, cy)
                                      * Units_GetTanTilt());
    int32_t site_y_drawn = site_y - (int32_t)((float)Terrain_SampleHeight(
                                        world, site_x, site_y) * Units_GetTanTilt());
    Units_SelectSingle(0);
    HUD_BeginBuildPlacement(tower_def);
    GameSound_DebugClear();
    InGame_WorldClick(cx, cy_drawn, 0);
    if (GameSound_DebugCountPrefix("notoktobuild") != 1) sfx_dump_events("refused placement");
    ASSERT_EQ_INT(1, GameSound_DebugCountPrefix("notoktobuild"));
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("oktobuild"));

    /* On clear ground: accepted. */
    Units_SelectSingle(0);
    HUD_BeginBuildPlacement(tower_def);
    GameSound_DebugClear();
    InGame_WorldClick(site_x, site_y_drawn, 0);
    if (GameSound_DebugCountPrefix("oktobuild") != 1) sfx_dump_events("placement");
    ASSERT_EQ_INT(1, GameSound_DebugCountPrefix("oktobuild"));
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("notoktobuild"));

    GameSound_DebugClear();
    InGame_DebugControlGroup(3, 1);
    ASSERT_EQ_INT(1, GameSound_DebugCountPrefix("CreateSquad"));
    InGame_DebugControlGroup(3, 0);
    ASSERT_EQ_INT(1, GameSound_DebugCountPrefix("SelectSquad"));
    /* The shipped data carries no wav under that name, so the cue
     * starts and resolves nothing, in the original too. */
    ASSERT_EQ_INT(0, GameSound_DebugEvent(GameSound_DebugFindPrefix("SelectSquad"))->loaded);

    sfx_teardown(&platform);
}

/* Script sounds in the chatty categories (below 2) play only while
 * the unit is selected (legacy:223769-223772). The Aramon god stamps
 * its feet at category 1 as it walks. */
TEST(sound_chatty_script_category_needs_selection) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, sfx_load_skirmish(&platform, &cfg, 1));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;
    int god_def = Units_FindDefByName("ARAGOD");
    ASSERT(god_def >= 0);
    int god = Units_Spawn(god_def, 1, 0, cx + 200, cy + 300);
    ASSERT(god >= 0);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    sfx_look_at(world, cx + 200, cy + 300);

    Units_SelectSingle(god);
    Units_CommandMoveSelected(cx + 200, cy + 900);
    GameSound_DebugClear();
    sfx_run_frames(&platform, &timer, 240);
    ASSERT(GameSound_DebugCountPrefix("BOOL_STEP") > 0);
    ASSERT_EQ_INT(1, GameSound_DebugEvent(GameSound_DebugFindPrefix("BOOL_STEP"))->priority);

    Units_SelectSingle(-1);
    GameSound_DebugClear();
    sfx_run_frames(&platform, &timer, 240);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("BOOL_STEP"));

    sfx_teardown(&platform);
}


/* Noise features play their ambient class on a randomised timer while
 * they sit in the viewport and in sight, flat at 0x40 and priority 1
 * (legacy:128619-128712). Out of the viewport they fall silent. */
TEST(sound_ambient_feature_plays_on_timer) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, sfx_load_skirmish(&platform, &cfg, 1));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    int jungle = Features_FindByName("AraAmbJungle");
    ASSERT(jungle >= 0);
    const FeatureDef *fd = Features_GetByIndex(jungle);
    ASSERT_NOT_NULL(fd);
    ASSERT_EQ_STR("jungle", fd->sound_class);
    ASSERT_EQ_INT(120, fd->sound_delay_ticks);
    ASSERT_EQ_INT(60, fd->sound_variance_ticks);
    ASSERT(world->feature_count > 0);
    /* Turn the first map feature into a jungle emitter beside the monarch. */
    world->features[0].global_idx = jungle;
    world->features[0].tile_x = (uint16_t)((cx + 64) / 16);
    world->features[0].tile_z = (uint16_t)(cy / 16);
    Features_MarkChanged(world);

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    sfx_look_at(world, cx, cy);
    GameSound_DebugClear();
    sfx_run_frames(&platform, &timer, 600);
    int n = GameSound_DebugCountPrefix("jungle");
    if (n < 2) sfx_dump_events("ambient");
    ASSERT(n >= 2);
    const GameSoundEvent *ev = GameSound_DebugEvent(GameSound_DebugFindPrefix("jungle"));
    ASSERT_EQ_INT(0x40, ev->volume);
    ASSERT_EQ_INT(1, ev->priority);
    ASSERT_EQ_INT(0, ev->positional);
    ASSERT_EQ_INT(1, ev->loaded);

    world->cam_x = cx + 4000;
    world->cam_y = cy + 4000;
    GameSound_DebugClear();
    sfx_run_frames(&platform, &timer, 600);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("jungle"));

    sfx_teardown(&platform);
}

/* Where a feature sits in the array right now. Removal compacts, so
 * an emitter's slot moves whenever something below it goes. */
static int sfx_find_feature(const GameWorld *world, int def,
                            int tile_x, int tile_z) {
    for (int i = 0; i < world->feature_count; i++) {
        if (world->features[i].global_idx == def &&
            world->features[i].tile_x == tile_x &&
            world->features[i].tile_z == tile_z) return i;
    }
    return -1;
}

/* A battle adds a feature for every body left and removes one for
 * every body that rots, while emitters keep their own countdowns, as
 * the original keeps each in its cell (legacy:128676-128706). The
 * timers used to be wiped on any change in the feature count, so an
 * emitter never played while anything died or rotted. The emitter
 * here stands above the bodies and every body that rots is below it,
 * so its slot keeps moving: a countdown held per slot drifts onto a
 * neighbour and the emitter falls silent again. */
TEST(sound_ambient_survives_feature_churn) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, sfx_load_skirmish(&platform, &cfg, 1));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    int jungle = Features_FindByName("AraAmbJungle");
    ASSERT(jungle >= 0);
    ASSERT(world->feature_count > 1);

    /* A silent def to stand in for the bodies. */
    int churn_def = -1;
    for (int i = 0; i < world->feature_count && churn_def < 0; i++) {
        const FeatureDef *fd = Features_GetByIndex(world->features[i].global_idx);
        if (fd && !fd->sound_class[0] && !fd->indestructible)
            churn_def = world->features[i].global_idx;
    }
    ASSERT(churn_def >= 0);

    /* Sixteen bodies far off, then the emitter above them all. */
    int cells_w = world->map_pixels_w / 16;
    int bodies = 0;
    for (int k = 0; k < 64 && bodies < 16; k++) {
        int x = cells_w - 8 - (k % 8) * 4;
        int z = 8 + (k / 8) * 4;
        if (Features_AddInstance(world, churn_def, x, z,
                                 x * 16 + 8, z * 16 + 8, 0, -1) >= 0) bodies++;
    }
    ASSERT_EQ_INT(16, bodies);
    int emitter = -1, emitter_x = 0, emitter_z = (int)(cy / 16);
    for (int k = 0; k < 8 && emitter < 0; k++) {
        emitter_x = (int)((cx + 64 + k * 16) / 16);
        emitter = Features_AddInstance(world, jungle, emitter_x, emitter_z,
                                       emitter_x * 16 + 8, emitter_z * 16 + 8,
                                       0, -1);
    }
    ASSERT(emitter > 0);
    int started_at = emitter;

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    sfx_look_at(world, cx, cy);
    GameSound_DebugClear();
    /* A body rots below the emitter and another falls above it, so
     * the count changes between every two ambient steps and the
     * emitter's slot walks down the array. */
    int added = 0;
    for (int f = 0; f < 600; f++) {
        if (f % 40 == 10) {
            int victim = -1;
            for (int i = 0; i < emitter && victim < 0; i++) {
                if (world->features[i].global_idx == churn_def) victim = i;
            }
            if (victim >= 0) ASSERT_EQ_INT(0, Features_RemoveInstance(world, victim));
        } else if (f % 40 == 30) {
            int x = cells_w - 8 - (added % 8) * 4;
            int z = 48 + (added / 8) * 4;
            if (Features_AddInstance(world, churn_def, x, z,
                                     x * 16 + 8, z * 16 + 8, 0, -1) >= 0) added++;
        }
        emitter = sfx_find_feature(world, jungle, emitter_x, emitter_z);
        ASSERT(emitter >= 0);
        sfx_run_frames(&platform, &timer, 1);
    }
    /* The emitter really did slide down the array. */
    ASSERT(emitter < started_at);
    int n = GameSound_DebugCountPrefix("jungle");
    if (n < 2) sfx_dump_events("ambient under churn");
    ASSERT(n >= 2);

    sfx_teardown(&platform);
}

/* Shared setup for the area-shot tests: the stronghold's cannon
 * shelling the ground under one unit, with the keep handed to
 * keep_owner once the order is out. A flying prey patrols the spot it
 * stands on, which keeps it up without moving it off the aim point: a
 * flyer lands the moment it runs out of orders (legacy:24302).
 * Returns 0 with both handles filled, or -1. */
static int sfx_area_shot_setup(TAK_Platform *platform, Timer *timer,
                               const char *prey_name, int keep_owner,
                               int prey_flies, int init_ingame,
                               int *out_keep, int *out_prey) {
    GameWorld *world = World_Get();
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    if (!world || unit_count <= 0) return -1;
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;
    int keep_def = Units_FindDefByName("ARASSH");
    int prey_def = Units_FindDefByName(prey_name);
    if (keep_def < 0 || prey_def < 0) return -1;
    /* The prey stands past the keep's minrange of 180, west on the
     * castle's floor, clear of the wall to the east. */
    int keep = Units_Spawn(keep_def, 1, 0, cx + 300, cy + 300);
    int prey = Units_Spawn(prey_def, 1, 0, cx + 300 - 320, cy + 300);
    if (keep < 0 || prey < 0) return -1;
    Units_SelectSingle(prey);
    Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
    if (prey_flies) {
        units = Units_GetActive(&unit_count);
        Units_CommandPatrolSelected(units[prey].world_x, units[prey].world_y);
    }
    Units_SelectSingle(-1);
    if (init_ingame && InGame_Init(platform) != 0) return -1;
    Timer_Init(timer);
    timer->max_ticks_per_frame = 30;
    units = Units_GetActive(&unit_count);
    sfx_look_at(world, units[prey].world_x, units[prey].world_y);
    /* A flyer reaches its cruise height before the shell is sent. */
    if (prey_flies) sfx_run_frames(platform, timer, 180);
    units = Units_GetActive(&unit_count);
    Units_SelectSingle(keep);
    Units_CommandAttackGroundSelected(units[prey].world_x, units[prey].world_y);
    Units_SelectSingle(-1);
    if (keep_owner != 1) Units_SetOwner(keep, keep_owner, 1);
    GameSound_DebugClear();
    *out_keep = keep;
    *out_prey = prey;
    return 0;
}

/* Runs the shot until an impact of the cannon class is heard. */
static void sfx_wait_for_impact(TAK_Platform *platform, Timer *timer) {
    for (int i = 0; i < 1200; i++) {
        sfx_run_frames(platform, timer, 1);
        if (GameSound_DebugFindPrefix("CHIT") >= 0) break;
    }
}

/* The stronghold's cannon: the attack script's CANNON1 cue when it
 * fires, then the cannon hit class on the knight's armour when the
 * shell lands (legacy:245008-245014). Both were silent: the impact
 * always asked for the flesh variant, and the volume law was wrong.
 * Then an area shot and a dragon's breath at the ground under it. */
TEST(sound_cannon_fire_and_impact_are_heard) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    /* Line of sight off: the sight gate is in the arrow case. */
    ASSERT_EQ_INT(0, sfx_load_skirmish(&platform, &cfg, 0));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    int32_t cx = units[0].world_x;
    int32_t cy = units[0].world_y;

    int keep_def = Units_FindDefByName("ARASSH");
    int prey_def = Units_FindDefByName("ARAKNIGH");
    ASSERT(keep_def >= 0);
    ASSERT(prey_def >= 0);
    const UnitDef *pd = Units_GetDef(prey_def);
    ASSERT_EQ_STR("armor", pd->bodytype);
    /* Every hit class in soundclasses.tdf loads, not only the first:
     * the cannon block sits third and used to be missing. */
    ASSERT_NOT_NULL(SoundClass_SelectHitSound("cannon", "armor"));
    ASSERT_NOT_NULL(SoundClass_SelectHitSound("lightning", "flesh"));
    ASSERT_EQ_STR("CHITGRND.wav", SoundClass_SelectHitSound("cannon", NULL));
    ASSERT_EQ_STR("AHITGRND.wav", SoundClass_SelectHitSound("arrow", "no such material"));

    ASSERT_EQ_INT(0, InGame_Init(&platform));
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;

    /* The dragon's fire breath is a line-of-sight weapon: it lands where
     * it is aimed once its front gets there. The original steps the ray
     * through the same cell test as any other shot and hands what it
     * finds to the impact sound (legacy:247590-247594,
     * legacy:246981-246985), so breathing at the ground under an enemy
     * knight takes the fire class's armour block, not its bare ground one. */
    int drag_def = Units_FindDefByName("ARADRAG");
    ASSERT(drag_def >= 0);
    const UnitDef *dd = Units_GetDef(drag_def);
    ASSERT(dd->num_weapons > 0);
    const UnitWeapon *breath = &dd->weapons[0];
    ASSERT(breath->is_los);
    ASSERT(breath->area_of_effect > 0);
    ASSERT_EQ_STR("fire", breath->hit_sound_class);
    ASSERT_EQ_STR("firemetl.wav", SoundClass_SelectHitSound("fire", "armor"));
    ASSERT_EQ_STR("firesky.wav", SoundClass_SelectHitSound("fire", NULL));
    int drag = Units_Spawn(drag_def, 1, 0, cx + 300, cy + 300);
    int prey = Units_Spawn(prey_def, 1, 0, cx + 300 - 300, cy + 300);
    ASSERT(drag >= 0);
    ASSERT(prey >= 0);
    Units_SelectSingle(prey);
    Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
    Units_SelectSingle(-1);
    units = Units_GetActive(&unit_count);
    sfx_look_at(world, units[prey].world_x, units[prey].world_y);
    Units_SelectSingle(drag);
    Units_CommandAttackGroundSelected(units[prey].world_x, units[prey].world_y);
    Units_SelectSingle(-1);
    /* The breath has to come from another player for the knight to
     * count as struck. */
    Units_SetOwner(drag, 2, 1);
    GameSound_DebugClear();
    for (int i = 0; i < 1200; i++) {
        sfx_run_frames(&platform, &timer, 1);
        if (GameSound_DebugFindPrefix("firemetl") >= 0 ||
            GameSound_DebugFindPrefix("firesky") >= 0) break;
    }
    int hit = GameSound_DebugFindPrefix("firemetl");
    if (hit < 0) sfx_dump_events("breath at the ground under a knight");
    ASSERT(hit >= 0);
    units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK_GROUND, units[drag].cmd_kind);
    const GameSoundEvent *ev = GameSound_DebugEvent(hit);
    ASSERT_EQ_INT(4, ev->priority);
    ASSERT_EQ_INT(1, ev->loaded);
    ASSERT(abs(ev->world_x - units[prey].world_x) <= 24);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("firesky"));
    Units_DebugRemove(drag);
    Units_DebugRemove(prey);
    sfx_run_frames(&platform, &timer, 240);
    GameSound_DebugClear();

    /* The knight is the local player's and the keep the AI's: the AI
     * orders its own units whatever their stance, and a knight sent
     * at the wall stands inside the cannon's minrange (180). */
    int keep = Units_Spawn(keep_def, 1, 0, cx + 300, cy + 300);
    prey = Units_Spawn(prey_def, 1, 0, cx + 300 - 320, cy + 300);
    ASSERT(keep >= 0);
    ASSERT(prey >= 0);
    Units_SelectSingle(prey);
    Units_CommandSetAggroSelected(UNIT_AGGRO_PASSIVE);
    Units_SelectSingle(-1);
    Units_SetOwner(keep, 2, 1);
    sfx_look_at(world, cx + 300 - 320, cy + 300);

    units = Units_GetActive(&unit_count);
    int hp0 = units[prey].health;
    /* The crew animation reaches its cue well after the shell lands,
     * so wait for both. */
    for (int i = 0; i < 1200; i++) {
        sfx_run_frames(&platform, &timer, 1);
        if (GameSound_DebugFindPrefix("CANNON1") >= 0 &&
            GameSound_DebugFindPrefix("CHITARM") >= 0) break;
    }
    units = Units_GetActive(&unit_count);
    ASSERT(units[prey].health < hp0);

    int fire = GameSound_DebugFindPrefix("CANNON1");
    ASSERT(fire >= 0);
    ev = GameSound_DebugEvent(fire);
    ASSERT_EQ_INT(1, ev->positional);
    ASSERT_EQ_INT(4, ev->priority);
    ASSERT_EQ_INT(1, ev->loaded);

    hit = GameSound_DebugFindPrefix("CHITARM");
    if (hit < 0) sfx_dump_events("no cannon impact");
    ASSERT(hit >= 0);
    ev = GameSound_DebugEvent(hit);
    ASSERT_EQ_INT(1, ev->positional);
    ASSERT_EQ_INT(4, ev->priority);
    ASSERT_EQ_INT(0x7f, ev->volume);
    ASSERT_EQ_INT(1, ev->loaded);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("CHITFL"));

    /* Looking elsewhere, the next shell lands at the quiet level
     * (legacy:221181-221190), never a fade. */
    GameSound_DebugClear();
    world->cam_x = cx + 4000;
    world->cam_y = cy + 4000;
    for (int i = 0; i < 900 && GameSound_DebugFindPrefix("CHITARM") < 0; i++) {
        sfx_run_frames(&platform, &timer, 1);
    }
    hit = GameSound_DebugFindPrefix("CHITARM");
    ASSERT(hit >= 0);
    ASSERT_EQ_INT(0x40, GameSound_DebugEvent(hit)->volume);

    /* Clear the field for the next shot, and let a shell still in the
     * air land first. */
    Units_DebugRemove(keep);
    Units_DebugRemove(prey);
    sfx_run_frames(&platform, &timer, 240);

    /* The cannon fires at the ground under an armoured knight of another
     * player and the shell takes the knight's material. Its cannonballs
     * fly straight, so the shell comes down on the aim point. The
     * original records the unit in the shell's cell for every shot
     * (legacy:245399-245435) and hands it to the impact sound
     * (legacy:245014). An area shot saw no unit: bare ground, or silence
     * over water. */
    const UnitDef *kd = Units_GetDef(keep_def);
    ASSERT(kd->num_weapons > 0);
    ASSERT(kd->weapons[0].area_of_effect > 0);
    ASSERT_EQ_INT(0, sfx_area_shot_setup(&platform, &timer, "ARAKNIGH", 2, 0, 0,
                                         &keep, &prey));
    sfx_wait_for_impact(&platform, &timer);
    hit = GameSound_DebugFindPrefix("CHITARM");
    if (hit < 0) sfx_dump_events("area shot on a knight");
    ASSERT(hit >= 0);
    units = Units_GetActive(&unit_count);
    /* The shell came down on the aim point, sent by the ground order. */
    ASSERT_EQ_INT(UNIT_CMD_ATTACK_GROUND, units[keep].cmd_kind);
    ev = GameSound_DebugEvent(hit);
    ASSERT(abs(ev->world_x - units[prey].world_x) <= 24);
    ASSERT(abs(ev->world_y - units[prey].world_y) <= 24);
    ASSERT_EQ_INT(4, ev->priority);
    ASSERT_EQ_INT(1, ev->loaded);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("CHITGRND"));
    Units_DebugRemove(keep);
    Units_DebugRemove(prey);
    sfx_run_frames(&platform, &timer, 240);


    sfx_teardown(&platform);
}

/* A shell that comes down on one of the firing player's own units
 * finds nothing to take a material from: the original counts a unit
 * in the cell only when its owner differs from the shell's
 * (legacy:245414-245423, compare legacy:245419). The knight's armour
 * stays quiet and the bare-ground block plays. */
TEST(sound_area_shot_over_its_own_side_is_bare_ground) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, sfx_load_skirmish(&platform, &cfg, 0));
    ASSERT_NOT_NULL(World_Get());
    ASSERT_EQ_STR("CHITGRND.wav", SoundClass_SelectHitSound("cannon", NULL));

    Timer timer;
    int keep = -1, prey = -1;
    ASSERT_EQ_INT(0, sfx_area_shot_setup(&platform, &timer, "ARAKNIGH", 1, 0, 1,
                                         &keep, &prey));
    sfx_wait_for_impact(&platform, &timer);

    int ground = GameSound_DebugFindPrefix("CHITGRND");
    if (ground < 0) sfx_dump_events("area shot on a friendly knight");
    ASSERT(ground >= 0);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK_GROUND, units[keep].cmd_kind);
    ASSERT_EQ_INT(1, units[prey].player_id);
    ASSERT_EQ_INT(1, units[keep].player_id);
    const GameSoundEvent *ev = GameSound_DebugEvent(ground);
    ASSERT(abs(ev->world_x - units[prey].world_x) <= 24);
    ASSERT(abs(ev->world_y - units[prey].world_y) <= 24);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("CHITARM"));

    sfx_teardown(&platform);
}

/* A dragon cruising over the aim point is not what the shell hit. The
 * original counts a flyer in the cell only when the shot's height
 * falls inside the flyer's own model (legacy:245426-245436, the test
 * at legacy:245432), and a cannonball skimming the dirt passes well
 * under one at cruise height, so the ground block plays and the
 * dragon's scales stay quiet. */
TEST(sound_area_shot_passes_under_a_cruising_flyer) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, sfx_load_skirmish(&platform, &cfg, 0));
    ASSERT_NOT_NULL(World_Get());

    int drag_def = Units_FindDefByName("ARADRAG");
    ASSERT(drag_def >= 0);
    ASSERT_EQ_STR("scale", Units_GetDef(drag_def)->bodytype);
    ASSERT(Units_GetDef(drag_def)->can_fly);
    ASSERT(Units_GetDef(drag_def)->cruise_alt > 100);
    ASSERT_NOT_NULL(SoundClass_SelectHitSound("cannon", "scale"));

    Timer timer;
    int keep = -1, prey = -1;
    ASSERT_EQ_INT(0, sfx_area_shot_setup(&platform, &timer, "ARADRAG", 2, 1, 1,
                                         &keep, &prey));
    sfx_wait_for_impact(&platform, &timer);

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    /* The dragon was up and over the aim point the whole time. */
    ASSERT(units[prey].flying);
    ASSERT(units[prey].flight_alt > 100.0f);
    int ground = GameSound_DebugFindPrefix("CHITGRND");
    if (ground < 0) sfx_dump_events("area shot under a dragon");
    ASSERT(ground >= 0);
    const GameSoundEvent *ev = GameSound_DebugEvent(ground);
    ASSERT(abs(ev->world_x - units[prey].world_x) <= 24);
    ASSERT(abs(ev->world_y - units[prey].world_y) <= 24);
    ASSERT_EQ_INT(0, GameSound_DebugCountPrefix("CHITREP"));

    sfx_teardown(&platform);
}

/* ---- In game menu and the cancel key ---------------------------------
 *
 * A live battle for the F1 menu and Escape to act on. King of the Hill
 * loads quickly and seats a monarch for each side. */
static int igm_boot(TAK_Platform *platform, BattleConfig *cfg) {
    BattleConfig_SetDefaults(cfg);
    strncpy(cfg->map_name, "King of the Hill", sizeof(cfg->map_name) - 1);
    cfg->players[1].kind = TAK_SLOT_AI;
    cfg->players[1].ai_difficulty = 1;
    if (World_BeginLoad(platform, cfg, "King of the Hill", "aramon") != 0) return -1;
    if (Loading_Init(platform) != 0) return -1;
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(platform, 1.0f / 60.0f);
    }
    if (next != GAMESTATE_IN_GAME) return -1;
    if (InGame_Init(platform) != 0) return -1;
    return 0;
}

static void igm_teardown(TAK_Platform *platform) {
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(platform);
    UI_Shutdown();
    teardown_platform(platform);
    VFS_Shutdown();
}

/* The first unit of the local player. */
static int igm_own_unit(void) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 1) return i;
    }
    return -1;
}

static int igm_selection_count(void) {
    int n = 0;
    Units_GetSelection(&n);
    return n;
}

/* One frame of the battle, the way main.c drives it. */
static int igm_frame(TAK_Platform *platform, Timer *timer) {
    timer->accumulator = timer->sim_dt * 30.0;
    return InGame_Tick(platform, timer);
}

/* Where the view lands when the minimap is pressed at a window point:
 * the point centred, kept on the map. */
static void mmc_expect(const GameWorld *w, const SDL_Rect *r, int mx, int my,
                       int32_t *cx, int32_t *cy) {
    int32_t x = (mx - r->x) * w->map_pixels_w / r->w - w->viewport_w / 2;
    int32_t y = (my - r->y) * w->map_pixels_h / r->h - w->viewport_h / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > w->map_pixels_w - w->viewport_w) x = w->map_pixels_w - w->viewport_w;
    if (y > w->map_pixels_h - w->viewport_h) y = w->map_pixels_h - w->viewport_h;
    *cx = x;
    *cy = y;
}

static int mmc_frame(TAK_Platform *platform, Timer *timer) {
    timer->accumulator = 0.0;
    return InGame_Tick(platform, timer);
}

/* The map point under a minimap pixel, and the ground an order given
 * there lands on. */
static void mmc_point(const GameWorld *w, const SDL_Rect *r, int mx, int my,
                      int32_t *x, int32_t *y) {
    *x = (int32_t)((int64_t)(mx - r->x) * w->map_pixels_w / r->w);
    *y = (int32_t)((int64_t)(my - r->y) * w->map_pixels_h / r->h);
}
static void mmc_ground(const GameWorld *w, const SDL_Rect *r, int mx, int my,
                       int32_t *gx, int32_t *gy) {
    int32_t x, y;
    mmc_point(w, r, mx, my, &x, &y);
    Units_GroundUnderPoint(x, y, gx, gy);
}

/* A minimap pixel near a unit's dot over walkable ground and no unit. */
static int mmc_open_pixel_near(const GameWorld *w, const SDL_Rect *r, int handle,
                               int *out_x, int *out_y) {
    static const int dir[8][2] = {
        { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 },
        { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 }
    };
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int ux = r->x + (int)((int64_t)units[handle].world_x * r->w / w->map_pixels_w);
    int uy = r->y + (int)((int64_t)units[handle].world_y * r->h / w->map_pixels_h);
    for (int d = 4; d <= 16; d++) {
        for (int k = 0; k < 8; k++) {
            int x = ux + dir[k][0] * d, y = uy + dir[k][1] * d;
            if (x < r->x || y < r->y || x >= r->x + r->w || y >= r->y + r->h) continue;
            int32_t px, py, gx, gy;
            mmc_point(w, r, x, y, &px, &py);
            mmc_ground(w, r, x, y, &gx, &gy);
            if (!Terrain_IsWalkable(w, gx, gy, 255)) continue;
            if (Units_PickAt(px, py, 0) >= 0) continue;
            *out_x = x;
            *out_y = y;
            return 1;
        }
    }
    return 0;
}

/* Boots King of the Hill with the local monarch selected and the pointer
 * resting on the minimap. */
static int mmc_boot(TAK_Platform *platform, Timer *timer, SDL_Rect *r, int *mine) {
    BattleConfig cfg;
    if (UI_Init() != 0 || igm_boot(platform, &cfg) != 0) return -1;
    Timer_Init(timer);
    if (!Minimap_DebugMapRect(platform, r)) return -1;
    *mine = igm_own_unit();
    if (*mine < 0) return -1;
    Units_SelectSingle(*mine);
    InGame_DebugMouse(1, r->x + 1, r->y + 1, 0);
    return mmc_frame(platform, timer) == GAMESTATE_IN_GAME ? 0 : -1;
}

/* The minimap pixel a unit's blip is drawn at, where a click finds it
 * (legacy:238386-238401). */
static int mmc_pixel_on(const GameWorld *w, const SDL_Rect *r, int handle,
                        int *out_x, int *out_y) {
    int n = 0;
    const Unit *units = Units_GetActive(&n);
    int x = r->x + (int)((int64_t)units[handle].world_x * r->w / w->map_pixels_w);
    int y = r->y + (int)((int64_t)units[handle].world_y * r->h / w->map_pixels_h);
    if (x < r->x || y < r->y || x >= r->x + r->w || y >= r->y + r->h) return 0;
    *out_x = x;
    *out_y = y;
    return 1;
}

/* With nothing armed the left button gives the order a field click
 * would over the blip there: an enemy is attacked, one only radar shows
 * among them, and a unit of your own is selected (legacy:243640-243648,
 * legacy:186540-186606, legacy:237934-237950). */
TEST(minimap_left_button_gives_the_field_order_over_a_unit) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    Timer timer;
    SDL_Rect r;
    int mine = -1;
    ASSERT_EQ_INT(0, mmc_boot(&platform, &timer, &r, &mine));
    GameWorld *w = World_Get();
    int n = 0;
    const Unit *units = NULL;

    /* The left button carries out an armed command at the point as a
     * click on the field would, and the view stays (legacy:243645-243647). */
    int mx = 0, my = 0;
    ASSERT(mmc_open_pixel_near(w, &r, mine, &mx, &my));
    int32_t gx, gy;
    mmc_ground(w, &r, mx, my, &gx, &gy);
    static const int modes[2] = { HUD_CMD_ATTACK, HUD_CMD_PATROL };
    static const int kinds[2] = { UNIT_CMD_ATTACK_GROUND, UNIT_CMD_PATROL };
    for (int i = 0; i < 2; i++) {
        HUD_SetCommandMode(modes[i]);
        InGame_DebugMouse(1, mx, my, 0);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        int32_t before_x = w->cam_x, before_y = w->cam_y;
        InGame_DebugMouse(1, mx, my, SDL_BUTTON(SDL_BUTTON_LEFT));
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        InGame_DebugMouse(1, mx, my, 0);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        TAK_CmdQueue_Run();
        ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
        units = Units_GetActive(&n);
        printf("(mode %d: order %d at %d,%d, want %d at %d,%d) ", modes[i],
               (int)units[mine].cmd_kind, (int)units[mine].cmd_x,
               (int)units[mine].cmd_y, kinds[i], (int)gx, (int)gy);
        ASSERT_EQ_INT(kinds[i], units[mine].cmd_kind);
        ASSERT_EQ_INT((int)gx, (int)units[mine].cmd_x);
        ASSERT_EQ_INT((int)gy, (int)units[mine].cmd_y);
        ASSERT_EQ_INT((int)before_x, (int)w->cam_x);
        ASSERT_EQ_INT((int)before_y, (int)w->cam_y);
    }

    /* With nothing armed the left button sends a selection there as a
     * Move and leaves the view, and with nothing selected it looks
     * (legacy:243645-243647, D-037). */
    {
        int32_t before_x = w->cam_x, before_y = w->cam_y;
        InGame_DebugMouse(1, mx, my, SDL_BUTTON(SDL_BUTTON_LEFT));
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        printf("(left with a selection: view %d,%d -> %d,%d) ", (int)before_x,
               (int)before_y, (int)w->cam_x, (int)w->cam_y);
        ASSERT_EQ_INT((int)before_x, (int)w->cam_x);
        ASSERT_EQ_INT((int)before_y, (int)w->cam_y);
        InGame_DebugMouse(1, mx, my, 0);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        TAK_CmdQueue_Run();
        units = Units_GetActive(&n);
        ASSERT_EQ_INT(UNIT_CMD_MOVE, units[mine].cmd_kind);
        printf("(move to %d,%d, want %d,%d) ", (int)units[mine].cmd_x,
               (int)units[mine].cmd_y, (int)gx, (int)gy);
        ASSERT(abs(units[mine].cmd_x - gx) <= 32 && abs(units[mine].cmd_y - gy) <= 32);
        Units_SelectSingle(-1);
        int32_t cx, cy;
        mmc_expect(w, &r, mx, my, &cx, &cy);
        InGame_DebugMouse(1, mx, my, SDL_BUTTON(SDL_BUTTON_LEFT));
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        ASSERT_EQ_INT((int)cx, (int)w->cam_x);
        ASSERT_EQ_INT((int)cy, (int)w->cam_y);
        InGame_DebugMouse(1, mx, my, 0);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    }

    /* With a command armed the right button only disarms it, as it does
     * on the field, and the selection stays (legacy:243709-243710). The
     * next press looks. */
    Units_SelectSingle(mine);
    HUD_SetCommandMode(HUD_CMD_ATTACK);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    ASSERT_EQ_INT(HUD_CMD_ATTACK, HUD_GetCommandMode());
    {
        int lx = r.x + r.w / 4, ly = r.y + r.h / 4;
        int32_t before_x = w->cam_x, before_y = w->cam_y;
        InGame_DebugMouse(1, lx, ly, SDL_BUTTON(SDL_BUTTON_RIGHT));
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
        ASSERT_EQ_INT(1, igm_selection_count());
        ASSERT_EQ_INT((int)before_x, (int)w->cam_x);
        ASSERT_EQ_INT((int)before_y, (int)w->cam_y);
        InGame_DebugMouse(1, lx, ly, 0);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        int32_t cx, cy;
        mmc_expect(w, &r, lx, ly, &cx, &cy);
        InGame_DebugMouse(1, lx, ly, SDL_BUTTON(SDL_BUTTON_RIGHT));
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        ASSERT_EQ_INT((int)cx, (int)w->cam_x);
        ASSERT_EQ_INT((int)cy, (int)w->cam_y);
        InGame_DebugMouse(1, lx, ly, 0);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    }

    /* Under the left click interface the right button finds a place on
     * the minimap whatever is selected: the press centres the view there,
     * a drag keeps it under the pointer even past the edge, and the
     * selection stays (legacy:243703-243716, legacy:120800-120815). Any
     * other press ends the look and goes no further (legacy:243774-243783). */
    {
        /* No order in hand, so any order the looks give shows. */
        Units_SelectSingle(mine);
        Units_CommandStopSelected();
        TAK_CmdQueue_Run();
        units = Units_GetActive(&n);
        int kind0 = units[mine].cmd_kind;
        ASSERT_EQ_INT(UNIT_CMD_NONE, kind0);
        const int px[3] = { r.x + r.w / 4, r.x + 3 * r.w / 4, r.x - 40 };
        const int py[3] = { r.y + r.h / 4, r.y + 3 * r.h / 4, r.y + r.h + 40 };
        for (int step = 0; step < 3; step++) {
            int hx = px[step] < r.x ? r.x : px[step];
            int hy = py[step] >= r.y + r.h ? r.y + r.h - 1 : py[step];
            int32_t cx, cy;
            mmc_expect(w, &r, hx, hy, &cx, &cy);
            InGame_DebugMouse(1, px[step], py[step], SDL_BUTTON(SDL_BUTTON_RIGHT));
            ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
            printf("(step %d at %d,%d: view %d,%d, want %d,%d) ", step, px[step],
                   py[step], (int)w->cam_x, (int)w->cam_y, (int)cx, (int)cy);
            ASSERT_EQ_INT((int)cx, (int)w->cam_x);
            ASSERT_EQ_INT((int)cy, (int)w->cam_y);
        }
        ASSERT_EQ_INT(1, igm_selection_count());
        int32_t held_x = w->cam_x, held_y = w->cam_y;
        int hx = r.x + r.w / 2, hy = r.y + r.h / 2;
        InGame_DebugMouse(1, hx, hy,
                          SDL_BUTTON(SDL_BUTTON_RIGHT) | SDL_BUTTON(SDL_BUTTON_LEFT));
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        InGame_DebugMouse(1, r.x + r.w / 4, r.y + r.h / 4, SDL_BUTTON(SDL_BUTTON_RIGHT));
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        ASSERT_EQ_INT((int)held_x, (int)w->cam_x);
        ASSERT_EQ_INT((int)held_y, (int)w->cam_y);
        InGame_DebugMouse(1, hx, hy, 0);
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
        TAK_CmdQueue_Run();
        units = Units_GetActive(&n);
        ASSERT_EQ_INT(kind0, units[mine].cmd_kind);
    }

    /* With nothing armed the left button gives the order a field click
     * would over a blip. */
    Fog_SetSeeAll(1);
    units = Units_GetActive(&n);
    int32_t ax = units[mine].world_x, ay = units[mine].world_y;
    int foe = Units_DebugSpawnEnemy(ax + 160, ay);
    int pal = Units_Spawn(units[mine].def_idx, 1, 0, ax - 160, ay);
    ASSERT(foe >= 0 && pal >= 0);
    Units_DebugSetAggro(mine, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(foe, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(pal, UNIT_AGGRO_PASSIVE);
    Units_SelectSingle(mine);

    int fx = 0, fy = 0, ox = 0, oy = 0;
    ASSERT(mmc_pixel_on(w, &r, foe, &fx, &fy));
    ASSERT(mmc_pixel_on(w, &r, pal, &ox, &oy));
    int32_t before_x = w->cam_x, before_y = w->cam_y;
    InGame_DebugMouse(1, fx, fy, SDL_BUTTON(SDL_BUTTON_LEFT));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    InGame_DebugMouse(1, fx, fy, 0);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    TAK_CmdQueue_Run();
    units = Units_GetActive(&n);
    printf("(on the foe: order %d at unit %d, want %d at %d) ",
           (int)units[mine].cmd_kind, units[mine].target, UNIT_CMD_ATTACK, foe);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, units[mine].cmd_kind);
    ASSERT_EQ_INT(foe, units[mine].target);
    ASSERT_EQ_INT((int)before_x, (int)w->cam_x);
    ASSERT_EQ_INT((int)before_y, (int)w->cam_y);

    InGame_DebugMouse(1, ox, oy, SDL_BUTTON(SDL_BUTTON_LEFT));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    InGame_DebugMouse(1, ox, oy, 0);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    int sel_n = 0;
    const int *sel = Units_GetSelection(&sel_n);
    ASSERT_EQ_INT(1, sel_n);
    ASSERT_EQ_INT(pal, sel[0]);
    Fog_SetSeeAll(0);

    /* A foe beyond sight that radar marks is picked by its blip as well
     * (legacy:238386-238401). The monarch sees 232 and radars 650. */
    int32_t far_dx = ax < w->map_pixels_w / 2 ? 420 : -420;
    int far = Units_Spawn(Units_FindDefByName("ARASWORD"), 2, 1, ax + far_dx, ay);
    ASSERT(far >= 0);
    Units_DebugSetAggro(far, UNIT_AGGRO_PASSIVE);
    Units_SelectSingle(mine);
    for (int i = 0; i < 40; i++) {
        timer.accumulator = timer.sim_dt;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    }
    units = Units_GetActive(&n);
    ASSERT_EQ_INT(0, Units_IsVisibleToLocalPlayer(&units[far]));
    ASSERT_EQ_INT(1, Units_RadarShowsToLocalPlayer(&units[far]));
    ASSERT(mmc_pixel_on(w, &r, far, &fx, &fy));
    InGame_DebugMouse(1, fx, fy, SDL_BUTTON(SDL_BUTTON_LEFT));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    InGame_DebugMouse(1, fx, fy, 0);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, mmc_frame(&platform, &timer));
    TAK_CmdQueue_Run();
    units = Units_GetActive(&n);
    printf("(on a radar blip: order %d at unit %d, want %d at %d) ",
           (int)units[mine].cmd_kind, units[mine].target, UNIT_CMD_ATTACK, far);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, units[mine].cmd_kind);
    ASSERT_EQ_INT(far, units[mine].target);
    InGame_DebugMouse(0, 0, 0, 0);
    igm_teardown(&platform);
}

/* ── The shipped map ───────────────────────────────────────────────
 *
 * Castle is the map from issue #60. These load it as it ships and
 * walk every tile, asking two questions of every class that can move.
 *
 * First, do the two structures a plan judges ground with agree? The
 * passability bitmap and the clearance map are built from one
 * predicate now, so on ground with nothing built on it they have to
 * answer alike, and any tile where they differ is ground one of them
 * is wrong about.
 *
 * Second, and this is the #60 rule on shipped ground: wherever a unit
 * of that class can stand with its whole footprint, a plan issued
 * from there must hand back either nothing at all or a route that
 * starts under the unit's feet. A start it cannot reach is the defect
 * the report describes, and there must be none. */

typedef struct CastleScan {
    long standable;     /* tiles the footprint fits on */
    long no_cell;       /* of those, tiles whose own path cell is shut */
    long disagree;      /* tiles where bitmap and clearance differ */
    long disconnected;  /* plans that began somewhere unreachable */
    int32_t first_x, first_y;   /* the first no_cell tile */
} CastleScan;

/* A filter that matches no case used to print "Results: 0 passed, 0 failed,
 * 0 total" and exit 0, which reads exactly like a pass. A targeted run is
 * evidence only if a typo fails, so a filter that selected nothing is an
 * error. */
static int no_case_matched(void) {
    printf("\nNo case name contains \"%s\". Nothing ran.\n", g_test_filter);
    printf("Check the filter against RUN_UI_TEST in this file, and against\n");
    printf("the case list in scripts/test-tiers.toml.\n");
    return 2;
}


/* ── The chat console ────────────────────────────────────────────────
 *
 * Enter opens the line, Escape throws it away, Enter sends it, and the
 * message shows top left until Text Delay runs out
 * (legacy:242892-242913, legacy:154417-154425, legacy:205907-205910).
 * The ring and the timing need no game data, so those cases run
 * anywhere. The keyboard cases need a battle to prove a key reached
 * nothing. */

/* Units still on their feet. */
/* The state hash is for a match to compare, every 60 ticks. A battle
 * with nobody to compare with hashes nothing, where it hashed every
 * unit, projectile and feature on every tick. */
TEST(outside_a_match_the_sim_hashes_nothing) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "two castles", sizeof(cfg.map_name) - 1);
    cfg.players[0].kind = TAK_SLOT_AI;
    cfg.players[1].kind = TAK_SLOT_AI;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "two castles", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugPlayWithoutHumans(1);
    uint32_t before = TAK_SimHashDebugCalls();
    InGame_DebugRunSimTicks(240);
    uint32_t hashed = TAK_SimHashDebugCalls() - before;
    printf("(%u hashes in 240 ticks) ", (unsigned)hashed);
    ASSERT_EQ_INT(0, (int)hashed);
    InGame_DebugPlayWithoutHumans(0);
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

static int chat_test_alive_units(void) {
    int count = 0, alive = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE) alive++;
    }
    return alive;
}

/* Known options, because another case in this binary may have moved
 * them, and an empty ring. */
static void chat_test_reset(int chat_level, int scroll_secs, int max_lines) {
    Settings_SetInt("ChatLevel", chat_level);
    Settings_SetInt("TextScrollTime", scroll_secs);
    Settings_SetInt("MaxTextLines", max_lines);
    Chat_Reset();
    Chat_SetLocalPlayer(1, "Player");
    Chat_SetSender(NULL, NULL);
}

/* One expiry pass looks only at the oldest entry and drops it after
 * (Text Delay + 1) seconds. A newer message never pushes an older one
 * off (legacy:205907-205910). */
TEST(a_chat_message_expires_after_its_text_delay) {
    chat_test_reset(1, 5, 8);          /* five seconds plus one */
    ASSERT_EQ_INT(1, Chat_Push("Player: first", CHAT_TYPE_MINE, 1, 1000));
    ASSERT_EQ_INT(1, Chat_Push("Player: second", CHAT_TYPE_MINE, 1, 2000));
    ASSERT_EQ_INT(2, Chat_Count());

    /* A moment short of six seconds: both stay. */
    Chat_Expire(1000 + 5999);
    ASSERT_EQ_INT(2, Chat_Count());

    /* Past six seconds the oldest goes, and only the oldest. */
    Chat_Expire(1000 + 6001);
    ASSERT_EQ_INT(1, Chat_Count());
    ASSERT_EQ_STR("Player: second", Chat_EntryText(0));

    /* The second lives its own six seconds from when it arrived. */
    Chat_Expire(2000 + 5999);
    ASSERT_EQ_INT(1, Chat_Count());
    Chat_Expire(2000 + 6001);
    ASSERT_EQ_INT(0, Chat_Count());

    /* Text Delay at its floor is one second. */
    chat_test_reset(1, 0, 8);
    Chat_Push("Player: quick", CHAT_TYPE_MINE, 1, 0);
    Chat_Expire(999);
    ASSERT_EQ_INT(1, Chat_Count());
    Chat_Expire(1001);
    ASSERT_EQ_INT(0, Chat_Count());
}

/* Your own line is stored as your own message, so the option that hides
 * chat hides yours and never anybody else's (legacy:206003-206004). */
TEST(chat_level_off_hides_your_own_line_and_not_theirs) {
    chat_test_reset(0, 5, 8);
    Chat_Open();
    Chat_TypeText("mine");
    ASSERT_EQ_INT(1, Chat_Submit(1000));
    ASSERT_EQ_INT(1, Chat_Count());
    ASSERT_EQ_INT(0, Chat_VisibleRows());

    TAK_MsgChat m;
    memset(&m, 0, sizeof(m));
    m.scope = TAK_CHAT_ALL;
    m.from_seat = 2;
    m.to_seat = TAK_NET_SEAT_NONE;
    snprintf(m.name, sizeof(m.name), "%s", "Elsin");
    snprintf(m.text, sizeof(m.text), "%s", "theirs");
    Chat_OnMessage(&m, 1000);
    ASSERT_EQ_INT(2, Chat_Count());
    ASSERT_EQ_INT(CHAT_TYPE_THEIRS, Chat_EntryType(1));
    /* The wire's seat 2 is the third player, whose colour the line takes. */
    ASSERT_EQ_INT(3, Chat_EntryOwner(1));
    ASSERT_EQ_INT(1, Chat_VisibleRows());
    ASSERT_EQ_STR("Elsin: theirs", Chat_VisibleRow(0));

    /* With it on, both show, oldest first. */
    Settings_SetInt("ChatLevel", 1);
    ASSERT_EQ_INT(2, Chat_VisibleRows());
    ASSERT_EQ_STR("Player: mine", Chat_VisibleRow(0));
    ASSERT_EQ_STR("Elsin: theirs", Chat_VisibleRow(1));
}

/* Text Lines at zero stores nothing at all, which is why it is not the
 * default (legacy:205792). */
TEST(text_lines_at_zero_stores_no_chat) {
    chat_test_reset(1, 5, 0);
    Chat_Open();
    Chat_TypeText("nowhere");
    ASSERT_EQ_INT(1, Chat_Submit(1000));   /* it still went on the wire */
    ASSERT_EQ_INT(0, Chat_Count());
    ASSERT_EQ_INT(0, Chat_VisibleRows());
}

/* The ring holds twenty nine and a new one pushes the oldest out. */
TEST(the_chat_ring_drops_its_oldest_when_it_fills) {
    chat_test_reset(1, 20, 20);
    char line[32];
    for (int i = 0; i < CHAT_RING_SLOTS + 5; i++) {
        snprintf(line, sizeof(line), "line %d", i);
        Chat_Push(line, CHAT_TYPE_THEIRS, 2, 1000);
    }
    ASSERT_EQ_INT(CHAT_RING_SLOTS - 1, Chat_Count());
    snprintf(line, sizeof(line), "line %d", CHAT_RING_SLOTS + 4);
    ASSERT_EQ_STR(line, Chat_EntryText(Chat_Count() - 1));
    /* The block still shows no more than Text Lines of them. */
    ASSERT_EQ_INT(20, Chat_VisibleRows());
}

/* Hue in degrees, or -1 for a grey. */
static int chat_test_hue(int r, int g, int b) {
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    if (mx - mn < 24) return -1;
    double d = mx - mn, h;
    if (mx == r)      h = 60.0 * ((g - b) / d);
    else if (mx == g) h = 60.0 * ((b - r) / d + 2.0);
    else              h = 60.0 * ((r - g) / d + 4.0);
    return (int)(h < 0 ? h + 360.0 : h);
}

/* Every player colour reads on the chat plate over bright snow and over
 * black water, keeps its hue, and stays apart from the others (D-047). */
TEST(chat_ink_reads_on_snow_and_water_for_every_player_colour) {
    ChatInk snow = { 255, 255, 255 }, water = { 0, 0, 0 };
    ChatInk on_snow = Chat_PlateOver(snow), on_water = Chat_PlateOver(water);
    ChatInk names[TAK_PLAYER_COLOR_COUNT];
    for (int c = 0; c < TAK_PLAYER_COLOR_COUNT; c++) {
        const TakPlayerColor *pc = BattleConfig_PlayerColor(c);
        ChatInk name, text;
        Chat_PlayerInk(c, &name, &text);
        printf("\n    %-6s name %3d %3d %3d (%d.%02d) text %3d %3d %3d (%d.%02d)", pc->name,
               name.r, name.g, name.b, Chat_ContrastX100(name, on_snow) / 100,
               Chat_ContrastX100(name, on_snow) % 100, text.r, text.g, text.b,
               Chat_ContrastX100(text, on_snow) / 100, Chat_ContrastX100(text, on_snow) % 100);
        ASSERT(Chat_ContrastX100(name, on_snow) >= 300);
        ASSERT(Chat_ContrastX100(text, on_snow) >= 450);
        ASSERT(Chat_ContrastX100(name, on_water) >= 700);
        ASSERT(Chat_ContrastX100(text, on_water) >= 700);
        int hue = chat_test_hue(pc->r, pc->g, pc->b);
        if (hue >= 0) {
            int dn = abs(chat_test_hue(name.r, name.g, name.b) - hue);
            if (dn > 180) dn = 360 - dn;
            ASSERT(dn <= 8);
        }
        names[c] = name;
    }
    for (int a = 0; a < TAK_PLAYER_COLOR_COUNT; a++)
        for (int b = a + 1; b < TAK_PLAYER_COLOR_COUNT; b++)
            ASSERT(abs(names[a].r - names[b].r) + abs(names[a].g - names[b].g) +
                   abs(names[a].b - names[b].b) >= 48);
    ASSERT(Chat_ContrastX100(Chat_SystemInk(), on_snow) >= 450);
    printf("\n    ");
}

/* One path to the network, the protocol's own chat message. A skirmish
 * with nobody listening still shows the line locally, the way the
 * original's send loop finds no other player and stores yours anyway. */
static int chat_sent_frames;
static uint8_t chat_sent_copy[512];
static size_t chat_sent_len;
static int chat_test_sender(const void *frame, size_t len, void *user) {
    (void)user;
    chat_sent_frames++;
    chat_sent_len = len < sizeof(chat_sent_copy) ? len : sizeof(chat_sent_copy);
    memcpy(chat_sent_copy, frame, chat_sent_len);
    return 0;
}

/* A command line runs and then goes out like any other line, so every
 * player sees "Player: +NOWISEE" (legacy:154470-154500). Refused here,
 * with no battle to allow it, and the typist alone is told so. */
TEST(a_plus_line_runs_and_is_echoed) {
    chat_test_reset(1, 5, 8);
    chat_sent_frames = 0;
    chat_sent_len = 0;
    Chat_SetSender(chat_test_sender, NULL);
    Chat_Open();
    Chat_TypeText("+NOWISEE");
    ASSERT_EQ_INT(1, Chat_Submit(1000));
    ASSERT_EQ_INT(1, chat_sent_frames);
    TAK_NetFrame f;
    ASSERT_EQ_INT(0, TAK_Net_Split(chat_sent_copy, chat_sent_len, &f));
    TAK_MsgChat got;
    ASSERT_EQ_INT(0, TAK_Msg_ChatDecode(&got, f.payload, f.payload_len));
    ASSERT_EQ_STR("+NOWISEE", got.text);
    ASSERT_EQ_INT(0, Chat_IsOpen());
    ASSERT_EQ_INT(2, Chat_Count());
    ASSERT_EQ_STR("Player: +NOWISEE", Chat_EntryText(0));
    ASSERT_EQ_INT(CHAT_TYPE_NOTICE, Chat_EntryType(1));
    ASSERT_EQ_STR("Power codes are off in this game.", Chat_EntryText(1));
    Chat_SetSender(NULL, NULL);
}

/* Typing into the console reaches the console and nothing else. The
 * word attack carries an a, which scrolls the camera, and a k, which
 * kills a unit, so a frame of it proves the battle never saw the keys
 * (legacy:242892-242913). */
TEST(typing_a_chat_line_issues_no_orders) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, igm_boot(&platform, &cfg));
    chat_test_reset(1, 5, 8);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    int mine = igm_own_unit();
    ASSERT(mine >= 0);

    /* Escape acts on the press, not on the hold: a held Escape that
     * cancelled a command does not go on to clear the selection. */
    Units_SelectSingle(mine);
    HUD_SetCommandMode(HUD_CMD_MOVE);
    InGame_DebugEscape(1);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    ASSERT_EQ_INT(1, igm_selection_count());
    InGame_DebugEscape(1);
    ASSERT_EQ_INT(1, igm_selection_count());
    /* Released and pressed again: the second press clears. */
    InGame_DebugEscape(0);
    ASSERT_EQ_INT(1, igm_selection_count());
    InGame_DebugEscape(1);
    ASSERT_EQ_INT(0, igm_selection_count());
    InGame_DebugEscape(0);

    /* Escape with the console open throws the line away and the battle
     * never sees it: the armed command survives (legacy:243003-243004).
     * The next Escape is the battle's own, and cancels the command. */
    Units_SelectSingle(mine);
    HUD_SetCommandMode(HUD_CMD_MOVE);
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    InGame_DebugKeyFrame(0, NULL);
    InGame_DebugKeyFrame(SDL_SCANCODE_G, "give up");
    InGame_DebugKeyFrame(0, NULL);
    ASSERT_EQ_STR("give up", Chat_Line());
    InGame_DebugKeyFrame(SDL_SCANCODE_ESCAPE, NULL);
    ASSERT_EQ_INT(0, Chat_IsOpen());
    ASSERT_EQ_INT(0, Chat_Count());
    ASSERT_EQ_INT(HUD_CMD_MOVE, HUD_GetCommandMode());
    InGame_DebugKeyFrame(0, NULL);
    InGame_DebugKeyFrame(SDL_SCANCODE_ESCAPE, NULL);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    InGame_DebugKeyFrame(0, NULL);

    /* The console takes keys and nothing else: the clock keeps running
     * and a whole frame still returns to the battle with the line up,
     * the one way it must not behave like the F1 menu. */
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    InGame_DebugKeyFrame(0, NULL);
    ASSERT_EQ_INT(1, Chat_IsOpen());
    ASSERT_EQ_INT(0, InGame_IsPaused());
    int ticks_before = world->skirmish_elapsed_ticks;
    InGame_DebugRunSimTicks(30);
    ASSERT_EQ_INT(ticks_before + 30, world->skirmish_elapsed_ticks);
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, igm_frame(&platform, &timer));
    ASSERT_EQ_INT(1, Chat_IsOpen());
    Chat_Cancel();

    /* Somewhere the camera can move in either direction. */
    world->cam_x = 256;
    world->cam_y = 256;
    Units_SelectSingle(mine);
    HUD_SetCommandMode(HUD_CMD_MOVE);

    int alive_before = chat_test_alive_units();
    ASSERT(alive_before > 0);
    int32_t cam_x = world->cam_x, cam_y = world->cam_y;

    /* Enter opens the line. */
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    ASSERT_EQ_INT(1, Chat_IsOpen());

    static const int scan[6] = {
        SDL_SCANCODE_A, SDL_SCANCODE_T, SDL_SCANCODE_T,
        SDL_SCANCODE_A, SDL_SCANCODE_C, SDL_SCANCODE_K
    };
    static const char *const chars[6] = { "a", "t", "t", "a", "c", "k" };
    for (int i = 0; i < 6; i++) {
        InGame_DebugKeyFrame(scan[i], chars[i]);
        InGame_DebugKeyFrame(0, NULL);          /* the key comes back up */
    }

    ASSERT_EQ_STR("attack", Chat_Line());
    /* Units_DebugKillFirst marks a unit dying the moment it runs, so an
     * unchanged count is proof the k never reached it. */
    ASSERT_EQ_INT(alive_before, chat_test_alive_units());
    ASSERT_EQ_INT((int)cam_x, (int)world->cam_x);   /* the a scrolled nothing */
    ASSERT_EQ_INT((int)cam_y, (int)world->cam_y);
    ASSERT_EQ_INT(HUD_CMD_MOVE, HUD_GetCommandMode());
    ASSERT_EQ_INT(1, igm_selection_count());

    /* Enter sends and closes, and the line is in the list. */
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    ASSERT_EQ_INT(0, Chat_IsOpen());
    ASSERT_EQ_INT(1, Chat_Count());
    ASSERT_EQ_STR("Player: attack", Chat_EntryText(0));
    InGame_DebugKeyFrame(0, NULL);

    /* The control: with the console shut the same key does move the
     * camera, so the assertions above were testing something. */
    InGame_DebugKeyFrame(SDL_SCANCODE_A, NULL);
    ASSERT(world->cam_x < cam_x);

    igm_teardown(&platform);
}

static void ui_usage(const char *argv0) {
    printf("usage: %s [--shard=K/N] [--verify-shards] [--list-shards=N]"
           " [--case-list=FILE] [name-substring]\n", argv0);
}


/* ── Saving and loading a battle ────────────────────────────────────
 *
 * The F1 menu opens the original's own dialogs (legacy:154703-154712
 * into legacy:158806-158813), the list is the saved game directory
 * with the extension stripped (legacy:159073-159085), and every
 * refusal is shown in the shipped ok.gui box rather than swallowed.
 *
 * The saves these write go to a scratch directory, never the player's
 * own, and the directory is emptied before each test. */

#define SB_SCRATCH_DIR "save_screens_scratch"

static void sb_clear_saves(void) {
    Paths_SetOverride(SB_SCRATCH_DIR);
    /* One global, so a case that failed before putting it back would
     * take the next one with it. */
    Paths_PretendSavesArePending(-1);
    TAK_SaveEntry *list = NULL;
    int n = SaveList_Scan(&list);
    for (int i = 0; i < n; i++) remove(list[i].path);
    SaveList_Free(list);
}

static void sb_teardown(TAK_Platform *platform) {
    if (SaveBrowser_IsOpen()) SaveBrowser_Close();
    sb_clear_saves();
    Paths_SetOverride(NULL);
    igm_teardown(platform);
}

/* Open the F1 menu over a live skirmish and press one of its buttons. */
static int sb_open_menu_and_press(const char *button) {
    InGame_DebugToggleMenu();
    if (!InGameMenu_IsOpen()) return -1;
    return InGameMenu_Press(button);
}

/* Live units by owner, and how many of those are monarchs. */
static void sb_count_by_player(int *live, int *kings) {
    int n = 0, i;
    const Unit *units = Units_GetActive(&n);
    for (i = 0; i <= TAK_MAX_PLAYERS; i++) { live[i] = 0; kings[i] = 0; }
    for (i = 0; i < n; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE) continue;
        if (u->player_id < 0 || u->player_id > TAK_MAX_PLAYERS) continue;
        live[u->player_id]++;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (d && d->commander) kings[u->player_id]++;
    }
}

/* ── The one button box ─────────────────────────────────────────────
 * Its message wraps to the Message cell (legacy:146815). */

/* The bounds of every canvas pixel a message changes against a blank. */
static int mb_ink(const char *text, SDL_Rect *ink) {
    SDL_Surface *off = UI_Offscreen();
    if (!off) return -1;
    size_t bytes = (size_t)off->pitch * (size_t)off->h;
    uint8_t *blank = malloc(bytes);
    if (!blank) return -1;
    SDL_FillRect(off, NULL, 0);
    if (MessageBox_Open(" ") != 0) { free(blank); return -1; }
    MessageBox_Render();
    memcpy(blank, off->pixels, bytes);
    SDL_FillRect(off, NULL, 0);
    if (MessageBox_Open(text) != 0) { free(blank); return -1; }
    MessageBox_Render();
    int x0 = off->w, y0 = off->h, x1 = -1, y1 = -1;
    for (int y = 0; y < off->h; y++) {
        const uint32_t *a = (const uint32_t *)(blank + (size_t)y * off->pitch);
        const uint32_t *b = (const uint32_t *)((const uint8_t *)off->pixels +
                                               (size_t)y * off->pitch);
        for (int x = 0; x < off->w; x++) {
            if (a[x] == b[x]) continue;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
    }
    free(blank);
    if (x1 < 0) return -1;
    ink->x = x0;
    ink->y = y0;
    ink->w = x1 - x0 + 1;
    ink->h = y1 - y0 + 1;
    return 0;
}

TEST(a_long_message_wraps_inside_the_one_button_box) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());

    /* A short message is one line, centred in its cell. */
    SDL_Rect ink1, cell;
    ASSERT_EQ_INT(0, mb_ink("There are no saved games.", &ink1));
    ASSERT_EQ_INT(0, MessageBox_Rect("Message", &cell));
    Font *f1 = GUIRuntime_WidgetFont(MessageBox_Runtime(), "Message");
    ASSERT_NOT_NULL(f1);
    printf("(ink %d,%d %dx%d cell %d,%d %dx%d line %d) ", ink1.x, ink1.y,
           ink1.w, ink1.h, cell.x, cell.y, cell.w, cell.h, Font_LineHeight(f1));
    ASSERT(ink1.h <= Font_LineHeight(f1));
    ASSERT(abs((2 * ink1.x + ink1.w) - (2 * cell.x + cell.w)) <= 2);
    ASSERT(abs((2 * ink1.y + ink1.h) - (2 * cell.y + cell.h)) <= 2 * 4);
    MessageBox_Close();

    /* Replays over an empty directory says so on one unwrapped line. */
    Paths_SetOverride("replay_message_scratch");
    ASSERT_EQ_INT(0, SaveBrowser_Open(SAVEBROWSER_REPLAYS));
    ASSERT_EQ_INT(0, SaveBrowser_RowCount());
    ASSERT_EQ_INT(1, MessageBox_IsOpen());
    ASSERT_EQ_INT(0, MessageBox_Rect("Message", &cell));
    int mw = GUIRuntime_MeasureWidgetText(MessageBox_Runtime(), "Message",
                                          MessageBox_Text());
    printf("(\"%s\" is %d px in a %d px cell) ", MessageBox_Text(), mw, cell.w);
    ASSERT(mw > 0);
    ASSERT(mw <= cell.w);
    SaveBrowser_Close();
    MessageBox_Close();
    Paths_SetOverride(NULL);
    /* A refusal naming a map, the longest the box takes, and one word
     * wider than the cell. */
    char longest[256], one_word[256];
    longest[0] = '\0';
    while (strlen(longest) + 12 < sizeof(longest))
        strcat(longest, "every word, ");
    memset(one_word, 'W', sizeof(one_word) - 1);
    one_word[sizeof(one_word) - 1] = '\0';
    const char *texts[3] = {
        "The map \"Darien Crossing\" on this system is a different size "
        "than the one this save was played on.",
        longest,
        one_word,
    };
    const int sizes[2][2] = { { 640, 480 }, { 1280, 720 } };
    for (int s = 0; s < 2; s++) {
        ASSERT_EQ_INT(0, UI_SetCanvasSize(&platform, sizes[s][0], sizes[s][1]));
        for (int t = 0; t < 3; t++) {
            SDL_Rect ink, box, ok;
            ASSERT_EQ_INT(0, mb_ink(texts[t], &ink));
            ASSERT_EQ_INT(0, MessageBox_Rect(NULL, &box));
            GUIRuntime *rt = MessageBox_Runtime();
            ASSERT_NOT_NULL(rt);
            ASSERT_EQ_INT(0, GUIRuntime_WidgetDrawRect(
                                 rt, widget_index_named(rt, "Ok"), &ok));
            Font *f = GUIRuntime_WidgetFont(rt, "Message");
            ASSERT_NOT_NULL(f);
            printf("(%dx%d text %d: ink %d,%d %dx%d box %d,%d %dx%d ok top %d) ",
                   sizes[s][0], sizes[s][1], t, ink.x, ink.y, ink.w, ink.h,
                   box.x, box.y, box.w, box.h, ok.y);
            ASSERT(ink.x >= box.x);
            ASSERT(ink.x + ink.w <= box.x + box.w);
            ASSERT(ink.y >= box.y);
            ASSERT(ink.y + ink.h <= ok.y);
            ASSERT(ink.h > Font_LineHeight(f));
        }
    }
    MessageBox_Close();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A load brings back one army, not two.
 *
 * The loading screen builds a world and spawns each player a monarch,
 * and a save carries the army it was written with. Those two have to
 * be the same army, or a load hands the player a battle with doubled
 * state and no error anywhere, which is the failure that survives
 * longest because nothing complains.
 *
 * The switch that stops the spawn is World_SetRestoring(1), and it
 * goes immediately AFTER World_BeginLoad, never before: BeginLoad
 * clears the flag, which is what stops a leaked one reaching the
 * next battle. Two sites need it, both on the line after a
 * successful World_BeginLoad:
 *
 *   src/ui/battle_setup.c, bs_take_browser_result, the lobby path;
 *   src/main.c, the GAMESTATE_IN_GAME branch that consumes
 *   InGameMenu_TakeRestart, guarded by Loading_HasPendingSave(),
 *   which is the F1 menu path because main.c is what brings that
 *   world up.
 *
 * Neither call is here yet, because World_SetRestoring lands with
 * the branch that writes units into the file. This case is green
 * today only because that file carries no units to double, and it
 * turns red the moment they arrive without those two lines. */
/* A playtester's report: Play the campaign, Load Game, and the battle
 * comes up with the music going and nothing answering a click. This is
 * that path, the book's Load Game on a save made in the first chapter:
 * one army and not two, the script's hero once, the briefing put away,
 * and a click on a unit selecting it. */
/* takmission32_mt is won by KillUnitType=VERSWORD, 17: the second seat
 * loses seventeen swordsmen, counted through a save and a load
 * (legacy:239432-239470, legacy:240604-240618). */
static int kc_swordsmen(int *out, int cap) {
    int n = 0, count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count && n < cap; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 2 &&
            (int)units[i].def_idx == Units_FindDefByName("VERSWORD")) out[n++] = i;
    return n;
}

static void kc_kill(int n) {
    int h[32];
    int have = kc_swordsmen(h, 32);
    for (int i = 0; i < n && i < have; i++) Units_DebugKillHandle(h[i]);
    InGame_DebugRunSimTicks(300);
}

TEST(seventeen_swordsmen_win_takmission32_through_a_save) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();
    int next = Story_StartMissionFile(&platform, "takmission32_mt.ota");
    ASSERT(next == GAMESTATE_GAME_LOADING || next == GAMESTATE_CREDITS);
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    /* Twenty swordsmen of the second seat, out of everyone's way. */
    for (int i = 0; i < 20; i++) {
        int h = Units_Spawn(Units_FindDefByName("VERSWORD"), 2, 0,
                            (30 + (i % 5) * 3) * 16, (215 + (i / 5) * 3) * 16);
        ASSERT(h >= 0);
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    }
    kc_kill(1);
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    kc_kill(4);
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    int h[32];
    int saved = kc_swordsmen(h, 32);
    printf("[%d swordsmen saved] ", saved);
    ASSERT(saved >= 12);

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("SaveGame"));
    SaveBrowser_SetName("Seventeen");
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));
    InGameMenu_Close();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);

    ASSERT_EQ_INT(0, Story_Init(&platform));
    ASSERT_EQ_INT(0, SaveBrowser_Open(SAVEBROWSER_LOAD));
    SaveBrowser_SelectRow(0);
    ASSERT_EQ_INT(SAVEBROWSER_LOAD_READY, SaveBrowser_Press("LoadGame"));
    TAK_SaveGame *sg = SaveBrowser_TakeLoad();
    ASSERT_NOT_NULL(sg);
    const TAK_SaveInfo *info = Save_Info(sg);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &info->cfg, info->map_name, info->map_kingdom));
    World_SetRestoring(1);
    Loading_SetPendingSave(sg);
    SaveBrowser_Close();
    Story_Shutdown();
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++)
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_STR("", Loading_SaveRefusal());
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    if (Briefing_IsOpen()) InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_INT(saved, kc_swordsmen(h, 32));

    kc_kill(11);
    ASSERT_EQ_INT(0, world->skirmish_game_over);
    kc_kill(1);
    ASSERT_EQ_INT(1, world->skirmish_game_over);
    ASSERT_EQ_INT(1, world->skirmish_local_result);

    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    sb_clear_saves();
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

TEST(a_campaign_save_loaded_from_the_book_takes_orders) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();

    /* A playtester's report: nothing answered a click while Escape left for
     * the menu. The book ticked the dialog without presenting the frame,
     * and the Escape that closed it was still down on the next frame. */
    ASSERT_EQ_INT(0, Story_Init(&platform));
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_DebugPress("LoadGame"));
    ASSERT_EQ_INT(1, SaveBrowser_IsOpen());
    uint32_t shown = UI_DebugPresentCount();
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_Tick(&platform, 1.0f / 60.0f));
    ASSERT_EQ_INT(1, SaveBrowser_IsOpen());
    ASSERT_EQ_INT((int)shown + 1, (int)UI_DebugPresentCount());
    /* Escape in the dialog closes it and is not a second press on the
     * book on the frame after. Released and pressed again, it leaves,
     * and a held key is one press. */
    ASSERT_EQ_INT(SAVEBROWSER_CANCELLED, SaveBrowser_PressKey("Esc"));
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_DebugBrowserResult(SAVEBROWSER_CANCELLED, &platform));
    ASSERT_EQ_INT(0, SaveBrowser_IsOpen());
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_DebugKeyFrame(SDL_SCANCODE_ESCAPE));
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_DebugKeyFrame(0));
    ASSERT_EQ_INT(GAMESTATE_MENU, Story_DebugKeyFrame(SDL_SCANCODE_ESCAPE));
    ASSERT_EQ_INT(GAMESTATE_CAMPAIGN, Story_DebugKeyFrame(SDL_SCANCODE_ESCAPE));
    Story_Shutdown();

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "takmission01_mt", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "takmission01_mt", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    InGame_DebugRunSimTicks(120);
    int emen_def = Units_FindDefByName("NPCEMEN");
    ASSERT(emen_def >= 0);
    int live_before[TAK_MAX_PLAYERS + 1], kings_before[TAK_MAX_PLAYERS + 1];
    sb_count_by_player(live_before, kings_before);

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("SaveGame"));
    SaveBrowser_SetName("Chapter One");
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));
    InGameMenu_Close();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);

    /* The book's Load Game (src/ui/story.c, take_browser_result). */
    ASSERT_EQ_INT(0, Story_Init(&platform));
    ASSERT_EQ_INT(0, SaveBrowser_Open(SAVEBROWSER_LOAD));
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    SaveBrowser_SelectRow(0);
    ASSERT_EQ_INT(SAVEBROWSER_LOAD_READY, SaveBrowser_Press("LoadGame"));
    TAK_SaveGame *sg = SaveBrowser_TakeLoad();
    ASSERT_NOT_NULL(sg);
    const TAK_SaveInfo *info = Save_Info(sg);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &info->cfg, info->map_name, info->map_kingdom));
    World_SetRestoring(1);
    Loading_SetPendingSave(sg);
    SaveBrowser_Close();
    Story_Shutdown();

    ASSERT_EQ_INT(0, Loading_Init(&platform));
    next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_STR("", Loading_SaveRefusal());
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    int live_after[TAK_MAX_PLAYERS + 1], kings_after[TAK_MAX_PLAYERS + 1];
    sb_count_by_player(live_after, kings_after);
    int unit_count = 0, emens = 0;
    const Unit *units = Units_GetActive(&unit_count);
    for (int i = 0; i < unit_count; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && (int)units[i].def_idx == emen_def) emens++;
    }
    printf("(p1 %d->%d, p2 %d->%d, Emen x%d, briefing %d, paused %d) ",
           live_before[1], live_after[1], live_before[2], live_after[2],
           emens, Briefing_IsOpen(), InGame_IsPaused());
    ASSERT_EQ_INT(live_before[1], live_after[1]);
    ASSERT_EQ_INT(live_before[2], live_after[2]);
    ASSERT_EQ_INT(1, emens);
    ASSERT_EQ_INT(1, MissionScript_HasScript());

    /* Past the briefing, the clock runs and a click takes. */
    if (Briefing_IsOpen()) InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    ASSERT_EQ_INT(0, Briefing_IsOpen());
    ASSERT_EQ_INT(0, InGame_IsPaused());
    Timer timer;
    Timer_Init(&timer);
    timer.accumulator = timer.sim_dt;
    int ticks0 = world->mission_elapsed_ticks;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &timer));
    ASSERT(world->mission_elapsed_ticks > ticks0);
    int mine = -1;
    units = Units_GetActive(&unit_count);
    for (int i = 0; i < unit_count && mine < 0; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 1) mine = i;
    }
    ASSERT(mine >= 0);
    Units_SelectSingle(-1);
    /* An earlier case can leave a command armed, which would take the
     * click as an order. */
    HUD_ClearCommandMode();
    /* The unit is drawn up the screen by its ground's lift, and the box
     * a click is tried against turns with it. Click where it is. */
    int32_t click_y = units[mine].world_y;
    for (int lift = 0; lift <= 96; lift += 2) {
        if (Units_PickAt(units[mine].world_x, units[mine].world_y - lift, 0) == mine) {
            click_y = units[mine].world_y - lift;
            break;
        }
    }
    InGame_WorldClick(units[mine].world_x, click_y, 0);
    int selected = 0;
    const int *sel = Units_GetSelection(&selected);
    (void)sel;
    ASSERT_EQ_INT(1, selected);

    sb_teardown(&platform);
}

/* A playtester's report, #275: a mission saved and loaded from the
 * skirmish screen's Load did not go on running its script. The original
 * restores the save's mission whichever screen the Load came from
 * (legacy:159443-159470), and the battle after it is the one that would
 * have been played. */
TEST(a_mission_loaded_from_the_skirmish_screen_plays_on_as_saved) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "takmission01_mt", sizeof(cfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "takmission01_mt", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    InGame_DebugRunSimTicks(120);
    /* Into the town, until the script takes down the trigger there and
     * Emen's orders are under way, and save in the middle of it. */
    ASSERT_EQ_INT(1, MissionScript_DebugTrigger(0, NULL, NULL, NULL, NULL, NULL));
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    for (int i = 0; i < unit_count; i++) {
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == 1) {
            Units_CommandMoveUnit(i, 130 * 16, 76 * 16);
        }
    }
    int waited = 0;
    while (waited < 6000 && MissionScript_DebugTrigger(0, NULL, NULL, NULL, NULL, NULL)) {
        InGame_DebugRunSimTicks(30);
        waited += 30;
    }
    printf("(town reached after %d ticks) ", waited);
    ASSERT_EQ_INT(0, MissionScript_DebugTrigger(0, NULL, NULL, NULL, NULL, NULL));
    InGame_DebugRunSimTicks(90);

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("SaveGame"));
    SaveBrowser_SetName("Chapter One");
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));
    InGameMenu_Close();
    /* On from the save, unsaved. */
    InGame_DebugRunSimTicks(1800);
    uint32_t played_script = TAK_SimHash_Mission(TAK_SIM_HASH_SEED);
    uint32_t played_world = TAK_SimHash();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);

    /* The lobby's Load. */
    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));
    BattleSetup_Press("LoadSkirmish");
    ASSERT_EQ_INT(1, BattleSetup_BrowserOpen());
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    SaveBrowser_SelectRow(0);
    ASSERT_EQ_INT(SAVEBROWSER_LOAD_READY, SaveBrowser_Press("LoadGame"));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING,
                  BattleSetup_DebugBrowserResult(SAVEBROWSER_LOAD_READY, &platform));
    BattleSetup_Shutdown();

    ASSERT_EQ_INT(0, Loading_Init(&platform));
    next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_STR("", Loading_SaveRefusal());
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    ASSERT_EQ_INT(1, MissionScript_HasScript());
    if (Briefing_IsOpen()) InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    InGame_DebugRunSimTicks(1800);
    uint32_t loaded_script = TAK_SimHash_Mission(TAK_SIM_HASH_SEED);
    uint32_t loaded_world = TAK_SimHash();
    printf("(script %08x / %08x, world %08x / %08x) ", played_script, loaded_script,
           played_world, loaded_world);
    ASSERT_EQ_INT((int)played_script, (int)loaded_script);
    ASSERT_EQ_INT((int)played_world, (int)loaded_world);

    sb_teardown(&platform);
}

/* A-013. Saved while a computer's ship is carrying a wave over the water,
 * the battle plays on from the load as it did unsaved. */
TEST(a_ferry_under_way_plays_on_the_same_after_a_load) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "Varro Passage", sizeof(cfg.map_name) - 1);
    cfg.seed = 7919;
    for (int k = 0; k < 2; k++) {
        cfg.players[k].kind = TAK_SLOT_AI;
        cfg.players[k].ai_difficulty = 2;
        cfg.players[k].side = 0;
    }
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "Varro Passage", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugPlayWithoutHumans(1);
    int sailing = 0, waited = 0;
    while (waited < 20 * 3600 && !sailing) {
        InGame_DebugRunSimTicks(60);
        waited += 60;
        for (int p = 1; p <= 2; p++)
            if (TAK_AI_DebugFerryStage(p) == 3) sailing = p;
    }
    printf("(seat %d sailing after %d ticks) ", sailing, waited);
    ASSERT(sailing > 0);

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("SaveGame"));
    SaveBrowser_SetName("Over the Water");
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));
    InGameMenu_Close();
    InGame_DebugRunSimTicks(1800);
    uint32_t played = TAK_SimHash();
    int played_stage = TAK_AI_DebugFerryStage(sailing);
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);

    ASSERT_EQ_INT(0, BattleSetup_Init(&platform));
    BattleSetup_Press("LoadSkirmish");
    ASSERT_EQ_INT(1, BattleSetup_BrowserOpen());
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    SaveBrowser_SelectRow(0);
    ASSERT_EQ_INT(SAVEBROWSER_LOAD_READY, SaveBrowser_Press("LoadGame"));
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING,
                  BattleSetup_DebugBrowserResult(SAVEBROWSER_LOAD_READY, &platform));
    BattleSetup_Shutdown();
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_STR("", Loading_SaveRefusal());
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugPlayWithoutHumans(1);
    ASSERT_EQ_INT(3, TAK_AI_DebugFerryStage(sailing));
    InGame_DebugRunSimTicks(1800);
    uint32_t loaded = TAK_SimHash();
    printf("(world %08x / %08x, ferry stage %d / %d) ", played, loaded, played_stage,
           TAK_AI_DebugFerryStage(sailing));
    ASSERT_EQ_INT(played_stage, TAK_AI_DebugFerryStage(sailing));
    ASSERT_EQ_INT((int)played, (int)loaded);
    InGame_DebugPlayWithoutHumans(0);
    sb_teardown(&platform);
}

TEST(a_load_brings_back_one_army_not_two) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();
    BattleConfig cfg;
    ASSERT_EQ_INT(0, igm_boot(&platform, &cfg));

    int live_before[TAK_MAX_PLAYERS + 1], kings_before[TAK_MAX_PLAYERS + 1];
    sb_count_by_player(live_before, kings_before);

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("SaveGame"));
    SaveBrowser_SetName("One Army");
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("LoadGame"));
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    SaveBrowser_SelectRow(0);
    SaveBrowserResult r = SaveBrowser_Press("LoadGame");
    ASSERT_EQ_INT(SAVEBROWSER_LOAD_READY, r);
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, InGameMenu_TakeBrowserResult(r));

    BattleConfig again;
    char again_map[96], again_kingdom[32];
    ASSERT_EQ_INT(1, InGameMenu_TakeRestart(&again, again_map, sizeof(again_map),
                                            again_kingdom, sizeof(again_kingdom)));
    InGame_Shutdown();
    World_End(&platform);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &again, again_map, again_kingdom));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_STR("", Loading_SaveRefusal());
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    int live_after[TAK_MAX_PLAYERS + 1], kings_after[TAK_MAX_PLAYERS + 1];
    sb_count_by_player(live_after, kings_after);
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (cfg.players[p - 1].kind == TAK_SLOT_CLOSED) continue;
        printf("(p%d %d->%d units, %d->%d kings) ", p,
               live_before[p], live_after[p], kings_before[p], kings_after[p]);
        ASSERT_EQ_INT(1, kings_after[p]);
        ASSERT_EQ_INT(live_before[p], live_after[p]);
    }

    sb_teardown(&platform);
}

/* Save Game brings up the shipped save dialog over the menu, which
 * stays drawn behind it (legacy:154703-154710). */
/* A save carrying Creon is expansion content, and a base install is
 * told so rather than shown a missing definition (legacy:159603). The
 * same file opens once the expansion is back. */
TEST(a_creon_save_needs_the_expansion_installed) {
    if (mount_iron_plague() != 0) SKIP("no game dir");
    if (!install_has_iron_plague_files()) {
        VFS_Shutdown();
        SKIP("install has no Iron Plague");
    }
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();

    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    strncpy(cfg.map_name, "King of the Hill", sizeof(cfg.map_name) - 1);
    cfg.players[0].side = TAK_SIDE_CREON;
    cfg.players[1].kind = TAK_SLOT_AI;
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &cfg, "King of the Hill",
                                     "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);

    char path[TAK_SAVE_PATH_MAX], err[256];
    err[0] = '\0';
    ASSERT_EQ_INT(0, Paths_SaveFile("Creon Field", path, sizeof(path)));
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof(err)));

    Loading_Shutdown();
    World_End(&platform);
    VFS_Shutdown();

    ASSERT_EQ_INT(0, mount_base_game());
    ASSERT_EQ_INT(0, SaveBrowser_Open(SAVEBROWSER_LOAD));
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    SaveBrowser_SelectRow(0);
    SaveBrowserResult refused = SaveBrowser_Press("LoadGame");
    SaveBrowser_Close();
    VFS_Shutdown();

    ASSERT_EQ_INT(0, mount_iron_plague());
    ASSERT_EQ_INT(0, SaveBrowser_Open(SAVEBROWSER_LOAD));
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    SaveBrowser_SelectRow(0);
    SaveBrowserResult allowed = SaveBrowser_Press("LoadGame");
    TAK_SaveGame *sg = SaveBrowser_TakeLoad();
    if (sg) Save_ReadClose(sg);
    SaveBrowser_Close();

    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();

    ASSERT_EQ_INT(SAVEBROWSER_OPEN, refused);
    ASSERT_EQ_INT(SAVEBROWSER_LOAD_READY, allowed);
}

/* Load Game brings up the other file, with its own accelerators and no
 * name field (legacy:158806-158813). */
/* The F1 menu: the shipped buttons, the clock stopped while it is up
 * in single player and skirmish (legacy:145870-145873, sim gate
 * legacy:242962), Escape resuming, Game Information and the exit
 * submenu. */
TEST(the_simulation_stops_while_the_menu_is_open) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig cfg;
    ASSERT_EQ_INT(0, igm_boot(&platform, &cfg));
    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);

    InGame_DebugRunSimTicks(30);
    int before = world->skirmish_elapsed_ticks;
    ASSERT_EQ_INT(30, before);
    ASSERT_EQ_INT(0, InGameMenu_IsOpen());
    InGame_DebugToggleMenu();
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());
    InGame_DebugRunSimTicks(60);
    ASSERT_EQ_INT(before, world->skirmish_elapsed_ticks);
    /* A whole frame with the menu up runs no ticks either. */
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, igm_frame(&platform, &timer));
    ASSERT_EQ_INT(before, world->skirmish_elapsed_ticks);
    InGame_DebugToggleMenu();
    ASSERT_EQ_INT(0, InGameMenu_IsOpen());
    InGame_DebugRunSimTicks(60);
    ASSERT_EQ_INT(before + 60, world->skirmish_elapsed_ticks);

    /* F1 brings up the mode's menu with the buttons the shipped file
     * authors, and the accelerator string that makes Enter and Escape
     * resume (legacy:154643-154655). */
    InGame_DebugToggleMenu();
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());
    ASSERT_EQ_STR("data/guis/f2menuskirmish.gui", InGameMenu_DialogPath());
    static const char *const names[6] = {
        "Options", "GameInfo", "Exit", "LoadGame", "SaveGame", "Resume"
    };
    for (int i = 0; i < 6; i++) {
        printf("(%s) ", names[i]);
        ASSERT_EQ_INT(1, InGameMenu_HasButton(names[i]));
    }
    ASSERT_EQ_STR("Exit/Restart Game", InGameMenu_ButtonHelp("Exit"));
    ASSERT_EQ_STR("Resume Game", InGameMenu_ButtonHelp("Resume"));
    ASSERT_EQ_STR("#Enter#Resume#Esc#Resume", InGameMenu_Accelerators());
    /* The menu owns the frame and the battle stays put. */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, igm_frame(&platform, &timer));
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());
    /* Its Options carry the Resolution slider's sizes as the menu's do,
     * and the battle takes a step at once (legacy:157711-157721). */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("Options"));
    ASSERT_EQ_INT(1, Options_ClickWidget("Visual"));
    ASSERT_EQ_INT(HUD_SCALE_FIT, platform.scale_mode);
    ASSERT_EQ_INT(1, Options_ClickWidget("incbutton"));
    ASSERT_EQ_INT(HUD_SCALE_ORIGINAL, platform.scale_mode);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, igm_frame(&platform, &timer));
    ASSERT_EQ_INT(1, Options_ClickWidget("Cancel"));
    ASSERT_EQ_INT(HUD_SCALE_FIT, platform.scale_mode);

    /* Escape presses the button the accelerator string names, which is
     * Resume, so the battle comes back (legacy:154721-154726). */
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_PressKey("Esc"));
    ASSERT_EQ_INT(0, InGameMenu_IsOpen());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, igm_frame(&platform, &timer));

    /* A playtester's report, "gameinfo": the menu's second button did
     * nothing. It opens the original's Game Information dialog over the
     * menu (legacy:154864-154930), a skirmish on the settings tab, the
     * battle's own options a row each in the original's order
     * (legacy:155173-155230). */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("GameInfo"));
    ASSERT_EQ_INT(1, GameInfo_IsOpen());
    ASSERT_EQ_STR("GameSettings", GameInfo_Tab());
    ASSERT_EQ_INT(6, GameInfo_RowCount());
    printf("[%s] ", GameInfo_Row(0));
    printf("[%s] ", GameInfo_Row(4));
    printf("[%s] ", GameInfo_Row(5));
    ASSERT_EQ_STR(cfg.line_of_sight ? "Line of Sight: On" : "Line of Sight: Off", GameInfo_Row(0));
    ASSERT_EQ_STR("Map: King of the Hill", GameInfo_Row(4));
    char units[64];
    snprintf(units, sizeof(units), "Max Units: %d", cfg.units_per_side);
    ASSERT_EQ_STR(units, GameInfo_Row(5));
    /* A skirmish has no briefing, and the tab says so. */
    ASSERT_EQ_INT(0, GameInfo_Press("Briefing"));
    ASSERT_EQ_STR("Briefing", GameInfo_Tab());
    ASSERT(GameInfo_RowCount() >= 1);
    ASSERT(strncmp(GameInfo_Row(0), "WARNING:", 8) == 0);
    /* The menu stays up behind it, and Ok comes back to the menu. */
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());
    ASSERT_EQ_INT(1, GameInfo_Press("Ok"));
    ASSERT_EQ_INT(0, GameInfo_IsOpen());
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());

    /* Exit opens the exit submenu, which leaves the battle only on Exit
     * Battle (legacy:154732 into legacy:156257-156272, handler
     * legacy:156320-156400). Cancel and Escape both go back. */
    ASSERT_EQ_STR("data/guis/f2menuskirmish.gui", InGameMenu_DialogPath());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("Exit"));
    ASSERT_EQ_STR("data/guis/singleplayerexitmenu.gui", InGameMenu_DialogPath());
    ASSERT_EQ_INT(1, InGameMenu_HasButton("ExitToWindows"));
    ASSERT_EQ_INT(1, InGameMenu_HasButton("ExitToMainMenu"));
    ASSERT_EQ_INT(1, InGameMenu_HasButton("Restart"));
    ASSERT_EQ_INT(1, InGameMenu_HasButton("Cancel"));
    ASSERT_EQ_STR("Exit Battle", InGameMenu_ButtonHelp("ExitToMainMenu"));
    ASSERT_EQ_STR("#Enter#Cancel#Esc#Cancel", InGameMenu_Accelerators());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("Cancel"));
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());
    ASSERT_EQ_STR("data/guis/f2menuskirmish.gui", InGameMenu_DialogPath());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("Exit"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_PressKey("Esc"));
    ASSERT_EQ_STR("data/guis/f2menuskirmish.gui", InGameMenu_DialogPath());
    /* Exit Battle is the one button that leaves. */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("Exit"));
    ASSERT_EQ_INT(GAMESTATE_MENU, InGameMenu_Press("ExitToMainMenu"));
    InGameMenu_Close();
    igm_teardown(&platform);

    /* A mission's Game Information opens on its briefing, the text a line
     * to a row. */
    ASSERT_EQ_INT(0, setup_vfs());
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    BattleConfig mcfg;
    BattleConfig_SetDefaults(&mcfg);
    strncpy(mcfg.map_name, "takmission01_mt", sizeof(mcfg.map_name) - 1);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &mcfg, "takmission01_mt", "aramon"));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_INT(0, InGame_Init(&platform));
    InGame_DebugKeyFrame(SDL_SCANCODE_RETURN, NULL);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("GameInfo"));
    ASSERT_EQ_STR("Briefing", GameInfo_Tab());
    /* The original's glyph advance makes the second objective, 286 px
     * with its bullet, wider than the 281 px text cell, so it takes two
     * rows. */
    ASSERT_EQ_INT(4, GameInfo_RowCount());
    {
        /* A frame of it, kept for looking at. */
        Timer t2;
        Timer_Init(&t2);
        t2.accumulator = 0.0;
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &t2));
        ASSERT_EQ_INT(0, GameInfo_Press("GameSettings"));
        ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGame_Tick(&platform, &t2));
        ASSERT_EQ_INT(0, GameInfo_Press("Briefing"));
    }
    ASSERT_NOT_NULL(strstr(GameInfo_Row(3), "Protect Emen at all costs."));
    ASSERT_EQ_INT(0, GameInfo_Press("GameSettings"));
    /* No Monarch Expendable row in a mission (legacy:155189). */
    ASSERT_EQ_INT(5, GameInfo_RowCount());
    ASSERT_EQ_STR("Map: takmission01_mt", GameInfo_Row(3));
    GameInfo_Close();
    InGameMenu_Close();
    InGame_Shutdown();
    Loading_Shutdown();
    World_End(&platform);
    UI_Shutdown();
    teardown_platform(&platform);
    VFS_Shutdown();
}

/* A saved game shows up in the list by the name the player typed, with
 * the map and the clock the right hand panel carries
 * (legacy:159131-159160). */
/* What a save shows in the shipped dialogs: the F1 menu opens the
 * original's save and load dialogs (legacy:154703-154712), the row
 * carries its map, time, side and a picture of the battle, saving over
 * a name replaces it and Delete takes it, both with nothing asked. */
TEST(a_saved_game_appears_in_the_load_list) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();
    BattleConfig cfg;
    ASSERT_EQ_INT(0, igm_boot(&platform, &cfg));

    /* A minute of battle, so the Game Time column has something to say. */
    InGame_DebugRunSimTicks(60 * SIM_TICKS_PER_SECOND);

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("SaveGame"));
    ASSERT_EQ_INT(1, InGameMenu_BrowserOpen());
    ASSERT_EQ_INT(1, SaveBrowser_IsOpen());
    ASSERT_EQ_STR("data/guis/savegame.gui", SaveBrowser_DialogPath());
    ASSERT_EQ_STR("#Enter#SaveGame#Esc#Cancel", SaveBrowser_Accelerators());
    static const char *const parts[6] = {
        "GameList", "GameName", "GameNameTemplate", "DeleteGame", "SaveGame", "Cancel"
    };
    for (int i = 0; i < 6; i++) {
        printf("(%s) ", parts[i]);
        ASSERT_EQ_INT(1, SaveBrowser_HasWidget(parts[i]));
    }
    /* The menu is still up behind it, and the battle was never left. */
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Tick(&platform));
    /* Cancel goes back to the menu (legacy:156337-156341 is the same
     * return). */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SaveBrowser_Press("Cancel")));
    ASSERT_EQ_INT(0, InGameMenu_BrowserOpen());
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("SaveGame"));
    SaveBrowser_SetName("Hill Fight");
    ASSERT_EQ_STR("", SaveBrowser_Message());
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("LoadGame"));
    ASSERT_EQ_INT(1, InGameMenu_BrowserOpen());
    ASSERT_EQ_STR("data/guis/loadgame.gui", SaveBrowser_DialogPath());
    ASSERT_EQ_STR("#Enter#LoadGame#Esc#Cancel", SaveBrowser_Accelerators());
    ASSERT_EQ_INT(1, SaveBrowser_HasWidget("LoadGame"));
    ASSERT_EQ_INT(0, SaveBrowser_HasWidget("GameName"));
    ASSERT_EQ_INT(1, SaveBrowser_HasWidget("RadarView"));
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    ASSERT_EQ_STR("Hill Fight", SaveBrowser_RowName(0));
    ASSERT_EQ_INT(0, SaveBrowser_SelectedRow());
    ASSERT_EQ_STR("King of the Hill", SaveBrowser_DetailMap());
    ASSERT_EQ_STR("00:01:00", SaveBrowser_DetailTime());
    ASSERT_EQ_STR("Aramon", SaveBrowser_DetailSide());

    /* The right hand panel is a picture of the battle the save holds,
     * which is what the original paints there (legacy:164966-164975).
     * It was an empty frame. */
    SaveBrowser_SelectRow(0);
    (void)SaveBrowser_Tick(&platform);
    SDL_Rect r;
    if (!SaveBrowser_RadarViewRect(&r)) printf("(no panel to paint) ");
    ASSERT_EQ_INT(1, SaveBrowser_RadarViewRect(&r));
    TAK_SaveEntry *written = NULL;
    ASSERT_EQ_INT(1, SaveList_Scan(&written));
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    TAK_SaveGame *sg = Save_Read(written[0].path, err, sizeof err);
    SaveList_Free(written);
    ASSERT_NOT_NULL(sg);
    int tw = 0, th = 0;
    const uint8_t *rgb = Save_Thumbnail(sg, &tw, &th);
    if (!rgb) printf("(the save carries no picture) ");
    ASSERT_NOT_NULL(rgb);
    ASSERT(tw > 0 && th > 0);
    /* And the panel is that picture, pixel for pixel, at the panel's
     * own size. Anything weaker passes on the authored frame. */
    SDL_Surface *off = UI_Offscreen();
    ASSERT_NOT_NULL(off);
    int pitch = off->pitch / 4;
    const uint32_t *px = (const uint32_t *)off->pixels;
    int wrong = 0, distinct = 0;
    uint32_t first = px[(size_t)r.y * pitch + r.x];
    for (int y = 0; y < r.h; y++) {
        for (int x = 0; x < r.w; x++) {
            const uint8_t *t =
                rgb + ((size_t)(y * th / r.h) * tw + (x * tw / r.w)) * 3u;
            uint32_t want = SDL_MapRGBA(off->format, t[0], t[1], t[2], 255);
            uint32_t got = px[(size_t)(r.y + y) * pitch + (r.x + x)];
            if (got != want) wrong++;
            if (got != first) distinct++;
        }
    }
    if (wrong) printf("(%d of %d panel pixels are not the save's picture) ",
                      wrong, r.w * r.h);
    ASSERT_EQ_INT(0, wrong);
    /* And the picture is a map, not one flat colour. */
    if (distinct <= 100) printf("(the panel is one colour) ");
    ASSERT(distinct > 100);
    Save_ReadClose(sg);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SaveBrowser_Press("Cancel")));

    /* Saving over a name replaces it, with nothing asked: the shipped
     * data carries no overwrite confirmation (legacy:159247-159292).
     * Clicking the row is how the original offers it (legacy:159300-159356). */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("Resume"));
    InGame_DebugRunSimTicks(90);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("SaveGame"));
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    SaveBrowser_SetName("");
    SaveBrowser_SelectRow(0);
    ASSERT_EQ_STR("Hill Fight", SaveBrowser_Name());
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_STR("", SaveBrowser_Message());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));
    /* Still one file, and it is the later battle. */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("LoadGame"));
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    ASSERT_EQ_STR("Hill Fight", SaveBrowser_RowName(0));
    ASSERT_EQ_STR("00:01:01", SaveBrowser_DetailTime());

    /* Delete takes the file at once, with nothing asked
     * (legacy:159241-159244). */
    SaveBrowser_SelectRow(0);
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_Press("DeleteGame"));
    ASSERT_EQ_STR("", SaveBrowser_Message());
    ASSERT_EQ_INT(0, SaveBrowser_RowCount());

    sb_teardown(&platform);
}

/* The whole round trip: save, load, and the battle that comes back is
 * on the same map, at the same clock, with the camera where it was. */
TEST(loading_a_save_reaches_a_running_battle) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();
    BattleConfig cfg;
    ASSERT_EQ_INT(0, igm_boot(&platform, &cfg));

    GameWorld *world = World_Get();
    ASSERT_NOT_NULL(world);
    InGame_DebugRunSimTicks(120);
    world->cam_x += 64;
    world->cam_y += 32;
    int want_ticks = world->skirmish_elapsed_ticks;
    int want_cam_x = world->cam_x;
    int want_cam_y = world->cam_y;

    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("SaveGame"));
    SaveBrowser_SetName("Hill Fight");
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));

    /* Run on past the save so the world the loader replaces is not the
     * world the save holds. The clock only moves with the menu shut
     * (legacy:145870-145873). */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("Resume"));
    InGame_DebugRunSimTicks(300);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("LoadGame"));
    ASSERT(want_ticks + 300 == World_Get()->skirmish_elapsed_ticks);

    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    SaveBrowser_SelectRow(0);
    SaveBrowserResult r = SaveBrowser_Press("LoadGame");
    ASSERT_EQ_INT(SAVEBROWSER_LOAD_READY, r);
    ASSERT_EQ_INT(GAMESTATE_GAME_LOADING, InGameMenu_TakeBrowserResult(r));
    ASSERT_EQ_INT(0, InGameMenu_IsOpen());

    /* What main.c does with that state (main.c:332-345). */
    BattleConfig again;
    char again_map[96], again_kingdom[32];
    ASSERT_EQ_INT(1, InGameMenu_TakeRestart(&again, again_map, sizeof(again_map),
                                            again_kingdom, sizeof(again_kingdom)));
    ASSERT_EQ_STR("King of the Hill", again_map);
    InGame_Shutdown();
    World_End(&platform);
    ASSERT_EQ_INT(0, World_BeginLoad(&platform, &again, again_map, again_kingdom));
    ASSERT_EQ_INT(0, Loading_Init(&platform));
    int next = GAMESTATE_GAME_LOADING;
    for (int i = 0; i < 600 && next == GAMESTATE_GAME_LOADING; i++) {
        next = Loading_Tick(&platform, 1.0f / 60.0f);
    }
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, next);
    ASSERT_EQ_STR("", Loading_SaveRefusal());
    ASSERT_EQ_INT(0, InGame_Init(&platform));

    world = World_Get();
    ASSERT_NOT_NULL(world);
    ASSERT_EQ_STR("King of the Hill", world->map_name);
    ASSERT_EQ_INT(want_ticks, world->skirmish_elapsed_ticks);
    ASSERT_EQ_INT(want_cam_x, world->cam_x);
    ASSERT_EQ_INT(want_cam_y, world->cam_y);

    /* And it is a battle, not a frozen screen. */
    Timer timer;
    Timer_Init(&timer);
    timer.max_ticks_per_frame = 30;
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, igm_frame(&platform, &timer));
    int after_frame = world->skirmish_elapsed_ticks;
    ASSERT(after_frame > want_ticks);
    InGame_DebugRunSimTicks(30);
    ASSERT_EQ_INT(after_frame + 30, world->skirmish_elapsed_ticks);

    sb_teardown(&platform);
}

/* Every refusal is shown in the shipped ok.gui box rather than
 * swallowed: no saves, a name that will not do, a write that cannot
 * land, a damaged save, a file that is not a save, and the browser's
 * wait for its saves before it calls the directory empty. */
TEST(a_damaged_save_is_refused_with_its_reason) {
    if (setup_vfs() != 0) SKIP("no data dir");
    TAK_Platform platform;
    if (setup_platform(&platform) != 0) { VFS_Shutdown(); return; }
    ASSERT_EQ_INT(0, UI_Init());
    sb_clear_saves();
    BattleConfig cfg;
    ASSERT_EQ_INT(0, igm_boot(&platform, &cfg));

    /* The load dialog opened over an empty directory says so and goes
     * (legacy:158733-158758). Reading it closes the dialog. */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, sb_open_menu_and_press("LoadGame"));
    ASSERT_EQ_INT(1, InGameMenu_BrowserOpen());
    ASSERT_EQ_INT(0, SaveBrowser_RowCount());
    ASSERT_EQ_STR("There are no saved games.", SaveBrowser_Message());
    ASSERT_EQ_INT(SAVEBROWSER_CANCELLED, SaveBrowser_DismissMessage());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SAVEBROWSER_CANCELLED));
    ASSERT_EQ_INT(0, InGameMenu_BrowserOpen());
    ASSERT_EQ_INT(1, InGameMenu_IsOpen());
    /* A directory that really is empty still says so after the wait for
     * a browser's saves. */
    Paths_PretendSavesArePending(1);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("LoadGame"));
    ASSERT_EQ_STR("", SaveBrowser_Message());
    Paths_PretendSavesArePending(0);
    (void)SaveBrowser_Tick(&platform);
    ASSERT_EQ_INT(0, SaveBrowser_RowCount());
    ASSERT(SaveBrowser_Message()[0] != '\0');
    Paths_PretendSavesArePending(-1);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SaveBrowser_DismissMessage()));

    /* A name that is empty, and a name that cannot be a file, each get
     * their own message (legacy:159247-159292), and nothing is written. */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("SaveGame"));
    SaveBrowser_SetName("");
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_STR("You must enter a game name.", SaveBrowser_Message());
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_DismissMessage());
    ASSERT_EQ_STR("", SaveBrowser_Message());
    SaveBrowser_SetName("saves/../elsewhere");
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_STR("The file name you have entered is not valid.",
                  SaveBrowser_Message());
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_DismissMessage());
    ASSERT_EQ_INT(0, SaveBrowser_RowCount());

    /* A write that cannot land says so instead of reporting success: a
     * directory stands where the container's temporary has to go. */
    SaveBrowser_SetName("Hill Fight");
    char path[TAK_SAVE_PATH_MAX];
    ASSERT_EQ_INT(0, Paths_SaveFile("Hill Fight", path, sizeof(path)));
    char tmp[TAK_SAVE_PATH_MAX + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
#ifdef _WIN32
    _mkdir(tmp);
#else
    mkdir(tmp, 0755);
#endif
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_Press("SaveGame"));
    ASSERT(strstr(SaveBrowser_Message(), "Could not") != NULL);
#ifdef _WIN32
    _rmdir(tmp);
#else
    rmdir(tmp);
#endif
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_DismissMessage());
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));

    /* A file that has been scribbled on well past the header, where the
     * payload lives, is refused by the container with its reason. */
    FILE *f = fopen(path, "r+b");
    ASSERT_NOT_NULL(f);
    ASSERT_EQ_INT(0, fseek(f, 300, SEEK_SET));
    int byte = fgetc(f);
    ASSERT(byte >= 0);
    ASSERT_EQ_INT(0, fseek(f, 300, SEEK_SET));
    fputc(byte ^ 0xff, f);
    fclose(f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("LoadGame"));
    /* The row is still listed: the player has to be able to delete it. */
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    ASSERT_EQ_STR("Hill Fight", SaveBrowser_RowName(0));
    SaveBrowser_SelectRow(0);
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_Press("LoadGame"));
    ASSERT_EQ_STR("This save is damaged and cannot be loaded.",
                  SaveBrowser_Message());
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_DismissMessage());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SaveBrowser_Press("Cancel")));
    remove(path);

    /* A file that is not a saved game at all is listed too, and Load
     * says what is wrong with it. Long enough to hold a header, so it is
     * refused for what it is rather than for being too short. */
    char junk[TAK_SAVE_PATH_MAX];
    ASSERT_EQ_INT(0, Paths_SaveFile("Not A Save", junk, sizeof(junk)));
    f = fopen(junk, "wb");
    ASSERT_NOT_NULL(f);
    for (int i = 0; i < 512; i++) fputc("not a save at all"[i % 17], f);
    fclose(f);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("LoadGame"));
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    ASSERT_EQ_STR("Not A Save", SaveBrowser_RowName(0));
    SaveBrowser_SelectRow(0);
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_Press("LoadGame"));
    ASSERT_EQ_STR("This is not a saved game.", SaveBrowser_Message());
    ASSERT_EQ_INT(SAVEBROWSER_OPEN, SaveBrowser_DismissMessage());
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SaveBrowser_Press("Cancel")));
    remove(junk);

    /* A browser keeps saves in storage it reads a promise at a time, so
     * the dialog opens before any have arrived. Calling the directory
     * empty then told a player with saves they had none, and closed the
     * dialog on the first press. The parked file is that moment. */
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("SaveGame"));
    SaveBrowser_SetName("Waiting");
    ASSERT_EQ_INT(SAVEBROWSER_SAVED, SaveBrowser_Press("SaveGame"));
    ASSERT_EQ_INT(GAMESTATE_IN_GAME,
                  InGameMenu_TakeBrowserResult(SAVEBROWSER_SAVED));
    TAK_SaveEntry *written = NULL;
    ASSERT_EQ_INT(1, SaveList_Scan(&written));
    char have[TAK_SAVE_PATH_MAX], parked[TAK_SAVE_PATH_MAX];
    snprintf(have, sizeof have, "%s", written[0].path);
    snprintf(parked, sizeof parked, "%s.parked", written[0].path);
    SaveList_Free(written);
    remove(parked);
    ASSERT_EQ_INT(0, rename(have, parked));
    Paths_PretendSavesArePending(1);
    ASSERT_EQ_INT(GAMESTATE_IN_GAME, InGameMenu_Press("LoadGame"));
    ASSERT_EQ_INT(1, SaveBrowser_IsOpen());
    /* Nothing is decided while they are still coming. */
    if (SaveBrowser_Message()[0])
        printf("(it said \"%s\" before looking) ", SaveBrowser_Message());
    ASSERT_EQ_STR("", SaveBrowser_Message());
    ASSERT_EQ_INT(0, SaveBrowser_RowCount());
    (void)SaveBrowser_Tick(&platform);
    ASSERT_EQ_INT(1, SaveBrowser_IsOpen());
    ASSERT_EQ_STR("", SaveBrowser_Message());
    /* They arrive, and the list is what is there. */
    ASSERT_EQ_INT(0, rename(parked, have));
    Paths_PretendSavesArePending(0);
    (void)SaveBrowser_Tick(&platform);
    ASSERT_EQ_INT(1, SaveBrowser_RowCount());
    ASSERT_EQ_STR("Waiting", SaveBrowser_RowName(0));
    ASSERT_EQ_STR("", SaveBrowser_Message());
    Paths_PretendSavesArePending(-1);

    sb_teardown(&platform);
}

static void ui_run_cases(void) {
    TEST_SUITE("A unit with nowhere to go");
    RUN_UI_TEST(outside_a_match_the_sim_hashes_nothing);
    RUN_UI_TEST(a_shot_still_in_the_air_when_its_shooter_falls_scores_its_player);

    TEST_SUITE("BattleConfig");

    TEST_SUITE("Data set");
    RUN_UI_TEST(iron_plague_is_detected_from_the_files_present);

    TEST_SUITE("Battle setup screen");
    RUN_UI_TEST(the_lobbys_options_close_back_onto_the_lobby);
    RUN_UI_TEST(story_offers_every_campaign_file_with_the_expansion);
    RUN_UI_TEST(story_progress_outlives_the_run);
    RUN_UI_TEST(story_chapter_heading_uses_the_book_font);
    RUN_UI_TEST(zhon_plants_and_ruins_resolve);
    RUN_UI_TEST(the_shipped_scenery_dies_and_burns_as_its_files_say);
    RUN_UI_TEST(the_classic_view_draws_a_burning_tree);
    RUN_UI_TEST(every_feature_a_map_names_resolves);
    RUN_UI_TEST(a_creon_save_needs_the_expansion_installed);
    RUN_UI_TEST(battle_setup_play_refuses_everyone_on_one_team);
    RUN_UI_TEST(battle_setup_map_names_are_authored);
    RUN_UI_TEST(battle_setup_lists_every_installed_map);
    RUN_UI_TEST(darien_crusades_map_runs_a_skirmish);
    RUN_UI_TEST(battle_setup_reads_map_size_and_player_counts);
    RUN_UI_TEST(the_map_query_searches_filters_and_orders);
    RUN_UI_TEST(battle_setup_game_info_rows_do_not_overlap);
    RUN_UI_TEST(battle_setup_swatches_match_authored_frames);
    RUN_UI_TEST(mp_room_shows_the_players_the_server_says_are_in_it);
    RUN_UI_TEST(a_match_does_not_start_until_the_server_says_go);
    RUN_UI_TEST(a_player_whose_tab_closed_gets_back_into_the_match);
    RUN_UI_TEST(a_beaten_seat_looking_around_keeps_the_battles_hash);
    RUN_UI_TEST(a_match_world_rebuilt_from_a_snapshot_plays_on_alike);
    RUN_UI_TEST(a_scripted_map_plays_its_script_in_a_match_and_through_a_snapshot);
    RUN_UI_TEST(mp_room_builds_the_world_the_server_described);
    RUN_UI_TEST(mp_room_host_sets_the_rules_the_cap_and_the_map);
    RUN_UI_TEST(the_game_options_are_kept_for_the_next_battle);
    RUN_UI_TEST(mp_room_host_cycles_a_slot_by_its_name);
    RUN_UI_TEST(a_click_on_a_scroll_arrow_reaches_the_arrow);
    RUN_UI_TEST(every_guided_weapon_unit_fires_at_an_enemy_in_range);
    RUN_UI_TEST(mp_room_chat_goes_out_and_comes_in);
    RUN_UI_TEST(select_game_lists_the_rooms_a_server_offers);
    RUN_UI_TEST(main_menu_plate_room_holds_no_control);
    RUN_UI_TEST(the_lobby_says_what_data_it_has_and_joins_a_linked_game);
    RUN_UI_TEST(mp_room_takes_a_map_a_player_made_from_the_host);
    RUN_UI_TEST(mp_room_host_offers_only_a_map_a_player_made);
    RUN_UI_TEST(select_game_takes_typing_in_both_of_its_boxes);
    RUN_UI_TEST(mp_room_rows_show_the_host_and_empty_slots);
    RUN_UI_TEST(hud_static_art_fits_its_cell);
    RUN_UI_TEST(hud_cursors_belong_to_the_renderer_that_made_them);
    RUN_UI_TEST(hud_magic_buttons_select_their_weapon_anywhere_on_the_art);

    TEST_SUITE("Options screen");
    RUN_UI_TEST(options_music_level_is_kept_by_ok_and_undone_by_cancel);
    RUN_UI_TEST(music_follows_the_screen);

    TEST_SUITE("Loading screen");
    RUN_UI_TEST(loading_backdrop_is_the_arch_and_its_glass);
    RUN_UI_TEST(loading_with_no_world_goes_back_rather_than_holding_the_bar);
    RUN_UI_TEST(the_first_mission_runs_its_script_and_its_orders);
    RUN_UI_TEST(black_peace_follows_its_mission_file);
    RUN_UI_TEST(campaign_mapping_off_starts_the_map_explored);
    RUN_UI_TEST(campaign_mapping_on_starts_the_map_black);
    RUN_UI_TEST(campaign_keeps_line_of_sight_whatever_the_file_says);
    RUN_UI_TEST(skirmish_lost_battle_plays_on_between_the_computers);
    RUN_UI_TEST(skirmish_expendable_player_stands_until_the_last_unit);
    RUN_UI_TEST(end_screen_shows_victory_dialog_with_the_tallies);
    RUN_UI_TEST(end_screen_takes_a_won_mission_to_the_book_of_deeds);
    RUN_UI_TEST(end_screen_shows_defeat_when_a_missions_army_dies);
    RUN_UI_TEST(the_battle_record_keeps_what_an_end_screen_tells);
    RUN_UI_TEST(a_claimed_start_is_kept_and_the_rest_fill_in_seat_order);
    RUN_UI_TEST(ai_rebuilds_and_fights_back_after_losing_its_base);
    RUN_UI_TEST(skirmish_ai_full_progression);
    /* A measuring tool: it runs only when asked for, and is not a case
     * that skipped when it is not. */
    if (getenv("TAK_AI_DUEL")) {
        RUN_UI_TEST(ai_duel_tactics_against_none);
    }
    if (getenv("TAK_AI_MONARCH_DUEL")) {
        RUN_UI_TEST(ai_monarch_duel_against_its_first_attack);
    }
    if (getenv("TAK_AI_RUSH")) {
        RUN_UI_TEST(ai_rush_on_the_computers_monarch);
    }
    if (getenv("TAK_AI_STARVE")) {
        RUN_UI_TEST(ai_starved_seat_trains_again);
    }
    if (getenv("TAK_AI_LURE")) {
        RUN_UI_TEST(ai_monarch_follows_a_lure);
    }
    if (getenv("TAK_SPIKE_PROBE")) {
        RUN_UI_TEST(sim_spike_probe);
    }
    if (getenv("TAK_FIRE_PROBE")) {
        RUN_UI_TEST(fire_census_of_the_shipped_maps);
        RUN_UI_TEST(fire_on_the_shipped_maps);
    }
    /* Measurements and a picture for eyes, run only when asked for. */
    if (getenv("TAK_PERF_PROBE")) {
        RUN_UI_TEST(perf_probe_duel);
        RUN_UI_TEST(perf_probe_ffa);
        RUN_UI_TEST(perf_probe_crowd);
        RUN_UI_TEST(perf_probe_shadows);
    }
    if (getenv("TAK_RENDER_PROBE")) {
        RUN_UI_TEST(render_probe_building_and_walker);
    }
    /* Soaks and sweeps, run when a change is about what they cover. */
    if (getenv("TAK_SOAK")) {
        RUN_UI_TEST(eight_ai_seats_each_build_an_army);
        RUN_UI_TEST(ai_long_run_no_entity_leak);
        RUN_UI_TEST(a_remastered_forest_fire_crosses_a_grove_in_tens_of_seconds);
        RUN_UI_TEST(every_flyer_kind_keeps_off_the_water);
        RUN_UI_TEST(building_previews_hold_the_finished_pose);
    }
    /* The same for a real mod: the mod is no part of any install. */
    if (getenv("TAK_TEST_MOD_ROOT")) {
        RUN_UI_TEST(tak_enhanced_plays_a_skirmish);
        /* Here rather than in the test, so a failed assert cannot leave
         * the mod mounted under the tests that follow. */
        if (!g_collecting) VFS_Shutdown();
        VFS_SetModArchives(NULL, 0);
        TAK_ModSet_SetActive(NULL);
    }
    RUN_UI_TEST(creon_skirmish_plays_with_two_sages);
    RUN_UI_TEST(render_probe_models);
    RUN_UI_TEST(render_probe_lodestone_covers_pad);
    RUN_UI_TEST(a_feature_past_the_known_map_is_cut_by_the_fog);
    RUN_UI_TEST(render_probe_unit_shadows);
    RUN_UI_TEST(render_probe_projectile_shadow);
    RUN_UI_TEST(a_unit_under_half_built_is_an_intangible_mass);
    RUN_UI_TEST(weapon_art_resolves_per_weapon);
    RUN_UI_TEST(a_veteran_shooters_shot_uses_the_veteran_model);
    RUN_UI_TEST(a_dragons_breath_starts_at_its_firing_piece);
    RUN_UI_TEST(render_probe_projectile_art);
    RUN_UI_TEST(factory_product_spawns_on_build_pad);
    RUN_UI_TEST(hud_idle_frames_selection_and_queue_badges);
    RUN_UI_TEST(tech_tree_all_builder_menus_resolve);
    RUN_UI_TEST(a_dead_unit_leaves_its_corpse_when_the_death_finishes);
    TEST_SUITE("Archers against melee");
    RUN_UI_TEST(a_swordsman_closes_on_the_archer_behind_and_wins);
    RUN_UI_TEST(an_idle_swordsman_looks_as_far_as_its_weapon_reaches);
    RUN_UI_TEST(a_drawn_arrow_is_lost_when_its_target_dies);
    RUN_UI_TEST(a_caster_pays_for_a_spell_as_it_leaves);
    RUN_UI_TEST(a_blow_the_target_steps_out_of_is_spent);
    RUN_UI_TEST(an_archer_against_a_swordsman_ends_as_the_originals_rules_give);
    RUN_UI_TEST(crusades_units_load_the_crusades_balance_set);
    RUN_UI_TEST(render_probe_death_flash);
    RUN_UI_TEST(swordsman_strikes_an_enemy_standing_beside_it);
    RUN_UI_TEST(a_wall_is_never_picked_but_falls_when_ordered);
    RUN_UI_TEST(a_monarch_raises_a_corpse_at_a_tenth_of_its_life);
    RUN_UI_TEST(a_damaged_monarch_heals_itself_in_four_minutes);
    RUN_UI_TEST(every_unit_self_heals_not_only_monarchs);
    RUN_UI_TEST(a_unit_with_zero_healtime_never_heals);
    RUN_UI_TEST(self_heal_stops_at_maximum);
    RUN_UI_TEST(a_nanoframe_does_not_self_heal);
    RUN_UI_TEST(a_raise_that_cannot_spawn_leaves_the_body);
    RUN_UI_TEST(an_ai_player_orders_a_raise_for_itself);
    RUN_UI_TEST(the_revive_cursor_plays_its_22_frames);
    RUN_UI_TEST(noair_weapon_drops_a_flyer_that_takes_off);
    RUN_UI_TEST(a_climbing_flyer_holds_fire_until_it_cruises);
    RUN_UI_TEST(an_earthquake_shakes_the_view);
    RUN_UI_TEST(a_hit_is_scaled_by_attack_and_armour);
    RUN_UI_TEST(caster_reserve_recharges_and_gates_shots);
    RUN_UI_TEST(caster_short_of_mana_drops_to_a_spell_it_can_pay_for);
    RUN_UI_TEST(cannoneer_downhill_shell_lands_where_the_original_does);
    RUN_UI_TEST(hud_rank_shield_follows_the_units_rank);
    RUN_UI_TEST(idle_units_of_a_closed_slot_see_their_foes);
    RUN_UI_TEST(los_off_idle_search_ignores_the_explored_map);
    RUN_UI_TEST(an_unfinished_kill_earns_nothing);
    RUN_UI_TEST(sound_cannon_fire_and_impact_are_heard);
    RUN_UI_TEST(sound_arrow_material_follows_bodytype);
    RUN_UI_TEST(sound_interface_cues);
    RUN_UI_TEST(sound_chatty_script_category_needs_selection);
    RUN_UI_TEST(sound_ambient_feature_plays_on_timer);
    RUN_UI_TEST(sound_ambient_survives_feature_churn);
    RUN_UI_TEST(sound_area_shot_over_its_own_side_is_bare_ground);
    RUN_UI_TEST(sound_area_shot_passes_under_a_cruising_flyer);
    RUN_UI_TEST(elsin_holds_his_raised_sword_while_he_builds);
    RUN_UI_TEST(tower_aim_faces_target);
    RUN_UI_TEST(monarch_attacks_large_structure);
    RUN_UI_TEST(main_menu_doors_follow_original_states);
    RUN_UI_TEST(bink_clip_lookup_forgives_the_names_case);
    RUN_UI_TEST(the_sweep_button_sends_a_builder_to_clear_a_map_feature);
    RUN_UI_TEST(a_reel_plays_its_soundtrack);
    RUN_UI_TEST(main_menu_credits_door_holds_up_without_its_clips);
    RUN_UI_TEST(a_towers_crew_draws_the_same_beside_a_second_tower);
    RUN_UI_TEST(minimap_draws_a_dot_per_visible_unit_in_its_setup_colour);
    RUN_UI_TEST(los_off_draws_what_stands_on_explored_ground);
    RUN_UI_TEST(los_off_minimap_blacks_only_unexplored_ground);
    RUN_UI_TEST(unload_sets_riders_down_one_at_a_time);
    RUN_UI_TEST(unload_onto_a_building_is_refused);
    RUN_UI_TEST(drag_load_leaves_riders_that_do_not_fit);
    RUN_UI_TEST(shift_drag_in_load_mode_appends_and_keeps_the_mode);
    RUN_UI_TEST(drag_in_load_mode_without_a_single_transport_box_selects);
    RUN_UI_TEST(click_load_with_shift_queues_behind_the_current_pickup);
    RUN_UI_TEST(own_unit_walks_through_its_gate_and_gate_opens);
    RUN_UI_TEST(ship_hulls_come_from_their_models);
    RUN_UI_TEST(the_next_chapter_plays_its_clip_after_a_win);
    RUN_UI_TEST(a_mission_gives_each_player_the_side_its_line_names);

    TEST_SUITE("In game menu");
    RUN_UI_TEST(minimap_left_button_gives_the_field_order_over_a_unit);
    RUN_UI_TEST(the_simulation_stops_while_the_menu_is_open);

    TEST_SUITE("Chat console");
    RUN_UI_TEST(a_chat_message_expires_after_its_text_delay);
    RUN_UI_TEST(chat_level_off_hides_your_own_line_and_not_theirs);
    RUN_UI_TEST(text_lines_at_zero_stores_no_chat);
    RUN_UI_TEST(the_chat_ring_drops_its_oldest_when_it_fills);
    RUN_UI_TEST(chat_ink_reads_on_snow_and_water_for_every_player_colour);
    RUN_UI_TEST(a_plus_line_runs_and_is_echoed);
    RUN_UI_TEST(typing_a_chat_line_issues_no_orders);

    TEST_SUITE("Saving and loading");
    RUN_UI_TEST(a_saved_game_appears_in_the_load_list);
    RUN_UI_TEST(loading_a_save_reaches_a_running_battle);
    RUN_UI_TEST(a_load_brings_back_one_army_not_two);
    RUN_UI_TEST(a_campaign_save_loaded_from_the_book_takes_orders);
    RUN_UI_TEST(seventeen_swordsmen_win_takmission32_through_a_save);
    RUN_UI_TEST(a_mission_loaded_from_the_skirmish_screen_plays_on_as_saved);
    RUN_UI_TEST(a_ferry_under_way_plays_on_the_same_after_a_load);
    RUN_UI_TEST(a_long_message_wraps_inside_the_one_button_box);
    RUN_UI_TEST(a_damaged_save_is_refused_with_its_reason);

}

int main(int argc, char **argv) {
    int argi;
    TAK_Crash_Install();
    for (argi = 1; argi < argc; argi++) {
        const char *a = argv[argi];
        if (!a || !a[0]) continue;
        if (strncmp(a, "--shard=", 8) == 0) {
            if (sscanf(a + 8, "%d/%d", &g_shard_index, &g_shard_count) != 2 ||
                g_shard_count < 1 || g_shard_count > UI_MAX_SHARDS ||
                g_shard_index < 1 || g_shard_index > g_shard_count) {
                printf("bad shard \"%s\", want K/N with 1 <= K <= N <= %d\n",
                       a + 8, UI_MAX_SHARDS);
                ui_usage(argv[0]);
                return 2;
            }
        } else if (strncmp(a, "--case-list=", 12) == 0) {
            if (ui_load_case_list(a + 12) != 0) {
                printf("cannot read case list \"%s\"\n", a + 12);
                return 2;
            }
        } else if (strcmp(a, "--verify-shards") == 0) {
            /* Walk the registration and run nothing, so the split can be
             * checked in a second and without any game data. */
            g_verify_only = 1;
        } else if (strncmp(a, "--list-shards=", 14) == 0) {
            g_shard_count = atoi(a + 14);
            if (g_shard_count < 1 || g_shard_count > UI_MAX_SHARDS) {
                printf("bad shard count \"%s\"\n", a + 14);
                return 2;
            }
            g_list_only = 1;
            g_verify_only = 1;
        } else if (strncmp(a, "--", 2) == 0) {
            printf("unknown option \"%s\"\n", a);
            ui_usage(argv[0]);
            return 2;
        } else {
            g_test_filter = a;
        }
    }
    /* First walk: names only, so the shards can be packed. Second walk:
     * run this process's share. */
    g_collecting = 1;
    ui_run_cases();
    g_collecting = 0;
    ui_plan_shards();
    if (!g_verify_only) ui_run_cases();
    ui_report_shards();
    /* --verify-shards runs nothing on purpose, so an empty run there
     * is the answer rather than a typo. */
    if (!g_verify_only && g_test_filter && _tf_total_count == 0)
        return no_case_matched();
    TEST_REPORT();
}
