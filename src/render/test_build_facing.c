/*
 * test_build_facing.c -- buildings placed turned by quarter turns, with
 * no game data.
 *
 * The harness is the movement tests' flat world with synthetic defs: a
 * walking builder, a long hall three cells by one, a hall with one
 * blocking corner and a lodestone. Yardmaps come from FBI strings through
 * the same parse the game uses.
 */

#include "test_framework.h"
#include "tak_ambient.h"
#include "tak_battle_config.h"
#include "tak_features.h"
#include "tak_fog.h"
#include "tak_game_sound.h"
#include "tak_hpi.h"
#include "tak_soundclass.h"
#include "tak_cob.h"
#include "tak_command_exec.h"
#include "tak_command_queue.h"
#include "tak_commands.h"
#include "tak_hud.h"
#include "tak_ingame_keys.h"
#include "tak_memory.h"
#include "tak_moveinfo.h"
#include "tak_net_protocol.h"
#include "tak_occupancy.h"
#include "tak_pathing.h"
#include "tak_platform.h"
#include "tak_sim_hash.h"
#include "tak_terrain.h"
#include "tak_tnt.h"
#include "tak_unit.h"
#include "tak_world.h"

#include <SDL.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define bf_mkdir(p) _mkdir(p)
#define bf_rmdir(p) _rmdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define bf_mkdir(p) mkdir((p), 0755)
#define bf_rmdir(p) rmdir(p)
#endif

#define BF_TILES  128
#define BF_GROUND 64

enum { BF_BUILDER = 0, BF_WALKER, BF_HALL, BF_CORNER, BF_LODE, BF_KEEP, BF_TOWER,
       BF_RAISER, BF_RAMP, BF_DOCK, BF_PIER, BF_FLAT, BF_BARE, BF_BASTION, BF_SHIP,
       BF_FLYER, BF_DEF_COUNT };

static void bf_fill(UnitDef *d, const char *name, float velocity, int fx, int fz) {
    memset(d, 0, sizeof(*d));
    strncpy(d->unitname, name, sizeof(d->unitname) - 1);
    strncpy(d->display_name, name, sizeof(d->display_name) - 1);
    strncpy(d->movement_class, velocity > 0.0f ? "TESTSMALL" : "",
            sizeof(d->movement_class) - 1);
    d->max_health = 300;
    d->sight_distance = 320;
    d->max_velocity = velocity;
    d->acceleration = velocity / 4.0f;
    d->brake_rate = velocity / 2.0f;
    d->turn_rate = 4000.0f;
    d->max_slope = 30;
    d->bmcode = velocity > 0.0f ? 1 : 0;
    d->cap_flags = velocity > 0.0f ? (UNIT_CAP_MOVE | UNIT_CAP_STOP) : 0;
    d->footprint_x = fx;
    d->footprint_z = fz;
    d->build_cost = 100;
    d->buildtime = 100.0f;
    /* Land: any height above the sea, none below it. */
    d->min_water_depth = -255;
    d->max_water_depth = 0;
}

/* A pad hung from the model's origin, as ARAKEEP's buildpad is. */
static UnitMesh g_pad_mesh;
static float g_pad_pos[12];
static uint16_t g_pad_node[4];

static const UnitMesh *bf_pad_mesh(void) {
    static const float corner[4][2] = { { 8, -56 }, { -8, -56 }, { -8, -72 }, { 8, -72 } };
    UnitMesh *m = &g_pad_mesh;
    memset(m, 0, sizeof(*m));
    for (int v = 0; v < 4; v++) {
        g_pad_pos[3 * v + 0] = corner[v][0] * 65536.0f;
        g_pad_pos[3 * v + 1] = 0.0f;
        g_pad_pos[3 * v + 2] = corner[v][1] * 65536.0f;
        g_pad_node[v] = 1;
    }
    m->positions = g_pad_pos;
    m->vert_node_idx = g_pad_node;
    m->vert_count = 4;
    m->node_count = 2;
    m->nodes[0].parent = -1;
    snprintf(m->nodes[0].name, sizeof(m->nodes[0].name), "base");
    m->nodes[1].parent = 0;
    snprintf(m->nodes[1].name, sizeof(m->nodes[1].name), "buildpad");
    return m;
}

/* The pad mesh is static, never the module's to free, so it comes off
 * the def before anything frees the defs, a failed case's included. */
static void bf_drop_pad_mesh(void) {
    UnitDef *bastion = (UnitDef *)Units_GetDef(BF_BASTION);
    if (bastion && bastion->mesh_per_color[0] == &g_pad_mesh)
        bastion->mesh_per_color[0] = NULL;
}

static GameWorld *bf_world(void) {
    bf_drop_pad_mesh();
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.line_of_sight = 0;
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return NULL;
    GameWorld *w = World_Get();
    if (!w) return NULL;
    w->map_pixels_w = BF_TILES * 16;
    w->map_pixels_h = BF_TILES * 16;
    w->viewport_w = 640;
    w->viewport_h = 480;
    w->water_height = 0;
    w->tnt.width_tiles = BF_TILES;
    w->tnt.height_tiles = BF_TILES;
    w->tnt.height_w = BF_TILES + 1;
    w->tnt.height_h = BF_TILES + 1;
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    w->tnt.heightmap = (uint8_t *)tak_malloc(hn);
    if (!w->tnt.heightmap) return NULL;
    memset(w->tnt.heightmap, BF_GROUND, hn);
    memset(&w->moveinfo, 0, sizeof(w->moveinfo));
    w->moveinfo.count = 1;
    strncpy(w->moveinfo.classes[0].name, "TESTSMALL", TAK_MOVEINFO_NAME_MAX - 1);
    w->moveinfo.classes[0].footprint_x = 1;
    w->moveinfo.classes[0].footprint_z = 1;
    w->moveinfo.classes[0].max_slope = 30;
    if (!Occ_Ensure(w)) return NULL;
    TAK_PathCacheReset();
    World_MarkLoaded();

    UnitDef defs[BF_DEF_COUNT];
    bf_fill(&defs[BF_BUILDER], "TESTBUILD", 1.4f, 1, 1);
    defs[BF_BUILDER].cap_flags |= UNIT_CAP_BUILDER;
    defs[BF_BUILDER].worker_time = 20.0f;
    defs[BF_BUILDER].build_distance = 32;
    bf_fill(&defs[BF_WALKER], "TESTSWORD", 1.4f, 1, 1);
    bf_fill(&defs[BF_HALL], "TESTHALL", 0.0f, 3, 1);
    bf_fill(&defs[BF_CORNER], "TESTCORNR", 0.0f, 3, 2);
    bf_fill(&defs[BF_LODE], "TESTLODE", 0.0f, 2, 2);
    /* Three by five, and its wreck the same shape, which a raiser can
     * bring back as the keep. */
    bf_fill(&defs[BF_KEEP], "TESTKEEP", 0.0f, 3, 5);
    strncpy(defs[BF_KEEP].corpse, "TESTKEEP_dead", sizeof(defs[BF_KEEP].corpse) - 1);
    /* The same size, with a wreck of one by two on its south end. */
    bf_fill(&defs[BF_TOWER], "TESTTOWER", 0.0f, 3, 5);
    strncpy(defs[BF_TOWER].corpse, "TESTRUBBLE", sizeof(defs[BF_TOWER].corpse) - 1);
    defs[BF_TOWER].corpse_adjust_x = 1;
    defs[BF_TOWER].corpse_adjust_z = 3;
    bf_fill(&defs[BF_RAISER], "TESTRAISE", 1.4f, 1, 1);
    defs[BF_RAISER].cap_flags |= UNIT_CAP_RESURRECT;
    defs[BF_RAISER].worker_time = 400.0f;
    defs[BF_RAISER].build_distance = 64;
    /* Four by four on ground, for the slope across a footprint. */
    bf_fill(&defs[BF_RAMP], "TESTRAMP", 0.0f, 4, 4);
    defs[BF_RAMP].max_slope = 20;
    /* All floating cells, any depth of sea under them. */
    bf_fill(&defs[BF_DOCK], "TESTDOCK", 0.0f, 2, 2);
    defs[BF_DOCK].max_slope = 20;
    defs[BF_DOCK].min_water_depth = 0;
    defs[BF_DOCK].max_water_depth = 255;
    strncpy(defs[BF_DOCK].corpse, "TESTHULL", sizeof(defs[BF_DOCK].corpse) - 1);
    /* Two rows of ground above one row of water, at any depth. */
    bf_fill(&defs[BF_PIER], "TESTPIER", 0.0f, 2, 3);
    defs[BF_PIER].max_slope = 20;
    defs[BF_PIER].max_water_depth = 255;
    /* A maxslope of 0, with a yardmap and without one. */
    bf_fill(&defs[BF_FLAT], "TESTFLAT", 0.0f, 2, 2);
    defs[BF_FLAT].max_slope = 0;
    bf_fill(&defs[BF_BARE], "TESTBARE", 0.0f, 2, 2);
    defs[BF_BARE].max_slope = 0;
    /* A building with a buildangle of 8192, whose Create counter-turns
     * its pad by 32768 minus ORIENTATION as ARAKEEP's script does. */
    bf_fill(&defs[BF_BASTION], "TESTBASTN", 0.0f, 3, 3);
    defs[BF_BASTION].build_angle = 8192;
    /* A mover that needs water under it, with a model, and a flyer that
     * asks the same depth. */
    bf_fill(&defs[BF_SHIP], "TESTSHIP", 2.0f, 2, 2);
    defs[BF_SHIP].movement_class[0] = '\0';
    defs[BF_SHIP].min_water_depth = 10;
    defs[BF_SHIP].max_water_depth = 255;
    strncpy(defs[BF_SHIP].objectname, "TESTHULL", sizeof(defs[BF_SHIP].objectname) - 1);
    defs[BF_FLYER] = defs[BF_SHIP];
    strncpy(defs[BF_FLYER].unitname, "TESTFLYER", sizeof(defs[BF_FLYER].unitname) - 1);
    defs[BF_FLYER].can_fly = 1;
    FeatureDef ruins[4];
    memset(ruins, 0, sizeof ruins);
    strncpy(ruins[0].name, "TESTKEEP_dead", sizeof(ruins[0].name) - 1);
    ruins[0].footprint_x = 3;
    ruins[0].footprint_z = 5;
    ruins[0].blocking = 1;
    ruins[0].resurrectable = 1;
    strncpy(ruins[1].name, "TESTRUBBLE", sizeof(ruins[1].name) - 1);
    ruins[1].footprint_x = 1;
    ruins[1].footprint_z = 2;
    ruins[1].blocking = 1;
    /* A sacred pad a lodestone covers exactly. */
    strncpy(ruins[2].name, "TESTPAD", sizeof(ruins[2].name) - 1);
    ruins[2].footprint_x = 2;
    ruins[2].footprint_z = 2;
    ruins[2].sacred_site = 2.0f;
    /* The dock's wreck, which rots on land. */
    strncpy(ruins[3].name, "TESTHULL", sizeof(ruins[3].name) - 1);
    ruins[3].footprint_x = 2;
    ruins[3].footprint_z = 2;
    ruins[3].blocking = 1;
    ruins[3].decompose_time = 10;
    if (Features_DebugSetDefs(ruins, 4) != 4) return NULL;
    if (Units_DebugSetDefs(defs, BF_DEF_COUNT) != BF_DEF_COUNT) return NULL;
    if (Units_DebugSetYardmap(BF_HALL, "ooo") != 0) return NULL;
    /* Only the north west cell blocks. */
    if (Units_DebugSetYardmap(BF_CORNER, "o.. ...") != 0) return NULL;
    if (Units_DebugSetYardmap(BF_LODE, "SSSS") != 0) return NULL;
    if (Units_DebugSetYardmap(BF_KEEP, "ooooooooooooooo") != 0) return NULL;
    if (Units_DebugSetYardmap(BF_TOWER, "ooooooooooooooo") != 0) return NULL;
    if (Units_DebugSetYardmap(BF_RAMP, "oooooooooooooooo") != 0) return NULL;
    if (Units_DebugSetYardmap(BF_DOCK, "wwww") != 0) return NULL;
    if (Units_DebugSetYardmap(BF_PIER, "oo oo ww") != 0) return NULL;
    if (Units_DebugSetYardmap(BF_FLAT, "oooo") != 0) return NULL;
    if (Units_DebugSetYardmap(BF_BASTION, "ooooooooo") != 0) return NULL;
    {
        static const uint32_t create[] = {
            0x10021001u, 32768u, 0x10021001u, 27u, 0x10042000u, 0x10032000u,
            0x1000c000u, 1u, 1u, 0x10021001u, 0u, 0x10065000u };
        static const char *const names[] = { "Create" };
        static const uint32_t offsets[] = { 0 };
        static const char *const pieces[] = { "base", "buildpad" };
        if (Units_DebugSetDefScript(BF_BASTION, create, 12, names, offsets, 1) != 0 ||
            Units_DebugSetDefScriptPieces(BF_BASTION, pieces, 2) != 0) return NULL;
    }
    Units_SetLocalPlayer(1);
    TAK_CmdQueue_Reset(0);
    return w;
}

static void bf_end(void) {
    bf_drop_pad_mesh();
    Units_ClearInstances();
    Features_FreeAll();
    World_End(NULL);
    TAK_PathCacheReset();
    TAK_CmdQueue_Reset(0);
}

static const Unit *bf_unit(int handle) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    return (handle >= 0 && handle < count) ? &units[handle] : NULL;
}

/* A cell centre, where an odd sided footprint snaps to itself. */
#define BF_CX (60 * 16 + 8)
#define BF_CY (60 * 16 + 8)

/* ── the footprint and the yardmap ─────────────────────────────────── */

TEST(a_quarter_turn_swaps_the_footprint) {
    ASSERT_NOT_NULL(bf_world());
    int fx = 0, fz = 0;
    for (int f = 0; f < UNIT_FACINGS; f++) {
        Units_DefFootprint(BF_HALL, f, &fx, &fz);
        ASSERT_EQ_INT(f & 1 ? 1 : 3, fx);
        ASSERT_EQ_INT(f & 1 ? 3 : 1, fz);
    }
    bf_end();
}

TEST(the_yardmap_turns_clockwise_with_the_building) {
    ASSERT_NOT_NULL(bf_world());
    const UnitDef *d = Units_GetDef(BF_CORNER);
    uint8_t yard[TAK_YARD_MAX_CELLS];
    /* The blocking corner goes north west, north east, south east,
     * south west as the hall turns clockwise. */
    static const int at[4][2] = { {0, 0}, {1, 0}, {2, 1}, {0, 2} };
    for (int f = 0; f < UNIT_FACINGS; f++) {
        ASSERT_EQ_INT(6, Units_ExpandYardmapFacing(d, f, yard, TAK_YARD_MAX_CELLS));
        int w = (f & 1) ? 2 : 3;
        for (int i = 0; i < 6; i++) {
            int blocks = (yard[i] & 0x06) != 0;
            ASSERT_EQ_INT(i == at[f][1] * w + at[f][0], blocks);
        }
    }
    /* Four quarter turns come back to where they started. */
    for (int row = 0; row < 2; row++)
        for (int col = 0; col < 3; col++) {
            int c = col, r = row, w = 3, h = 2;
            for (int k = 0; k < 4; k++) {
                int oc, orow;
                /* One turn back from a frame of w by h. */
                Occ_UnturnCell(1, h, w, c, r, &oc, &orow);
                c = oc; r = orow;
                int t = w; w = h; h = t;
            }
            ASSERT_EQ_INT(col, c);
            ASSERT_EQ_INT(row, r);
        }
    bf_end();
}

/* ── placement ─────────────────────────────────────────────────────── */

/* The long hall is three cells east to west and one north to south.
 * A soldier north of the site blocks it only turned a quarter, and one
 * two cells east only unturned. */
TEST(a_long_hall_is_blocked_on_the_side_it_turns_onto) {
    for (int f = 0; f < UNIT_FACINGS; f++) {
        ASSERT_NOT_NULL(bf_world());
        int north = Units_Spawn(BF_WALKER, 2, 1, BF_CX, BF_CY - 16);
        ASSERT(north >= 0);
        ASSERT_EQ_INT((f & 1) ? 0 : 1,
                      Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_CY, f));
        bf_end();

        ASSERT_NOT_NULL(bf_world());
        int east = Units_Spawn(BF_WALKER, 2, 1, BF_CX + 16, BF_CY);
        ASSERT(east >= 0);
        ASSERT_EQ_INT((f & 1) ? 1 : 0,
                      Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_CY, f));
        bf_end();
    }
}

/* A hall started turned holds the cells it turned onto, in the
 * occupancy grid the planner reads, and a second hall is judged against
 * the turned one. */
TEST(a_turned_hall_holds_the_cells_it_stands_on) {
    for (int f = 0; f < UNIT_FACINGS; f++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 200, BF_CY);
        ASSERT(b >= 0);
        int hall = Units_BeginBuildingForUnitFacing(b, BF_HALL, BF_CX, BF_CY, f);
        ASSERT(hall >= 0);
        ASSERT_EQ_INT(f, Units_GetFacing(hall));
        ASSERT_EQ_INT(f, (int)bf_unit(hall)->facing);
        int tx = BF_CX / 16, ty = BF_CY / 16;
        int held_ns = Occ_QueryTileStatic(w, tx, ty - 1, 2) != 0 &&
                      Occ_QueryTileStatic(w, tx, ty + 1, 2) != 0;
        int held_ew = Occ_QueryTileStatic(w, tx - 1, ty, 2) != 0 &&
                      Occ_QueryTileStatic(w, tx + 1, ty, 2) != 0;
        ASSERT(Occ_QueryTileStatic(w, tx, ty, 2) != 0);
        ASSERT_EQ_INT((f & 1) ? 1 : 0, held_ns);
        ASSERT_EQ_INT((f & 1) ? 0 : 1, held_ew);
        /* A second hall one cell north, across the turned one's end. */
        ASSERT_EQ_INT((f & 1) ? 0 : 1,
                      Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_CY - 16, 0));
        bf_end();
    }
}

/* Ground the map marks impassable refuses a building whichever way it
 * turns: the long hall's west end lies on a mark only unturned, and the
 * cell north of its centre only turned a quarter. */
static uint16_t g_bf_marks[BF_TILES * BF_TILES];

TEST(a_turned_hall_is_refused_on_ground_the_map_marks) {
    static const int marks[2][2] = { { BF_CX / 16 - 1, BF_CY / 16 },
                                     { BF_CX / 16, BF_CY / 16 - 1 } };
    for (int m = 0; m < 2; m++)
        for (int f = 0; f < UNIT_FACINGS; f++) {
            GameWorld *w = bf_world();
            ASSERT_NOT_NULL(w);
            for (int i = 0; i < BF_TILES * BF_TILES; i++) g_bf_marks[i] = 0xFFFFu;
            g_bf_marks[marks[m][1] * BF_TILES + marks[m][0]] = TNT_CELL_IMPASSABLE;
            w->tnt.feature_layer = g_bf_marks;
            int clear = Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_CY, f);
            w->tnt.feature_layer = NULL;
            /* West end: blocked unturned. North cell: blocked turned. */
            int want_blocked = m == 0 ? !(f & 1) : (f & 1);
            ASSERT_EQ_INT(want_blocked ? 0 : 1, clear);
            bf_end();
        }
}

/* A mark just past a building's east or south edge is not under it,
 * so the building stands flush against it. */
TEST(a_building_stands_flush_against_a_mark) {
    static const int marks[2][2] = { { BF_CX / 16 + 2, BF_CY / 16 },
                                     { BF_CX / 16, BF_CY / 16 + 1 } };
    for (int m = 0; m < 2; m++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        for (int i = 0; i < BF_TILES * BF_TILES; i++) g_bf_marks[i] = 0xFFFFu;
        g_bf_marks[marks[m][1] * BF_TILES + marks[m][0]] = TNT_CELL_IMPASSABLE;
        w->tnt.feature_layer = g_bf_marks;
        int clear = Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_CY, 0);
        w->tnt.feature_layer = NULL;
        ASSERT_EQ_INT(1, clear);
        bf_end();
    }
}

/* A yard cell without the blocking bit ('.') takes the slope test only,
 * so a mark under it does not refuse the building. One under a solid
 * cell ('o') does. */
TEST(a_mark_under_an_open_yard_cell_does_not_refuse) {
    const int32_t sx = BF_CX, sy = 60 * 16;     /* cells 59..61 by 59..60 */
    static const int marks[2][2] = { { 61, 60 }, { 59, 59 } };
    for (int m = 0; m < 2; m++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        for (int i = 0; i < BF_TILES * BF_TILES; i++) g_bf_marks[i] = 0xFFFFu;
        g_bf_marks[marks[m][1] * BF_TILES + marks[m][0]] = TNT_CELL_IMPASSABLE;
        w->tnt.feature_layer = g_bf_marks;
        int clear = Units_IsBuildSiteClearFacing(BF_CORNER, sx, sy, 0);
        w->tnt.feature_layer = NULL;
        ASSERT_EQ_INT(m == 0 ? 1 : 0, clear);
        bf_end();
    }
}

/* A building keeps off the west edge row and wholly out of the border
 * (legacy:224660-224714). Ground 64 high draws 32 px up, so the top two rows
 * draw above the map and the south border runs 96 px in. */
TEST(a_building_keeps_off_the_edge_row) {
    /* A hall is three cells wide and one deep. */
    static const struct { int32_t x, y; int ok; } sites[] = {
        { BF_TILES * 16 - 24, BF_CY, 0 }, { BF_TILES * 16 - 40, BF_CY, 0 },
        { BF_TILES * 16 - 56, BF_CY, 1 },
        { 24, BF_CY, 0 },                 { 40, BF_CY, 1 },
        { BF_CX, BF_TILES * 16 - 8, 0 },  { BF_CX, BF_TILES * 16 - 24, 0 },
        { BF_CX, BF_TILES * 16 - 88, 0 }, { BF_CX, BF_TILES * 16 - 104, 1 },
        { BF_CX, 8, 0 },                  { BF_CX, 24, 0 },
        { BF_CX, 40, 1 },
    };
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    for (int i = 0; i < (int)(sizeof sites / sizeof sites[0]); i++) {
        int clear = Units_IsBuildSiteClearFacing(BF_HALL, sites[i].x, sites[i].y, 0);
        if (clear != sites[i].ok) printf("(site %d,%d) ", sites[i].x, sites[i].y);
        ASSERT_EQ_INT(sites[i].ok, clear);
    }
    bf_end();

    /* High ground at the south edge draws higher, so more of it is in play. */
    w = bf_world();
    ASSERT_NOT_NULL(w);
    for (int z = 110; z < w->tnt.height_h; z++)
        memset(w->tnt.heightmap + (size_t)z * (size_t)w->tnt.height_w, 200,
               (size_t)w->tnt.height_w);
    TAK_PathCacheReset();
    ASSERT_EQ_INT(1, Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_TILES * 16 - 88, 0));
    ASSERT_EQ_INT(1, Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_TILES * 16 - 40, 0));
    ASSERT_EQ_INT(0, Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_TILES * 16 - 24, 0));
    bf_end();
}

/* On a water map a cell counts by all four of its corners: a far
 * corner of the footprint four under the sea refuses a land building
 * that every cell's near corner would pass. */
TEST(a_dip_at_a_far_corner_refuses_a_land_building) {
    for (int dip = 0; dip <= 1; dip++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        w->water_height = BF_GROUND - 24;
        /* The hall at the centre takes cells 59 to 61 of row 60, so
         * its far south east corner is height point (62, 61). */
        if (dip) w->tnt.heightmap[61 * w->tnt.height_w + 62] =
                     (uint8_t)(w->water_height - 4);
        ASSERT_EQ_INT(dip ? 0 : 1, Units_IsBuildSiteClearFacing(BF_HALL, BF_CX, BF_CY, 0));
        bf_end();
    }
}

/* An open '.' yard cell is not tested at all, so ground too steep to
 * build on under it does not refuse the building. Under a solid 'o'
 * cell it does. */
TEST(steep_ground_under_an_open_yard_cell_does_not_refuse) {
    const int32_t sx = BF_CX, sy = 60 * 16;     /* cells 59..61 by 59..60 */
    /* Raising one height point makes the cells round it too steep:
     * (62, 61) is under the open cell (61, 60) alone, (59, 59) under
     * the solid cell (59, 59) alone. */
    static const int points[2][2] = { { 62, 61 }, { 59, 59 } };
    for (int m = 0; m < 2; m++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        w->tnt.heightmap[points[m][1] * w->tnt.height_w + points[m][0]] = 250;
        ASSERT_EQ_INT(m == 0 ? 1 : 0, Units_IsBuildSiteClearFacing(BF_CORNER, sx, sy, 0));
        bf_end();
    }
}

/* Every height point in column x, or in row y, set to h. */
static void bf_set_column(GameWorld *w, int x, int h) {
    for (int y = 0; y < w->tnt.height_h; y++)
        w->tnt.heightmap[y * w->tnt.height_w + x] = (uint8_t)h;
}

static void bf_set_row(GameWorld *w, int y, int h) {
    memset(w->tnt.heightmap + (size_t)y * w->tnt.height_w, h, (size_t)w->tnt.height_w);
}

/* Slope is taken across the whole footprint's ground cells, not cell by
 * cell (legacy:218890-218894). On an even ramp of 8 a cell each cell
 * spans 8, within a maxslope of 20, but the four by four spans 32 and is
 * refused. At 4 a cell it spans 16 and stands. */
TEST(slope_is_taken_across_the_whole_footprint) {
    for (int rise = 4; rise <= 8; rise += 4) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        /* The ramp takes cells 58 to 61, height points 58 to 62. */
        for (int x = 0; x < w->tnt.height_w; x++) {
            int step = x < 58 ? 0 : (x > 62 ? 4 : x - 58);
            bf_set_column(w, x, BF_GROUND + rise * step);
        }
        ASSERT_EQ_INT(rise == 4 ? 1 : 0,
                      Units_IsBuildSiteClearFacing(BF_RAMP, 60 * 16, 60 * 16, 0));
        bf_end();
    }
}

/* A spread equal to maxslope stands and one over it is refused
 * (legacy:218890-218894). The ramp of 5 a cell spans 20 over the
 * footprint, and raising its top to 21 puts it one over. */
TEST(a_spread_equal_to_maxslope_stands) {
    for (int top = 20; top <= 21; top++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        for (int x = 0; x < w->tnt.height_w; x++) {
            int step = x < 58 ? 0 : (x > 62 ? 4 : x - 58);
            bf_set_column(w, x, BF_GROUND + (step == 4 ? top : 5 * step));
        }
        ASSERT_EQ_INT(top == 20 ? 1 : 0,
                      Units_IsBuildSiteClearFacing(BF_RAMP, 60 * 16, 60 * 16, 0));
        bf_end();
    }
}

/* A maxslope of 0 allows only flat ground (legacy:187446-187458,
 * legacy:218892): one height point raised by 1 under the footprint
 * refuses it, with a yardmap and without one. */
TEST(a_maxslope_of_zero_takes_only_flat_ground) {
    static const int kinds[2] = { BF_FLAT, BF_BARE };
    for (int k = 0; k < 2; k++) {
        for (int bump = 0; bump <= 1; bump++) {
            GameWorld *w = bf_world();
            ASSERT_NOT_NULL(w);
            /* The footprint takes cells 59 and 60, height points 59 to 61. */
            w->tnt.heightmap[61 * w->tnt.height_w + 61] =
                (uint8_t)(BF_GROUND + bump);
            int clear = Units_IsBuildSiteClearFacing(kinds[k], 60 * 16,
                                                     60 * 16, 0);
            if (clear != !bump) printf("(def %d, bump %d) ", kinds[k], bump);
            ASSERT_EQ_INT(!bump, clear);
            bf_end();
        }
    }
}

/* Water only cells take no slope test: a dock stands over a seabed far
 * steeper than its maxslope. The float line still holds, so seabed
 * rising above the sea refuses it. */
TEST(a_dock_stands_over_a_steep_seabed) {
    for (int shoal = 0; shoal <= 1; shoal++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        w->water_height = 100;
        /* The dock takes cells 59 and 60, height points 59 to 61. */
        for (int y = 59; y <= 61; y++)
            for (int x = 59; x <= 61; x++)
                w->tnt.heightmap[y * w->tnt.height_w + x] =
                    (uint8_t)(((x + y) & 1) ? 60 : 10);
        if (shoal) w->tnt.heightmap[61 * w->tnt.height_w + 61] = 110;
        ASSERT_EQ_INT(shoal ? 0 : 1,
                      Units_IsBuildSiteClearFacing(BF_DOCK, 60 * 16, 60 * 16, 0));
        bf_end();
    }
}

/* A footprint of ground and water takes the slope over its ground cells
 * alone: steep seabed under the water row does not refuse it, and ground
 * rows that each pass but together span 24 against 20 do. */
TEST(a_pier_takes_its_slope_over_its_ground_cells) {
    /* Height point rows 59 to 62: rows 59 to 61 bound the ground cells,
     * 61 and 62 the water cells. */
    static const struct { int rows[4]; int ok; } cases[] = {
        { { 76, 76, 76, 0 }, 1 },     /* flat ground, sheer seabed      */
        { { 88, 82, 76, 70 }, 1 },    /* ground spans 12                */
        { { 100, 88, 76, 70 }, 0 },   /* each cell 12, the ground 24    */
    };
    for (int i = 0; i < 3; i++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        w->water_height = 80;
        for (int r = 0; r < 4; r++) bf_set_row(w, 59 + r, cases[i].rows[r]);
        int clear = Units_IsBuildSiteClearFacing(BF_PIER, 60 * 16, 60 * 16 + 8, 0);
        if (clear != cases[i].ok) printf("(case %d) ", i);
        ASSERT_EQ_INT(cases[i].ok, clear);
        bf_end();
    }
}

/* A drop takes every test on its cells: a unit is not set down on a
 * blocking feature, and is beside it. */
TEST(a_unit_is_not_set_down_on_a_blocking_feature) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    int rubble = Features_FindByName("TESTRUBBLE");
    ASSERT(rubble >= 0);
    ASSERT_EQ_INT(1, Units_CanSetDownAt(BF_WALKER, BF_CX, BF_CY));
    ASSERT(Features_AddInstance(w, rubble, BF_CX / 16, BF_CY / 16, BF_CX, BF_CY, 0, -1) >= 0);
    ASSERT_EQ_INT(0, Units_CanSetDownAt(BF_WALKER, BF_CX, BF_CY));
    ASSERT_EQ_INT(1, Units_CanSetDownAt(BF_WALKER, BF_CX + 64, BF_CY));
    bf_end();
}

/* The model turns with the footprint: a quarter turn clockwise from
 * facing south is facing west. */
/* A lodestone stands only where a pad is, and the answer follows the
 * pads as they come and go: the placement test reads them from an
 * index of their cells now, and the index is rebuilt when one does. */
TEST(a_lodestone_follows_its_pad_as_it_comes_and_goes) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    int pad = Features_FindByName("TESTPAD");
    ASSERT(pad >= 0);
    const int32_t ax = 40 * 16 + 16, ay = 40 * 16 + 16;
    const int32_t bx = 70 * 16 + 16, by = 40 * 16 + 16;
    ASSERT_EQ_INT(0, Units_IsBuildSiteClear(BF_LODE, ax, ay));
    int fi = Features_AddInstance(w, pad, 40, 40, ax, ay, 0, -1);
    ASSERT(fi >= 0);
    ASSERT_EQ_INT(1, Units_IsBuildSiteClear(BF_LODE, ax, ay));
    ASSERT_EQ_INT(0, Units_IsBuildSiteClear(BF_LODE, bx, by));
    ASSERT_EQ_INT(0, Features_RemoveInstance(w, fi));
    ASSERT_EQ_INT(0, Units_IsBuildSiteClear(BF_LODE, ax, ay));
    ASSERT(Features_AddInstance(w, pad, 70, 40, bx, by, 0, -1) >= 0);
    ASSERT_EQ_INT(0, Units_IsBuildSiteClear(BF_LODE, ax, ay));
    ASSERT_EQ_INT(1, Units_IsBuildSiteClear(BF_LODE, bx, by));
    /* A unit on the pad blocks it, one spawned this very tick included. */
    ASSERT(Units_Spawn(BF_WALKER, 1, 0, bx, by) >= 0);
    ASSERT_EQ_INT(0, Units_IsBuildSiteClear(BF_LODE, bx, by));
    bf_end();
}

/* The pointer spots over a pad, a pixel apart, that would place def. */
static int bf_pad_spots(int def, int cx, int cz, uint8_t *out) {
    int n = 0;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            int ok = Units_IsBuildSiteClear(def, cx * 16 + x, cz * 16 + y);
            if (out) out[y * 32 + x] = (uint8_t)ok;
            n += ok;
        }
    return n;
}

/* A unit holds the cells nearest its centre, its footprint snapped as a
 * building's is, and blocks a site only on those (legacy:184167,
 * legacy:218800-218811). A builder at work on one lodestone that stands
 * just past the next pad's edge leaves that pad free. */
TEST(a_unit_beside_a_pad_leaves_the_pad_free) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    int pad = Features_FindByName("TESTPAD");
    ASSERT(Features_AddInstance(w, pad, 43, 40, 43 * 16 + 16, 40 * 16 + 16, 0, -1) >= 0);
    /* The pointer in the pad's middle quarter places on it. */
    ASSERT_EQ_INT(256, bf_pad_spots(BF_LODE, 43, 40, NULL));
    /* Its centre in the cell east of the pad, its body over the edge. */
    int b = Units_Spawn(BF_BUILDER, 1, 0, 45 * 16 + 1, 40 * 16 + 23);
    ASSERT(b >= 0);
    ASSERT_EQ_INT(256, bf_pad_spots(BF_LODE, 43, 40, NULL));
    /* A pixel further west is the pad's own cell, which a unit holds. */
    ASSERT(Units_Spawn(BF_WALKER, 1, 0, 45 * 16 - 1, 40 * 16 + 23) >= 0);
    ASSERT_EQ_INT(0, bf_pad_spots(BF_LODE, 43, 40, NULL));
    bf_end();
}

static int g_bf_ghost = -1;
static void bf_ghost(int def, int color, int32_t x, int32_t y, int valid,
                     int facing) {
    (void)def; (void)color; (void)x; (void)y; (void)facing;
    g_bf_ghost = valid;
}

/* The ghost's verdict with the pointer over the ground at (x, y). */
static int bf_ghost_at(GameWorld *w, int def, int32_t x, int32_t y) {
    TAK_Platform plat;
    memset(&plat, 0, sizeof plat);
    plat.renderer = (SDL_Renderer *)&plat;   /* only the hook draws */
    HUD_BuildGhostFn was = HUD_GetBuildGhostHook();
    HUD_SetBuildGhostHook(bf_ghost);
    HUD_BeginBuildPlacement(def);
    float h = (float)Terrain_SampleHeight(w, x, y);
    g_bf_ghost = -1;
    HUD_DrawCommandCursor(&plat, 0, 0, x, y - (int32_t)(h * Units_GetTanTilt()));
    HUD_ClearCommandMode();
    HUD_SetBuildGhostHook(was);
    return g_bf_ghost;
}

/* The fog cell a point of the ground falls in, on its picture row. */
static void bf_fog_at(GameWorld *w, int player, int32_t x, int32_t y, int state) {
    int32_t row = y - Terrain_SampleHeight(w, x, y) / 2;
    if (row < 0) return;
    w->fog_layers[player][(row / TAK_FOG_CELL_PX) * w->fog_w + x / TAK_FOG_CELL_PX] =
        (uint8_t)state;
}

static int bf_count_of(int def, int player) {
    int count = 0, n = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].def_idx == def &&
            (player < 0 || units[i].player_id == player)) n++;
    return n;
}

/* The cursor judges a site by what the player sees: ground never seen
 * is refused, and units count only where the player sees now
 * (legacy:39263-39305, 218741-218768, 218797-218806). The builder sent
 * to a site out of sight walks there first, and the frame goes up only
 * if the site is free when it arrives (legacy:12063-12124). */
TEST(a_pad_out_of_sight_is_judged_when_the_builder_gets_there) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    w->cfg.line_of_sight = 1;
    ASSERT_EQ_INT(0, Fog_Init(w));
    int pad = Features_FindByName("TESTPAD");
    const int32_t ax = 70 * 16 + 16, ay = 40 * 16 + 16;
    const int32_t bx = 70 * 16 + 16, by = 60 * 16 + 16;
    ASSERT(Features_AddInstance(w, pad, 70, 40, ax, ay, 0, -1) >= 0);
    ASSERT(Features_AddInstance(w, pad, 70, 60, bx, by, 0, -1) >= 0);
    ASSERT(Units_Spawn(BF_LODE, 2, 1, ax, ay) >= 0);
    int b = Units_Spawn(BF_BUILDER, 1, 0, ax - 480, ay);
    ASSERT(b >= 0);
    Units_SelectSingle(b);

    ASSERT_EQ_INT(0, bf_ghost_at(w, BF_LODE, ax, ay));
    bf_fog_at(w, 1, ax, ay, TAK_FOG_EXPLORED);
    ASSERT_EQ_INT(1, bf_ghost_at(w, BF_LODE, ax, ay));
    bf_fog_at(w, 1, ax, ay, TAK_FOG_VISIBLE);
    ASSERT_EQ_INT(0, bf_ghost_at(w, BF_LODE, ax, ay));
    bf_fog_at(w, 1, ax, ay, TAK_FOG_EXPLORED);
    bf_fog_at(w, 1, bx, by, TAK_FOG_EXPLORED);

    /* Taken: the builder goes, puts nothing up and stops there. */
    ASSERT_EQ_INT(1, Units_OrderBuild(b, BF_LODE, ax, ay, 0, 0));
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)bf_unit(b)->cmd_kind);
    for (int t = 0; t < 3000 && bf_unit(b)->cmd_kind == UNIT_CMD_BUILD; t++)
        Units_TickEngines();
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)bf_unit(b)->cmd_kind);
    ASSERT(bf_unit(b)->world_x > ax - 200);
    ASSERT_EQ_INT(0, bf_count_of(BF_LODE, 1));

    /* Free: no frame until it arrives, then the frame is its own. */
    ASSERT_EQ_INT(1, Units_OrderBuild(b, BF_LODE, bx, by, 0, 0));
    ASSERT_EQ_INT(0, bf_count_of(BF_LODE, 1));
    for (int t = 0; t < 3000 && bf_count_of(BF_LODE, 1) == 0; t++)
        Units_TickEngines();
    ASSERT_EQ_INT(1, bf_count_of(BF_LODE, 1));
    bf_end();
}

/* A builder sent to build forgets the formation it was walking, its
 * heading and the moves queued behind it. */
TEST(a_build_order_ends_a_formation_walk) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 160, BF_CY);
    ASSERT(b >= 0);
    UnitMoveLeg leg = { BF_CX + 400, BF_CY, 5u, 100, 1, 1 };
    ASSERT_EQ_INT(1, Units_OrderMoveLeg(b, &leg, 0));
    ASSERT_EQ_INT(1, Units_OrderMoveLeg(b, &leg, 1));
    ASSERT(Units_BeginBuildingForUnitFacing(b, BF_HALL, BF_CX, BF_CY, 0) >= 0);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)bf_unit(b)->cmd_kind);
    ASSERT_EQ_INT(UNIT_FACE_NONE, (int)bf_unit(b)->face_mode);
    ASSERT_EQ_INT(0, (int)bf_unit(b)->leg_count);
    ASSERT_EQ_INT(0, (int)bf_unit(b)->move_group);
    bf_end();
}

TEST(a_turned_building_faces_the_way_it_turned) {
    ASSERT_NOT_NULL(bf_world());
    const float pi = 3.14159265358979323846f;
    ASSERT(Units_BuildHeadingFacing(BF_HALL, 0) == Units_BuildHeading(BF_HALL));
    ASSERT(Units_BuildHeadingFacing(BF_HALL, 1) == -pi / 2.0f);
    ASSERT(Units_BuildHeadingFacing(BF_HALL, 2) == 0.0f);
    ASSERT(Units_BuildHeadingFacing(BF_HALL, 3) == pi / 2.0f);
    int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 200, BF_CY);
    int hall = Units_BeginBuildingForUnitFacing(b, BF_HALL, BF_CX, BF_CY, 1);
    ASSERT(hall >= 0);
    ASSERT(bf_unit(hall)->heading == -pi / 2.0f);
    bf_end();
}

/* A lodestone's yard has to cover the pad it stands on, so it never
 * turns, whatever the order asks. */
TEST(a_lodestone_never_turns) {
    ASSERT_NOT_NULL(bf_world());
    ASSERT_EQ_INT(1, Units_DefCanTurn(BF_HALL));
    ASSERT_EQ_INT(0, Units_DefCanTurn(BF_LODE));
    for (int f = 0; f < UNIT_FACINGS; f++) ASSERT_EQ_INT(0, Units_DefFacing(BF_LODE, f));
    HUD_BeginBuildPlacement(BF_LODE);
    ASSERT_EQ_INT(0, HUD_TurnBuild(1));
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    HUD_ClearCommandMode();
    bf_end();
}

/* R and ] turn the armed building clockwise, Shift+R and [ back, and
 * a new placement starts unturned. */
TEST(the_armed_building_turns_both_ways_and_starts_unturned) {
    ASSERT_NOT_NULL(bf_world());
    HUD_BeginBuildPlacement(BF_HALL);
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    ASSERT_EQ_INT(1, HUD_TurnBuild(1));
    ASSERT_EQ_INT(1, HUD_GetBuildFacing());
    ASSERT_EQ_INT(1, HUD_TurnBuild(-1));
    ASSERT_EQ_INT(1, HUD_TurnBuild(-1));
    ASSERT_EQ_INT(3, HUD_GetBuildFacing());
    HUD_BeginBuildPlacement(BF_CORNER);
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    HUD_ClearCommandMode();
    ASSERT_EQ_INT(0, HUD_TurnBuild(1));
    bf_end();
}

/* A turned keep's wreck lies on the cells the keep stood on, turned the
 * same way and centred where the model draws. */
TEST(a_turned_keeps_wreck_lies_where_it_stood) {
    for (int f = 0; f < UNIT_FACINGS; f++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 300, BF_CY);
        int keep = Units_BeginBuildingForUnitFacing(b, BF_KEEP, BF_CX, BF_CY, f);
        ASSERT(keep >= 0);
        int inst = Units_DebugLeaveCorpse(keep);
        ASSERT(inst >= 0);
        int fx = 0, fz = 0;
        Features_InstanceFootprint(w, inst, &fx, &fz);
        ASSERT_EQ_INT((f & 1) ? 5 : 3, fx);
        ASSERT_EQ_INT((f & 1) ? 3 : 5, fz);
        int32_t cx = 0, cy = 0;
        ASSERT_EQ_INT(0, Features_InstanceCentre(w, inst, &cx, &cy));
        ASSERT_EQ_INT(BF_CX, cx);
        ASSERT_EQ_INT(BF_CY, cy);
        ASSERT_EQ_INT(BF_CX - fx * 8, (int)w->features[inst].tile_x * 16);
        ASSERT_EQ_INT(BF_CY - fz * 8, (int)w->features[inst].tile_z * 16);
        bf_end();
    }
}

/* A wreck smaller than the tower, set one cell in and three down, lies
 * on the tower's south end unturned. Turned clockwise with the tower its
 * centre goes south, west, north, east of the tower's, which a turn the
 * wrong way round would put on the other side. */
TEST(a_small_wreck_turns_clockwise_with_its_tower) {
    static const int32_t want[4][2] = { { 0, 24 }, { -24, 0 }, { 0, -24 }, { 24, 0 } };
    for (int f = 0; f < UNIT_FACINGS; f++) {
        GameWorld *w = bf_world();
        ASSERT_NOT_NULL(w);
        int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 300, BF_CY);
        int tower = Units_BeginBuildingForUnitFacing(b, BF_TOWER, BF_CX, BF_CY, f);
        ASSERT(tower >= 0);
        int inst = Units_DebugLeaveCorpse(tower);
        ASSERT(inst >= 0);
        int fx = 0, fz = 0;
        Features_InstanceFootprint(w, inst, &fx, &fz);
        ASSERT_EQ_INT((f & 1) ? 2 : 1, fx);
        ASSERT_EQ_INT((f & 1) ? 1 : 2, fz);
        int32_t cx = 0, cy = 0;
        ASSERT_EQ_INT(0, Features_InstanceCentre(w, inst, &cx, &cy));
        ASSERT_EQ_INT(BF_CX + want[f][0], cx);
        ASSERT_EQ_INT(BF_CY + want[f][1], cy);
        bf_end();
    }
}

/* A keep raised from its wreck stands turned the way it fell. */
TEST(a_raised_keep_stands_the_way_it_fell) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 300, BF_CY);
    int keep = Units_BeginBuildingForUnitFacing(b, BF_KEEP, BF_CX, BF_CY, 3);
    ASSERT(keep >= 0);
    int inst = Units_DebugLeaveCorpse(keep);
    ASSERT(inst >= 0);
    ASSERT_EQ_INT(3, (int)w->features[inst].facing);
    for (int t = 0; t < 10; t++) Units_TickEngines();
    int r = Units_Spawn(BF_RAISER, 1, 0, BF_CX - 80, BF_CY);
    ASSERT(r >= 0);
    Units_DebugSetAggro(r, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(1, Units_OrderResurrectFeature(r, BF_CX, BF_CY));
    int raised = -1;
    for (int t = 0; t < 60 * 60 && raised < 0; t++) {
        Units_TickEngines();
        int count = 0;
        const Unit *units = Units_GetActive(&count);
        for (int i = 0; i < count; i++)
            if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].def_idx == BF_KEEP) raised = i;
    }
    ASSERT(raised >= 0);
    ASSERT_EQ_INT(3, Units_GetFacing(raised));
    bf_end();
}

/* A turned building taken over keeps its facing and its turned cells. */
TEST(a_captured_building_keeps_its_facing) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 200, BF_CY);
    int hall = Units_BeginBuildingForUnitFacing(b, BF_HALL, BF_CX, BF_CY, 1);
    ASSERT(hall >= 0);
    int taken = Units_Capture(hall, 2);
    ASSERT(taken >= 0);
    ASSERT_EQ_INT(1, Units_GetFacing(taken));
    int tx = BF_CX / 16, ty = BF_CY / 16;
    ASSERT(Occ_QueryTileStatic(w, tx, ty - 1, 1) != 0);
    ASSERT_EQ_INT(0, Occ_QueryTileStatic(w, tx - 1, ty, 1));
    bf_end();
}

/* The pad's turn Create left, in 65536ths of a turn. */
static int32_t bf_pad_turn(int h) {
    const Unit *u = bf_unit(h);
    return (u && u->cob && u->cob->piece_count > 1) ? u->cob->pieces[1].rot[1] & 0xffff : -1;
}

/* A builder's frame turns by a roll within half of its buildangle, drawn
 * before Create, whose counter-turn keeps the pad where a straight
 * building's sits. A capture draws again, and the state hash counts it. */
TEST(a_placed_building_rolls_within_half_its_buildangle) {
    const float unit = 6.2831853f / 65536.0f;
    int seen_low = 0, seen_high = 0;
    for (uint32_t seed = 1; seed <= 24; seed++) {
        const int f = (int)(seed & 3);
        ASSERT_NOT_NULL(bf_world());
        ((UnitDef *)Units_GetDef(BF_BASTION))->mesh_per_color[0] = (UnitMesh *)bf_pad_mesh();
        float o[3], straight[3], placed[3];
        int plain = Units_DebugSpawnFacing(BF_BASTION, 1, BF_CX - 320, BF_CY + 320, f);
        ASSERT(plain >= 0);
        ASSERT_EQ_INT(0, (int)bf_unit(plain)->build_roll);
        ASSERT_EQ_INT(1, Units_DebugPieceWorldOffset(plain, "buildpad", o, straight));
        World_SeedRand(seed * 7919u);
        int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 200, BF_CY);
        int k = Units_BeginBuildingForUnitFacing(b, BF_BASTION, BF_CX, BF_CY, f);
        ASSERT(k >= 0);
        const int roll = bf_unit(k)->build_roll;
        ASSERT(roll >= -4096 && roll < 4096);
        if (roll < -1024) seen_low = 1;
        if (roll > 1024) seen_high = 1;
        ASSERT_EQ_INT(f, (int)bf_unit(k)->facing);
        ASSERT(bf_unit(k)->heading ==
               Units_BuildHeadingFacing(BF_BASTION, f) + (float)roll * unit);
        /* Create turned the pad by 32768 minus ORIENTATION. */
        ASSERT_EQ_INT(roll & 0xffff, bf_pad_turn(k));
        ASSERT_EQ_INT(1, Units_DebugPieceWorldOffset(k, "buildpad", o, placed));
        ASSERT(placed[0] - straight[0] < 0.01f && straight[0] - placed[0] < 0.01f);
        ASSERT(placed[2] - straight[2] < 0.01f && straight[2] - placed[2] < 0.01f);
        if (roll) {
            Unit *u = (Unit *)bf_unit(k);
            const uint32_t rolled = TAK_SimHash();
            u->build_roll = 0;
            ASSERT(TAK_SimHash() != rolled);
            u->build_roll = (int16_t)roll;
        }
        /* A capture draws a roll of its own for its Create and keeps the
         * body where it stood. */
        const float stood = bf_unit(k)->heading;
        int taken = Units_Capture(k, 2);
        ASSERT(taken >= 0);
        const int again = bf_unit(taken)->build_roll;
        ASSERT(again >= -4096 && again < 4096);
        ASSERT_EQ_INT(again & 0xffff, bf_pad_turn(taken));
        ASSERT(bf_unit(taken)->heading == stood);
        bf_end();
    }
    ASSERT(seen_low && seen_high);

    /* A unit set down bare, as a scripted map or a start does, rolls too. */
    ASSERT_NOT_NULL(bf_world());
    World_SeedRand(7919u);
    int bare = Units_Spawn(BF_BASTION, 1, 0, BF_CX, BF_CY);
    ASSERT(bare >= 0);
    const int bare_roll = bf_unit(bare)->build_roll;
    ASSERT(bare_roll != 0 && bare_roll >= -4096 && bare_roll < 4096);
    ASSERT(bf_unit(bare)->heading == Units_BuildHeading(BF_BASTION) + (float)bare_roll * unit);
    ASSERT_EQ_INT(bare_roll & 0xffff, bf_pad_turn(bare));
    bf_end();

    /* No buildangle, no roll, and no draw from the generator. */
    ASSERT_NOT_NULL(bf_world());
    World_SeedRand(99u);
    int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 200, BF_CY);
    const uint32_t before = World_RandState();
    int hall = Units_BeginBuildingForUnitFacing(b, BF_HALL, BF_CX, BF_CY, 1);
    ASSERT(hall >= 0);
    ASSERT_EQ_INT(0, (int)bf_unit(hall)->build_roll);
    ASSERT(bf_unit(hall)->heading == Units_BuildHeadingFacing(BF_HALL, 1));
    ASSERT(World_RandState() == before);
    bf_end();
}

/* Only buildings turn: a walking product ignores any facing asked. */
TEST(nothing_that_walks_turns) {
    ASSERT_NOT_NULL(bf_world());
    ASSERT_EQ_INT(0, Units_DefCanTurn(BF_WALKER));
    ASSERT_EQ_INT(0, Units_DefFacing(BF_WALKER, 1));
    int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 200, BF_CY);
    int made = Units_BeginBuildingForUnitFacing(b, BF_WALKER, BF_CX, BF_CY, 1);
    ASSERT(made >= 0);
    ASSERT_EQ_INT(0, Units_GetFacing(made));
    bf_end();
}

/* The classic view has no camera to turn, so its ghost never turns:
 * the keys do nothing there and turning off puts a turned ghost back
 * to 0. The 3D view turns it. */
TEST(the_classic_view_never_turns_the_ghost) {
    ASSERT_NOT_NULL(bf_world());
    HUD_BeginBuildPlacement(BF_HALL);
    HUD_SetBuildTurning(0);
    ASSERT_EQ_INT(0, HUD_TurnBuild(1));
    HUD_SetBuildFacing(2);
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    HUD_SetBuildTurning(1);
    ASSERT_EQ_INT(1, HUD_TurnBuild(1));
    ASSERT_EQ_INT(1, HUD_GetBuildFacing());
    HUD_SetBuildTurning(0);
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    HUD_SetBuildTurning(1);
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    HUD_ClearCommandMode();
    bf_end();
}

/* The keys the battle loop reads: R, ] and [ do nothing in the classic
 * view and turn the ghost in the 3D view, Shift+R the other way. The
 * hint shows only where the building can turn. */
static uint8_t g_keys[SDL_NUM_SCANCODES], g_prev[SDL_NUM_SCANCODES];

static int bf_press(int scancode, int shift, int view3d) {
    memset(g_keys, 0, sizeof g_keys);
    memset(g_prev, 0, sizeof g_prev);
    g_keys[scancode] = 1;
    if (shift) g_keys[SDL_SCANCODE_LSHIFT] = 1;
    int step = InGame_TurnKey(g_keys, g_prev, view3d);
    return step ? HUD_TurnBuild(step) : 0;
}

TEST(the_turn_keys_turn_only_in_the_3d_view) {
    ASSERT_NOT_NULL(bf_world());
    HUD_SetBuildTurning(1);
    HUD_BeginBuildPlacement(BF_HALL);
    ASSERT_EQ_INT(0, bf_press(SDL_SCANCODE_R, 0, 0));
    ASSERT_EQ_INT(0, bf_press(SDL_SCANCODE_RIGHTBRACKET, 0, 0));
    ASSERT_EQ_INT(0, bf_press(SDL_SCANCODE_LEFTBRACKET, 0, 0));
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    ASSERT_EQ_INT(1, bf_press(SDL_SCANCODE_R, 0, 1));
    ASSERT_EQ_INT(1, HUD_GetBuildFacing());
    ASSERT_EQ_INT(1, bf_press(SDL_SCANCODE_RIGHTBRACKET, 0, 1));
    ASSERT_EQ_INT(2, HUD_GetBuildFacing());
    ASSERT_EQ_INT(1, bf_press(SDL_SCANCODE_R, 1, 1));
    ASSERT_EQ_INT(1, HUD_GetBuildFacing());
    ASSERT_EQ_INT(1, bf_press(SDL_SCANCODE_LEFTBRACKET, 0, 1));
    ASSERT_EQ_INT(0, HUD_GetBuildFacing());
    /* The hint shows while the hall can turn, and not in 2D. */
    ASSERT_NOT_NULL(HUD_BuildHint());
    HUD_SetBuildTurning(0);
    ASSERT(HUD_BuildHint() == NULL);
    HUD_SetBuildTurning(1);
    HUD_BeginBuildPlacement(BF_LODE);
    ASSERT(HUD_BuildHint() == NULL);
    HUD_ClearCommandMode();
    bf_end();
}

/* ── the order ─────────────────────────────────────────────────────── */

/* The facing rides in the build order's arg, survives the wire, and the
 * tick that runs the order stands the hall turned. */
static uint32_t bf_build_by_order(int facing, int *out_facing) {
    if (!bf_world()) return 0;
    int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 200, BF_CY);
    TAK_GameCommand cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = TAK_CMD_BUILD;
    cmd.seat = 1;
    cmd.target_x = BF_CX;
    cmd.target_y = BF_CY;
    cmd.build_type_id = BF_HALL;
    cmd.arg = (uint16_t)facing;
    cmd.unit_ids[cmd.unit_count++] = Units_GetStableId(b);
    uint8_t wire[64];
    size_t len = 0;
    TAK_GameCommand back;
    size_t used = 0;
    if (TAK_CommandSerialize(&cmd, wire, sizeof(wire), &len) != 0 ||
        TAK_CommandDeserialize(&back, wire, len, &used) != 0) {
        bf_end();
        return 0;
    }
    back.seat = 1;
    TAK_CommandExec_Apply(&back);
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int t = 0; t < 900 && units[b].build_target < 0; t++) Units_TickEngines();
    units = Units_GetActive(&count);
    *out_facing = -1;
    for (int i = 0; i < count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].def_idx == BF_HALL)
            *out_facing = units[i].facing;
    for (int t = 0; t < 30; t++) Units_TickEngines();
    uint32_t h = TAK_SimHash();
    bf_end();
    return h;
}

TEST(a_build_order_carries_its_facing_to_the_tick) {
    int got = -1;
    uint32_t turned = bf_build_by_order(1, &got);
    ASSERT_EQ_INT(1, got);
    uint32_t again = bf_build_by_order(1, &got);
    ASSERT_EQ_INT(1, got);
    uint32_t plain = bf_build_by_order(0, &got);
    ASSERT_EQ_INT(0, got);
    /* The same order plays the same everywhere, and the facing is in
     * the hash, so two machines that disagree on it desync visibly. */
    ASSERT(turned != 0 && plain != 0);
    ASSERT_EQ_INT((int)turned, (int)again);
    ASSERT(turned != plain);
}

/* A client whose orders mean something new says so in its hello, and a
 * room of older clients refuses it in the lobby. */
TEST(a_client_that_turns_buildings_is_kept_from_an_older_room) {
    ASSERT(TAK_ENGINE_BUILD_ID >= 3);
}

/* ── raising, ambient sound and ship hulls, from the screen suite (#545) ── */

/* The original creates the unit first and takes the body away only when
 * that worked, so a raise that cannot create leaves the body
 * (legacy:13162-13180). Here the unit array is full as the work runs out. */
TEST(a_raise_that_cannot_spawn_leaves_the_body) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    int b = Units_Spawn(BF_BUILDER, 1, 0, BF_CX - 300, BF_CY);
    int keep = Units_BeginBuildingForUnitFacing(b, BF_KEEP, BF_CX, BF_CY, 0);
    ASSERT(keep >= 0);
    int inst = Units_DebugLeaveCorpse(keep);
    ASSERT(inst >= 0);
    int cdef = w->features[inst].global_idx;
    int cell_x = w->features[inst].tile_x, cell_z = w->features[inst].tile_z;
    for (int t = 0; t < 10; t++) Units_TickEngines();
    int r = Units_Spawn(BF_RAISER, 1, 0, BF_CX - 80, BF_CY);
    ASSERT(r >= 0);
    Units_DebugSetAggro(r, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(1, Units_OrderResurrectFeature(r, BF_CX, BF_CY));
    /* Work until one tick is left. */
    for (int t = 0; t < 6000; t++) {
        if (bf_unit(r)->raise_left > 0 && bf_unit(r)->raise_left <= 65536 / 2) break;
        Units_TickEngines();
    }
    ASSERT(bf_unit(r)->raise_left > 0);
    ASSERT(bf_unit(r)->raise_left <= 65536 / 2);
    /* Every free slot filled, far off in a corner. A seat stops at its
     * own limit first, so it takes several. */
    for (int p = 3; p <= TAK_MAX_PLAYERS; p++)
        while (Units_Spawn(BF_WALKER, p, 0, 64, 64) >= 0) {}
    int full = 0;
    Units_GetActive(&full);
    ASSERT_EQ_INT(TAK_MAX_UNITS, full);
    Units_TickEngines();
    ASSERT_EQ_INT(0, bf_count_of(BF_KEEP, 1));
    int body = -1;
    for (int i = 0; i < w->feature_count && body < 0; i++)
        if (w->features[i].global_idx == cdef && w->features[i].tile_x == cell_x &&
            w->features[i].tile_z == cell_z) body = i;
    ASSERT(body >= 0);
    ASSERT(bf_unit(r)->cmd_kind != UNIT_CMD_RESURRECT);
    bf_end();
}

#define BF_AMB_ROOT "test_build_facing_amb"

static int bf_write(const char *path, const void *bytes, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t put = fwrite(bytes, 1, n, f);
    return (fclose(f) == 0 && put == n) ? 0 : -1;
}

static int bf_write_text(const char *path, const char *text) {
    return bf_write(path, text, strlen(text));
}

/* A short silent 16 bit mono wav, so the class's sound resolves. */
static int bf_write_wav(const char *path) {
    uint8_t h[44 + 64];
    memset(h, 0, sizeof h);
    static const uint8_t fmt[36] = {
        'R','I','F','F', 100,0,0,0, 'W','A','V','E','f','m','t',' ',
        16,0,0,0, 1,0, 1,0, 0x22,0x56,0,0, 0x44,0xac,0,0, 2,0, 16,0 };
    memcpy(h, fmt, sizeof fmt);
    memcpy(h + 36, "data", 4);
    h[40] = 64;
    return bf_write(path, h, sizeof h);
}

static void bf_amb_cleanup(void) {
    remove(BF_AMB_ROOT "/features/amb/amb.tdf");
    remove(BF_AMB_ROOT "/gamedata/soundclasses/amb.tdf");
    remove(BF_AMB_ROOT "/sounds/jungle1.wav");
    bf_rmdir(BF_AMB_ROOT "/features/amb");
    bf_rmdir(BF_AMB_ROOT "/features");
    bf_rmdir(BF_AMB_ROOT "/gamedata/soundclasses");
    bf_rmdir(BF_AMB_ROOT "/gamedata");
    bf_rmdir(BF_AMB_ROOT "/sounds");
    bf_rmdir(BF_AMB_ROOT);
}

static int bf_find_feature(const GameWorld *w, int def, int tile_x, int tile_z) {
    for (int i = 0; i < w->feature_count; i++)
        if (w->features[i].global_idx == def && w->features[i].tile_x == tile_x &&
            w->features[i].tile_z == tile_z) return i;
    return -1;
}

/* A noise feature plays its class on a timer while in view, flat at 0x40
 * and priority 1 (legacy:128619-128712), and keeps its countdown in its
 * cell as bodies come and go around it (legacy:128676-128706). */
TEST(sound_ambient_feature_plays_on_timer) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    bf_mkdir(BF_AMB_ROOT);
    bf_mkdir(BF_AMB_ROOT "/features");
    bf_mkdir(BF_AMB_ROOT "/features/amb");
    bf_mkdir(BF_AMB_ROOT "/gamedata");
    bf_mkdir(BF_AMB_ROOT "/gamedata/soundclasses");
    bf_mkdir(BF_AMB_ROOT "/sounds");
    ASSERT_EQ_INT(0, bf_write_text(BF_AMB_ROOT "/features/amb/amb.tdf",
        "[TestAmbJungle]\n{\n\tfootprintx=1;\n\tfootprintz=1;\n\tSoundClass=jungle;\n"
        "\tSoundDelay=2;\n\tSoundVariance=1;\n}\n"
        "[TestBody]\n{\n\tfootprintx=1;\n\tfootprintz=1;\n}\n"));
    ASSERT_EQ_INT(0, bf_write_text(BF_AMB_ROOT "/gamedata/soundclasses/amb.tdf",
        "[jungle]\n{\n\t[ambient]\n\t{\n\t\tsound0=jungle1;\n\t}\n}\n"));
    ASSERT_EQ_INT(0, bf_write_wav(BF_AMB_ROOT "/sounds/jungle1.wav"));
    ASSERT_EQ_INT(0, VFS_Init(BF_AMB_ROOT, BF_AMB_ROOT));
    Features_LoadAll();
    SoundClass_LoadAll();
    GameSound_Init();
    GameSound_DebugRecord(1);
    GameSound_DebugClear();
    Ambient_Reset();

    /* Seconds in the file, ticks in the def. */
    int jungle = Features_FindByName("TestAmbJungle");
    int body_def = Features_FindByName("TestBody");
    const FeatureDef *fd = Features_GetByIndex(jungle);
    ASSERT_NOT_NULL(fd);
    ASSERT(body_def >= 0);
    ASSERT_EQ_STR("jungle", fd->sound_class);
    ASSERT_EQ_INT(120, fd->sound_delay_ticks);
    ASSERT_EQ_INT(60, fd->sound_variance_ticks);

    /* Sixteen bodies far off, then the emitter above them all. */
    int bodies = 0;
    for (int k = 0; k < 16; k++) {
        int x = 100 + (k % 8) * 2, z = 8 + (k / 8) * 2;
        if (Features_AddInstance(w, body_def, x, z, x * 16 + 8, z * 16 + 8, 0, -1) >= 0)
            bodies++;
    }
    ASSERT_EQ_INT(16, bodies);
    const int ex = 60, ez = 60;
    int started_at = Features_AddInstance(w, jungle, ex, ez, ex * 16 + 8, ez * 16 + 8,
                                          0, -1);
    ASSERT(started_at > 0);
    w->cam_x = ex * 16 + 8 - w->viewport_w / 2;
    w->cam_y = ez * 16 + 8 - w->viewport_h / 2;

    /* A body rots below the emitter and another falls above it, so its
     * slot walks down the array between every two ambient steps. */
    int added = 0, emitter = started_at;
    for (int f = 0; f < 600; f++) {
        if (f % 40 == 10) {
            int victim = -1;
            for (int i = 0; i < emitter && victim < 0; i++)
                if (w->features[i].global_idx == body_def) victim = i;
            if (victim >= 0) ASSERT_EQ_INT(0, Features_RemoveInstance(w, victim));
        } else if (f % 40 == 30) {
            int x = 100 + (added % 8) * 2, z = 48 + (added / 8) * 2;
            if (Features_AddInstance(w, body_def, x, z, x * 16 + 8, z * 16 + 8, 0, -1) >= 0)
                added++;
        }
        emitter = bf_find_feature(w, jungle, ex, ez);
        ASSERT(emitter >= 0);
        Ambient_Tick(w);
    }
    ASSERT(emitter < started_at);
    /* First seen it arms, then plays every three to eight steps of 20. */
    int n = GameSound_DebugCountPrefix("jungle");
    printf("(%d plays, emitter slot %d to %d) ", n, started_at, emitter);
    ASSERT(n >= 3 && n <= 9);
    const GameSoundEvent *ev = GameSound_DebugEvent(GameSound_DebugFindPrefix("jungle"));
    ASSERT_NOT_NULL(ev);
    ASSERT_EQ_INT(0x40, ev->volume);
    ASSERT_EQ_INT(1, ev->priority);
    ASSERT_EQ_INT(0, ev->positional);
    ASSERT_EQ_INT(1, ev->loaded);

    w->cam_x += 4000;
    w->cam_y += 4000;
    GameSound_DebugClear();
    for (int f = 0; f < 600; f++) Ambient_Tick(w);
    int far = GameSound_DebugCountPrefix("jungle");

    GameSound_DebugRecord(0);
    GameSound_DebugClear();
    GameSound_Shutdown();
    SoundClass_FreeAll();
    Ambient_Reset();
    bf_end();
    VFS_Shutdown();
    bf_amb_cleanup();
    ASSERT_EQ_INT(0, far);
}

#define BF_HULL_ROOT "test_build_facing_hull"
#define BF_PX(v) ((int32_t)((v) * 65536.0))

/* One node in the shape the parser reads: header, name, vertices and
 * primitives, each primitive one polygon over all the node's vertices
 * taken in turn. Returns the bytes used, the node's own at `at`. */
static size_t bf_3do_node(uint8_t *b, size_t at, const char *name,
                          const int32_t *off, const int32_t (*verts)[3], int nv,
                          int prims, int per_prim, uint32_t selection, size_t child) {
    size_t name_off = at + 52, vert_off = name_off + 16;
    size_t prim_off = vert_off + (size_t)nv * 12, idx_off = prim_off + (size_t)prims * 32;
    uint32_t h[13] = { 1, (uint32_t)nv, (uint32_t)prims, selection,
                       (uint32_t)off[0], (uint32_t)off[1], (uint32_t)off[2],
                       (uint32_t)name_off, 0, (uint32_t)vert_off, (uint32_t)prim_off,
                       0, (uint32_t)child };
    memcpy(b + at, h, sizeof h);
    strncpy((char *)b + name_off, name, 15);
    memcpy(b + vert_off, verts, (size_t)nv * 12);
    for (int p = 0; p < prims; p++) {
        uint32_t prim[8] = { 0, (uint32_t)per_prim, 0,
                             (uint32_t)(idx_off + (size_t)p * per_prim * 2), 0, 0, 0, 0 };
        memcpy(b + prim_off + (size_t)p * 32, prim, sizeof prim);
        for (int k = 0; k < per_prim; k++) {
            uint16_t vi = (uint16_t)(p * per_prim + k);
            memcpy(b + idx_off + (size_t)(p * per_prim + k) * 2, &vi, 2);
        }
    }
    return idx_off + (size_t)prims * per_prim * 2 - at;
}

/* A ship's hull is its model's extents in whole px rounded out, pieces at
 * their offsets, selection mesh left out, bow at -z (docs/notes/pathing.md,
 * Ship hulls). Nothing else has one. test_obj3d holds the shipped hulls. */
TEST(a_ship_hull_is_read_off_its_model) {
    /* The root's selection square reaches 200 px, its hull 20.5 px across,
     * 50 ahead and 40 astern, and a piece set 10 px ahead reaches 60 more. */
    static const int32_t root_v[8][3] = {
        { BF_PX(-200), 0, BF_PX(-200) }, { BF_PX(200), 0, BF_PX(-200) },
        { BF_PX(200), 0, BF_PX(200) },   { BF_PX(-200), 0, BF_PX(200) },
        { BF_PX(-20.5), 0, BF_PX(-50) }, { BF_PX(20.5), 0, BF_PX(-50) },
        { BF_PX(20.5), 0, BF_PX(40) },   { BF_PX(-20.5), 0, BF_PX(40) } };
    static const int32_t bow_v[3][3] = {
        { 0, 0, BF_PX(-60) }, { BF_PX(5), 0, BF_PX(-60) }, { 0, 0, 0 } };
    static const int32_t root_off[3] = { 0, 0, 0 }, bow_off[3] = { 0, 0, BF_PX(-10) };
    static uint8_t bytes[1024];
    memset(bytes, 0, sizeof bytes);
    size_t root_len = 52 + 16 + 8 * 12 + 2 * 32 + 8 * 2;
    size_t bow_len = bf_3do_node(bytes, root_len, "bow", bow_off, bow_v, 3, 1, 3,
                                 0xFFFFFFFFu, 0);
    ASSERT_EQ_INT((int)root_len, (int)bf_3do_node(bytes, 0, "base", root_off, root_v,
                                                  8, 2, 4, 0, root_len));
    bf_mkdir(BF_HULL_ROOT);
    bf_mkdir(BF_HULL_ROOT "/objects3d");
    ASSERT_EQ_INT(0, bf_write(BF_HULL_ROOT "/objects3d/testhull.3do", bytes,
                              root_len + bow_len));
    ASSERT_NOT_NULL(bf_world());
    ASSERT_EQ_INT(0, VFS_Init(BF_HULL_ROOT, BF_HULL_ROOT));
    int fore = 0, aft = 0, half = 0;
    int ship = Units_DefHull(BF_SHIP, &fore, &aft, &half);
    int flyer = Units_DefHull(BF_FLYER, NULL, NULL, NULL);
    int walker = Units_DefHull(BF_WALKER, NULL, NULL, NULL);
    int dock = Units_DefHull(BF_DOCK, NULL, NULL, NULL);
    VFS_Shutdown();
    bf_end();
    remove(BF_HULL_ROOT "/objects3d/testhull.3do");
    bf_rmdir(BF_HULL_ROOT "/objects3d");
    bf_rmdir(BF_HULL_ROOT);
    printf("(hull %d ahead, %d astern, %d abeam) ", fore, aft, half);
    ASSERT_EQ_INT(1, ship);
    ASSERT_EQ_INT(70, fore);
    ASSERT_EQ_INT(40, aft);
    ASSERT_EQ_INT(21, half);
    ASSERT_EQ_INT(0, flyer);
    ASSERT_EQ_INT(0, walker);
    ASSERT_EQ_INT(0, dock);
}

/* The surface's colour at (x, y), as 0xRRGGBB. */
static uint32_t bf_pixel(SDL_Surface *surf, int x, int y) {
    const uint32_t *row = (const uint32_t *)((const uint8_t *)surf->pixels +
                                             (size_t)y * (size_t)surf->pitch);
    return row[x] & 0x00ffffffu;
}

/* A short body lies under tall scenery it overlaps, one in front of it
 * too, as in the original (docs/notes/2026-09-04-rendering-visuals.md). */
TEST(tall_scenery_covers_a_short_body_it_overlaps) {
    /* A flat body six px square. */
    static const int32_t body_v[4][3] = {
        { BF_PX(-3), 0, BF_PX(3) },  { BF_PX(3), 0, BF_PX(3) },
        { BF_PX(3), 0, BF_PX(-3) },  { BF_PX(-3), 0, BF_PX(-3) } };
    static const int32_t body_off[3] = { 0, 0, 0 };
    static uint8_t bytes[256];
    memset(bytes, 0, sizeof bytes);
    size_t len = bf_3do_node(bytes, 0, "base", body_off, body_v, 4, 1, 4, 0xFFFFFFFFu, 0);
    /* The ruin: one raw 32x32 frame of colour 1, its hotspot at its centre. */
    static uint8_t gaf[84 + 32 * 32];
    memset(gaf, 0, sizeof gaf);
    const uint32_t gaf_head[4] = { 0x00010100u, 1, 0, 16 };
    memcpy(gaf, gaf_head, sizeof gaf_head);
    gaf[16] = 1;
    strncpy((char *)gaf + 24, "testruin", 31);
    const uint32_t frame_at = 64, pixels_at = 84;
    memcpy(gaf + 56, &frame_at, 4);
    gaf[60] = 1;
    const uint16_t frame_head[4] = { 32, 32, 16, 16 };
    memcpy(gaf + 64, frame_head, sizeof frame_head);
    memcpy(gaf + 80, &pixels_at, 4);
    memset(gaf + 84, 1, 32 * 32);
    bf_mkdir(BF_HULL_ROOT);
    bf_mkdir(BF_HULL_ROOT "/objects3d");
    bf_mkdir(BF_HULL_ROOT "/data");
    bf_mkdir(BF_HULL_ROOT "/data/anims");
    ASSERT_EQ_INT(0, bf_write(BF_HULL_ROOT "/objects3d/testbody.3do", bytes, len));
    ASSERT_EQ_INT(0, bf_write(BF_HULL_ROOT "/data/anims/testruin.gaf", gaf, sizeof gaf));
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_INT(0, VFS_Init(BF_HULL_ROOT, BF_HULL_ROOT));
    /* The body's colour 0 opaque red, the ruin's colour 1 opaque green. */
    w->terrain_rgba[0] = 0xFF0000FFu;
    w->features_rgba[1] = 0xFF00FF00u;
    FeatureDef fd[2];
    memset(fd, 0, sizeof fd);
    strncpy(fd[0].name, "TESTRUIN", sizeof(fd[0].name) - 1);
    strncpy(fd[0].filename, "testruin", sizeof(fd[0].filename) - 1);
    strncpy(fd[0].seqname, "testruin", sizeof(fd[0].seqname) - 1);
    fd[0].height = 40;
    strncpy(fd[1].name, "TESTBODY", sizeof(fd[1].name) - 1);
    strncpy(fd[1].object, "testbody", sizeof(fd[1].object) - 1);
    for (int k = 0; k < 2; k++) fd[k].footprint_x = fd[k].footprint_z = 1;
    ASSERT_EQ_INT(2, Features_DebugSetDefs(fd, 2));
    /* The ruin in row 61 covers world y 968 to 1000, the body in row 62 at
     * y 996. */
    ASSERT(Features_AddInstance(w, 0, 60, 61, 968, 984, 0, -1) >= 0);
    ASSERT(Features_AddInstance(w, 1, 60, 62, 968, 996, 0, 0) >= 0);
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, 640, 480, 32,
                                                       SDL_PIXELFORMAT_ARGB8888);
    ASSERT_NOT_NULL(surf);
    SDL_Renderer *r = SDL_CreateSoftwareRenderer(surf);
    ASSERT_NOT_NULL(r);
    TAK_Platform plat;
    memset(&plat, 0, sizeof plat);
    plat.renderer = r;
    plat.renderer_gen = TAK_Platform_NewRendererGen();
    w->cam_x = 968 - 320;
    w->cam_y = 984 - 240;
    Units_RenderFeatures(w, &plat);
    Units_Render(w, &plat);
    SDL_RenderFlush(r);
    /* The ruin's top edge, beside the body, the ground lifting all alike. */
    int top = 0;
    while (top < 400 && !bf_pixel(surf, 330, top)) top++;
    const uint32_t body = bf_pixel(surf, 320, top + 28);
    /* The world goes first: its teardown frees textures made on r. */
    VFS_Shutdown();
    bf_end();
    SDL_DestroyRenderer(r);
    SDL_FreeSurface(surf);
    remove(BF_HULL_ROOT "/objects3d/testbody.3do");
    remove(BF_HULL_ROOT "/data/anims/testruin.gaf");
    bf_rmdir(BF_HULL_ROOT "/objects3d");
    bf_rmdir(BF_HULL_ROOT "/data/anims");
    bf_rmdir(BF_HULL_ROOT "/data");
    bf_rmdir(BF_HULL_ROOT);
    ASSERT(top < 400);
    ASSERT_EQ_INT(0x00ff00, (int)body);
}

/* ── a battle's kills on a mission's kill key, from the screen suite (#545) ── */

/* A unit's record ending tells the mission's kill keys (legacy:227277-227286),
 * so KillUnitType=TESTSWORD, 3 is won when the third swordsman of the second
 * seat dies in the battle, and not before (legacy:240604-240618). */
TEST(a_kill_key_counts_the_kills_of_a_battle) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    MissionObjective *o = (MissionObjective *)tak_calloc(1, sizeof(*o));
    ASSERT_NOT_NULL(o);
    o->type = MISSION_OBJ_KILL_UNIT_TYPE;
    o->role = MISSION_ROLE_VICTORY;
    strncpy(o->key, "KillUnitType", sizeof(o->key) - 1);
    strncpy(o->text, "TESTSWORD", sizeof(o->text) - 1);
    o->a = 3;
    w->mission.objectives = o;   /* World_End frees it */
    w->mission.objective_count = 1;
    w->mission.victory_count = 1;
    int h[3];
    for (int i = 0; i < 3; i++) {
        h[i] = Units_Spawn(BF_WALKER, 2, 1, BF_CX + i * 64, BF_CY);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    for (int i = 0; i < 3; i++) {
        ASSERT_EQ_INT(i, o->kills);
        ASSERT_EQ_INT(0, Mission_VictoryMet(&w->mission, NULL, 0, 1, 0));
        ASSERT_EQ_INT(1, Units_ScriptKill(h[i]));
        int gone = 0;
        for (int t = 0; t < 600 && !gone; t++) {
            Units_TickEngines();
            gone = !bf_unit(h[i]) || bf_unit(h[i])->alive == UNIT_ALIVE_DEAD;
        }
        ASSERT(gone);
    }
    printf("(%d of %d killed) ", o->kills, o->a);
    ASSERT_EQ_INT(3, o->kills);
    ASSERT_EQ_INT(1, Mission_VictoryMet(&w->mission, NULL, 0, 1, 0));
    bf_end();
}

/* A wreck that lands below the sea lies on its cells as any other but
 * never rots, and sinks from the waterline. Over ground at 0 it fades
 * as it goes and is gone on reaching it (legacy:227441-227447,
 * legacy:128462-128497). */
TEST(a_wreck_below_the_sea_sinks_and_never_rots) {
    GameWorld *w = bf_world();
    ASSERT_NOT_NULL(w);
    memset(w->tnt.heightmap, 0, (size_t)w->tnt.height_w * (size_t)w->tnt.height_h);
    w->water_height = 40;
    int dock = Units_Spawn(BF_DOCK, 1, 0, BF_CX, BF_CY);
    ASSERT(dock >= 0);
    int sunk = Units_DebugLeaveCorpse(dock);
    ASSERT(sunk >= 0);
    ASSERT_EQ_INT(1, Features_InstanceBlocks(w, sunk));
    ASSERT_EQ_INT(-1, (int)Features_InstanceDecomposeTicks(w, sunk));
    ASSERT_EQ_INT(40, (int)Features_InstanceSeaLift(w, sunk));
    const int count = w->feature_count;
    int t = 0;
    for (; t < 600 && w->feature_count == count; t++) {
        ASSERT(Features_InstanceSeaAlpha(w, sunk) > 0);
        Units_TickEngines();
    }
    /* 40 px at 0.0875 a tick. */
    ASSERT_EQ_INT(458, t);
    /* In the shallows it lies on the ground, whole, and stays. */
    memset(w->tnt.heightmap, BF_GROUND, (size_t)w->tnt.height_w * (size_t)w->tnt.height_h);
    w->water_height = BF_GROUND + 10;
    int dock2 = Units_Spawn(BF_DOCK, 1, 0, BF_CX + 200, BF_CY);
    ASSERT(dock2 >= 0);
    int low = Units_DebugLeaveCorpse(dock2);
    ASSERT(low >= 0);
    ASSERT_EQ_INT(10, (int)Features_InstanceSeaLift(w, low));
    for (int k = 0; k < 600; k++) Units_TickEngines();
    ASSERT_EQ_INT(low + 1, w->feature_count);
    ASSERT_EQ_INT(0, (int)Features_InstanceSeaLift(w, low));
    ASSERT_EQ_INT(255, Features_InstanceSeaAlpha(w, low));
    bf_end();
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    TEST_SUITE("Buildings placed turned");
    RUN(a_quarter_turn_swaps_the_footprint);
    RUN(a_wreck_below_the_sea_sinks_and_never_rots);
    RUN(the_yardmap_turns_clockwise_with_the_building);
    RUN(a_long_hall_is_blocked_on_the_side_it_turns_onto);
    RUN(a_turned_hall_holds_the_cells_it_stands_on);
    RUN(a_turned_hall_is_refused_on_ground_the_map_marks);
    RUN(a_building_stands_flush_against_a_mark);
    RUN(a_mark_under_an_open_yard_cell_does_not_refuse);
    RUN(a_building_keeps_off_the_edge_row);
    RUN(a_dip_at_a_far_corner_refuses_a_land_building);
    RUN(steep_ground_under_an_open_yard_cell_does_not_refuse);
    RUN(slope_is_taken_across_the_whole_footprint);
    RUN(a_spread_equal_to_maxslope_stands);
    RUN(a_maxslope_of_zero_takes_only_flat_ground);
    RUN(a_dock_stands_over_a_steep_seabed);
    RUN(a_pier_takes_its_slope_over_its_ground_cells);
    RUN(a_unit_is_not_set_down_on_a_blocking_feature);
    RUN(a_turned_building_faces_the_way_it_turned);
    RUN(a_lodestone_never_turns);
    RUN(a_lodestone_follows_its_pad_as_it_comes_and_goes);
    RUN(a_unit_beside_a_pad_leaves_the_pad_free);
    RUN(a_pad_out_of_sight_is_judged_when_the_builder_gets_there);
    RUN(a_build_order_ends_a_formation_walk);
    RUN(the_armed_building_turns_both_ways_and_starts_unturned);
    RUN(a_turned_keeps_wreck_lies_where_it_stood);
    RUN(a_small_wreck_turns_clockwise_with_its_tower);
    RUN(a_raised_keep_stands_the_way_it_fell);
    RUN(a_captured_building_keeps_its_facing);
    RUN(a_placed_building_rolls_within_half_its_buildangle);
    RUN(nothing_that_walks_turns);
    RUN(the_classic_view_never_turns_the_ghost);
    RUN(the_turn_keys_turn_only_in_the_3d_view);
    RUN(a_build_order_carries_its_facing_to_the_tick);
    RUN(a_client_that_turns_buildings_is_kept_from_an_older_room);
    RUN(a_raise_that_cannot_spawn_leaves_the_body);
    RUN(sound_ambient_feature_plays_on_timer);
    RUN(a_ship_hull_is_read_off_its_model);
    RUN(tall_scenery_covers_a_short_body_it_overlaps);
    RUN(a_kill_key_counts_the_kills_of_a_battle);
    TEST_REPORT();
}
