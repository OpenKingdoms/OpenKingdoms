/*
 * test_movement.c -- movement tests that need no game data.
 *
 * The harness registers synthetic unit defs (no model, no script, no
 * yardmap) and installs a world with a flat heightmap and an occupancy
 * layer, so the mover, the planner and the occupancy layer can be
 * driven in CI where no game files exist. Behaviour that used to be
 * checkable only against a real map is checked here, next to the state
 * hash streams that guard determinism.
 */

#include "test_framework.h"
#include "tak_world.h"
#include "tak_unit.h"
#include "tak_occupancy.h"
#include "tak_pathing.h"
#include "tak_moveinfo.h"
#include "tak_memory.h"
#include "tak_battle_config.h"
#include "tak_ai.h"
#include "tak_ingame.h"
#include "tak_command_queue.h"
#include "tak_terrain.h"
#include "tak_economy.h"
#include "tak_fog.h"
#include "tak_sim_rand.h"
#include "tak_sim_hash.h"
#include "tak_savegame.h"
#include "tak_features.h"
#include "tak_rules.h"
#include "tak_mission_script.h"

#include <SDL.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>

/* ── the harness ───────────────────────────────────────────────────── */

#define MV_TILES   192      /* 16 px tiles per side, so a 3072 px map */
#define MV_GROUND  64       /* flat height, clear of the water line */

enum { MV_DEF_WALKER = 0, MV_DEF_KNIGHT, MV_DEF_BUILDER, MV_DEF_HUT,
       MV_DEF_HORSE, MV_DEF_HORSE3, MV_DEF_COUNT };
/* A sea world has ships and a shipyard as well. */
enum { MV_DEF_GALLEY = MV_DEF_COUNT, MV_DEF_IRONCLAD, MV_DEF_TREB,
       MV_DEF_SKIFF, MV_DEF_MANOWAR, MV_DEF_YARD, MV_DEF_FLAGSHIP,
       MV_DEF_SEA_COUNT };
#define MV_SEABED  20       /* a sea world's floor, deep under its water */
#define MV_WATER   80

static void mv_fill_def(UnitDef *d, const char *name, const char *mclass,
                        float velocity, int health) {
    memset(d, 0, sizeof(*d));
    strncpy(d->unitname, name, sizeof(d->unitname) - 1);
    strncpy(d->display_name, name, sizeof(d->display_name) - 1);
    strncpy(d->category, "TEST WALKER", sizeof(d->category) - 1);
    strncpy(d->movement_class, mclass, sizeof(d->movement_class) - 1);
    d->max_health = health;
    d->sight_distance = 320;
    d->max_velocity = velocity;
    d->acceleration = velocity / 4.0f;
    d->brake_rate = velocity / 2.0f;
    d->turn_rate = 4000.0f;
    d->max_slope = 30;
    d->bmcode = 1;          /* mobile: no yardmap, no structure imprint */
    d->cap_flags = UNIT_CAP_MOVE | UNIT_CAP_STOP;
    d->footprint_x = 1;
    d->footprint_z = 1;
}

/* A ship from the game's own numbers: speed, turn and the hull of its
 * 3DO in px (bow ahead of the centre, stern behind, half the beam). */
static void mv_fill_ship(UnitDef *d, const char *name, const char *mclass,
                         float velocity, float accel, float brake, float turn,
                         int fore, int aft, int half_beam) {
    mv_fill_def(d, name, mclass, velocity, 900);
    strncpy(d->category, "TEST BOAT", sizeof(d->category) - 1);
    d->acceleration = accel;
    d->brake_rate = brake;
    d->turn_rate = turn;
    d->footprint_x = 0;
    d->footprint_z = 0;
    d->hull_fore_px = (int16_t)fore;
    d->hull_aft_px = (int16_t)aft;
    d->hull_half_beam_px = (int16_t)half_beam;
    d->hull_set = 1;
}

static void mv_water_class(MoveClassDef *c, const char *name, int fp, int min_depth) {
    memset(c, 0, sizeof(*c));
    strncpy(c->name, name, TAK_MOVEINFO_NAME_MAX - 1);
    c->footprint_x = fp;
    c->footprint_z = fp;
    c->min_water_depth = min_depth;
    c->bad_min_water_depth = min_depth + 30;
    /* What the loader takes for a key the class leaves out. */
    c->max_water_depth = 10000;
    c->bad_max_water_depth = 10000;
    c->max_slope = 255;
    c->bad_slope = 127;
    c->max_water_slope = 255;
    c->bad_water_slope = 127;
}

/* Tiles per side of the next world only, MV_TILES unless a test wants
 * more. */
static int g_mv_tiles = MV_TILES;

/* A flat world with an occupancy layer, two move classes and two
 * synthetic defs. A sea world is the same under water deep enough to
 * sail, with the game's water classes and ships besides. Returns NULL
 * if anything could not be built. */
static GameWorld *mv_world_with(int sea) {
    const int tiles = g_mv_tiles;
    g_mv_tiles = MV_TILES;
    Units_DebugSetPathTickWork(0);
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.line_of_sight = 0;
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return NULL;
    GameWorld *w = World_Get();
    if (!w) return NULL;
    w->map_pixels_w = tiles * 16;
    w->map_pixels_h = tiles * 16;
    w->viewport_w = 640;
    w->viewport_h = 480;
    w->water_height = sea ? MV_WATER : 0;
    w->tnt.width_tiles = tiles;
    w->tnt.height_tiles = tiles;
    w->tnt.height_w = tiles + 1;
    w->tnt.height_h = tiles + 1;
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    w->tnt.heightmap = (uint8_t *)tak_malloc(hn);
    if (!w->tnt.heightmap) return NULL;
    memset(w->tnt.heightmap, sea ? MV_SEABED : MV_GROUND, hn);

    /* The footprints of the game's GROUND2 and GROUND3, the classes
     * of the swordsman and the knight the needs-data tests use. The
     * game has no one tile class. A wall of one tile units is thinner
     * than a path cell, so the planner routes straight through it. */
    memset(&w->moveinfo, 0, sizeof(w->moveinfo));
    w->moveinfo.count = 2;
    strncpy(w->moveinfo.classes[0].name, "TESTSMALL", TAK_MOVEINFO_NAME_MAX - 1);
    w->moveinfo.classes[0].footprint_x = 2;
    w->moveinfo.classes[0].footprint_z = 2;
    w->moveinfo.classes[0].max_slope = 30;
    strncpy(w->moveinfo.classes[1].name, "TESTBIG", TAK_MOVEINFO_NAME_MAX - 1);
    w->moveinfo.classes[1].footprint_x = 3;
    w->moveinfo.classes[1].footprint_z = 3;
    w->moveinfo.classes[1].max_slope = 30;
    if (sea) {
        /* WATER3 to WATER5 from data/gamedata/moveinfo.tdf. */
        w->moveinfo.count = 5;
        mv_water_class(&w->moveinfo.classes[2], "TESTWATER3", 3, 14);
        mv_water_class(&w->moveinfo.classes[3], "TESTWATER4", 4, 15);
        mv_water_class(&w->moveinfo.classes[4], "TESTWATER5", 5, 15);
    }

    if (!Occ_Ensure(w)) return NULL;
    TAK_PathCacheReset();
    World_MarkLoaded();

    UnitDef defs[MV_DEF_COUNT];
    mv_fill_def(&defs[MV_DEF_WALKER], "TESTSWORD", "TESTSMALL", 1.4f, 200);
    mv_fill_def(&defs[MV_DEF_KNIGHT], "TESTKNIGH", "TESTBIG", 2.2f, 400);
    /* A walking builder and a two tile thing for it to build. */
    mv_fill_def(&defs[MV_DEF_BUILDER], "TESTBUILD", "TESTSMALL", 1.4f, 300);
    defs[MV_DEF_BUILDER].cap_flags |= UNIT_CAP_BUILDER;
    defs[MV_DEF_BUILDER].worker_time = 20.0f;
    defs[MV_DEF_BUILDER].build_distance = 32;
    /* The horseman's speed and turnrate, from data/units/araknigh.fbi.
     * It travels 1.45 px a tick and turns 0.048 radians, so it needs a
     * 30 px radius to come round. The other defs turn eight times
     * tighter than they travel and never leave the line they walk. */
    mv_fill_def(&defs[MV_DEF_HORSE], "TESTHORSE", "TESTSMALL", 2.9f, 400);
    defs[MV_DEF_HORSE].turn_rate = 1000.0f;
    defs[MV_DEF_HORSE].acceleration = 10.0f;
    defs[MV_DEF_HORSE].brake_rate = 10.0f;
    /* The same horseman in the three tile class the knight really
     * carries, from data/gamedata/moveinfo.tdf: ARAKNIGH is
     * GROUND3 and GROUND3 is three tiles square. */
    mv_fill_def(&defs[MV_DEF_HORSE3], "TESTHOR3", "TESTBIG", 2.9f, 400);
    defs[MV_DEF_HORSE3].turn_rate = 1000.0f;
    defs[MV_DEF_HORSE3].acceleration = 10.0f;
    defs[MV_DEF_HORSE3].brake_rate = 10.0f;
    mv_fill_def(&defs[MV_DEF_HUT], "TESTHUT", "", 0.0f, 500);
    defs[MV_DEF_HUT].cap_flags = 0;
    defs[MV_DEF_HUT].footprint_x = 2;
    defs[MV_DEF_HUT].footprint_z = 2;
    defs[MV_DEF_HUT].build_cost = 100;
    defs[MV_DEF_HUT].buildtime = 100.0f;
    if (!sea) {
        if (Units_DebugSetDefs(defs, MV_DEF_COUNT) != MV_DEF_COUNT) return NULL;
        return w;
    }
    /* The ships' FBI numbers and the hulls their 3DOs measure: the War
     * Galley, the Iron Clad, the Trebuchet Ship, the Skiff and the Man
     * of War (docs/notes/pathing.md, Ship hulls). */
    UnitDef sea_defs[MV_DEF_SEA_COUNT];
    memcpy(sea_defs, defs, sizeof(defs));
    mv_fill_ship(&sea_defs[MV_DEF_GALLEY], "TESTGALLEY", "TESTWATER4",
                 2.9f, 0.31f, 0.062f, 186.0f, 75, 75, 25);
    mv_fill_ship(&sea_defs[MV_DEF_IRONCLAD], "TESTIRON", "TESTWATER3",
                 2.9f, 0.33f, 0.05f, 216.0f, 73, 73, 15);
    mv_fill_ship(&sea_defs[MV_DEF_TREB], "TESTTREB", "TESTWATER5",
                 1.8f, 0.18f, 0.036f, 108.0f, 70, 75, 79);
    mv_fill_ship(&sea_defs[MV_DEF_SKIFF], "TESTSKIFF", "TESTWATER3",
                 4.0f, 0.4f, 0.08f, 240.0f, 51, 62, 41);
    /* The Repair Skiff's mending aura (unitscb/verscout.fbi). */
    sea_defs[MV_DEF_SKIFF].auras[UNIT_AURA_JOY].adjustment = 45.0f;
    sea_defs[MV_DEF_SKIFF].auras[UNIT_AURA_JOY].radius = 150;
    sea_defs[MV_DEF_SKIFF].auras[UNIT_AURA_JOY].edge = 1.0f;
    mv_fill_ship(&sea_defs[MV_DEF_MANOWAR], "TESTMOW", "TESTWATER4",
                 3.1f, 0.31f, 0.062f, 186.0f, 100, 76, 34);
    /* A shipyard that builds in the middle of its own footprint, as one
     * with no script does, and blocks all of it. */
    mv_fill_def(&sea_defs[MV_DEF_YARD], "TESTYARD", "", 0.0f, 2000);
    sea_defs[MV_DEF_YARD].bmcode = 0;
    sea_defs[MV_DEF_YARD].cap_flags = UNIT_CAP_BUILDER;
    sea_defs[MV_DEF_YARD].worker_time = 400.0f;
    sea_defs[MV_DEF_YARD].footprint_x = 6;
    sea_defs[MV_DEF_YARD].footprint_z = 6;
    sea_defs[MV_DEF_YARD].min_water_depth = 0;
    sea_defs[MV_DEF_YARD].max_water_depth = 255;
    /* The Flagship, a builder with no turninplacerate (verflag.fbi). */
    mv_fill_ship(&sea_defs[MV_DEF_FLAGSHIP], "TESTFLAG", "TESTWATER4",
                 3.3f, 0.33f, 0.066f, 198.0f, 71, 79, 31);
    sea_defs[MV_DEF_FLAGSHIP].cap_flags |= UNIT_CAP_BUILDER;
    sea_defs[MV_DEF_FLAGSHIP].worker_time = 10.0f;
    sea_defs[MV_DEF_FLAGSHIP].build_distance = 300;
    for (int i = MV_DEF_GALLEY; i <= MV_DEF_MANOWAR; i++) {
        sea_defs[i].build_cost = 100;
        sea_defs[i].buildtime = 100.0f;
    }
    if (Units_DebugSetDefs(sea_defs, MV_DEF_SEA_COUNT) != MV_DEF_SEA_COUNT)
        return NULL;
    if (Units_DebugSetYardmap(MV_DEF_YARD, "oooooooooooooooooooooooooooooooooooo") != 0)
        return NULL;
    Economy_AdjustCaps(&w->economy, 1, 1000000, 0.0f);
    Economy_Earn(&w->economy, 1, 1000000);
    return w;
}

static GameWorld *mv_world(void) { return mv_world_with(0); }
static GameWorld *mv_sea(void) { return mv_world_with(1); }

static void mv_end(void) {
    Units_ClearInstances();
    World_End(NULL);
    TAK_PathCacheReset();
}

static void mv_run(int ticks) {
    for (int i = 0; i < ticks; i++) Units_TickEngines();
}

static int64_t mv_dist2(const Unit *u, int32_t x, int32_t y) {
    int64_t dx = (int64_t)u->world_x - x;
    int64_t dy = (int64_t)u->world_y - y;
    return dx * dx + dy * dy;
}

static const Unit *mv_unit(int handle) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    return (handle >= 0 && handle < count) ? &units[handle] : NULL;
}

/* ── what the harness is for ───────────────────────────────────────── */

/* One walker over open ground. This is the harness itself under test:
 * a unit with no model and no script still spawns, plans and walks. */
TEST(a_walker_crosses_open_ground) {
    ASSERT_NOT_NULL(mv_world());
    int h = Units_Spawn(MV_DEF_WALKER, 1, 0, 800, 800);
    ASSERT(h >= 0);
    Units_CommandMoveUnit(h, 1600, 800);
    int arrived = 0;
    for (int i = 0; i < 3600 && !arrived; i++) {
        Units_TickEngines();
        if (mv_dist2(mv_unit(h), 1600, 800) <= 96 * 96) arrived = 1;
    }
    ASSERT(arrived);
    mv_end();
}

static int mv_walk_threads(const Unit *u) {
    int n = 0;
    for (int s = 0; s < COB_THREADS_PER_UNIT; s++)
        n += Cob_ThreadRunsScript(u->cob, s, "walk");
    return n;
}

/* A script whose watcher calls its own walk is left to it, so one walk
 * runs and the cycle never plays twice. */
TEST(a_script_that_walks_itself_runs_the_only_walk) {
    ASSERT_NOT_NULL(mv_world());
    /* An operand that looks like a start of walk is not one. */
    static const uint32_t trap[] = {
        0x10065000u,                                   /* walk: return */
        0x10063000u, 0x10061000u, 0u, 0x10065000u,     /* Create: host args */
    };
    static const char *const trap_names[] = { "walk", "Create" };
    static const uint32_t trap_offsets[] = { 0, 1 };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(MV_DEF_WALKER, trap, 5, trap_names,
                                             trap_offsets, 2));
    ASSERT_EQ_INT(0, Units_GetDef(MV_DEF_WALKER)->script_walks);
    static const uint32_t code[] = {
        0x10021001u, 100u, 0x10013000u, 0x10065000u,   /* walk: sleep, return */
        0x10061000u, 2u, 0u, 0x10065000u,              /* Create: start Watch */
        0x10062000u, 0u, 0u, 0x10064000u, 8u,          /* Watch: call walk, loop */
    };
    static const char *const names[] = { "walk", "Create", "Watch" };
    static const uint32_t offsets[] = { 0, 4, 8 };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(MV_DEF_WALKER, code, 13, names, offsets, 3));
    ASSERT_EQ_INT(1, Units_GetDef(MV_DEF_WALKER)->script_walks);
    int h = Units_Spawn(MV_DEF_WALKER, 1, 0, 800, 800);
    ASSERT(h >= 0);
    Units_CommandMoveUnit(h, 1600, 800);
    int moving = 0, worst = 0;
    for (int t = 0; t < 300; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->anim_state != UNIT_ANIM_MOVING) continue;
        moving++;
        ASSERT_EQ_INT(-1, (int)u->walk_thread_slot);
        if (mv_walk_threads(u) > worst) worst = mv_walk_threads(u);
    }
    ASSERT(moving > 100);
    ASSERT_EQ_INT(1, worst);
    mv_end();
}

/* Ported from the needs-data suite: a wall of passive friends lies
 * across the straight line and the mover has to go round it. */
TEST(unit_walks_around_a_wall_of_friendly_units) {
    ASSERT_NOT_NULL(mv_world());
    #define MV_WALL_N 13
    int32_t rx = 1600, ry = 1600;
    int wall[MV_WALL_N];
    for (int i = 0; i < MV_WALL_N; i++) {
        wall[i] = Units_Spawn(MV_DEF_WALKER, 1, 0, rx,
                              ry + (i - MV_WALL_N / 2) * 32);
        ASSERT(wall[i] >= 0);
        Units_DebugSetAggro(wall[i], UNIT_AGGRO_PASSIVE);
    }
    int h = Units_Spawn(MV_DEF_KNIGHT, 1, 0, rx - 350, ry);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    int32_t gx = rx + 350, gy = ry;
    Units_CommandMoveUnit(h, gx, gy);
    int arrived = 0, ticks = 0;
    for (int i = 0; i < 3600 && !arrived; i++) {
        Units_TickEngines();
        ticks = i + 1;
        if (mv_dist2(mv_unit(h), gx, gy) <= 96 * 96) arrived = 1;
    }
    printf("(%d ticks) ", ticks);
    ASSERT(arrived);
    /* Nobody was shoved through the wall. */
    for (int i = 0; i < MV_WALL_N; i++) {
        int32_t wy = ry + (i - MV_WALL_N / 2) * 32;
        ASSERT(mv_dist2(mv_unit(wall[i]), rx, wy) <= 16 * 16);
    }
    #undef MV_WALL_N
    mv_end();
}

/* Ported: twenty walkers ordered onto one point end up beside each
 * other, never on one tile, and still gather. */
TEST(units_do_not_stack_on_one_another) {
    ASSERT_NOT_NULL(mv_world());
    #define MV_STACK_N 20
    int h[MV_STACK_N];
    int32_t rx = 1600, ry = 1600;
    for (int i = 0; i < MV_STACK_N; i++) {
        h[i] = Units_Spawn(MV_DEF_WALKER, 1, 0,
                           rx - 480 + (i % 5) * 64, ry - 160 + (i / 5) * 64);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    for (int i = 0; i < MV_STACK_N; i++) Units_CommandMoveUnit(h[i], rx, ry);
    mv_run(4200);
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    int shared = 0;
    int64_t worst = 0;
    for (int i = 0; i < MV_STACK_N; i++) {
        ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)units[h[i]].alive);
        int64_t d2 = mv_dist2(&units[h[i]], rx, ry);
        if (d2 > worst) worst = d2;
        /* Compare the stamped footprint, not the tile the centre falls
         * in. A footprint is stamped from its centre minus half its
         * size, so two units can share a centre tile while standing on
         * ground of their own. What must never happen is two units
         * stamped from the same occupancy tile. */
        for (int j = i + 1; j < MV_STACK_N; j++) {
            if (units[h[i]].occ_tx == units[h[j]].occ_tx &&
                units[h[i]].occ_ty == units[h[j]].occ_ty) {
                shared++;
            }
        }
    }
    ASSERT_EQ_INT(0, shared);
    ASSERT(worst <= (int64_t)512 * 512);
    #undef MV_STACK_N
    mv_end();
}

/* ── Issue #60: units give way to each other ────────────────────
 *
 * Head on at the same speed on open ground. Neither step may ever be
 * refused by the other unit, which is the difference between giving
 * way and barging, and the swap still has to finish.
 */
TEST(two_units_walking_into_each_other_give_way) {
    ASSERT_NOT_NULL(mv_world());
    int32_t ax = 1200, ay = 1600, bx = 2000, by = 1600;
    int a = Units_Spawn(MV_DEF_WALKER, 1, 0, ax, ay);
    int b = Units_Spawn(MV_DEF_WALKER, 1, 0, bx, by);
    ASSERT(a >= 0 && b >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(b, UNIT_AGGRO_PASSIVE);
    Units_CommandMoveUnit(a, bx, by);
    Units_CommandMoveUnit(b, ax, ay);
    int arrived = 0, ticks = 0, worst_blocked = 0;
    for (int t = 0; t < 1800 && !arrived; t++) {
        Units_TickEngines();
        ticks = t + 1;
        const Unit *ua = mv_unit(a), *ub = mv_unit(b);
        if ((int)ua->blocked_ticks > worst_blocked)
            worst_blocked = (int)ua->blocked_ticks;
        if ((int)ub->blocked_ticks > worst_blocked)
            worst_blocked = (int)ub->blocked_ticks;
        if (mv_dist2(ua, bx, by) <= 48 * 48 &&
            mv_dist2(ub, ax, ay) <= 48 * 48) arrived = 1;
    }
    printf("(%d ticks, worst block count %d) ", ticks, worst_blocked);
    ASSERT(arrived);
    ASSERT(worst_blocked <= 2);
    mv_end();
}

/* Two files of six walking through each other, the crowd shape the
 * perf probe uses. Each unit gives way to several at once and all
 * twelve still reach where they were sent.
 */
TEST(two_files_of_units_walk_through_each_other) {
    ASSERT_NOT_NULL(mv_world());
    #define MV_FILE_N 6
    int32_t left = 1400, right = 2000, top = 1400;
    int h[2 * MV_FILE_N];
    for (int i = 0; i < MV_FILE_N; i++) {
        h[i] = Units_Spawn(MV_DEF_WALKER, 1, 0, left, top + i * 64);
        h[MV_FILE_N + i] = Units_Spawn(MV_DEF_WALKER, 1, 0,
                                       right, top + i * 64);
        ASSERT(h[i] >= 0 && h[MV_FILE_N + i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
        Units_DebugSetAggro(h[MV_FILE_N + i], UNIT_AGGRO_PASSIVE);
    }
    for (int i = 0; i < MV_FILE_N; i++) {
        Units_CommandMoveUnit(h[i], right, top + i * 64);
        Units_CommandMoveUnit(h[MV_FILE_N + i], left, top + i * 64);
    }
    int ticks = 0, done = 0, worst = 0;
    for (int t = 0; t < 3600 && !done; t++) {
        Units_TickEngines();
        ticks = t + 1;
        int in = 0;
        for (int i = 0; i < MV_FILE_N; i++) {
            if (mv_dist2(mv_unit(h[i]), right, top + i * 64) <= 96 * 96) in++;
            if (mv_dist2(mv_unit(h[MV_FILE_N + i]), left,
                         top + i * 64) <= 96 * 96) in++;
        }
        for (int i = 0; i < 2 * MV_FILE_N; i++) {
            int b = (int)mv_unit(h[i])->blocked_ticks;
            if (b > worst) worst = b;
        }
        if (in == 2 * MV_FILE_N) done = 1;
    }
    printf("(%d ticks, worst block count %d) ", ticks, worst);
    ASSERT(done);
    /* Nobody spent half a second pressed against anybody. */
    ASSERT(worst <= 30);
    #undef MV_FILE_N
    mv_end();
}

/* A line abreast holds its lane. The give way steer answers a pass
 * that is still ahead, so units walking along together, whose
 * closest approach is now and whose gap nothing can widen, are left
 * alone. They start 32 px apart, inside the gap the steer wants, so
 * a steer that fired on proximity rather than on closing would show
 * here. A guard, not evidence: it passes before the change too,
 * where there is no steer at all.
 */
TEST(a_line_abreast_holds_its_lane) {
    ASSERT_NOT_NULL(mv_world());
    #define MV_LANE_N 6
    int32_t x0 = 1200, x1 = 2400, y0 = 1400;
    int h[MV_LANE_N];
    for (int i = 0; i < MV_LANE_N; i++) {
        h[i] = Units_Spawn(MV_DEF_WALKER, 1, 0, x0, y0 + i * 32);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
        Units_CommandMoveUnit(h[i], x1, y0 + i * 32);
    }
    int ticks = 0, done = 0, drift = 0;
    for (int t = 0; t < 2400 && !done; t++) {
        Units_TickEngines();
        ticks = t + 1;
        int in = 0;
        for (int i = 0; i < MV_LANE_N; i++) {
            const Unit *u = mv_unit(h[i]);
            int d = (int)(u->world_y - (y0 + i * 32));
            if (d < 0) d = -d;
            if (d > drift) drift = d;
            if (mv_dist2(u, x1, y0 + i * 32) <= 48 * 48) in++;
        }
        if (in == MV_LANE_N) done = 1;
    }
    printf("(%d ticks, worst drift %d px) ", ticks, drift);
    ASSERT(done);
    /* Under a tile of wander over 1200 px of ground. */
    ASSERT(drift <= 16);
    #undef MV_LANE_N
    mv_end();
}

/* ── Issue #60: covering ground is not making progress ─────────────
 *
 * A pocket that opens west, walled north, south and east, with the
 * goal far to the east behind a wall too long to see round. It is a
 * long pocket, so a unit with nothing better to do covers ground in
 * it. The only
 * route out runs west, out of the mouth and the long way about, so
 * the way the unit must walk and the way it wants to face point in
 * opposite directions. Friends shuffle in the mouth, one on each of
 * its three walkable rows, so it is held across its width: they
 * never stand still long enough to become planning obstacles, so the
 * search keeps routing through them and the mover keeps refusing the
 * step, and the unit paces the length of the pocket for ever.
 *
 * It covers thousands of pixels of ground and closes none of it on
 * the goal. That is the case the stall ladder is for, and while the
 * ladder measured displacement from a reference point that moved
 * with the unit, each length of the pocket reset it and the last
 * rung was never reached. Measured on the unfixed mover: after 3000
 * ticks the order was still live, the unit had paced 2023 px, was no
 * closer to the goal than the 345 px it started at, and the ladder had
 * reset three times and never climbed past its first rung of four. The
 * ground joins the pocket to the goal, so the last rung keeps the order.
 */
#define MV_POCKET_TICKS 3000

TEST(a_unit_that_covers_ground_without_closing_on_its_goal_climbs_the_ladder) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    /* The pocket: four tiles of it, so the unit stands legally inside
     * and the walls really hold it. */
    for (int tx = 70; tx <= 110; tx++) {
        w->tnt.heightmap[(size_t)99 * w->tnt.height_w + tx] = 255;
        w->tnt.heightmap[(size_t)104 * w->tnt.height_w + tx] = 255;
    }
    for (int ty = 60; ty <= 140; ty++) {
        w->tnt.heightmap[(size_t)ty * w->tnt.height_w + 110] = 255;
    }
    TAK_PathCacheReset();
    int32_t cy = 102 * 16, gx = 130 * 16 + 8, gy = cy;
    int h = Units_Spawn(MV_DEF_WALKER, 1, 0, 108 * 16, cy);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    /* The mouth is three tiles of walkable ground across, rows 100
     * to 102, and a friend stands in each. */
    int b[3];
    for (int i = 0; i < 3; i++) {
        b[i] = Units_Spawn(MV_DEF_WALKER, 1, 0, 72 * 16,
                           (100 + i) * 16 + 8);
        ASSERT(b[i] >= 0);
        Units_DebugSetAggro(b[i], UNIT_AGGRO_PASSIVE);
    }
    Units_CommandMoveUnit(h, gx, gy);

    int32_t lx = mv_unit(h)->world_x, ly = mv_unit(h)->world_y;
    int64_t best2 = mv_dist2(mv_unit(h), gx, gy);
    long travelled = 0;
    int ended = -1, max_esc = 0, resets = 0, last_esc = 0;
    for (int t = 0; t < MV_POCKET_TICKS && ended < 0; t++) {
        /* The friend keeps its feet moving in the mouth. Two points
         * a tile apart, re-ordered often enough that it never parks. */
        if ((t % 90) == 0) {
            int32_t bx = ((t / 90) & 1) ? 71 * 16 : 73 * 16;
            for (int i = 0; i < 3; i++)
                Units_CommandMoveUnit(b[i], bx, (100 + i) * 16 + 8);
        }
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        int e = (int)u->stall_esc;
        if (e > max_esc) max_esc = e;
        if (e < last_esc) resets++;
        last_esc = e;
        int32_t dx = u->world_x - lx, dy = u->world_y - ly;
        travelled += (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
        lx = u->world_x; ly = u->world_y;
        int64_t d2 = mv_dist2(u, gx, gy);
        if (d2 < best2) best2 = d2;
        if (u->cmd_kind == UNIT_CMD_NONE) ended = t + 1;
    }
    int best = 0;
    while ((int64_t)(best + 1) * (best + 1) <= best2) best++;
    printf("(ended at %d, travelled %ld px, closest %d px, max rung %d, "
           "%d resets) ", ended, travelled, best, max_esc, resets);
    /* It really was pacing, not standing still: the stationary case
     * was already served and proves nothing here. */
    ASSERT(travelled > 1000);
    /* And none of that pacing was progress. The goal is 345 px away
     * through a wall and it never got near it. */
    ASSERT(best > 300);
    /* So the ladder climbed all four rungs and on to the kept one, 5.
     * The resets it took on the way are the mover really getting
     * further along its route than it ever had, which is progress and
     * is meant to start the ladder over. There can only ever be a
     * bounded number of those, because the best way left to walk only
     * ever falls. The order is kept, not ended: that is the check the
     * last rung's change fails before it. */
    ASSERT_EQ_INT(5, max_esc);
    ASSERT(resets <= 4);
    ASSERT(ended < 0);
    mv_end();
}

/* Issue #191. A builder boxed in by ground it cannot climb, ordered to
 * build outside the box. The mover's give up ends the build order, the
 * builder stands free again, and the computer player whose builder it
 * is hears which site failed. A human's builder gives up the same way
 * and nobody keeps a record. */
TEST(a_builder_that_cannot_reach_its_site_gives_the_build_up) {
    for (int seat_is_ai = 1; seat_is_ai >= 0; seat_is_ai--) {
        GameWorld *w = mv_world();
        ASSERT_NOT_NULL(w);
        if (seat_is_ai) w->cfg.players[0].kind = TAK_SLOT_AI;
        for (int tx = 96; tx <= 112; tx++) {
            w->tnt.heightmap[(size_t)96 * w->tnt.height_w + tx] = 255;
            w->tnt.heightmap[(size_t)108 * w->tnt.height_w + tx] = 255;
        }
        for (int ty = 96; ty <= 108; ty++) {
            w->tnt.heightmap[(size_t)ty * w->tnt.height_w + 96] = 255;
            w->tnt.heightmap[(size_t)ty * w->tnt.height_w + 112] = 255;
        }
        TAK_PathCacheReset();
        int b = Units_Spawn(MV_DEF_BUILDER, 1, 0, 104 * 16, 102 * 16);
        ASSERT(b >= 0);
        Units_DebugSetAggro(b, UNIT_AGGRO_PASSIVE);
        int32_t sx = 130 * 16, sy = 102 * 16;
        int frame = Units_BeginBuildingForUnit(b, MV_DEF_HUT, sx, sy);
        ASSERT(frame >= 0);
        ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)mv_unit(b)->cmd_kind);
        ASSERT_EQ_INT(0, TAK_AI_DebugFailedSites(1));

        int ended = -1;
        for (int t = 0; t < MV_POCKET_TICKS && ended < 0; t++) {
            Units_TickEngines();
            if (mv_unit(b)->cmd_kind == UNIT_CMD_NONE) ended = t + 1;
        }
        const Unit *u = mv_unit(b);
        printf("(%s seat: ended at %d, builder at %d,%d, cmd %d) ",
               seat_is_ai ? "ai" : "human", ended, u->world_x, u->world_y,
               (int)u->cmd_kind);
        ASSERT(ended > 0);
        ASSERT_EQ_INT(-1, (int)u->build_target);
        /* Still in its box: it never found a way through. */
        ASSERT(u->world_x > 96 * 16 && u->world_x < 112 * 16);
        ASSERT_EQ_INT(seat_is_ai ? 1 : 0, TAK_AI_DebugFailedSites(1));
        /* The frame nobody reached goes with the order rather than
         * standing there to decay, and no unit is counted lost. */
        for (int t = 0; t < 900; t++) Units_TickEngines();
        ASSERT(mv_unit(frame)->alive != UNIT_ALIVE_ACTIVE);
        ASSERT_EQ_INT(0, (int)w->stats[1].losses);
        mv_end();
    }
}

/* Issue #99: what a near blocked unit costs in turning. The mover aims
 * 16 px along its route while a block flag is set and 80 px otherwise,
 * which is the original's own pair (legacy:183439-183443). A guard and
 * not evidence, since it passed before the fix on this branch too. */
#define MV_CORRIDOR_LEN 1400

/* Turning over a leg: every tick's heading change, wrapped and summed
 * without its sign, plus how often that change swapped direction. */
static float mv_leg_turning(int h, int32_t gx, int32_t gy, int max_ticks,
                            int *out_ticks, int *out_blocked,
                            int *out_reversals) {
    float prev = mv_unit(h)->heading, total = 0.0f;
    int blocked = 0, sign = 0, reversals = 0, t = 0;
    for (; t < max_ticks; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        float d = u->heading - prev;
        while (d >  3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        total += (d < 0.0f ? -d : d);
        prev = u->heading;
        /* A tick that barely moved the heading is neither direction. */
        int sg = (d > 0.002f) ? 1 : (d < -0.002f ? -1 : 0);
        if (sg != 0) {
            if (sign != 0 && sg != sign) reversals++;
            sign = sg;
        }
        if (u->route_flags & (UNIT_ROUTE_BLOCKED | UNIT_ROUTE_BLOCKED_HARD |
                              UNIT_ROUTE_NEAR_BLOCK)) blocked++;
        int64_t dx = (int64_t)u->world_x - gx, dy = (int64_t)u->world_y - gy;
        if (dx * dx + dy * dy <= 48 * 48) { t++; break; }
    }
    if (out_ticks) *out_ticks = t;
    if (out_blocked) *out_blocked = blocked;
    if (out_reversals) *out_reversals = reversals;
    return total;
}

TEST(a_near_blocked_unit_holds_its_line) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    /* Corners 101 to 104 are the only flat ones, so tiles 101 to 103
     * carry the unit and everything either side of them is a cliff.
     * Three tiles of corridor for a two tile unit is one cell of
     * slack, and the 16 px neighbour probe finds the south wall from
     * anywhere in it. */
    for (int tx = 40; tx <= 180; tx++) {
        for (int ty = 94; ty <= 100; ty++)
            w->tnt.heightmap[(size_t)ty * w->tnt.height_w + tx] = 255;
        for (int ty = 105; ty <= 111; ty++)
            w->tnt.heightmap[(size_t)ty * w->tnt.height_w + tx] = 255;
    }
    TAK_PathCacheReset();
    int32_t sx = 60 * 16, sy = 1648;
    int h = Units_Spawn(MV_DEF_HORSE, 1, 0, sx, sy);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    /* It starts facing south, across the corridor, and is sent along
     * it, so half a pi of the budget is the turn onto the route. */
    ASSERT(mv_unit(h)->heading > 3.0f);
    int32_t gx = sx + MV_CORRIDOR_LEN, gy = sy;
    Units_CommandMoveUnit(h, gx, gy);
    int ticks = 0, blocked = 0, reversals = 0;
    float turned = mv_leg_turning(h, gx, gy, 2400, &ticks, &blocked,
                                  &reversals);
    const Unit *u = mv_unit(h);
    printf("(%.2fpi turned, %d reversals, %d ticks, %d blocked, at %d,%d) ",
           (double)(turned / 3.14159265f), reversals, ticks, blocked,
           u->world_x, u->world_y);
    /* It walked the corridor, and it was near blocked for nearly every
     * tick of it: a leg that sailed through open ground proves nothing
     * about the 16 px aim point. */
    int64_t dx = (int64_t)u->world_x - gx, dy = (int64_t)u->world_y - gy;
    ASSERT(dx * dx + dy * dy <= 48 * 48);
    ASSERT(blocked * 10 > ticks * 9);
    /* One settling swing, not a hunt. Today it is one reversal and
     * 0.86 pi, and both are flat against corridor length. */
    ASSERT(reversals <= 4);
    ASSERT(turned < 1.1f * 3.14159265f);
    mv_end();
}
/* Issue #229. A frame is held by a builder that is closing on it. One
 * that has stopped getting nearer is not coming, so the order ends
 * well before the mover's own give up, the frame comes off the ground
 * and the site is free for somebody else. */
TEST(a_frame_whose_builder_is_not_closing_frees_the_site) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    for (int tx = 96; tx <= 112; tx++) {
        w->tnt.heightmap[(size_t)96 * w->tnt.height_w + tx] = 255;
        w->tnt.heightmap[(size_t)108 * w->tnt.height_w + tx] = 255;
    }
    for (int ty = 96; ty <= 108; ty++) {
        w->tnt.heightmap[(size_t)ty * w->tnt.height_w + 96] = 255;
        w->tnt.heightmap[(size_t)ty * w->tnt.height_w + 112] = 255;
    }
    TAK_PathCacheReset();
    int b = Units_Spawn(MV_DEF_BUILDER, 1, 0, 104 * 16, 102 * 16);
    ASSERT(b >= 0);
    Units_DebugSetAggro(b, UNIT_AGGRO_PASSIVE);
    int32_t sx = 130 * 16, sy = 102 * 16;
    int frame = Units_BeginBuildingForUnit(b, MV_DEF_HUT, sx, sy);
    ASSERT(frame >= 0);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)mv_unit(b)->cmd_kind);
    ASSERT_EQ_INT(0, Units_IsBuildSiteFree(MV_DEF_HUT, sx, sy));

    /* The mover climbs four rungs of 240 ticks before it gives the
     * order up, and that is what the owner sees as ages. The frame
     * has to go well inside it. */
    int gone = 0;
    for (int t = 0; t < 900 && !gone; t++) {
        Units_TickEngines();
        if (mv_unit(frame)->alive != UNIT_ALIVE_ACTIVE) gone = t + 1;
    }
    printf("(frame gone at %d, builder cmd %d) ",
           gone, (int)mv_unit(b)->cmd_kind);
    ASSERT(gone > 0);
    ASSERT(gone < 900);
    /* The builder is free, the pad is clear again and nothing is
     * counted lost: no work was ever done on the frame. */
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)mv_unit(b)->cmd_kind);
    ASSERT_EQ_INT(-1, (int)mv_unit(b)->build_target);
    ASSERT_EQ_INT(1, Units_IsBuildSiteFree(MV_DEF_HUT, sx, sy));
    ASSERT_EQ_INT(0, (int)w->stats[1].losses);
    mv_end();
}

/* Issue #229. The other side of the same rule: a long walk to a site
 * the builder really can reach must not cost it the frame. The walk
 * here runs many times the ten second grace before the builder is in
 * range, and the site has to still be there when it arrives. */
TEST(a_builder_walking_a_long_way_keeps_its_frame) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    int b = Units_Spawn(MV_DEF_BUILDER, 1, 0, 400, 400);
    ASSERT(b >= 0);
    Units_DebugSetAggro(b, UNIT_AGGRO_PASSIVE);
    int32_t sx = 2600, sy = 2600;
    int frame = Units_BeginBuildingForUnit(b, MV_DEF_HUT, sx, sy);
    ASSERT(frame >= 0);

    int arrived = 0, lost = 0;
    for (int t = 0; t < 6000 && !arrived && !lost; t++) {
        Units_TickEngines();
        if (mv_unit(frame)->alive != UNIT_ALIVE_ACTIVE) lost = t + 1;
        else if (mv_dist2(mv_unit(b), sx, sy) <= 96 * 96) arrived = t + 1;
    }
    printf("(arrived at %d, lost at %d, builder at %d,%d) ",
           arrived, lost, mv_unit(b)->world_x, mv_unit(b)->world_y);
    ASSERT_EQ_INT(0, lost);
    ASSERT(arrived > 600);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)mv_unit(frame)->alive);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)mv_unit(b)->cmd_kind);
    mv_end();
}

/* ── state hash streams ────────────────────────────────────────────── */

#define MV_HASH_TICKS  1800
#define MV_HASH_N      (MV_HASH_TICKS / 60)
/* How often the cold run drops the planner's caches. Small enough that
 * this scenario really does drop them, and the test checks that. */
#define MV_COLD_EVERY  17

/* Twelve units of two classes crossing the same ground: movement,
 * crowding and a replan or two. Sampled every 60 ticks. */
static int mv_hash_run(uint32_t *out, int reset_every, int *out_plans) {
    if (!mv_world()) return 0;
    TAK_PathDebugCounters before, after;
    TAK_PathDebugGetCounters(&before);
    TAK_PathDebugResetEvery(reset_every);
    int32_t rx = 1600, ry = 1600;
    for (int i = 0; i < 12; i++) {
        int h = Units_Spawn(i & 1 ? MV_DEF_KNIGHT : MV_DEF_WALKER, 1, 0,
                            rx - 400 + (i % 4) * 48, ry - 200 + (i / 4) * 48);
        if (h < 0) return 0;
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
        Units_CommandMoveUnit(h, rx + 400, ry + 200);
    }
    for (int s = 0; s < MV_HASH_N; s++) {
        /* Halfway through, send everyone back the way they came. A
         * second order is a second search per unit, so the cold run
         * really does plan against dropped caches. */
        if (s == MV_HASH_N / 2) {
            int count = 0;
            Units_GetActive(&count);
            for (int h = 0; h < count; h++) {
                Units_CommandMoveUnit(h, rx - 400, ry - 200);
            }
        }
        mv_run(60);
        out[s] = Units_DebugStateHash() ^ (uint32_t)TAK_AI_DebugStateHash();
    }
    TAK_PathDebugResetEvery(0);
    TAK_PathDebugGetCounters(&after);
    if (out_plans) *out_plans = (int)(after.plans - before.plans);
    mv_end();
    return 1;
}

/* Issue #60. Thirty two walkers sent to one point read their routes
 * off one flow field, so the whole group sets out on the tick it is
 * ordered instead of sixteen searches a tick, and every one of them
 * gets there. Seven sent together are not a group and each searches. */
/* A search that cannot reach its goal opens its whole budget of cells.
 * One tick starts searches only until it has opened three budgets, and
 * the units left over search on the ticks after. */
static int mv_waiting(const int *h, int n) {
    int waiting = 0;
    for (int i = 0; i < n; i++) waiting += mv_unit(h[i])->path_pending != 0;
    return waiting;
}

TEST(a_tick_opens_a_bounded_number_of_cells_on_route_searches) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    /* A closed box of cliff round the goals. */
    for (int t = 138; t <= 162; t++) {
        w->tnt.heightmap[(size_t)138 * w->tnt.height_w + t] = 255;
        w->tnt.heightmap[(size_t)162 * w->tnt.height_w + t] = 255;
        w->tnt.heightmap[(size_t)t * w->tnt.height_w + 138] = 255;
        w->tnt.heightmap[(size_t)t * w->tnt.height_w + 162] = 255;
    }
    TAK_PathCacheReset();
    int h[12];
    for (int i = 0; i < 12; i++) {
        h[i] = Units_Spawn(MV_DEF_WALKER, 1, 0, 300 + (i % 4) * 48,
                           300 + (i / 4) * 48);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    /* A point each, so no two make a group that shares one field. */
    for (int i = 0; i < 12; i++)
        Units_CommandMoveUnit(h[i], 150 * 16 + (i % 4) * 32, 150 * 16 + (i / 4) * 32);
    TAK_PathDebugCounters c0, c1;
    TAK_PathDebugGetCounters(&c0);
    Units_TickEngines();
    TAK_PathDebugGetCounters(&c1);
    int waiting = mv_waiting(h, 12);
    printf("(first tick opened %llu cells, %d waiting) ",
           (unsigned long long)(c1.work - c0.work), waiting);
    ASSERT(c1.work - c0.work <= 4 * 8192 + 1);
    ASSERT(waiting > 0);
    for (int t = 0; t < 8 && waiting > 0; t++) {
        Units_TickEngines();
        waiting = mv_waiting(h, 12);
    }
    ASSERT_EQ_INT(0, waiting);
    mv_end();
}

TEST(a_group_sent_to_one_place_sets_out_together) {
    ASSERT_NOT_NULL(mv_world());
    int h[32];
    for (int i = 0; i < 32; i++) {
        h[i] = Units_Spawn(MV_DEF_WALKER, 1, 0, 600 + (i % 8) * 40,
                           600 + (i / 8) * 40);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    int32_t gx = 2300, gy = 2200;
    uint32_t builds0 = TAK_PathDebugFlowBuilds();
    for (int i = 0; i < 32; i++) Units_CommandMoveUnit(h[i], gx, gy);
    mv_run(1);
    int routed = 0;
    for (int i = 0; i < 32; i++) routed += mv_unit(h[i])->path_len > 0;
    printf("(%d of 32 routed on the first tick, %u fields) ", routed,
           (unsigned)(TAK_PathDebugFlowBuilds() - builds0));
    ASSERT_EQ_INT(32, routed);
    ASSERT_EQ_INT(1, (int)(TAK_PathDebugFlowBuilds() - builds0));

    /* And they get there, packed round the point. */
    mv_run(60 * 60);
    int near = 0;
    for (int i = 0; i < 32; i++)
        near += mv_dist2(mv_unit(h[i]), gx, gy) <= (int64_t)260 * 260;
    printf("(%d of 32 there) ", near);
    ASSERT_EQ_INT(32, near);

    /* Seven is not a group. */
    uint32_t builds1 = TAK_PathDebugFlowBuilds();
    for (int i = 0; i < 7; i++) Units_CommandMoveUnit(h[i], 600, 600);
    mv_run(1);
    ASSERT_EQ_INT(0, (int)(TAK_PathDebugFlowBuilds() - builds1));
    mv_end();
}

/* The same battle twice in one process gives the same stream. */
TEST(a_repeated_run_hashes_the_same) {
    static uint32_t a[MV_HASH_N], b[MV_HASH_N];
    ASSERT(mv_hash_run(a, 0, NULL));
    ASSERT(mv_hash_run(b, 0, NULL));
    int moved = 0;
    for (int i = 1; i < MV_HASH_N; i++) if (a[i] != a[i - 1]) moved = 1;
    ASSERT(moved);      /* a stream that never changes would pass blind */
    for (int i = 0; i < MV_HASH_N; i++) ASSERT_EQ_INT((int)a[i], (int)b[i]);
}

/* Dropping the planner's caches part way through must not change the
 * battle: cache warmth is not allowed to reach the simulation. */
TEST(a_cold_planner_hashes_the_same) {
    static uint32_t warm[MV_HASH_N], cold[MV_HASH_N];
    int warm_plans = 0, cold_plans = 0;
    ASSERT(mv_hash_run(warm, 0, &warm_plans));
    ASSERT(mv_hash_run(cold, MV_COLD_EVERY, &cold_plans));
    printf("(%d searches) ", cold_plans);
    /* The caches have to have been dropped at least once, or this
     * proves nothing. */
    ASSERT(cold_plans > MV_COLD_EVERY);
    ASSERT_EQ_INT(warm_plans, cold_plans);
    for (int i = 0; i < MV_HASH_N; i++) {
        ASSERT_EQ_INT((int)warm[i], (int)cold[i]);
    }
}

/* Ticks until the unit has stood still for a while, or gives up. */
static int mv_settle(int h, int max_ticks) {
    int still = 0, t = 0;
    while (t < max_ticks && still < 120) {
        Units_TickEngines();
        t++;
        const Unit *u = mv_unit(h);
        if (!u) return t;
        if (u->velocity == 0 && u->cur_speed_ppt == 0.0f) still++;
        else still = 0;
    }
    return t;
}

/* A move order ends at the point it was given, whichever way the unit
 * had to walk to get there. */
TEST(a_move_order_ends_at_its_point) {
    static const int32_t goals[][2] = {
        { 2300, 1500 }, { 700, 1500 }, { 1500, 2300 }, { 1500, 700 },
        { 2100, 2100 }, { 2317, 1433 }, { 803, 2197 },
    };
    static const int defs[] = { MV_DEF_WALKER, MV_DEF_KNIGHT };
    int64_t worst = 0;
    for (int d = 0; d < 2; d++) {
        for (size_t i = 0; i < sizeof(goals) / sizeof(goals[0]); i++) {
            ASSERT_NOT_NULL(mv_world());
            int h = Units_Spawn(defs[d], 1, 0, 1500, 1500);
            ASSERT(h >= 0);
            Units_CommandMoveUnit(h, goals[i][0], goals[i][1]);
            int t = mv_settle(h, 6000);
            const Unit *u = mv_unit(h);
            ASSERT_NOT_NULL(u);
            int64_t d2 = mv_dist2(u, goals[i][0], goals[i][1]);
            printf("\n    def %d goal (%d,%d) stopped at (%d,%d) off by (%d,%d) d2=%lld after %d ticks cmd=%d",
                   d, goals[i][0], goals[i][1], u->world_x, u->world_y,
                   (int)(u->world_x - goals[i][0]), (int)(u->world_y - goals[i][1]),
                   (long long)d2, t, (int)u->cmd_kind);
            if (d2 > worst) worst = d2;
            mv_end();
        }
    }
    printf("\n    worst d2=%lld ", (long long)worst);
    ASSERT(worst <= 8 * 8);
}

/* Where a unit is drawn: lifted by half the ground's height. */
static int32_t mv_drawn_y(const Unit *u) {
    return u->world_y - (int32_t)((float)Terrain_SampleHeight(
                            World_Get(), u->world_x, u->world_y) *
                        Units_GetTanTilt());
}

/* A click on the ground sends the unit to the spot under the pointer,
 * so it stops where the pointer was, not half the ground's height
 * above it. The harness ground sits at 64, a 32 px lift. */
TEST(a_click_sends_the_unit_to_the_ground_under_the_pointer) {
    static const int32_t clicks[][2] = {
        { 1500, 1900 }, { 1500, 1100 }, { 1900, 1500 }, { 1180, 1820 },
    };
    ASSERT_EQ_INT(32, (int)(MV_GROUND * Units_GetTanTilt()));
    for (size_t i = 0; i < sizeof(clicks) / sizeof(clicks[0]); i++) {
        GameWorld *w = mv_world();
        ASSERT_NOT_NULL(w);
        w->cam_x = 0;
        w->cam_y = 0;
        Units_SetLocalPlayer(1);
        int h = Units_Spawn(MV_DEF_WALKER, 1, 0, 1500, 1500);
        ASSERT(h >= 0);
        Units_SelectSingle(h);
        InGame_WorldClick(clicks[i][0], clicks[i][1], 0);
        TAK_CmdQueue_Run();
        mv_settle(h, 6000);
        const Unit *u = mv_unit(h);
        ASSERT_NOT_NULL(u);
        int32_t dx = u->world_x - clicks[i][0];
        int32_t dy = mv_drawn_y(u) - clicks[i][1];
        printf("\n    click (%d,%d) drawn at (%d,%d) off by (%d,%d)",
               clicks[i][0], clicks[i][1], u->world_x, mv_drawn_y(u),
               (int)dx, (int)dy);
        ASSERT(dx * dx + dy * dy <= 10 * 10);
        mv_end();
    }
    printf("\n    ");
}

/* A marquee takes the units drawn inside it. The box is on the screen,
 * so a unit counts by where it is drawn, lifted, not by its flat
 * position half the ground's height below. */
TEST(a_marquee_takes_the_units_it_is_drawn_over) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    Units_SetLocalPlayer(1);
    int h = Units_Spawn(MV_DEF_WALKER, 1, 0, 1500, 1500);
    ASSERT(h >= 0);
    const Unit *u = mv_unit(h);
    ASSERT_NOT_NULL(u);
    ASSERT_EQ_INT(1468, (int)mv_drawn_y(u));
    int n = 0;
    /* Over the drawn unit, clear of its flat position. */
    InGame_WorldDrag(1450, 1440, 1550, 1490, 0);
    Units_GetSelection(&n);
    ASSERT_EQ_INT(1, n);
    /* Over the flat position, clear of the drawn unit. */
    InGame_WorldDrag(1450, 1495, 1550, 1540, 0);
    Units_GetSelection(&n);
    ASSERT_EQ_INT(0, n);
    mv_end();
}

/* Issue #99: a unit as wide as the corridor it walks. Our ground test
 * asks only about the pixel the unit steers by, where the original
 * sweeps the whole footprint (legacy:219098-219170) over the cell it
 * rounds onto (legacy:184165-184170), so the count printed here is a
 * standing deviation and the bound on it is loose on purpose. */

/* The tiles a footprint covers, anchored the way the original does. */
static int mv_fp_tile(int32_t pos, int fp) {
    return Occ_TileOf(pos - (fp - 1) * 8);
}

static int mv_footprint_in_wall(const GameWorld *w, const Unit *u, int fp,
                                int slope) {
    int tx0 = mv_fp_tile(u->world_x, fp);
    int ty0 = mv_fp_tile(u->world_y, fp);
    for (int row = 0; row < fp; row++) {
        for (int col = 0; col < fp; col++) {
            int32_t x = (int32_t)(tx0 + col) * 16 + 8;
            int32_t y = (int32_t)(ty0 + row) * 16 + 8;
            if (!Terrain_IsWalkable(w, x, y, slope)) return 1;
        }
    }
    return 0;
}

/* One leg down a corridor three tiles across for a three tile unit,
 * with the corridor's first tile row given. Says what the leg cost. */
static int mv_corridor_leg(int first_row, float *out_turned, int *out_wall,
                           int *out_ticks, int *out_plans) {
    GameWorld *w = mv_world();
    if (!w) return 0;
    /* Corner rows first_row to first_row + 3 are the only flat ones,
     * so three tile rows carry the unit and either side is a cliff. */
    for (int tx = 0; tx < w->tnt.height_w; tx++) {
        for (int ty = 0; ty < w->tnt.height_h; ty++) {
            w->tnt.heightmap[(size_t)ty * w->tnt.height_w + tx] =
                (ty >= first_row && ty <= first_row + 3) ? MV_GROUND : 255;
        }
    }
    TAK_PathCacheReset();
    int32_t sx = 60 * 16, sy = first_row * 16 + 24;
    int h = Units_Spawn(MV_DEF_HORSE3, 1, 0, sx, sy);
    if (h < 0) { mv_end(); return 0; }
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    /* It starts on the line, with its footprint clear of both walls,
     * and facing across the corridor. */
    if (mv_footprint_in_wall(w, mv_unit(h), 3, 30) ||
        !(mv_unit(h)->heading > 3.0f)) { mv_end(); return 0; }
    int32_t gx = sx + 700, gy = sy;
    TAK_PathDebugCounters before, after;
    TAK_PathDebugGetCounters(&before);
    Units_CommandMoveUnit(h, gx, gy);
    float prev = mv_unit(h)->heading, turned = 0.0f;
    int in_wall = 0, ticks = 0, arrived = 0;
    for (; ticks < 1600; ticks++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        float d = u->heading - prev;
        while (d >  3.14159265f) d -= 6.2831853f;
        while (d < -3.14159265f) d += 6.2831853f;
        turned += (d < 0.0f ? -d : d);
        prev = u->heading;
        if (mv_footprint_in_wall(w, u, 3, 30)) in_wall++;
        int64_t dx = (int64_t)u->world_x - gx, dy = (int64_t)u->world_y - gy;
        if (dx * dx + dy * dy <= 48 * 48) { arrived = 1; ticks++; break; }
    }
    TAK_PathDebugGetCounters(&after);
    *out_turned = turned;
    *out_wall = in_wall;
    *out_ticks = ticks;
    *out_plans = (int)(after.plans - before.plans);
    mv_end();
    return arrived;
}

/* Issue #99. The same horseman on the same three tiles of ground, a
 * tile apart. A 32 px path cell held a three tile footprint only when
 * the corridor began on an even tile row, so one tile over nothing in
 * the corridor was open to the search, the route came back pinched and
 * was replaced every five ticks: 197 plans and 7.48 pi of turning
 * where the even row took one plan and 1.03 pi. Planning on every
 * placement in a cell (#96) made the two the same leg. */
TEST(a_wide_unit_walks_a_corridor_its_own_width) {
    static const int rows[2] = { 102, 101 };
    for (int k = 0; k < 2; k++) {
        float turned = 0.0f;
        int in_wall = 0, ticks = 0, plans = 0;
        int arrived = mv_corridor_leg(rows[k], &turned, &in_wall, &ticks, &plans);
        printf("(rows from %d: %d ticks in the wall, %.2fpi turned, %d plans, "
               "%d ticks) ", rows[k], in_wall,
               (double)(turned / 3.14159265f), plans, ticks);
        ASSERT(arrived);
        /* A unit that lives in the wall rather than clipping it. */
        ASSERT(in_wall * 4 < ticks);
        /* The turn onto the corridor is most of it. */
        ASSERT(turned < 1.6f * 3.14159265f);
        /* A route that holds is planned a handful of times, not every
         * five ticks. */
        ASSERT(plans <= 8);
    }
}

/* Whether any tile of a walker's two tile body lies in the map's border. */
static int mv_body_in_border(const GameWorld *w, const Unit *u) {
    int tx = (int)((u->world_x - 8) / 16), ty = (int)((u->world_y - 8) / 16);
    for (int z = ty; z < ty + 2; z++)
        for (int x = tx; x < tx + 2; x++)
            if (Terrain_IsBorderCell(w, x, z)) return 1;
    return 0;
}

/* A map closes ground with its own mark, 0xFFFC in the feature layer,
 * whatever the slope says (legacy:225023, :219659). Here the ground is
 * flat and a marked wall with one gap lies across the walker's line. */
static uint16_t g_mv_marks[MV_TILES * MV_TILES];

/* How far a walker gets in five seconds on ground the given mark and
 * sea make it stand on, with the given multipliers. */
static int32_t mv_ground_run(int road, int wet, float water_mul, float road_mul) {
    GameWorld *w = mv_world();
    if (!w) return -1;
    UnitDef *d = (UnitDef *)Units_GetDef(MV_DEF_WALKER);
    d->water_multiplier = water_mul;
    d->road_multiplier = road_mul;
    for (int i = 0; i < MV_TILES * MV_TILES; i++)
        g_mv_marks[i] = road ? TNT_CELL_ROAD : 0xFFFFu;
    w->tnt.feature_layer = g_mv_marks;
    /* Ankle deep, under any walker's limit. */
    if (wet) {
        w->water_height = MV_GROUND + 4;
        w->moveinfo.classes[0].max_water_depth = 20;
    }
    int32_t y = 40 * 16 + 8;
    int h = Units_Spawn(MV_DEF_WALKER, 1, 0, 40 * 16, y);
    if (h < 0) return -1;
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_CommandMoveUnit(h, 170 * 16, y);
    for (int i = 0; i < 300; i++) Units_TickEngines();
    int32_t got = mv_unit(h)->world_x - 40 * 16;
    w->tnt.feature_layer = NULL;
    mv_end();
    return got;
}

/* Below the sea a walker takes its watermultiplier, on a road its
 * roadmultiplier, and a road through the shallows counts as a road
 * (legacy:183206-183224, legacy:185197-185206). */
TEST(a_walker_takes_the_multiplier_of_the_ground_it_is_on) {
    int32_t dry = mv_ground_run(0, 0, 2.0f, 1.5f);
    int32_t wet = mv_ground_run(0, 1, 2.0f, 1.5f);
    int32_t slow = mv_ground_run(0, 1, 0.5f, 1.5f);
    int32_t road = mv_ground_run(1, 0, 2.0f, 1.5f);
    int32_t both = mv_ground_run(1, 1, 2.0f, 1.5f);
    printf("(dry %d, in water at 2 %d, at 0.5 %d, on a road at 1.5 %d, both %d) ",
           dry, wet, slow, road, both);
    ASSERT(dry > 100);
    ASSERT(wet * 10 >= dry * 18 && wet * 10 <= dry * 21);
    ASSERT(slow * 10 >= dry * 4 && slow * 10 <= dry * 6);
    ASSERT(road * 10 >= dry * 13 && road * 10 <= dry * 16);
    ASSERT(both * 10 >= dry * 13 && both * 10 <= dry * 16);
}

TEST(ground_the_map_marks_impassable_is_walked_round) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    for (int i = 0; i < MV_TILES * MV_TILES; i++) g_mv_marks[i] = 0xFFFFu;
    const int wall_tx = 100, gap_ty0 = 90, gap_ty1 = 95;
    for (int ty = 0; ty < MV_TILES; ty++) {
        if (ty >= gap_ty0 && ty <= gap_ty1) continue;
        g_mv_marks[ty * MV_TILES + wall_tx] = TNT_CELL_IMPASSABLE;
        g_mv_marks[ty * MV_TILES + wall_tx + 1] = TNT_CELL_IMPASSABLE;
    }
    w->tnt.feature_layer = g_mv_marks;
    TAK_PathCacheReset();
    int wall_open = Terrain_IsWalkable(w, wall_tx * 16 + 8, 40 * 16 + 8, 30);
    int gap_open = Terrain_IsWalkable(w, wall_tx * 16 + 8, gap_ty0 * 16 + 8, 30);

    int32_t sy = 40 * 16 + 8, gx = 130 * 16, gy = sy;
    int h = Units_Spawn(MV_DEF_WALKER, 1, 0, 70 * 16, sy);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_CommandMoveUnit(h, gx, gy);
    int on_mark = 0, arrived = 0;
    for (int i = 0; i < 6000 && !arrived; i++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        int tx = (int)(u->world_x / 16), ty = (int)(u->world_y / 16);
        if (g_mv_marks[ty * MV_TILES + tx] == TNT_CELL_IMPASSABLE) on_mark++;
        if (mv_dist2(u, gx, gy) <= 48 * 48) arrived = 1;
    }
    printf("(%d ticks on marked ground) ", on_mark);
    w->tnt.feature_layer = NULL;
    ASSERT(!wall_open);
    ASSERT(gap_open);
    ASSERT_EQ_INT(0, on_mark);
    ASSERT(arrived);
    mv_end();

    /* The border the original closes (legacy:224660-224714) stops a walker
     * short, and one a mission sets down in it walks out. Ground 64 high
     * closes columns 190 and 191 and rows 186 to 190. */
    w = mv_world();
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_INT(0, Terrain_IsBorderCell(w, 100, 185));
    ASSERT_EQ_INT(1, Terrain_IsBorderCell(w, 100, 186));
    ASSERT_EQ_INT(1, Terrain_IsBorderCell(w, 190, 100));
    ASSERT_EQ_INT(0, Terrain_IsBorderCell(w, 189, 100));
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, 100 * 16 + 8, 186 * 16 + 8, 30));

    static const int32_t goal[2][2] = { { 1500, 3060 }, { 3060, 1500 } };
    for (int k = 0; k < 2; k++) {
        int hk = Units_Spawn(MV_DEF_WALKER, 1, 0, goal[k][0] - (k ? 400 : 0),
                             goal[k][1] - (k ? 0 : 400));
        ASSERT(hk >= 0);
        Units_DebugSetAggro(hk, UNIT_AGGRO_PASSIVE);
        Units_CommandMoveUnit(hk, goal[k][0], goal[k][1]);
        int in_border = 0;
        for (int i = 0; i < 1200; i++) {
            Units_TickEngines();
            in_border += mv_body_in_border(w, mv_unit(hk));
        }
        const Unit *u = mv_unit(hk);
        printf("(sent to %d,%d, stopped at %d,%d) ", goal[k][0], goal[k][1],
               (int)u->world_x, (int)u->world_y);
        ASSERT_EQ_INT(0, in_border);
        /* It gets within a few cells of the border. */
        ASSERT(k ? u->world_x >= 3040 - 64 : u->world_y >= 2976 - 64);
        Units_DebugRemove(hk);
    }

    /* Set down in the border, it walks in and not further out. */
    h = Units_Spawn(MV_DEF_WALKER, 1, 0, 1500, 3020);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_CommandMoveUnit(h, 1500, 3060);
    int32_t far_y = 3020;
    for (int i = 0; i < 300; i++) {
        Units_TickEngines();
        if (mv_unit(h)->world_y > far_y) far_y = mv_unit(h)->world_y;
    }
    printf("(set down at 1500,3020, sent out, got to y %d) ", (int)far_y);
    ASSERT(far_y <= 3020 + 2);
    Units_CommandMoveUnit(h, 1500, 2700);
    arrived = 0;
    for (int i = 0; i < 1200 && !arrived; i++) {
        Units_TickEngines();
        if (mv_dist2(mv_unit(h), 1500, 2700) <= 32 * 32) arrived = 1;
    }
    ASSERT(arrived);
    mv_end();

    /* With the whole map enhancement (D-062) nothing is closed: the same
     * cells are open, the play area is the map, and a walker reaches the
     * rows the original closes. */
    w = mv_world();
    ASSERT_NOT_NULL(w);
    TAK_Rules_Set(&w->cfg, TAK_ENH_WHOLE_MAP, 1);
    TAK_PathCacheReset();
    int south = Terrain_IsBorderCell(w, 100, 186), east = Terrain_IsBorderCell(w, 190, 100);
    int top = -1, end = -1;
    Terrain_BorderRows(w, 190, &top, &end);
    h = Units_Spawn(MV_DEF_WALKER, 1, 0, 1500, 2700);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_CommandMoveUnit(h, 1500, 3040);
    arrived = 0;
    for (int i = 0; i < 1200 && !arrived; i++) {
        Units_TickEngines();
        if (mv_dist2(mv_unit(h), 1500, 3040) <= 16 * 16) arrived = 1;
    }
    printf("(whole map: walker at %d,%d) ", (int)mv_unit(h)->world_x,
           (int)mv_unit(h)->world_y);
    int play_w = World_PlayW(w), play_h = World_PlayH(w);
    mv_end();
    ASSERT_EQ_INT(0, south);
    ASSERT_EQ_INT(0, east);
    ASSERT_EQ_INT(0, top);
    ASSERT_EQ_INT(MV_TILES, end);
    ASSERT_EQ_INT(MV_TILES * 16, play_w);
    ASSERT_EQ_INT(MV_TILES * 16, play_h);
    ASSERT(arrived);
}

/* ── Ships keep apart by their hulls (M-012) ───────────────────────── */

/* A hull read off the def: its line along the heading and half the beam
 * round it. Worked out here, so the measure does not take the rule's
 * word for itself. */
static void mv_hull_line(const Unit *u, float *ax, float *ay, float *bx,
                         float *by, float *r) {
    const UnitDef *d = Units_GetDef(u->def_idx);
    float fore = d ? (float)d->hull_fore_px : 0.0f;
    float aft = d ? (float)d->hull_aft_px : 0.0f;
    *r = d ? (float)d->hull_half_beam_px : 0.0f;
    float mid = (fore - aft) * 0.5f;
    float half = (fore + aft) * 0.5f - *r;
    if (half < 0.0f) half = 0.0f;
    float fx = sinf(u->heading), fy = -cosf(u->heading);
    *ax = (float)u->world_x + fx * (mid - half);
    *ay = (float)u->world_y + fy * (mid - half);
    *bx = (float)u->world_x + fx * (mid + half);
    *by = (float)u->world_y + fy * (mid + half);
}

static float mv_clamp01(float t) { return t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t; }

/* Closest distance between segments p1q1 and p2q2. */
static float mv_seg_dist(float p1x, float p1y, float q1x, float q1y,
                         float p2x, float p2y, float q2x, float q2y) {
    float d1x = q1x - p1x, d1y = q1y - p1y, d2x = q2x - p2x, d2y = q2y - p2y;
    float rx = p1x - p2x, ry = p1y - p2y;
    float a = d1x * d1x + d1y * d1y, e = d2x * d2x + d2y * d2y;
    float f = d2x * rx + d2y * ry;
    float s = 0.0f, t = 0.0f;
    if (a <= 1e-6f && e <= 1e-6f) {
        s = t = 0.0f;
    } else if (a <= 1e-6f) {
        t = mv_clamp01(f / e);
    } else {
        float c = d1x * rx + d1y * ry;
        if (e <= 1e-6f) {
            s = mv_clamp01(-c / a);
        } else {
            float b = d1x * d2x + d1y * d2y, den = a * e - b * b;
            s = den > 1e-6f ? mv_clamp01((b * f - c * e) / den) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f) { t = 0.0f; s = mv_clamp01(-c / a); }
            else if (t > 1.0f) { t = 1.0f; s = mv_clamp01((b - c) / a); }
        }
    }
    float cx = (p1x + d1x * s) - (p2x + d2x * t);
    float cy = (p1y + d1y * s) - (p2y + d2y * t);
    return sqrtf(cx * cx + cy * cy);
}

/* How far two hulls, each grown by pad px, run into each other, 0 when
 * they are clear. */
static float mv_hull_overlap_by(const Unit *a, const Unit *b, float pad) {
    float a0x, a0y, a1x, a1y, ar, b0x, b0y, b1x, b1y, br;
    mv_hull_line(a, &a0x, &a0y, &a1x, &a1y, &ar);
    mv_hull_line(b, &b0x, &b0y, &b1x, &b1y, &br);
    float d = mv_seg_dist(a0x, a0y, a1x, a1y, b0x, b0y, b1x, b1y);
    float o = ar + br + pad - d;
    return o > 0.0f ? o : 0.0f;
}

static float mv_hull_overlap(const Unit *a, const Unit *b) {
    return mv_hull_overlap_by(a, b, 0.0f);
}

static float mv_worst_overlap(const int *h, int n) {
    float worst = 0.0f;
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++) {
            float o = mv_hull_overlap(mv_unit(h[i]), mv_unit(h[j]));
            if (o > worst) worst = o;
        }
    return worst;
}

/* Ten ships of five kinds with the game's hulls, sent from all round
 * onto one point as a click sends a selection. */
TEST(ships_sent_to_one_place_keep_their_hulls_apart) {
    ASSERT_NOT_NULL(mv_sea());
    static const int kinds[5] = { MV_DEF_GALLEY, MV_DEF_IRONCLAD, MV_DEF_TREB,
                                  MV_DEF_SKIFF, MV_DEF_MANOWAR };
    #define MV_FLEET_N 10
    int h[MV_FLEET_N];
    int32_t gx = 1536, gy = 1536;
    for (int i = 0; i < MV_FLEET_N; i++) {
        int32_t x = 816 + (i % 5) * 360, y = (i < 5) ? 816 : 2256;
        h[i] = Units_Spawn(kinds[i % 5], 1, 0, x, y);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    ASSERT(mv_worst_overlap(h, MV_FLEET_N) == 0.0f);
    for (int i = 0; i < MV_FLEET_N; i++) Units_OrderMove(h[i], gx, gy);
    float worst_moving = 0.0f;
    for (int t = 0; t < 4800; t++) {
        Units_TickEngines();
        if (t % 4 == 0) {
            float o = mv_worst_overlap(h, MV_FLEET_N);
            if (o > worst_moving) worst_moving = o;
        }
    }
    float worst_end = mv_worst_overlap(h, MV_FLEET_N);
    int64_t far2 = 0;
    for (int i = 0; i < MV_FLEET_N; i++) {
        int64_t d2 = mv_dist2(mv_unit(h[i]), gx, gy);
        if (d2 > far2) far2 = d2;
    }
    printf("(worst overlap %.1f px under way, %.1f px at rest, farthest "
           "%.0f px from the point) ", (double)worst_moving, (double)worst_end,
           (double)sqrtf((float)far2));
    /* A pixel or two is rounding on a hull 150 px long. */
    ASSERT(worst_end <= 2.0f);
    ASSERT(worst_moving <= 4.0f);
    /* And they gathered rather than holding off. */
    ASSERT(far2 <= (int64_t)480 * 480);
    #undef MV_FLEET_N
    mv_end();
}

/* A ship mending another holds its heading, as one with no
 * turninplacerate does in the original, and the work goes on. */
TEST(a_ship_mending_another_does_not_swing_round) {
    ASSERT_NOT_NULL(mv_sea());
    int f = Units_Spawn(MV_DEF_FLAGSHIP, 1, 0, 1200, 1500);
    int m = Units_Spawn(MV_DEF_MANOWAR, 1, 0, 1400, 1500);
    ASSERT(f >= 0 && m >= 0);
    Units_DebugSetAggro(f, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(m, UNIT_AGGRO_PASSIVE);
    Unit *mu = (Unit *)mv_unit(m);   /* test-only wound */
    mu->health = mu->max_health / 2;
    int hp0 = mu->health;
    float h0 = mv_unit(f)->heading;
    ASSERT(Units_OrderRepair(f, m));
    float worst = 0.0f;
    for (int t = 0; t < 600; t++) {
        float was = mv_unit(f)->heading;
        Units_TickEngines();
        float d = fabsf(mv_unit(f)->heading - was);
        if (d > 3.14159265f) d = 6.2831853f - d;
        if (d > worst) worst = d;
    }
    printf("(turned %.2f rad, most in a tick %.3f rad, mended %d hp) ",
           (double)fabsf(mv_unit(f)->heading - h0), (double)worst,
           mv_unit(m)->health - hp0);
    ASSERT(mv_unit(m)->health > hp0);
    ASSERT(fabsf(mv_unit(f)->heading - h0) < 0.001f);
    mv_end();
}

/* A Repair Skiff against a Man of War's bow mends it, though their
 * hulls hold their centres further apart than its reach. With a blade
 * it bites an enemy there, as touching cells do (legacy:246390-246403). */
TEST(a_skiff_bow_to_bow_with_a_ship_mends_it) {
    ASSERT_NOT_NULL(mv_sea());
    int m = Units_Spawn(MV_DEF_MANOWAR, 1, 0, 1500, 1500);
    int k = Units_Spawn(MV_DEF_SKIFF, 1, 0, 1500, 1500 + 155);
    ASSERT(m >= 0 && k >= 0);
    Units_DebugSetAggro(m, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(k, UNIT_AGGRO_PASSIVE);
    Unit *ku = (Unit *)mv_unit(k);   /* test-only: turned to face the bow */
    ku->heading = 0.0f;
    Unit *mu = (Unit *)mv_unit(m);   /* test-only wound */
    ASSERT(mu->heading > 3.0f);
    mu->health = mu->max_health / 4;
    int hp0 = mu->health;
    mv_run(130);
    printf("(%d px apart, mended %d hp, overlap %.1f px) ",
           mv_unit(k)->world_y - mv_unit(m)->world_y, mv_unit(m)->health - hp0,
           (double)Units_DebugHullOverlap(k, m));
    ASSERT(mv_unit(k)->world_y - mv_unit(m)->world_y > 150);
    ASSERT(mv_unit(m)->health > hp0);
    /* test-only: a Barracuda's teeth on the skiff and the ship an enemy */
    UnitDef *kd = (UnitDef *)Units_GetDef(mv_unit(k)->def_idx);
    kd->num_weapons = 1;
    strncpy(kd->weapons[0].type, "Melee", sizeof(kd->weapons[0].type) - 1);
    kd->weapons[0].range = 985;
    kd->weapons[0].damage = 50;
    kd->weapons[0].reload_ticks = 60;
    Units_SetOwner(m, 2, 1);
    int hp1 = mv_unit(m)->health;
    ASSERT(Units_OrderAttack(k, m));
    mv_run(240);
    printf("(bit %d hp from %d px) ", hp1 - mv_unit(m)->health,
           mv_unit(k)->world_y - mv_unit(m)->world_y);
    ASSERT(mv_unit(m)->health < hp1);
    mv_end();
}

/* A yard builds each ship in the middle of its footprint. All three
 * sail clear of the yard and of one another. */
TEST(a_shipyard_launches_ship_after_ship) {
    ASSERT_NOT_NULL(mv_sea());
    int32_t yx = 1536, yy = 1536;
    int yard = Units_Spawn(MV_DEF_YARD, 1, 0, yx, yy);
    ASSERT(yard >= 0);
    for (int k = 0; k < 3; k++)
        ASSERT_EQ_INT(0, Units_FactoryEnqueue(yard, k == 1 ? MV_DEF_MANOWAR
                                                           : MV_DEF_GALLEY));
    int h[3], n = 0;
    for (int t = 0; t < 9000 && n < 3; t++) {
        Units_TickEngines();
        int count = 0;
        const Unit *units = Units_GetActive(&count);
        n = 0;
        for (int i = 0; i < count && n < 3; i++)
            if (units[i].alive == UNIT_ALIVE_ACTIVE && i != yard &&
                !units[i].under_construction) h[n++] = i;
    }
    ASSERT_EQ_INT(3, n);
    mv_run(1800);
    float worst = mv_worst_overlap(h, 3);
    int on_yard = 0;
    for (int i = 0; i < 3; i++) {
        const Unit *u = mv_unit(h[i]);
        ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)u->alive);
        /* Clear of the yard's 96 px square. */
        int32_t dx = u->world_x - yx, dy = u->world_y - yy;
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        if (dx < 48 && dy < 48) on_yard++;
    }
    printf("(worst overlap %.1f px, %d left on the yard) ", (double)worst, on_yard);
    ASSERT_EQ_INT(0, on_yard);
    ASSERT(worst <= 2.0f);
    mv_end();
}

/* Finished products of the yard at (yx, yy), counted over handles past
 * skip. */
static int mv_yard_built(int yard, int skip) {
    int count = 0, n = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++)
        if (i != yard && i != skip && units[i].alive == UNIT_ALIVE_ACTIVE &&
            !units[i].under_construction) n++;
    return n;
}

/* A ship of the side's left idle over the pad is sent off it, and the
 * yard builds (M-012). */
TEST(a_shipyard_builds_past_an_idle_ship_on_its_pad) {
    ASSERT_NOT_NULL(mv_sea());
    int32_t yx = 1536, yy = 1536;
    int yard = Units_Spawn(MV_DEF_YARD, 1, 0, yx, yy);
    int parked = Units_Spawn(MV_DEF_GALLEY, 1, 0, yx, yy + 120);
    ASSERT(yard >= 0 && parked >= 0);
    Units_DebugSetAggro(parked, UNIT_AGGRO_PASSIVE);
    mv_run(2);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(yard, MV_DEF_GALLEY));
    int t = 0;
    for (; t < 3600 && mv_yard_built(yard, parked) < 1; t++) Units_TickEngines();
    printf("(built after %d ticks, the parked ship moved to %d,%d) ", t,
           mv_unit(parked)->world_x - yx, mv_unit(parked)->world_y - yy);
    ASSERT_EQ_INT(1, mv_yard_built(yard, parked));
    mv_end();
}

/* A yard begins its ship turned as its pad test was, and waits while that
 * pose lies on a Galley moored abeam, 6 px clear of a straight one. */
TEST(a_shipyard_tests_its_pad_with_the_rolled_hull) {
    int waited = 0;
    for (uint32_t seed = 1; seed <= 4; seed++) {
        ASSERT_NOT_NULL(mv_sea());
        int32_t yx = 1536, yy = 1536;
        int yard = Units_Spawn(MV_DEF_YARD, 1, 0, yx, yy);
        int moored = Units_Spawn(MV_DEF_GALLEY, 2, 1, yx + 60, yy);
        ASSERT(yard >= 0 && moored >= 0);
        Units_DebugSetAggro(moored, UNIT_AGGRO_PASSIVE);
        ((UnitDef *)Units_GetDef(MV_DEF_GALLEY))->build_angle = 32768;   /* test-only */
        mv_run(2);
        World_SeedRand(seed * 7919u);
        ASSERT_EQ_INT(0, Units_FactoryEnqueue(yard, MV_DEF_GALLEY));
        int t = 0;
        for (; t < 6000 && mv_unit(yard)->build_target < 0; t++) Units_TickEngines();
        int f = mv_unit(yard)->build_target;
        ASSERT(f >= 0 && f != moored);
        double rolled = (mv_unit(f)->heading - 3.14159265f) * (65536.0f / 6.2831853f);
        printf("(seed %u: begun after %d ticks, rolled %.0f, overlap %.1f px) ", seed, t,
               rolled, (double)Units_DebugHullOverlap(f, moored));
        ASSERT_EQ_INT(yx + 60, mv_unit(moored)->world_x);
        ASSERT(Units_DebugHullOverlap(f, moored) == 0.0f);
        /* Each seed's accepted roll is off straight, so the frame must carry it. */
        ASSERT(fabs(rolled) >= 1.0 && fabs(rolled) <= 16385.0);
        if (t > 0) waited = 1;
        mv_end();
    }
    ASSERT(waited);
}

/* A ship parked near the rally point is no business of the yard's while
 * its products sail past it (M-012). 200 px east it is clear of the spots
 * the yard sends a product that stops short to. */
TEST(a_shipyard_leaves_a_ship_parked_by_its_rally_point_alone) {
    ASSERT_NOT_NULL(mv_sea());
    int32_t yx = 1536, yy = 1536;
    int yard = Units_Spawn(MV_DEF_YARD, 1, 0, yx, yy);
    int parked = Units_Spawn(MV_DEF_GALLEY, 1, 0, yx + 200, yy + 450);
    ASSERT(yard >= 0 && parked >= 0);
    Units_DebugSetAggro(parked, UNIT_AGGRO_PASSIVE);
    Units_FactorySetRally(yard, yx, yy + 450);
    for (int k = 0; k < 6; k++)
        ASSERT_EQ_INT(0, Units_FactoryEnqueue(yard, MV_DEF_GALLEY));
    int orders = 0;
    for (int t = 0; t < 9000 && mv_yard_built(yard, parked) < 6; t++) {
        Units_TickEngines();
        if (mv_unit(parked)->cmd_kind != UNIT_CMD_NONE) {
            orders++;
            Units_OrderStop(parked);
        }
    }
    printf("(%d built, the parked ship ordered off %d times) ",
           mv_yard_built(yard, parked), orders);
    ASSERT_EQ_INT(6, mv_yard_built(yard, parked));
    ASSERT_EQ_INT(0, orders);
    mv_end();
}

/* The hulls standing on the map, a yard's products under way included. */
static int mv_hulls(void) {
    int count = 0, n = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].def_idx == MV_DEF_GALLEY) n++;
    return n;
}

/* A world that loads a snapshot of a tick and one that played that tick
 * see the same ships when the next tick's orders run. A second yard told
 * to begin beside the hull its neighbour began on that tick then does
 * the same on both, and the two hash alike. */
TEST(a_loaded_world_sees_the_ships_a_running_one_does) {
    ASSERT_NOT_NULL(mv_sea());
    int32_t yx = 1536, yy = 1536;
    int y1 = Units_Spawn(MV_DEF_YARD, 1, 0, yx, yy);
    int y2 = Units_Spawn(MV_DEF_YARD, 1, 0, yx, yy - 96);
    ASSERT(y1 >= 0 && y2 >= 0);
    Units_FactorySetRally(y1, yx + 900, yy + 300);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(y1, MV_DEF_GALLEY));
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(y1, MV_DEF_GALLEY));
    ASSERT_EQ_INT(1, mv_hulls());
    /* Up to the tick the second hull goes up inside the tick. */
    int t = 0;
    for (; t < 9000 && mv_hulls() < 2; t++) Units_TickEngines();
    ASSERT_EQ_INT(2, mv_hulls());
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    size_t len = 0;
    uint8_t *snap = Save_WriteMemory(&len, err, sizeof err);
    if (!snap) printf("(%s) ", err);
    ASSERT_NOT_NULL(snap);

    ASSERT_EQ_INT(0, Units_FactoryEnqueue(y2, MV_DEF_GALLEY));
    Units_TickEngines();
    uint32_t played = TAK_SimHash();
    int played_hulls = mv_hulls();

    TAK_SaveGame *sg = Save_ReadMemory(snap, len, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof err));
    Save_ReadClose(sg);
    tak_free(snap);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(y2, MV_DEF_GALLEY));
    Units_TickEngines();
    uint32_t loaded = TAK_SimHash();
    printf("(second hull after %d ticks, %d hulls played on, %d loaded, %08x and %08x) ",
           t, played_hulls, mv_hulls(), (unsigned)played, (unsigned)loaded);
    ASSERT(played == loaded);
    mv_end();
}

/* Two ships caught bow to bow, each ordered across the other, do not
 * stand there for good (M-012). */
TEST(two_ships_caught_bow_to_bow_get_past_each_other) {
    ASSERT_NOT_NULL(mv_sea());
    int32_t x = 1536, y = 1536;
    int a = Units_Spawn(MV_DEF_MANOWAR, 1, 0, x, y);
    int b = Units_Spawn(MV_DEF_SKIFF, 1, 0, x + 113, y - 78);
    ASSERT(a >= 0 && b >= 0);
    Units_DebugSetAggro(a, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(b, UNIT_AGGRO_PASSIVE);
    ((Unit *)mv_unit(a))->heading = 1.39f;
    ((Unit *)mv_unit(b))->heading = -2.66f;
    int32_t ax = x + 157, ay = y - 693, bx = x - 57, by = y - 257;
    Units_OrderMove(a, ax, ay);
    Units_OrderMove(b, bx, by);
    int t = 0;
    for (; t < 1800; t++) {
        Units_TickEngines();
        if (mv_dist2(mv_unit(a), ax, ay) < 300 * 300 &&
            mv_dist2(mv_unit(b), bx, by) < 300 * 300) break;
    }
    printf("(on their way after %d ticks, at %d,%d and %d,%d) ", t,
           mv_unit(a)->world_x - x, mv_unit(a)->world_y - y,
           mv_unit(b)->world_x - x, mv_unit(b)->world_y - y);
    ASSERT(t < 1800);
    mv_end();
}

/* A yard in a corner of the sea, with no rally point, launches its whole
 * queue and is never held long on its pad (M-012). */
TEST(a_shipyard_in_a_corner_launches_its_whole_queue) {
    ASSERT_NOT_NULL(mv_sea());
    int32_t yx = 160, yy = 160;
    int yard = Units_Spawn(MV_DEF_YARD, 1, 0, yx, yy);
    ASSERT(yard >= 0);
    #define MV_CORNER_N 16
    static const int kinds[4] = { MV_DEF_MANOWAR, MV_DEF_SKIFF, MV_DEF_TREB,
                                  MV_DEF_GALLEY };
    for (int k = 0; k < MV_CORNER_N; k++)
        ASSERT_EQ_INT(0, Units_FactoryAdd(yard, kinds[k % 4], 1, 0));
    int t = 0, last = 0, longest = 0, built = 0;
    for (; t < 36000 && built < MV_CORNER_N; t++) {
        Units_TickEngines();
        int now = mv_yard_built(yard, -1);
        if (now != built) {
            if (t - last > longest) longest = t - last;
            last = t;
            built = now;
        }
    }
    printf("(%d of %d in %d ticks, longest between launches %d) ", built,
           MV_CORNER_N, t, longest);
    ASSERT_EQ_INT(MV_CORNER_N, built);
    ASSERT(longest < 1200);
    #undef MV_CORNER_N
    mv_end();
}

/* A fleet sent through a strait about two hulls wide gets through with
 * no hull through another. Past it there is room for the fleet in line. */
TEST(a_fleet_sails_a_narrow_strait) {
    GameWorld *w = mv_sea();
    ASSERT_NOT_NULL(w);
    /* Land either side of a channel 12 tiles (192 px) wide, 40 long. */
    const int c0 = 90, c1 = 102, x0 = 40, x1 = 80;
    for (int ty = 0; ty <= MV_TILES; ty++)
        for (int tx = x0; tx <= x1; tx++)
            if (ty < c0 || ty > c1)
                w->tnt.heightmap[(size_t)ty * w->tnt.height_w + tx] = 120;
    TAK_PathCacheReset();
    static const int kinds[4] = { MV_DEF_GALLEY, MV_DEF_MANOWAR, MV_DEF_IRONCLAD,
                                  MV_DEF_SKIFF };
    #define MV_STRAIT_N 8
    int h[MV_STRAIT_N];
    int32_t gx = 176 * 16, gy = 96 * 16;
    for (int i = 0; i < MV_STRAIT_N; i++) {
        h[i] = Units_Spawn(kinds[i % 4], 1, 0, 12 * 16 + (i / 4) * 220,
                           76 * 16 + (i % 4) * 200);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    ASSERT(mv_worst_overlap(h, MV_STRAIT_N) == 0.0f);
    for (int i = 0; i < MV_STRAIT_N; i++) Units_OrderMove(h[i], gx, gy);
    int through = 0, t = 0;
    float worst = 0.0f;
    for (; t < 9000 && through < MV_STRAIT_N; t++) {
        Units_TickEngines();
        through = 0;
        for (int i = 0; i < MV_STRAIT_N; i++)
            if (mv_unit(h[i])->world_x > (x1 + 2) * 16) through++;
        if (t % 4 == 0) {
            float o = mv_worst_overlap(h, MV_STRAIT_N);
            if (o > worst) worst = o;
        }
    }
    printf("(%d of %d through in %d ticks, worst overlap %.1f px) ", through,
           MV_STRAIT_N, t, (double)worst);
    ASSERT_EQ_INT(MV_STRAIT_N, through);
    ASSERT(worst <= 4.0f);
    #undef MV_STRAIT_N
    mv_end();
}

/* A ship sent past one that stands across its way, its hull far longer
 * than its cells, sails round the hull rather than into it (M-012). */
TEST(a_ship_sails_round_a_ship_standing_in_its_way) {
    ASSERT_NOT_NULL(mv_sea());
    int s = Units_Spawn(MV_DEF_MANOWAR, 1, 0, 1536, 1536);
    int m = Units_Spawn(MV_DEF_IRONCLAD, 1, 0, 936, 1536);
    ASSERT(s >= 0 && m >= 0);
    Units_DebugSetAggro(s, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(m, UNIT_AGGRO_PASSIVE);
    ((Unit *)mv_unit(s))->heading = 0.0f;
    ((Unit *)mv_unit(m))->heading = 1.5707963f;
    int32_t gx = 2136, gy = 1536;
    Units_OrderMove(m, gx, gy);
    float worst = 0.0f;
    int t = 0, pressed = 0;
    for (; t < 1800 && mv_dist2(mv_unit(m), gx, gy) > 48 * 48; t++) {
        Units_TickEngines();
        float o = mv_hull_overlap(mv_unit(s), mv_unit(m));
        if (o > worst) worst = o;
        /* Within 4 px of the hull: pressed on it rather than round it. */
        if (mv_hull_overlap_by(mv_unit(s), mv_unit(m), 4.0f) > 0.0f) pressed++;
    }
    printf("(there after %d ticks, %d pressed on the hull, worst overlap "
           "%.1f px) ", t, pressed, (double)worst);
    ASSERT(t < 1800);
    ASSERT(pressed < 30);
    ASSERT(worst <= 4.0f);
    mv_end();
}

/* A fast ship behind a slow one on the same line goes by it, clear of its
 * hull, rather than trailing it (M-012). */
TEST(a_fast_ship_goes_by_a_slow_one_ahead) {
    ASSERT_NOT_NULL(mv_sea());
    int s = Units_Spawn(MV_DEF_TREB, 1, 0, 900, 1536);
    int f = Units_Spawn(MV_DEF_SKIFF, 1, 0, 620, 1536);
    ASSERT(s >= 0 && f >= 0);
    Units_DebugSetAggro(s, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(f, UNIT_AGGRO_PASSIVE);
    ((Unit *)mv_unit(s))->heading = 1.5707963f;
    ((Unit *)mv_unit(f))->heading = 1.5707963f;
    Units_OrderMove(s, 2700, 1536);
    Units_OrderMove(f, 2900, 1536);
    int pair[2] = { s, f };
    float worst = 0.0f;
    int t = 0, by = -1;
    for (; t < 2400 && mv_dist2(mv_unit(f), 2900, 1536) > 48 * 48; t++) {
        Units_TickEngines();
        float o = mv_worst_overlap(pair, 2);
        if (o > worst) worst = o;
        if (by < 0 && mv_unit(f)->world_x > mv_unit(s)->world_x + 200) by = t;
    }
    printf("(ahead after %d ticks, there after %d, the slow one at %d, worst "
           "overlap %.1f px) ", by, t, mv_unit(s)->world_x, (double)worst);
    ASSERT(by >= 0);
    ASSERT(t < 2400);
    ASSERT(worst <= 4.0f);
    mv_end();
}

/* An 11 cell channel from column x0 to x0 + 40, a Galley across it with room
 * by the cells and none round its hull, and an Iron Clad west of it. */
#define MV_CHANNEL_END ((80 + 2) * 16)
static GameWorld *mv_channel_at(int x0) {
    GameWorld *w = mv_sea();
    if (!w) return NULL;
    const int c0 = 91, c1 = 101, x1 = x0 + 40;
    for (int ty = 0; ty < w->tnt.height_h; ty++)
        for (int tx = x0; tx <= x1; tx++)
            if (ty < c0 || ty > c1)
                w->tnt.heightmap[(size_t)ty * w->tnt.height_w + tx] = 120;
    TAK_PathCacheReset();
    return w;
}

static int mv_channel_ships(int *s, int *m, int x0) {
    *s = Units_Spawn(MV_DEF_GALLEY, 1, 0, (x0 + 20) * 16, 1544);
    *m = Units_Spawn(MV_DEF_IRONCLAD, 1, 0, (x0 - 20) * 16, 1544);
    if (*s < 0 || *m < 0) return 0;
    Units_DebugSetAggro(*s, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(*m, UNIT_AGGRO_PASSIVE);
    ((Unit *)mv_unit(*s))->heading = 0.0f;
    ((Unit *)mv_unit(*m))->heading = 1.5707963f;
    return 1;
}

static int mv_channel_galley_at(int *s, int *m, int x0) {
    return mv_channel_at(x0) && mv_channel_ships(s, m, x0);
}

static int mv_channel_galley(int *s, int *m) { return mv_channel_galley_at(s, m, 40); }

/* With no way round a ship across a strait, a ship held on its hull goes
 * through by the cells alone, the original's rule, after the engine's 4 s. */
TEST(a_ship_held_with_no_way_round_goes_through) {
    int s, m;
    ASSERT(mv_channel_galley(&s, &m));
    Units_OrderMove(m, 120 * 16, 1544);
    int t = 0;
    for (; t < 3600 && mv_unit(m)->world_x <= MV_CHANNEL_END; t++)
        Units_TickEngines();
    printf("(through after %d ticks) ", t);
    /* Held from about tick 420: through on the 4 s hold, not the 8 s
     * rungs of the order's ladder. */
    ASSERT(t < 1250);
    mv_end();
}

/* The same with more sea behind the held ship than a search opens: the
 * search round the hulls stops short, and the cells' way is taken. */
TEST(a_ship_held_before_a_wide_sea_goes_through) {
    int s, m;
    g_mv_tiles = 384;
    ASSERT(mv_channel_galley_at(&s, &m, 100));
    Units_OrderMove(m, 180 * 16, 1544);
    int t = 0;
    for (; t < 3600 && mv_unit(m)->world_x <= (140 + 2) * 16; t++)
        Units_TickEngines();
    printf("(through after %d ticks) ", t);
    ASSERT(t < 1250);
    mv_end();
}

/* The same with no work left for the cells' way when the hull search caps:
 * its part is walked, the rest asked for next tick, and the order goes on. */
TEST(a_ship_whose_tick_ran_out_of_searches_still_goes_through) {
    int s, m;
    g_mv_tiles = 384;
    ASSERT(mv_channel_galley_at(&s, &m, 100));
    Units_DebugSetPathTickWork(4096);
    Units_OrderMove(m, 180 * 16, 1544);
    int t = 0, held = -1, end = -1;
    for (; t < 3600 && mv_unit(m)->world_x <= (140 + 2) * 16; t++) {
        Units_TickEngines();
        const Unit *mu = mv_unit(m);
        if (held < 0 && mu->hull_pin >= 2) {
            held = t;
            end = mu->path_len ? mu->path_x[mu->path_len - 1] : -1;
            Units_DebugSetPathTickWork(0);
        }
    }
    printf("(held on tick %d, its route then ends at x %d, through after %d "
           "ticks) ", held, end, t);
    ASSERT(t < 1250);
    ASSERT(end >= 0 && end < 140 * 16);
    mv_end();
}

/* A held ship whose order is given again and again, as a mission's
 * orders are, keeps its hold and goes through on it (M-012). */
TEST(a_held_ship_keeps_its_hold_through_orders_given_again) {
    int s, m;
    ASSERT(mv_channel_galley(&s, &m));
    int t = 0, most = 0;
    for (; t < 3600 && mv_unit(m)->world_x <= MV_CHANNEL_END; t++) {
        if (t % 30 == 0) Units_OrderMove(m, 120 * 16, 1544);
        Units_TickEngines();
        if (mv_unit(m)->hull_pin > most) most = mv_unit(m)->hull_pin;
    }
    printf("(through after %d ticks, held %d at most) ", t, most);
    ASSERT(most >= 240);
    ASSERT(t < 1250);
    mv_end();
}

/* A ship put aboard leaves its hold behind (M-012). */
TEST(a_ship_put_aboard_lets_go_of_its_hold) {
    int s, m;
    ASSERT(mv_channel_galley(&s, &m));
    Unit *mu = (Unit *)mv_unit(m);
    mu->hull_pin = 240;
    ASSERT(Units_BoardAtOnce(m, s));
    printf("(held %d aboard) ", mv_unit(m)->hull_pin);
    ASSERT_EQ_INT(0, mv_unit(m)->hull_pin);
    mv_end();
}

/* A ship walking back to its post after a fight of its own has no order,
 * and is held and goes through on its hold all the same (M-012). */
TEST(a_ship_walking_back_to_its_post_keeps_its_hold) {
    int s, m;
    ASSERT(mv_channel_galley(&s, &m));
    Unit *mu = (Unit *)mv_unit(m);
    mu->post_set = UNIT_POST_FIGHT;
    mu->post_x = 120 * 16;
    mu->post_y = 1544;
    int t = 0, most = 0;
    for (; t < 3600 && mv_unit(m)->world_x <= MV_CHANNEL_END; t++) {
        Units_TickEngines();
        if (mv_unit(m)->hull_pin > most) most = mv_unit(m)->hull_pin;
    }
    printf("(through after %d ticks, held %d at most) ", t, most);
    ASSERT(most >= 240);
    ASSERT(t < 1250);
    mv_end();
}

/* A held ship told to stop is no longer held, so it rests and others
 * may go round or through it (M-012). */
TEST(a_held_ship_that_stops_lets_go_of_its_hold) {
    int s, m;
    ASSERT(mv_channel_galley(&s, &m));
    Units_OrderMove(m, 120 * 16, 1544);
    int t = 0;
    for (; t < 1200 && mv_unit(m)->hull_pin < 60; t++) Units_TickEngines();
    ASSERT(mv_unit(m)->hull_pin >= 60);
    Units_OrderStop(m);
    for (int k = 0; k < 4; k++) Units_TickEngines();
    printf("(held 60 ticks by tick %d, %d after the stop) ", t,
           (int)mv_unit(m)->hull_pin);
    ASSERT_EQ_INT(0, (int)mv_unit(m)->hull_pin);
    mv_end();
}

/* ── Flyers ──────────────────────────────────────────────────────────────── */

/* The Harpy from units/zonharp.fbi, with a script that has the flight
 * pair so it takes off and lands. Returns its def index or -1. */
static int mv_add_harpy(void) {
    UnitDef defs[MV_DEF_COUNT + 1];
    for (int i = 0; i < MV_DEF_COUNT; i++) defs[i] = *Units_GetDef(i);
    UnitDef *d = &defs[MV_DEF_COUNT];
    mv_fill_def(d, "TESTHARPY", "", 3.5f, 913);
    strncpy(d->category, "TEST FLY", sizeof(d->category) - 1);
    d->acceleration = 0.25f;
    d->brake_rate = 0.25f;
    d->turn_rate = 300.0f;
    d->footprint_x = 2;
    d->footprint_z = 2;
    d->can_fly = 1;
    d->cruise_alt = 200;
    /* Its maxwaterdepth, and the minwaterdepth every file defaults. */
    d->max_water_depth = 0;
    d->min_water_depth = -10000;
    if (Units_DebugSetDefs(defs, MV_DEF_COUNT + 1) != MV_DEF_COUNT + 1) return -1;
    static const uint32_t ret[] = { 0x10065000u };
    static const char *const names[] = { "BeginFlight", "BeginLanding" };
    static const uint32_t offsets[] = { 0, 0 };
    if (Units_DebugSetDefScript(MV_DEF_COUNT, ret, 1, names, offsets, 2) != 0) return -1;
    return MV_DEF_COUNT;
}

/* Do two two tile footprints, stamped as the step test stamps them,
 * share a cell. */
static int mv_flyers_share(const Unit *a, const Unit *b) {
    return abs(Occ_TileOf(a->world_x - 16) - Occ_TileOf(b->world_x - 16)) < 2 &&
           abs(Occ_TileOf(a->world_y - 16) - Occ_TileOf(b->world_y - 16)) < 2;
}

/* Pairs whose two tile footprints, stamped as the step test stamps
 * them, share a cell. */
static int mv_flyer_overlaps(const int *h, int n, int32_t *out_min_px) {
    int pairs = 0;
    int64_t best = INT64_MAX;
    for (int i = 0; i < n; i++) {
        const Unit *a = mv_unit(h[i]);
        int ax = Occ_TileOf(a->world_x - 16), ay = Occ_TileOf(a->world_y - 16);
        for (int j = i + 1; j < n; j++) {
            const Unit *b = mv_unit(h[j]);
            int bx = Occ_TileOf(b->world_x - 16), by = Occ_TileOf(b->world_y - 16);
            if (abs(ax - bx) < 2 && abs(ay - by) < 2) pairs++;
            int64_t d2 = mv_dist2(a, b->world_x, b->world_y);
            if (d2 < best) best = d2;
        }
    }
    if (out_min_px) *out_min_px = (int32_t)sqrtf((float)best);
    return pairs;
}

/* Ten Harpies sent to one point. A flyer whose footprint shares cells
 * with others in the air moves off (legacy:236040-236113,
 * legacy:32801-32880) and one lands only where its footprint is clear
 * (legacy:24297-24399, legacy:220068-220178), so the flock does not
 * end as one stack. */
TEST(flyers_sent_to_one_place_do_not_stack) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    #define MV_FLOCK_N 10
    int h[MV_FLOCK_N];
    for (int i = 0; i < MV_FLOCK_N; i++) {
        h[i] = Units_Spawn(harpy, 1, 0, 1000 + (i % 5) * 48, 1500 + (i / 5) * 48);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    ASSERT_EQ_INT(0, mv_flyer_overlaps(h, MV_FLOCK_N, NULL));
    int32_t gx = 2000, gy = 1600;
    for (int i = 0; i < MV_FLOCK_N; i++) Units_OrderMove(h[i], gx, gy);
    int worst_air = 0, airborne_ticks = 0, landed_at = -1, longest = 0;
    int shared_for[MV_FLOCK_N][MV_FLOCK_N];
    memset(shared_for, 0, sizeof shared_for);
    for (int t = 0; t < 3600; t++) {
        Units_TickEngines();
        int up = 0;
        for (int i = 0; i < MV_FLOCK_N; i++) up += mv_unit(h[i])->flying ? 1 : 0;
        if (up) airborne_ticks++;
        else if (landed_at < 0 && t > 60) landed_at = t;
        if (up == MV_FLOCK_N && mv_dist2(mv_unit(h[0]), gx, gy) <= 160 * 160) {
            int o = mv_flyer_overlaps(h, MV_FLOCK_N, NULL);
            if (o > worst_air) worst_air = o;
        }
        /* The longest any two airborne Harpies go on sharing cells. */
        for (int i = 0; i < MV_FLOCK_N; i++) {
            for (int j = i + 1; j < MV_FLOCK_N; j++) {
                const Unit *a = mv_unit(h[i]), *b = mv_unit(h[j]);
                if (a->flying && b->flying && mv_flyers_share(a, b)) {
                    if (++shared_for[i][j] > longest) longest = shared_for[i][j];
                } else {
                    shared_for[i][j] = 0;
                }
            }
        }
    }
    int32_t min_px = 0;
    int rest = mv_flyer_overlaps(h, MV_FLOCK_N, &min_px);
    int64_t far2 = 0;
    for (int i = 0; i < MV_FLOCK_N; i++) {
        int64_t d2 = mv_dist2(mv_unit(h[i]), gx, gy);
        if (d2 > far2) far2 = d2;
    }
    printf("(%d of 45 pairs overlap in the air at the point, %d at rest, "
           "closest pair %d px apart, farthest %.0f px from the point, "
           "airborne %d ticks, all down at tick %d, longest shared in the "
           "air %d ticks) ", worst_air, rest, (int)min_px,
           (double)sqrtf((float)far2), airborne_ticks, landed_at, longest);
    ASSERT_EQ_INT(0, rest);
    ASSERT(far2 <= (int64_t)480 * 480);
    ASSERT(landed_at > 0);
    ASSERT(longest <= 360);
    #undef MV_FLOCK_N
    mv_end();
}

/* The Veruna dirigible has canfly and no BeginFlight in its script. It
 * flies and lands like any flyer (legacy:162986-162987,
 * legacy:24120-24131), so six sent to one point part in the air and come
 * down on cells of their own. */
TEST(flyers_without_flight_scripts_part_and_land) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    UnitDef defs[MV_DEF_COUNT + 2];
    for (int i = 0; i <= MV_DEF_COUNT; i++) defs[i] = *Units_GetDef(i);
    defs[MV_DEF_COUNT + 1] = defs[MV_DEF_COUNT];
    strncpy(defs[MV_DEF_COUNT + 1].unitname, "TESTBALL",
            sizeof(defs[0].unitname) - 1);
    ASSERT_EQ_INT(MV_DEF_COUNT + 2, Units_DebugSetDefs(defs, MV_DEF_COUNT + 2));
    int ball = MV_DEF_COUNT + 1;
    #define MV_BALL_N 6
    int h[MV_BALL_N];
    for (int i = 0; i < MV_BALL_N; i++) {
        h[i] = Units_Spawn(ball, 1, 0, 1000 + (i % 3) * 48, 1500 + (i / 3) * 48);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    for (int i = 0; i < MV_BALL_N; i++) Units_OrderMove(h[i], 2000, 1600);
    int flew = 0;
    for (int t = 0; t < 3600; t++) {
        Units_TickEngines();
        for (int i = 0; i < MV_BALL_N; i++) flew |= mv_unit(h[i])->flying;
    }
    int down = 0;
    for (int i = 0; i < MV_BALL_N; i++) {
        const Unit *u = mv_unit(h[i]);
        if (!u->flying && u->flight_alt <= 0.0f) down++;
    }
    int rest = mv_flyer_overlaps(h, MV_BALL_N, NULL);
    printf("(flew %d, %d of %d down, %d pairs share cells) ", flew, down,
           MV_BALL_N, rest);
    ASSERT_EQ_INT(1, flew);
    ASSERT_EQ_INT(MV_BALL_N, down);
    ASSERT_EQ_INT(0, rest);
    #undef MV_BALL_N
    mv_end();
}

/* A Harpy taken over in the air is still up at its height: the unit made
 * in its place keeps the movement mode and the place it had
 * (legacy:228969, legacy:226947), and comes down from there like any
 * idle flyer. */
TEST(a_flyer_taken_over_in_the_air_is_still_up) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    int h = Units_Spawn(harpy, 1, 0, 1000, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, 2600, 1500);
    for (int t = 0; t < 600 && mv_unit(h)->flight_alt < 200.0f; t++)
        Units_TickEngines();
    ASSERT_EQ_INT(1, (int)mv_unit(h)->flying);
    float alt = mv_unit(h)->flight_alt;
    int n = Units_Capture(h, 2);
    ASSERT(n >= 0);
    printf("(up at %.0f, taken over at %.0f flying %d) ", (double)alt,
           (double)mv_unit(n)->flight_alt, (int)mv_unit(n)->flying);
    ASSERT_EQ_INT(1, (int)mv_unit(n)->flying);
    ASSERT(mv_unit(n)->flight_alt >= alt - 1.0f);
    Units_TickEngines();
    ASSERT(mv_unit(n)->flight_alt >= alt - 10.0f);
    mv_end();
}

/* Eight Harpies packed closer than their footprints patrol to one point
 * and back. On patrol they never land, so only the step outs part them
 * (legacy:26180, legacy:32733-32880): pairs that share cells in the air
 * do so for a few seconds at a time and for a small part of the flight. */
TEST(a_patrolling_flock_spreads_out) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    #define MV_PATROL_N 8
    int h[MV_PATROL_N];
    for (int i = 0; i < MV_PATROL_N; i++) {
        h[i] = Units_Spawn(harpy, 1, 0, 1000 + (i % 4) * 20, 1500 + (i / 4) * 20);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    for (int i = 0; i < MV_PATROL_N; i++) Units_OrderPatrol(h[i], 2400, 1500);
    int run[MV_PATROL_N][MV_PATROL_N];
    memset(run, 0, sizeof run);
    int64_t shared = 0, sampled = 0;
    int longest = 0, landed = 0;
    for (int t = 0; t < 4800; t++) {
        Units_TickEngines();
        for (int i = 0; i < MV_PATROL_N; i++) {
            const Unit *a = mv_unit(h[i]);
            if (t >= 600 && !a->flying) landed++;
            for (int j = i + 1; j < MV_PATROL_N; j++) {
                const Unit *b = mv_unit(h[j]);
                int both = a->flying && b->flying;
                int share = both && mv_flyers_share(a, b);
                run[i][j] = share ? run[i][j] + 1 : 0;
                if (run[i][j] > longest) longest = run[i][j];
                if (t >= 600 && both) {
                    sampled++;
                    shared += share;
                }
            }
        }
    }
    printf("(%.1f%% of airborne pair ticks shared after the first 10 s, "
           "longest shared %d ticks) ",
           sampled ? 100.0 * (double)shared / (double)sampled : 0.0, longest);
    ASSERT_EQ_INT(0, landed);
    ASSERT(sampled > 0);
    ASSERT(shared * 4 < sampled);
    ASSERT(longest <= 600);
    #undef MV_PATROL_N
    mv_end();
}

/* Two Harpies flying north side by side, a few px apart, each step out
 * away from the other: the cheapest bearing for each is the one away
 * from its neighbour (legacy:29973-30000, legacy:32801-32860). */
TEST(flyers_side_by_side_step_apart) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    int a = Units_Spawn(harpy, 1, 0, 1500, 2600);
    int b = Units_Spawn(harpy, 1, 0, 1510, 2600);
    ASSERT(a >= 0 && b >= 0);
    Units_SetHeading(a, 0.0f);
    Units_SetHeading(b, 0.0f);
    Units_DebugSetAggro(a, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(b, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(a, 1500, 300);
    Units_OrderMove(b, 1510, 300);
    int met = -1, parted = -1;
    int32_t ax = 0, bx = 0;
    for (int t = 0; t < 1200 && parted < 0; t++) {
        Units_TickEngines();
        const Unit *ua = mv_unit(a), *ub = mv_unit(b);
        if (!ua->flying || !ub->flying) continue;
        int share = mv_flyers_share(ua, ub);
        if (share && met < 0) met = t;
        if (!share && met >= 0) {
            parted = t;
            ax = ua->world_x;
            bx = ub->world_x;
        }
    }
    printf("(met at %d, parted at %d, %d px abreast) ", met, parted,
           (int)(bx - ax));
    ASSERT(met >= 0);
    ASSERT(parted >= 0 && parted - met <= 300);
    /* Neither crossed over the other. */
    ASSERT(ax < bx);
    mv_end();
}

/* A Harpy that comes down where a walker stands takes a clear spot near
 * by instead (legacy:24297-24399), and once down it holds its cells
 * like any walker (legacy:218217-218250) until it takes off again. */
TEST(a_flyer_lands_clear_and_holds_its_ground) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    int walker = Units_Spawn(MV_DEF_WALKER, 2, 1, 1500, 1500);
    int h = Units_Spawn(harpy, 1, 0, 1500, 1500);
    ASSERT(walker >= 0 && h >= 0);
    Units_DebugSetAggro(walker, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, 1510, 1500);
    int up = 0, down_at = -1;
    for (int t = 0; t < 1800 && down_at < 0; t++) {
        Units_TickEngines();
        if (mv_unit(h)->flying) up = 1;
        else if (up) down_at = t;
    }
    const Unit *u = mv_unit(h);
    const Unit *wk = mv_unit(walker);
    int32_t hx = u->world_x, hy = u->world_y;
    printf("(down at %d, %d px from the walker) ", down_at,
           (int)sqrtf((float)mv_dist2(u, wk->world_x, wk->world_y)));
    ASSERT(down_at > 0);
    ASSERT(!mv_flyers_share(u, wk));
    ASSERT(mv_dist2(u, 1500, 1500) <= (int64_t)320 * 320);
    /* Down, its cells are held against the other side. */
    int tx = Occ_TileOf(hx - 16), ty = Occ_TileOf(hy - 16);
    for (int r = 0; r < 2; r++)
        for (int c = 0; c < 2; c++)
            ASSERT_EQ_INT(1, Occ_QueryTile(w, tx + c, ty + r, 2, 0));
    /* The walker sent onto it stops short of its cells. */
    Units_OrderMove(walker, hx, hy);
    int stood_on = 0;
    for (int t = 0; t < 900; t++) {
        Units_TickEngines();
        if (mv_flyers_share(mv_unit(h), mv_unit(walker))) stood_on++;
    }
    ASSERT_EQ_INT(0, stood_on);
    ASSERT_EQ_INT(0, (int)mv_unit(h)->flying);
    /* Up again, the cells are free. */
    Units_OrderMove(h, hx + 800, hy);
    for (int t = 0; t < 120; t++) Units_TickEngines();
    ASSERT_EQ_INT(1, (int)mv_unit(h)->flying);
    for (int r = 0; r < 2; r++)
        for (int c = 0; c < 2; c++)
            ASSERT_EQ_INT(0, Occ_QueryTile(w, tx + c, ty + r, 2, 0));
    mv_end();
}

/* A ground crowd lands where it did before ships had hulls. The layout
 * hash is pinned from that build. */
TEST(a_ground_crowd_packs_as_it_did) {
    ASSERT_NOT_NULL(mv_world());
    #define MV_GROUND_N 24
    int h[MV_GROUND_N];
    for (int i = 0; i < MV_GROUND_N; i++) {
        int def = (i % 4 == 3) ? MV_DEF_HORSE3 : MV_DEF_WALKER;
        h[i] = Units_Spawn(def, 1, 0, 1100 + (i % 6) * 80, 1200 + (i / 6) * 80);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    for (int i = 0; i < MV_GROUND_N; i++) Units_OrderMove(h[i], 1800, 1700);
    mv_run(3000);
    uint32_t hash = 2166136261u;
    for (int i = 0; i < MV_GROUND_N; i++) {
        const Unit *u = mv_unit(h[i]);
        uint32_t v[2] = { (uint32_t)u->world_x, (uint32_t)u->world_y };
        for (int k = 0; k < 2; k++)
            for (int b = 0; b < 4; b++) {
                hash ^= (v[k] >> (8 * b)) & 0xFFu;
                hash *= 16777619u;
            }
    }
    printf("(layout 0x%08x) ", (unsigned)hash);
    ASSERT_EQ_INT((int)0x7792f478u, (int)hash);
    #undef MV_GROUND_N
    mv_end();
}

/* ── Flyers land only where the original lets them ─────────────────── */

#define MV_SHORE_TX 128     /* the island's first dry corner column */
#define MV_ISLAND   120     /* the island's height, dry over the sea */
#define MV_SHALLOW   60     /* wet, but above an amphibious flyer's floor */

enum { MV_FLY_DRAG = MV_DEF_SEA_COUNT, MV_FLY_HUNT, MV_FLY_AMPH,
       MV_FLY_COUNT };

static void mv_fill_flyer(UnitDef *d, const char *name, int max_wd,
                          int amphibious) {
    /* The Aramon dragon's numbers from units/aradrag.fbi. */
    mv_fill_def(d, name, "", 7.0f, 2000);
    strncpy(d->category, "TEST FLY", sizeof(d->category) - 1);
    d->acceleration = 0.2f;
    d->brake_rate = 0.15f;
    d->turn_rate = 500.0f;
    d->footprint_x = 4;
    d->footprint_z = 4;
    d->can_fly = 1;
    d->cruise_alt = 150;
    d->max_slope = 40;
    d->max_water_depth = max_wd;
    d->min_water_depth = -10000;
    d->amphibious = (uint8_t)amphibious;
}

/* A sea world whose east part, from corner column MV_SHORE_TX on, is an
 * island of flat dry ground, and three flyers with the flight pair in
 * their scripts: one with the dragon's maxwaterdepth of 0, one that
 * keeps the default 10000 as the Zhon hunter does, and an amphibious
 * one that may go 30 under. */
static GameWorld *mv_island(void) {
    GameWorld *w = mv_sea();
    if (!w) return NULL;
    for (int y = 0; y < w->tnt.height_h; y++)
        for (int x = MV_SHORE_TX; x < w->tnt.height_w; x++)
            w->tnt.heightmap[y * w->tnt.height_w + x] = MV_ISLAND;
    TAK_PathCacheReset();
    UnitDef defs[MV_FLY_COUNT];
    for (int i = 0; i < MV_DEF_SEA_COUNT; i++) defs[i] = *Units_GetDef(i);
    mv_fill_flyer(&defs[MV_FLY_DRAG], "TESTDRAG", 0, 0);
    mv_fill_flyer(&defs[MV_FLY_HUNT], "TESTHUNT", 10000, 0);
    mv_fill_flyer(&defs[MV_FLY_AMPH], "TESTAMPH", 30, 1);
    if (Units_DebugSetDefs(defs, MV_FLY_COUNT) != MV_FLY_COUNT) return NULL;
    static const uint32_t ret[] = { 0x10065000u };
    static const char *const names[] = { "BeginFlight", "BeginLanding" };
    static const uint32_t offsets[] = { 0, 0 };
    for (int d = MV_FLY_DRAG; d < MV_FLY_COUNT; d++)
        if (Units_DebugSetDefScript(d, ret, 1, names, offsets, 2) != 0) return NULL;
    return w;
}

/* Every corner under a flyer's footprint, lowest first. */
static int mv_lowest_corner(const GameWorld *w, const Unit *u) {
    const UnitDef *d = Units_GetDef(u->def_idx);
    int fx = d->footprint_x, fz = d->footprint_z;
    int tx = (u->world_x - fx * 8 + 8) >> 4, tz = (u->world_y - fz * 8 + 8) >> 4;
    int low = 255;
    for (int z = tz; z <= tz + fz; z++)
        for (int x = tx; x <= tx + fx; x++) {
            int h = w->tnt.heightmap[z * w->tnt.height_w + x];
            if (h < low) low = h;
        }
    return low;
}

/* Take off from the island and fly west; stop is called once the flyer
 * is up at cruise height with its x at or past stop_x, or never when
 * stop_x is 0 and it is left to arrive. Returns the handle. */
static int mv_fly_west(int32_t to_x, int32_t stop_x, int32_t *at_x, int32_t *at_y) {
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2600, 1500);
    if (h < 0) return -1;
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, to_x, 1500);
    for (int t = 0; t < 4000; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (stop_x && u->flying && u->flight_alt >= 150.0f && u->world_x <= stop_x) {
            Units_OrderStop(h);
            break;
        }
        if (!stop_x && u->flying && u->cmd_kind == UNIT_CMD_NONE) break;
    }
    *at_x = mv_unit(h)->world_x;
    *at_y = mv_unit(h)->world_y;
    return h;
}

/* The landing test, case by case (legacy:220068-220183). */
TEST(the_landing_test_is_the_originals) {
    GameWorld *w = mv_island();
    ASSERT_NOT_NULL(w);
    int drag = Units_Spawn(MV_FLY_DRAG, 1, 0, 2600, 1504);
    int hunt = Units_Spawn(MV_FLY_HUNT, 1, 0, 2600, 1200);
    int amph = Units_Spawn(MV_FLY_AMPH, 1, 0, 2600, 900);
    ASSERT(drag >= 0 && hunt >= 0 && amph >= 0);
    /* Its own cells do not count against it. */
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 2600, 1504));
    /* Open sea, and a footprint whose west column takes the shore cell. */
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 800, 1504));
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 125 * 16 + 32, 1504));
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 128 * 16 + 32, 1504));
    /* The footprint must stop short of the border, the last two columns
     * here (legacy:224662-224672). */
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 186 * 16 + 32, 1504));
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 187 * 16 + 32, 1504));
    /* One corner a step under the sea refuses its cells. */
    uint8_t *corner = &w->tnt.heightmap[100 * w->tnt.height_w + 170];
    *corner = (uint8_t)(MV_WATER - 1);
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 170 * 16, 100 * 16));
    *corner = (uint8_t)MV_WATER;
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 170 * 16, 100 * 16));
    /* A spread past maxslope, 40 here. */
    *corner = (uint8_t)(MV_ISLAND + 41);
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 170 * 16, 100 * 16));
    *corner = (uint8_t)(MV_ISLAND + 40);
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 170 * 16, 100 * 16));
    *corner = (uint8_t)MV_ISLAND;
    /* The corner cell is the nearest one (legacy:220088-220089): half a
     * cell over, the footprint takes in the next column's wet corner. */
    uint8_t *east = &w->tnt.heightmap[100 * w->tnt.height_w + 171];
    *east = (uint8_t)(MV_WATER - 1);
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 166 * 16 + 8 + 32, 100 * 16));
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 166 * 16 + 7 + 32, 100 * 16));
    *east = (uint8_t)MV_ISLAND;
    /* A cell the map marks blocked. */
    for (int i = 0; i < MV_TILES * MV_TILES; i++) g_mv_marks[i] = 0xFFFFu;
    g_mv_marks[60 * MV_TILES + 150] = TNT_CELL_IMPASSABLE;
    w->tnt.feature_layer = g_mv_marks;
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 150 * 16 + 16, 60 * 16 + 16));
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 150 * 16 + 16 + 64, 60 * 16 + 16));
    w->tnt.feature_layer = NULL;
    /* Another unit on the cells, and the cells beside it. */
    int sword = Units_Spawn(MV_DEF_WALKER, 2, 0, 2400, 2000);
    ASSERT(sword >= 0);
    mv_run(30);
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 2400, 2000));
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 2400 + 48, 2000));
    /* maxwaterdepth 10000 still needs dry ground on a flyer, and an
     * amphibious one may go under, down to sea level less its depth. */
    for (int z = 40; z < 60; z++)
        for (int x = 40; x < 60; x++)
            w->tnt.heightmap[z * w->tnt.height_w + x] = MV_SHALLOW;
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(hunt, 50 * 16, 50 * 16));
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 50 * 16, 50 * 16));
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(amph, 50 * 16, 50 * 16));
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(amph, 800, 1504));
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(hunt, 2800, 1200));
    /* Ground its owner has never explored passes untested. */
    ASSERT_EQ_INT(0, Fog_Init(w));
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 800, 1504));
    /* Its owner's map, not the other seat's that is still blank. */
    for (int i = 0; i < w->fog_w * w->fog_h; i++)
        w->fog_layers[1][i] = TAK_FOG_EXPLORED;
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 800, 1504));
    /* The fog cell read is the footprint's middle one, from its origin. */
    int ftx = ((800 - 32 + 8) >> 4), ftz = ((1504 - 32 + 8) >> 4);
    w->fog_layers[1][((ftz >> 1) + 1) * w->fog_w + (ftx >> 1) + 1] = TAK_FOG_UNEXPLORED;
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 800, 1504));
    mv_end();
}

/* Left over open sea, a flyer never lands. It circles the point where
 * it went idle, 160 px out (legacy:24363-24381), and stays a flyer. */
TEST(a_flyer_left_over_open_sea_stays_up) {
    ASSERT_NOT_NULL(mv_island());
    int32_t ax = 0, ay = 0;
    int h = mv_fly_west(800, 0, &ax, &ay);
    ASSERT(h >= 0);
    ASSERT_EQ_INT(UNIT_CMD_NONE, mv_unit(h)->cmd_kind);
    int64_t far2 = 0;
    int landed = 0, circling = 0;
    for (int t = 0; t < 1200; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (!u->flying) landed = 1;
        if (u->air_mode == UNIT_AIR_CIRCLE) circling = 1;
        int64_t d2 = mv_dist2(u, ax, ay);
        if (d2 > far2) far2 = d2;
    }
    const Unit *u = mv_unit(h);
    printf("(farthest %.0f px from where it went idle) ", sqrt((double)far2));
    ASSERT_EQ_INT(0, landed);
    ASSERT(circling);
    ASSERT_EQ_INT(0, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING));
    ASSERT_EQ_INT(1, (int)u->flying);
    ASSERT(u->flight_alt >= 150.0f);
    ASSERT(far2 <= (int64_t)320 * 320);
    mv_end();
}

/* Stopped over the water off the island, a flyer finds dry ground in
 * reach and lands there (legacy:24331-24362). */
TEST(a_flyer_stopped_off_the_shore_lands_on_the_island) {
    ASSERT_NOT_NULL(mv_island());
    int32_t sx = 0, sy = 0;
    int h = mv_fly_west(800, MV_SHORE_TX * 16 - 80, &sx, &sy);
    ASSERT(h >= 0);
    ASSERT(sx < MV_SHORE_TX * 16 - 32);
    int landed_at = -1;
    for (int t = 0; t < 3600 && landed_at < 0; t++) {
        Units_TickEngines();
        if (!mv_unit(h)->flying) landed_at = t;
    }
    const Unit *u = mv_unit(h);
    printf("(down after %d ticks at %d,%d) ", landed_at, (int)u->world_x,
           (int)u->world_y);
    ASSERT(landed_at >= 0);
    mv_run(600);
    u = mv_unit(h);
    ASSERT_EQ_INT(0, (int)u->flying);
    ASSERT(u->flight_alt <= 0.0f);
    ASSERT(mv_lowest_corner(World_Get(), u) >= MV_WATER);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING));
    mv_end();
}

/* Stopped over dry ground, a flyer flies on toward a point 32 px ahead
 * while it is still fast (legacy:24276-24295) and lands where it slows,
 * once, with no search. */
TEST(a_flyer_stopped_over_land_lands_where_it_is) {
    ASSERT_NOT_NULL(mv_island());
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2300, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, 2900, 1500);
    int stopped = 0, searched = 0, landed_at = -1;
    int32_t sx = 0, sy = 0;
    for (int t = 0; t < 4000 && landed_at < 0; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (!stopped && u->flying && u->flight_alt >= 21.5f) {
            Units_OrderStop(h);
            stopped = 1;
            sx = u->world_x;
            sy = u->world_y;
        }
        if (u->air_mode == UNIT_AIR_SPOT || u->air_mode == UNIT_AIR_CIRCLE)
            searched = 1;
        if (stopped && !u->flying) landed_at = t;
    }
    const Unit *u = mv_unit(h);
    printf("(down %.0f px past the stop) ", sqrt((double)mv_dist2(u, sx, sy)));
    ASSERT(stopped);
    ASSERT(landed_at >= 0);
    ASSERT_EQ_INT(0, searched);
    ASSERT(u->world_x > sx);
    ASSERT(mv_dist2(u, sx, sy) <= (int64_t)48 * 48);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING));
    mv_end();
}

/* A flyer that crosses the shore keeps its height and comes to its cruise
 * height over the new floor at its climb, a quarter of its speed and 1 px a
 * frame at the least (legacy:184013-184036). The floor steps 40 px up here. */
TEST(a_flyer_keeps_its_height_over_a_step_in_the_ground) {
    ASSERT_NOT_NULL(mv_island());
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, MV_SHORE_TX * 16 - 400, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, MV_SHORE_TX * 16 + 500, 1500);
    float last = 0.0f, worst = -1.0f, bound = 0.0f;
    int up = 0;
    for (int t = 0; t < 900; t++) {
        float speed = mv_unit(h)->cur_speed_ppt;
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        float now = Units_DebugStandHeight(h);
        if (up && u->flying) {
            float d = now > last ? now - last : last - now;
            if (d > worst) worst = d;
            float r = (speed > u->cur_speed_ppt ? speed : u->cur_speed_ppt) * 0.25f;
            if (r > bound) bound = r;
        }
        if (u->flying && u->flight_alt >= 40.0f) up = 1;
        last = now;
    }
    printf("(worst step in a tick: %.2f, a quarter of its speed: %.2f) ", (double)worst,
           (double)bound);
    ASSERT(mv_unit(h)->world_x > MV_SHORE_TX * 16);
    /* The dragon flies fast enough to climb faster than 1 px a frame. */
    ASSERT(worst > 0.51f);
    ASSERT(worst <= bound + 0.01f);
    mv_end();
}

/* BeginLanding starts the descent (legacy:24302), and setSFXoccupy says
 * 5 until the flyer is down: the script's landing loop runs on that 5. */
TEST(a_landing_flyer_is_in_the_air_until_it_is_down) {
    ASSERT_NOT_NULL(mv_island());
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2300, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, 2900, 1500);
    int stopped = 0, descent = 0, not_air = 0, down = 0, began = -1;
    float began_at = -1.0f, last_alt = 0.0f, steepest = 0.0f;
    for (int t = 0; t < 4000 && !down; t++) {
        last_alt = mv_unit(h)->flight_alt;
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (stopped && !u->flying && last_alt - u->flight_alt > steepest)
            steepest = last_alt - u->flight_alt;
        if (!stopped && u->flying && u->flight_alt >= 60.0f) {
            Units_OrderStop(h);
            stopped = 1;
        }
        if (!stopped || u->flying) continue;
        if (began < 0) {
            began = Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING);
            began_at = u->flight_alt;
        }
        if (u->flight_alt <= 0.0f) {
            down = 1;
        } else {
            descent++;
            if (u->sfx_occupy != 5) not_air++;
        }
    }
    mv_run(1);
    const Unit *u = mv_unit(h);
    printf("(landing began %.0f px up, %d of %d descent ticks not in the air, "
           "down %.2f px a tick at most) ", (double)began_at, not_air, descent,
           (double)steepest);
    ASSERT(down);
    /* Onto the ground beneath it, it comes down at twice its climb
     * (legacy:184019-184023). */
    ASSERT(steepest >= 0.99f);
    ASSERT_EQ_INT(1, began);
    ASSERT(began_at > 40.0f);
    ASSERT(descent > 0);
    ASSERT_EQ_INT(0, not_air);
    /* Down on dry ground it is told 1. */
    ASSERT_EQ_INT(1, (int)u->sfx_occupy);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING));
    mv_end();
}

/* The search draws from the simulation's generator, so the same game
 * lands the flyer on the same spot. */
TEST(the_landing_search_repeats_exactly) {
    int32_t end_x[2], end_y[2];
    uint32_t rand_state[2];
    for (int run = 0; run < 2; run++) {
        ASSERT_NOT_NULL(mv_island());
        int32_t sx = 0, sy = 0;
        int h = mv_fly_west(800, MV_SHORE_TX * 16 - 80, &sx, &sy);
        ASSERT(h >= 0);
        mv_run(2400);
        end_x[run] = mv_unit(h)->world_x;
        end_y[run] = mv_unit(h)->world_y;
        rand_state[run] = World_RandState();
        mv_end();
    }
    ASSERT_EQ_INT(end_x[0], end_x[1]);
    ASSERT_EQ_INT(end_y[0], end_y[1]);
    ASSERT_EQ_INT((int)rand_state[0], (int)rand_state[1]);
}

/* A search may make for sea its side has never explored, which passes
 * untested (legacy:220095-220102), but the flyer looks again where it
 * arrives, ground its own sight has explored, and never lands in water. */
TEST(a_flyer_never_lands_on_sea_it_had_not_explored) {
    GameWorld *w = mv_island();
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_INT(0, Fog_Init(w));
    /* Aloft it sees twice this, 7 whole cells, 224 px, near the 230 px the
     * case was built on. */
    ((UnitDef *)Units_GetDef(MV_FLY_DRAG))->sight_distance = 115;
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2600, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, 800, 1500);
    int flew = 0, unseen_wet = 0, landings = 0, wet = 0;
    int32_t sx = -1, sy = -1;
    for (int t = 0; t < 7200; t++) {
        Units_TickEngines();
        /* The battle loop stamps a seat's sight every 12 ticks. */
        if ((t + 1) % 12 == 0) Fog_Update(w, 1);
        const Unit *u = mv_unit(h);
        if (u->flying) flew = 1;
        if (u->air_mode == UNIT_AIR_SPOT && (u->air_x != sx || u->air_y != sy)) {
            sx = u->air_x;
            sy = u->air_y;
            int tx = (sx - 32 + 8) >> 4, ty = (sy - 32 + 8) >> 4;
            if (sx < MV_SHORE_TX * 16 - 64 &&
                Fog_StateAtForPlayer(w, 1, ((tx >> 1) + 1) * TAK_FOG_CELL_PX,
                                     ((ty >> 1) + 1) * TAK_FOG_CELL_PX) ==
                    TAK_FOG_UNEXPLORED)
                unseen_wet++;
        }
        if (flew && !u->flying) {
            landings++;
            if (mv_lowest_corner(w, u) < MV_WATER) wet++;
            flew = 0;
        }
    }
    printf("(%d searches made for unexplored sea, %d landings) ", unseen_wet,
           landings);
    ASSERT(unseen_wet > 0);
    ASSERT_EQ_INT(0, wet);
    ASSERT_EQ_INT(landings, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING));
    mv_end();
}

/* Over the sea a flyer cruises cruisealt over the water, not over the
 * sea floor (legacy:190499-190507). Over land nothing changes. */
TEST(a_flyer_cruises_over_the_sea_not_the_sea_floor) {
    GameWorld *w = mv_island();
    ASSERT_NOT_NULL(w);
    int32_t ax = 0, ay = 0;
    int h = mv_fly_west(800, 0, &ax, &ay);
    ASSERT(h >= 0);
    const Unit *u = mv_unit(h);
    ASSERT_EQ_INT(1, (int)u->flying);
    int ground = Terrain_SampleHeight(w, u->world_x, u->world_y);
    printf("(sea floor %d, sea %d, stands at %.0f, drawn at %.0f) ", ground,
           MV_WATER, (double)Units_DebugStandHeight(h),
           (double)((float)ground + Units_DrawnAlt(w, u)));
    ASSERT(ground < MV_WATER);
    ASSERT(Units_DebugStandHeight(h) >= (float)(MV_WATER + 150));
    ASSERT((float)ground + Units_DrawnAlt(w, u) >= (float)(MV_WATER + 150));
    /* On the island a landed flyer stands on the ground. */
    int down = Units_Spawn(MV_FLY_DRAG, 1, 0, 2600, 900);
    ASSERT(down >= 0);
    mv_run(2);
    ASSERT_EQ_INT(MV_ISLAND, (int)Units_DebugStandHeight(down));
    ASSERT(Units_DrawnAlt(w, mv_unit(down)) == 0.0f);
    mv_end();
}

/* A ship is drawn with its origin its waterline under the sea and an
 * upright hover unit wades the same way, neither under the ground; a
 * hover that is not upright, the Rictus, rides the surface
 * (legacy:234194-234212); a land unit stands on the sea floor
 * (legacy:234287-234330). */
TEST(a_ship_is_drawn_at_its_waterline_not_on_the_sea_floor) {
    GameWorld *w = mv_sea();
    ASSERT_NOT_NULL(w);
    UnitDef defs[MV_DEF_SEA_COUNT];
    for (int i = 0; i < MV_DEF_SEA_COUNT; i++) defs[i] = *Units_GetDef(i);
    defs[MV_DEF_GALLEY].floater = 1;
    defs[MV_DEF_GALLEY].waterline = 5;
    defs[MV_DEF_KNIGHT].can_hover = 1;
    defs[MV_DEF_KNIGHT].upright = 1;
    defs[MV_DEF_KNIGHT].waterline = 40;
    defs[MV_DEF_HORSE].can_hover = 1;
    defs[MV_DEF_HORSE].upright = 0;
    defs[MV_DEF_HORSE].waterline = 40;
    ASSERT_EQ_INT(MV_DEF_SEA_COUNT, Units_DebugSetDefs(defs, MV_DEF_SEA_COUNT));
    int ship = Units_Spawn(MV_DEF_GALLEY, 1, 0, 1500, 1500);
    int wader = Units_Spawn(MV_DEF_KNIGHT, 1, 0, 1700, 1500);
    int walker = Units_Spawn(MV_DEF_WALKER, 1, 0, 1900, 1500);
    int skimmer = Units_Spawn(MV_DEF_HORSE, 1, 0, 2100, 1500);
    ASSERT(ship >= 0 && wader >= 0 && walker >= 0 && skimmer >= 0);
    /* Each ground: the deep sea, the shallows, dry land. */
    static const int ground[3] = { MV_SEABED, MV_WATER - 10, MV_WATER + 10 };
    static const int ship_at[3] = { MV_WATER - 5, MV_WATER - 5, MV_WATER + 10 };
    static const int wader_at[3] = { MV_WATER - 40, MV_WATER - 10, MV_WATER + 10 };
    static const int skim_at[3] = { MV_WATER, MV_WATER, MV_WATER + 10 };
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    for (int k = 0; k < 3; k++) {
        memset(w->tnt.heightmap, ground[k], hn);
        float g = (float)ground[k];
        printf("(ground %d: ship %.0f, wader %.0f) ", ground[k],
               (double)(g + Units_DrawnAlt(w, mv_unit(ship))),
               (double)(g + Units_DrawnAlt(w, mv_unit(wader))));
        ASSERT_EQ_INT(ship_at[k], (int)(g + Units_DrawnAlt(w, mv_unit(ship))));
        ASSERT_EQ_INT(wader_at[k], (int)(g + Units_DrawnAlt(w, mv_unit(wader))));
        ASSERT_EQ_INT(skim_at[k], (int)(g + Units_DrawnAlt(w, mv_unit(skimmer))));
        /* and its shots and flames leave from the same height. */
        ASSERT_EQ_INT(skim_at[k], (int)Units_DebugStandHeight(skimmer));
        ASSERT(Units_DrawnAlt(w, mv_unit(walker)) == 0.0f);
    }
    mv_end();
}

/* A script's IN_WATER reads 1 for a mover standing below the sea, the
 * wader at its waterline among them, and 0 on dry land or for a
 * building (legacy:185197-185206, legacy:223296-223299). The Mer
 * Warrior swims on it. */
TEST(a_unit_under_the_sea_tells_its_script_it_is_in_water) {
    GameWorld *w = mv_sea();
    ASSERT_NOT_NULL(w);
    UnitDef defs[MV_DEF_SEA_COUNT];
    for (int i = 0; i < MV_DEF_SEA_COUNT; i++) defs[i] = *Units_GetDef(i);
    defs[MV_DEF_KNIGHT].can_hover = 1;
    defs[MV_DEF_KNIGHT].upright = 1;
    defs[MV_DEF_KNIGHT].waterline = 26;
    ASSERT_EQ_INT(MV_DEF_SEA_COUNT, Units_DebugSetDefs(defs, MV_DEF_SEA_COUNT));
    int wader = Units_Spawn(MV_DEF_KNIGHT, 1, 0, 1500, 1500);
    int walker = Units_Spawn(MV_DEF_WALKER, 1, 0, 1700, 1500);
    int hut = Units_Spawn(MV_DEF_HUT, 1, 0, 1900, 1500);
    ASSERT(wader >= 0 && walker >= 0 && hut >= 0);
    enum { IN_WATER = 28 };
    /* The deep sea, the shallows, dry land. */
    static const int ground[3] = { MV_SEABED, MV_WATER - 10, MV_WATER + 10 };
    static const int wet[3] = { 1, 1, 0 };
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    for (int k = 0; k < 3; k++) {
        memset(w->tnt.heightmap, ground[k], hn);
        printf("(ground %d: wader %d, walker %d, hut %d) ", ground[k],
               (int)Units_DebugScriptPort(wader, IN_WATER),
               (int)Units_DebugScriptPort(walker, IN_WATER),
               (int)Units_DebugScriptPort(hut, IN_WATER));
        ASSERT_EQ_INT(wet[k], (int)Units_DebugScriptPort(wader, IN_WATER));
        ASSERT_EQ_INT(wet[k], (int)Units_DebugScriptPort(walker, IN_WATER));
        ASSERT_EQ_INT(0, (int)Units_DebugScriptPort(hut, IN_WATER));
    }
    mv_end();
}

/* A building whose yard has no ground cell stands at its waterline over
 * the sea and on dry ground elsewhere, drawn and shot at, and one with
 * ground cells on the sea floor (legacy:218971-218975). */
TEST(a_building_on_a_water_yard_floats_at_its_waterline) {
    GameWorld *w = mv_sea();
    ASSERT_NOT_NULL(w);
    UnitDef defs[MV_DEF_SEA_COUNT];
    for (int i = 0; i < MV_DEF_SEA_COUNT; i++) defs[i] = *Units_GetDef(i);
    defs[MV_DEF_HUT].bmcode = 0;
    defs[MV_DEF_HUT].waterline = 1;
    ASSERT_EQ_INT(MV_DEF_SEA_COUNT, Units_DebugSetDefs(defs, MV_DEF_SEA_COUNT));
    ASSERT_EQ_INT(0, Units_DebugSetYardmap(MV_DEF_HUT, "w"));
    ASSERT_EQ_INT(0, Units_DebugSetYardmap(MV_DEF_YARD, "o"));
    int tower = Units_Spawn(MV_DEF_HUT, 1, 0, 1500, 1500);
    int yard = Units_Spawn(MV_DEF_YARD, 1, 0, 1800, 1500);
    ASSERT(tower >= 0 && yard >= 0);
    /* The deep sea, then dry land. */
    static const int ground[2] = { MV_SEABED, MV_WATER + 10 };
    static const int drawn_at[2] = { MV_WATER - 1, MV_WATER + 10 };
    static const int stands_at[2] = { MV_WATER, MV_WATER + 10 };
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    for (int k = 0; k < 2; k++) {
        memset(w->tnt.heightmap, ground[k], hn);
        float g = (float)ground[k];
        printf("(ground %d: tower drawn %.0f, stands %.0f) ", ground[k],
               (double)(g + Units_DrawnAlt(w, mv_unit(tower))),
               (double)Units_DebugStandHeight(tower));
        ASSERT_EQ_INT(drawn_at[k], (int)(g + Units_DrawnAlt(w, mv_unit(tower))));
        ASSERT_EQ_INT(drawn_at[k], (int)Units_SiteHeight(w, MV_DEF_HUT, 1500, 1500));
        ASSERT_EQ_INT(stands_at[k], (int)Units_DebugStandHeight(tower));
        ASSERT(Units_DrawnAlt(w, mv_unit(yard)) == 0.0f);
        ASSERT_EQ_INT(ground[k], (int)Units_DebugStandHeight(yard));
    }
    mv_end();
}

/* ── Hover attack ────────────────────────────────────────────────────── */

enum { MV_HOVER_HARPY = MV_DEF_COUNT, MV_HOVER_POST, MV_HOVER_COUNT };

/* The Harpy with its hoverattack keys, hoverattack = 1 and
 * hoverattackdistance = 200 from units/zonharp.fbi, and a weapon of its
 * 300 px reach that fires a slow shot every two seconds. Also a post with
 * health enough to outlast a flock's shots. */
static int mv_add_hover_harpy(void) {
    UnitDef defs[MV_HOVER_COUNT];
    for (int i = 0; i < MV_DEF_COUNT; i++) defs[i] = *Units_GetDef(i);
    UnitDef *d = &defs[MV_HOVER_HARPY];
    mv_fill_def(d, "TESTHARPY", "", 3.5f, 913);
    strncpy(d->category, "TEST FLY", sizeof(d->category) - 1);
    d->acceleration = 0.25f;
    d->brake_rate = 0.25f;
    d->turn_rate = 300.0f;
    d->footprint_x = 2;
    d->footprint_z = 2;
    d->can_fly = 1;
    d->cruise_alt = 200;
    d->max_water_depth = 0;
    d->min_water_depth = -10000;
    d->hover_attack = 1;
    d->hover_attack_dist = 200;
    d->hover_attack_alt = 200;
    d->num_weapons = 1;
    strncpy(d->weapons[0].name, "TESTSPIT", sizeof(d->weapons[0].name) - 1);
    d->weapons[0].range = 300;
    d->weapons[0].damage = 1;
    d->weapons[0].reload_ticks = 120;
    d->weapons[0].velocity_pps = 300;
    mv_fill_def(&defs[MV_HOVER_POST], "TESTPOST", "TESTBIG", 1.4f, 1000000);
    if (Units_DebugSetDefs(defs, MV_HOVER_COUNT) != MV_HOVER_COUNT) return -1;
    static const uint32_t ret[] = { 0x10065000u };
    static const char *const names[] = { "BeginFlight", "BeginLanding" };
    static const uint32_t offsets[] = { 0, 0 };
    if (Units_DebugSetDefScript(MV_HOVER_HARPY, ret, 1, names, offsets, 2) != 0)
        return -1;
    return MV_HOVER_HARPY;
}

/* Others of the flock within r px of unit h[i]. */
static int mv_near_count(const int *h, int n, int i, int r) {
    int c = 0;
    for (int j = 0; j < n; j++) {
        if (j == i) continue;
        const Unit *b = mv_unit(h[j]);
        if (mv_dist2(mv_unit(h[i]), b->world_x, b->world_y) <= (int64_t)r * r)
            c++;
    }
    return c;
}

/* Twelve Harpies sent onto one still enemy. Each closes to 360 px, then
 * holds its own bearing 200 px out and, after a shot of its lands, one
 * time in two flies to a bearing drawn at random (legacy:30188-30455),
 * so the flock spreads round the target rather than stacking at the
 * edge of its reach. */
TEST(a_hover_flock_spreads_round_a_still_target) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_hover_harpy();
    ASSERT(harpy >= 0);
    int post = Units_Spawn(MV_HOVER_POST, 0, 0, 1900, 1600);
    ASSERT(post >= 0);
    Units_DebugSetAggro(post, UNIT_AGGRO_PASSIVE);
    #define MV_HOVER_N 12
    int h[MV_HOVER_N];
    for (int i = 0; i < MV_HOVER_N; i++) {
        h[i] = Units_Spawn(harpy, 1, 0, 1000 + (i % 4) * 64, 1500 + (i / 4) * 64);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    for (int i = 0; i < MV_HOVER_N; i++) ASSERT(Units_OrderAttack(h[i], post));
    int64_t near_sum = 0, samples = 0, on_ring = 0, attacking = 0;
    for (int t = 0; t < 5400; t++) {
        Units_TickEngines();
        if (t < 1800 || t % 30 != 0) continue;
        const Unit *p = mv_unit(post);
        for (int i = 0; i < MV_HOVER_N; i++) {
            const Unit *a = mv_unit(h[i]);
            near_sum += mv_near_count(h, MV_HOVER_N, i, 50);
            samples++;
            if (a->target != post) continue;
            attacking++;
            int64_t d2 = mv_dist2(a, p->world_x, p->world_y);
            if (d2 >= 170 * 170 && d2 <= 240 * 240) on_ring++;
        }
    }
    int octant[8] = { 0 }, still = 0, sectors = 0;
    const Unit *p = mv_unit(post);
    for (int i = 0; i < MV_HOVER_N; i++) {
        const Unit *a = mv_unit(h[i]);
        if (a->target != post) continue;
        still++;
        float ang = atan2f((float)(a->world_y - p->world_y),
                           (float)(a->world_x - p->world_x));
        int k = (int)floorf((ang + 3.14159265f) / 0.78539816f) & 7;
        octant[k]++;
    }
    for (int k = 0; k < 8; k++) sectors += octant[k] ? 1 : 0;
    double near_avg = samples ? (double)near_sum / (double)samples : 0.0;
    printf("(%.2f others within 50 px on average, %.0f%% of attacking "
           "samples 170 to 240 px out, %d still attacking over %d of 8 "
           "octants) ", near_avg,
           attacking ? 100.0 * (double)on_ring / (double)attacking : 0.0,
           still, sectors);
    ASSERT(attacking > 0);
    ASSERT(on_ring * 4 >= attacking * 3);
    ASSERT(near_avg < 1.0);
    ASSERT(still >= 6);
    ASSERT(sectors >= 5);
    #undef MV_HOVER_N
    mv_end();
}

/* A Harpy sent to attack a point on the ground from 600 px east holds
 * its bearing at its hoverattackdistance, 200 px plus rand(8) - 3, not
 * at its weapon's 300 px reach, and fires from there
 * (legacy:30254-30293). */
TEST(a_hover_attacker_holds_its_bearing_off_a_ground_point) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_hover_harpy();
    ASSERT(harpy >= 0);
    int h = Units_Spawn(harpy, 1, 0, 2100, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderAttackGround(h, 1500, 1500));
    int shots = 0, held = 0, samples = 0;
    int64_t far2 = 0, near2 = INT64_MAX;
    for (int t = 0; t < 2400; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->weapon_state[0].cooldown_ticks == 120) shots++;
        if (t < 900) continue;
        int64_t d2 = mv_dist2(u, 1500, 1500);
        if (d2 > far2) far2 = d2;
        if (d2 < near2) near2 = d2;
        samples++;
        if (u->world_x > 1500 && abs(u->world_y - 1500) < 70) held++;
    }
    printf("(%d shots, %.0f to %.0f px from the point, east of it %d of %d "
           "ticks) ", shots, sqrt((double)near2), sqrt((double)far2), held,
           samples);
    ASSERT(shots >= 5);
    /* Its distance is kept while within 16 px of 200 plus rand(8) - 3,
     * and it glides a little past where it was kept. */
    ASSERT(near2 >= 176 * 176);
    ASSERT(far2 <= 212 * 212);
    ASSERT_EQ_INT(samples, held);
    mv_end();
}

/* A Harpy on a walker that walks away fires as it follows, since the
 * hover attack sets its weapons on the target and moves the flyer by
 * its own script (legacy:30214-30240, legacy:30295-30352). */
TEST(a_hover_attacker_fires_as_it_flies) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_hover_harpy();
    ASSERT(harpy >= 0);
    int post = Units_Spawn(MV_HOVER_POST, 0, 0, 1300, 1500);
    ASSERT(post >= 0);
    Units_DebugSetAggro(post, UNIT_AGGRO_PASSIVE);
    int h = Units_Spawn(harpy, 1, 0, 1000, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderAttack(h, post));
    ASSERT(Units_OrderMove(post, 2800, 1500));
    int shots = 0, on_the_move = 0;
    for (int t = 0; t < 2400; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->weapon_state[0].cooldown_ticks != 120) continue;
        shots++;
        if (u->cur_speed_ppt != 0.0f) on_the_move++;
    }
    printf("(%d shots, %d of them on the move) ", shots, on_the_move);
    ASSERT(shots >= 6);
    ASSERT(on_the_move * 2 >= shots);
    mv_end();
}

/* Crowded at its point, a hover attacker steps out
 * (rand(10) + rand(10) + rand(10) + footprint) * 16 px, further than the
 * (rand(15) + footprint) * 16 of other missions, and gives the attack up
 * once rand(5) + 1 + rand(5) is under its step outs
 * (legacy:30636-30705). Eight Harpies far apart are held crowded
 * while they hold their points. */
TEST(a_crowded_hover_attacker_steps_out_far_and_gives_up) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_hover_harpy();
    ASSERT(harpy >= 0);
    #define MV_CROWD_N 8
    int h[MV_CROWD_N], legs[MV_CROWD_N] = { 0 }, ended_at[MV_CROWD_N];
    for (int i = 0; i < MV_CROWD_N; i++) {
        h[i] = Units_Spawn(harpy, 1, 0, 400 + (i % 4) * 700, 700 + (i / 4) * 1200);
        ASSERT(h[i] >= 0);
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
        ASSERT(Units_OrderAttackGround(h[i], mv_unit(h[i])->world_x + 300,
                                                 mv_unit(h[i])->world_y));
        ended_at[i] = -1;
    }
    double len_sum = 0.0;
    int len_n = 0, len_max = 0;
    for (int t = 0; t < 12000; t++) {
        for (int i = 0; i < MV_CROWD_N; i++) {
            Unit *u = (Unit *)mv_unit(h[i]);   /* test-only mutation */
            if (u->hover_state == UNIT_HOVER_WAIT) u->air_crowd = 10;
        }
        Units_TickEngines();
        for (int i = 0; i < MV_CROWD_N; i++) {
            const Unit *u = mv_unit(h[i]);
            if (u->air_mode == UNIT_AIR_STEP && !legs[i]) {
                double len = sqrt((double)mv_dist2(u, u->air_x, u->air_y));
                len_sum += len;
                len_n++;
                if ((int)len > len_max) len_max = (int)len;
            }
            legs[i] = u->air_mode == UNIT_AIR_STEP;
            if (ended_at[i] < 0 && u->cmd_kind != UNIT_CMD_ATTACK_GROUND)
                ended_at[i] = t;
        }
    }
    int ended = 0;
    for (int i = 0; i < MV_CROWD_N; i++) ended += ended_at[i] >= 0;
    printf("(%d step outs, %.0f px on average, longest %d px, %d of %d "
           "attacks given up) ", len_n, len_n ? len_sum / len_n : 0.0,
           len_max, ended, MV_CROWD_N);
    ASSERT(len_n >= 2 * MV_CROWD_N);
    ASSERT(len_sum / len_n > 200.0);
    ASSERT_EQ_INT(MV_CROWD_N, ended);
    #undef MV_CROWD_N
    mv_end();
}

/* The Sky Knight from units/tarknigh.fbi in the Harpy's slot: its
 * flight numbers, hoverattackdistance 175 and a 600 px weapon. */
static int mv_add_sky_knight(void) {
    if (mv_add_hover_harpy() < 0) return -1;
    UnitDef defs[MV_HOVER_COUNT];
    for (int i = 0; i < MV_HOVER_COUNT; i++) defs[i] = *Units_GetDef(i);
    UnitDef *d = &defs[MV_HOVER_HARPY];
    d->max_velocity = 4.5f;
    d->acceleration = 0.5f;
    d->brake_rate = 0.15f;
    d->turn_rate = 200.0f;
    d->footprint_x = 4;
    d->footprint_z = 4;
    d->cruise_alt = 150;
    d->hover_attack_dist = 175;
    d->hover_attack_alt = 150;
    d->weapons[0].range = 600;
    d->weapons[0].reload_ticks = 180;
    if (Units_DebugSetDefs(defs, MV_HOVER_COUNT) != MV_HOVER_COUNT) return -1;
    static const uint32_t ret[] = { 0x10065000u };
    static const char *const names[] = { "BeginFlight", "BeginLanding" };
    static const uint32_t offsets[] = { 0, 0 };
    if (Units_DebugSetDefScript(MV_HOVER_HARPY, ret, 1, names, offsets, 2) != 0)
        return -1;
    return MV_HOVER_HARPY;
}

/* A Sky Knight holds its point off a walker that then walks at it and on
 * under it. The point stays where it was picked and the knight flies
 * turned onto the walker, so it backs off no faster than its creep, about
 * 0.42 px a frame, and is never carried back at the walker's pace
 * (legacy:190495-190496, legacy:183992-184004). */
TEST(a_walker_does_not_push_a_hover_attacker_back) {
    ASSERT_NOT_NULL(mv_world());
    int knight = mv_add_sky_knight();
    ASSERT(knight >= 0);
    int post = Units_Spawn(MV_HOVER_POST, 0, 0, 1700, 1500);
    int h = Units_Spawn(knight, 1, 0, 1000, 1500);
    ASSERT(post >= 0 && h >= 0);
    Units_DebugSetAggro(post, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderAttack(h, post));
    mv_run(900);
    ASSERT(Units_OrderMove(post, 300, 1500));
    float back_max = 0.0f;
    int64_t nearest2 = INT64_MAX, point_far2 = 0;
    const Unit *u = mv_unit(h);
    float px = (float)u->world_x + u->subpixel_x;
    float py = (float)u->world_y + u->subpixel_y;
    for (int t = 0; t < 1200; t++) {
        Units_TickEngines();
        u = mv_unit(h);
        float x = (float)u->world_x + u->subpixel_x;
        float y = (float)u->world_y + u->subpixel_y;
        float back = -((x - px) * sinf(u->heading) - (y - py) * cosf(u->heading));
        if (u->flying && back > back_max) back_max = back;
        px = x;
        py = y;
        const Unit *p = mv_unit(post);
        int64_t d2 = mv_dist2(u, p->world_x, p->world_y);
        if (d2 < nearest2) nearest2 = d2;
        /* Its point is a place on the map near it, not an offset. */
        if (u->hover_state != UNIT_HOVER_NONE) {
            int64_t pd2 = mv_dist2(u, u->hover_x, u->hover_y);
            if (pd2 > point_far2) point_far2 = pd2;
        }
    }
    printf("(backed off at up to %.2f px a tick, came within %.0f px of the "
           "walker, still on it %d) ", (double)back_max, sqrt((double)nearest2),
           mv_unit(h)->target == post);
    ASSERT(back_max <= 0.23f);
    ASSERT(nearest2 < 120 * 120);
    ASSERT(point_far2 < 500 * 500);
    ASSERT_EQ_INT(post, (int)mv_unit(h)->target);
    mv_end();
}

/* One Harpy on a still post for two minutes: the flights it makes to a
 * bearing drawn at random, and the shots it fires. A flight takes over
 * 20 s, so a minute holds two to four by the draws. */
static int mv_hover_round_flights(int damage, int *shots) {
    if (!mv_world()) return -1;
    int harpy = mv_add_hover_harpy();
    if (harpy < 0) { mv_end(); return -1; }
    ((UnitDef *)Units_GetDef(harpy))->weapons[0].damage = damage;  /* test-only */
    int post = Units_Spawn(MV_HOVER_POST, 0, 0, 1900, 1600);
    int h = Units_Spawn(harpy, 1, 0, 1400, 1500);
    if (post < 0 || h < 0) { mv_end(); return -1; }
    Units_DebugSetAggro(post, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    if (!Units_OrderAttack(h, post)) { mv_end(); return -1; }
    int flights = 0, was = 0;
    *shots = 0;
    for (int t = 0; t < 7200; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->weapon_state[0].cooldown_ticks == 120) (*shots)++;
        int round = u->hover_state == UNIT_HOVER_ROUND;
        if (round && !was) flights++;
        was = round;
    }
    mv_end();
    return flights;
}

/* A shot that lands without hurting the other side wakes the attack, and
 * one time in two the flyer then flies round a still target. A shot
 * that hurts the other side more than twice its own raises another
 * event, which the attack does not wake on (legacy:15038-15060,
 * legacy:30616-30635). */
TEST(a_hover_attacker_flies_round_a_target_its_shots_do_not_hurt) {
    int harmless_shots = 0, harmful_shots = 0;
    int harmless = mv_hover_round_flights(0, &harmless_shots);
    int harmful = mv_hover_round_flights(1, &harmful_shots);
    printf("(%d flights round it in %d harmless shots, %d in %d that "
           "hurt) ", harmless, harmless_shots, harmful, harmful_shots);
    ASSERT(harmless_shots >= 10);
    ASSERT(harmful_shots >= 10);
    ASSERT(harmless >= 3);
    ASSERT_EQ_INT(0, harmful);
}


/* The hover harpy turned into a Dirigible: no hoverattack, the original's
 * Dropped bomb, weaponvelocity 15 and range 200 (units/verball.fbi). */
static int mv_add_dirigible(int hover) {
    int harpy = mv_add_hover_harpy();
    if (harpy < 0) return -1;
    UnitDef *d = (UnitDef *)Units_GetDef(harpy);   /* test-only */
    d->hover_attack = (uint8_t)hover;
    d->weapons[0].range = 200;
    d->weapons[0].velocity_pps = 15;
    d->weapons[0].dropped = 1;
    d->weapons[0].gravity_adjust = 1.0f;
    return harpy;
}

/* A flyer without hoverattack attacks in runs: at the target, on past it
 * three times its range, off to one side and round again
 * (legacy:28630-28925). It never holds off its target. */
TEST(a_flyer_without_hoverattack_attacks_in_runs) {
    ASSERT_NOT_NULL(mv_world());
    int ball = mv_add_dirigible(0);
    ASSERT(ball >= 0);
    int h = Units_Spawn(ball, 1, 0, 2100, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderAttackGround(h, 1500, 1500));
    int passes = 0, over = 0, beyond = 0, held = 0, still = 0;
    for (int t = 0; t < 7200; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        int64_t d2 = mv_dist2(u, 1500, 1500);
        if (d2 < 60 * 60 && !over) { passes++; over = 1; }
        if (d2 > 120 * 120) over = 0;
        if (d2 > 400 * 400 && passes > 0) beyond = 1;
        if (t > 1200 && u->flying && u->cur_speed_ppt <= 0.0f) still++;
        if (t > 1200 && d2 > 150 * 150 && d2 < 260 * 260 && u->cur_speed_ppt <= 0.0f) held++;
    }
    printf("(%d passes over the point, %d ticks still, past it %d) ", passes, still, beyond);
    ASSERT(passes >= 2);
    ASSERT(beyond);
    ASSERT_EQ_INT(0, held);
    mv_end();
}

/* A Dirigible's run at a point in a corner of the map keeps its legs a
 * turning circle inside the edges, so it never flies off the map. */
TEST(a_flyer_on_an_attack_run_stays_on_the_map) {
    static const int32_t aims[2][2] = { { 60, 60 }, { 3012, 1500 } };
    int32_t lo = INT32_MAX, hi = INT32_MIN;
    for (int a = 0; a < 2; a++) {
        ASSERT_NOT_NULL(mv_world());
        int ball = mv_add_dirigible(0);
        ASSERT(ball >= 0);
        UnitDef *d = (UnitDef *)Units_GetDef(ball);   /* test-only */
        d->max_velocity = 1.5f;
        d->turn_rate = 100.0f;
        int h = Units_Spawn(ball, 1, 0, 1500, 1500);
        ASSERT(h >= 0);
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
        ASSERT(Units_OrderAttackGround(h, aims[a][0], aims[a][1]));
        for (int t = 0; t < 10800; t++) {
            Units_TickEngines();
            const Unit *u = mv_unit(h);
            int32_t m = u->world_x < u->world_y ? u->world_x : u->world_y;
            int32_t x = u->world_x > u->world_y ? u->world_x : u->world_y;
            if (m < lo) lo = m;
            if (x > hi) hi = x;
        }
        mv_end();
    }
    printf("(kept between %d and %d px of a 3072 px map) ", lo, hi);
    ASSERT(lo >= 0);
    ASSERT(hi <= MV_TILES * 16);
}

/* A dropped shot leaves level and falls, its run across the ground set
 * so the fall ends on its aim (legacy:246799-246829): from a Dirigible
 * hovering 200 px off a point it lands there in under 2 s. */
TEST(a_dropped_shot_falls_onto_its_aim) {
    ASSERT_NOT_NULL(mv_world());
    int ball = mv_add_dirigible(1);
    ASSERT(ball >= 0);
    int h = Units_Spawn(ball, 1, 0, 2100, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderAttackGround(h, 1500, 1500));
    int landed = 0, life = 0, slot = -1;
    int32_t ex = 0, ey = 0;
    float speed = 0.0f;
    for (int t = 0; t < 3600 && !landed; t++) {
        Units_TickEngines();
        int n = 0;
        const Projectile *ps = Units_GetProjectiles(&n);
        if (slot < 0) {
            for (int i = 0; i < n; i++)
                if (ps[i].alive && ps[i].shooter == h) { slot = i; speed = ps[i].speed_ppt; }
            continue;
        }
        if (slot < n && ps[slot].alive) {
            ex = ps[slot].world_x;
            ey = ps[slot].world_y;
            life++;
        } else {
            landed = 1;
        }
    }
    int64_t dx = ex - 1500, dy = ey - 1500;
    printf("(%.2f px a tick, landed %d ticks on, %.0f px from the aim) ", speed, life,
           sqrt((double)(dx * dx + dy * dy)));
    ASSERT(landed);
    ASSERT(speed > 1.0f);
    ASSERT(life < 140);
    ASSERT(dx * dx + dy * dy <= 24 * 24);
    mv_end();
}

/* A flyer's patrol leg makes for its point (D-049) and it carries its
 * speed round there: the Wisp from units/zonflies.fbi between two points
 * keeps a quarter to under half of its top speed through the reversal,
 * where the original's came down to 0.11 (D-051), and makes its top speed
 * between them. */
TEST(a_patrolling_flyer_carries_its_speed_round_its_points) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    UnitDef *d = (UnitDef *)Units_GetDef(harpy);   /* test-only */
    d->max_velocity = 4.0f;
    d->acceleration = 0.5f;
    d->brake_rate = 0.25f;
    d->turn_rate = 1000.0f;
    d->turn_in_place_rate = 1500.0f;
    int h = Units_Spawn(harpy, 1, 0, 1400, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderPatrol(h, 2000, 1500));
    float top = 0.0f, low = 1e9f;
    for (int t = 0; t < 3600; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->cur_speed_ppt > top) top = u->cur_speed_ppt;
        if (t >= 600 && u->cur_speed_ppt < low) low = u->cur_speed_ppt;
    }
    printf("(top %.2f, slowest %.2f px a tick after 10 s) ", top, low);
    ASSERT(top >= 1.9f);
    ASSERT(low >= top * 0.25f && low <= top * 0.45f);
    mv_end();
}

/* A mission list's `m A, m B` gives B queued behind A, so a flyer keeps
 * flying through A, as in the original (D-018). */
TEST(a_mission_list_takes_a_flyer_through_its_moves) {
    ASSERT_NOT_NULL(mv_world());
    int def = mv_add_harpy();
    ASSERT(def >= 0);
    UnitDef *d = (UnitDef *)Units_GetDef(def);   /* test-only */
    d->max_velocity = 4.0f;
    d->acceleration = 0.5f;
    d->turn_rate = 1000.0f;
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int h = Units_Spawn(def, 1, 0, 800, 1504);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(3, MissionOrders_Give(h, "m 75 94, m 75 119, m 50 119"));
    static const int32_t px[3] = { 1200, 1200, 800 }, py[3] = { 1504, 1904, 1904 };
    int64_t best[3] = { INT64_MAX, INT64_MAX, INT64_MAX };
    float low = 1e9f, top = 0.0f;
    for (int t = 0; t < 2400; t++) {
        MissionScript_Tick();
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->cur_speed_ppt > top) top = u->cur_speed_ppt;
        for (int n = 0; n < 3; n++) {
            int64_t d2 = mv_dist2(u, px[n], py[n]);
            if (d2 < best[n]) best[n] = d2;
            /* By the two points it goes on from. */
            if (n < 2 && d2 <= 160 * 160 && u->cur_speed_ppt < low)
                low = u->cur_speed_ppt;
        }
    }
    printf("(nearest %.0f, %.0f and %.0f px, slowest %.2f of %.2f) ",
           sqrt((double)best[0]), sqrt((double)best[1]), sqrt((double)best[2]),
           (double)low, (double)top);
    ASSERT_EQ_INT(0, MissionOrders_Holds(h));
    for (int n = 0; n < 3; n++) ASSERT(best[n] <= 150 * 150);
    ASSERT(low >= top * 0.5f);
    MissionScript_End();
    mv_end();
}

/* A move a player queues while a list's `m A, m B, m D` runs is kept: the
 * unit goes A, B, the player's C and then D, and stops at D. */
TEST(a_mission_lists_moves_keep_what_the_player_queues) {
    static const int32_t px[4] = { 1200, 1200, 1000, 800 };
    static const int32_t py[4] = { 1504, 1904, 1700, 1904 };
    ASSERT_NOT_NULL(mv_world());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int h = Units_Spawn(MV_DEF_HORSE, 1, 0, 800, 1504);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(3, MissionOrders_Give(h, "m 75 94, m 75 119, m 50 119"));
    MissionScript_Tick();
    UnitMoveLeg leg;
    memset(&leg, 0, sizeof leg);
    leg.kind = UNIT_LEG_MOVE;
    leg.x = px[2];
    leg.y = py[2];
    ASSERT(Units_OrderLeg(h, &leg, 1));
    const Unit *u = mv_unit(h);
    int32_t gx = u->cmd_x, gy = u->cmd_y;
    int seen = 1, order = gx == px[0] && gy == py[0];
    for (int t = 0; t < 4000; t++) {
        MissionScript_Tick();
        Units_TickEngines();
        u = mv_unit(h);
        if (u->cmd_kind == UNIT_CMD_NONE && u->leg_count == 0 &&
            !MissionOrders_Running(h)) break;
        if (u->cmd_kind != UNIT_CMD_NONE && (u->cmd_x != gx || u->cmd_y != gy)) {
            gx = u->cmd_x;
            gy = u->cmd_y;
            if (seen >= 4 || gx != px[seen] || gy != py[seen]) order = 0;
            seen++;
        }
    }
    int64_t d2 = mv_dist2(u, px[3], py[3]);
    printf("(%d places, in order %d, %.0f px from D at the end) ", seen, order,
           sqrt((double)d2));
    ASSERT_EQ_INT(4, seen);
    ASSERT_EQ_INT(1, order);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)u->cmd_kind);
    ASSERT(d2 <= 12 * 12);
    MissionScript_End();
    mv_end();
}

/* A mission list's patrol points go on the unit as one queued patrol, which
 * it walks round with the place it began, as in the original (D-018). */
TEST(a_mission_lists_patrol_is_one_route_round_its_start) {
    static const struct { const char *list; int n; int32_t x[4], y[4]; int hut; } run[] = {
        { "p 75 94, p 75 119, p 50 119", 3,
          { 1200, 1200, 800 }, { 1504, 1904, 1904 }, -1 },
        { "p 75 94, p 75 119, p 75 119, p 50 119", 4,
          { 1200, 1200, 1200, 800 }, { 1504, 1904, 1904, 1904 }, 1 },
        { "p 75 94, p 75 119, p 50 119, p 75 94", 4,
          { 1200, 1200, 800, 1200 }, { 1504, 1904, 1904, 1504 }, -1 },
    };
    for (int k = 0; k < (int)(sizeof run / sizeof run[0]); k++) {
        ASSERT_NOT_NULL(mv_world());
        ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
        if (run[k].hut >= 0)
            ASSERT(Units_Spawn(MV_DEF_HUT, 1, 0, run[k].x[run[k].hut],
                               run[k].y[run[k].hut]) >= 0);
        int h = Units_Spawn(MV_DEF_HORSE, 1, 0, 800, 1504);
        ASSERT(h >= 0);
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
        int n = run[k].n;
        ASSERT_EQ_INT(n, MissionOrders_Give(h, run[k].list));
        MissionScript_Tick();
        const Unit *u = mv_unit(h);
        /* All of them at once: the first in hand, the rest queued behind. */
        ASSERT_EQ_INT(UNIT_CMD_PATROL, (int)u->cmd_kind);
        ASSERT_EQ_INT(run[k].x[0], u->cmd_x);
        ASSERT_EQ_INT(run[k].y[0], u->cmd_y);
        ASSERT_EQ_INT(n - 1, (int)u->leg_count);
        for (int i = 1; i < n; i++) {
            ASSERT_EQ_INT(UNIT_LEG_PATROL, (int)u->legs[i - 1].kind);
            ASSERT_EQ_INT(run[k].x[i], u->legs[i - 1].x);
            ASSERT_EQ_INT(run[k].y[i], u->legs[i - 1].y);
        }
        ASSERT_EQ_INT(0, MissionOrders_Running(h));
        ASSERT_EQ_INT(1, MissionOrders_Holds(h));
        /* The route is its points and then the place it began, each place the
         * unit makes for in turn, equal points in a row as one. */
        int32_t ex[5], ey[5];
        int en = 0;
        for (int i = 0; i <= n; i++) {
            int32_t x = i < n ? run[k].x[i] : 800, y = i < n ? run[k].y[i] : 1504;
            int nx = i + 1 <= n ? i + 1 : 0;
            if (x != (nx < n ? run[k].x[nx] : 800) || y != (nx < n ? run[k].y[nx] : 1504)) {
                ex[en] = x;
                ey[en++] = y;
            }
        }
        int32_t gx = u->cmd_x, gy = u->cmd_y;
        int seen = 1, order = gx == ex[0] && gy == ey[0], round_ticks = 0, kept = 1;
        int64_t worst = 0, at = INT64_MAX;
        for (int t = 0; t < 9000 && seen <= 2 * en; t++) {
            MissionScript_Tick();
            Units_TickEngines();
            u = mv_unit(h);
            int64_t d2 = mv_dist2(u, gx, gy);
            if (d2 < at) at = d2;
            if (u->cmd_x != gx || u->cmd_y != gy) {
                int on_hut = run[k].hut >= 0 && gx == run[k].x[run[k].hut] &&
                             gy == run[k].y[run[k].hut];
                if (!on_hut && at > worst) worst = at;
                at = INT64_MAX;
                gx = u->cmd_x;
                gy = u->cmd_y;
                if (gx != ex[seen % en] || gy != ey[seen % en]) order = 0;
                seen++;
                round_ticks = t + 1;
            }
            if (u->cmd_kind != UNIT_CMD_PATROL || u->leg_count != n - 1) kept = 0;
        }
        printf("(%d points: %d places in %d ticks, worst %.0f px off one) ", n, seen,
               round_ticks, sqrt((double)worst));
        ASSERT_EQ_INT(2 * en + 1, seen);
        ASSERT_EQ_INT(1, order);
        ASSERT(worst <= 12 * 12);
        ASSERT_EQ_INT(1, kept);
        MissionScript_End();
        mv_end();
    }
    /* 39 points round a square, more than the unit's queue holds: the list
     * keeps the rest and the unit still goes round every one in order. */
    enum { LONG = 39 };
    int32_t lx[LONG], ly[LONG];
    char list[LONG * 12];
    int len = 0;
    for (int i = 0; i < LONG; i++) {
        int e = (i + 1) * 3, side = e / 30, along = e % 30;
        int sx = side == 0 ? along : side == 1 ? 30 : side == 2 ? 30 - along : 0;
        int sy = side == 0 ? 0 : side == 1 ? along : side == 2 ? 30 : 30 - along;
        lx[i] = (50 + sx) * 16;
        ly[i] = (94 + sy) * 16;
        len += snprintf(list + len, sizeof list - (size_t)len, "%sp %d %d",
                        i ? ", " : "", 50 + sx, 94 + sy);
    }
    ASSERT_NOT_NULL(mv_world());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int h = Units_Spawn(MV_DEF_HORSE, 1, 0, 800, 1504);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(LONG, MissionOrders_Give(h, list));
    MissionScript_Tick();
    ASSERT_EQ_INT(UNIT_MOVE_LEGS_MAX, (int)mv_unit(h)->leg_count);
    int stop = 0, round_ticks = 0, kept = 1, order = 1;
    int64_t worst = 0, at = INT64_MAX;
    for (int t = 0; t < 12000 && stop < 2 * (LONG + 1); t++) {
        if (t == 1500) {   /* the list's part of the route goes through a save */
            static unsigned char saved[1 << 14];
            ASSERT(MissionScript_SaveSize() <= sizeof saved);
            MissionScript_SaveState(saved);
            ASSERT_EQ_INT(0, MissionScript_LoadState(saved, MissionScript_SaveSize()));
        }
        MissionScript_Tick();
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        int i = stop % (LONG + 1);
        int32_t gx = i < LONG ? lx[i] : 800, gy = i < LONG ? ly[i] : 1504;
        int64_t d2 = mv_dist2(u, gx, gy);
        if (d2 < at) at = d2;
        if (u->cmd_x != gx || u->cmd_y != gy) {
            int n = (stop + 1) % (LONG + 1);
            int32_t nx = n < LONG ? lx[n] : 800, ny = n < LONG ? ly[n] : 1504;
            if (u->cmd_x != nx || u->cmd_y != ny) order = 0;
            if (at > worst) worst = at;
            at = INT64_MAX;
            stop++;
            round_ticks = t + 1;
        }
        if (u->cmd_kind != UNIT_CMD_PATROL || u->leg_count != UNIT_MOVE_LEGS_MAX)
            kept = 0;
    }
    printf("(%d points: %d stops in %d ticks, in order %d, worst %.0f px off one) ",
           LONG, stop, round_ticks, order, sqrt((double)worst));
    ASSERT_EQ_INT(2 * (LONG + 1), stop);
    ASSERT_EQ_INT(1, order);
    ASSERT(worst <= 12 * 12);
    ASSERT_EQ_INT(1, kept);
    MissionScript_End();
    mv_end();
    /* After an `s` a run that fits gives the unit back, and so does one
     * the list keeps part of. */
    for (int n = UNIT_MOVE_LEGS_MAX + 1; n <= UNIT_MOVE_LEGS_MAX + 2; n++) {
        len = snprintf(list, sizeof list, "s");
        for (int i = 0; i < n; i++)
            len += snprintf(list + len, sizeof list - (size_t)len, ", p %d %d",
                            lx[i] / 16, ly[i] / 16);
        ASSERT_NOT_NULL(mv_world());
        ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
        h = Units_Spawn(MV_DEF_HORSE, 1, 0, 800, 1504);
        ASSERT(h >= 0);
        ASSERT_EQ_INT(n + 1, MissionOrders_Give(h, list));
        MissionScript_Tick();
        ASSERT_EQ_INT(n > UNIT_MOVE_LEGS_MAX + 1, MissionOrders_Running(h));
        ASSERT_EQ_INT(0, MissionOrders_Holds(h));
        MissionScript_End();
        mv_end();
    }
    /* Equal points in a long run stay apart, a point on the start among
     * them. A run of equal stops in a row is one place to go. */
    static const struct { const char *head, *unit, *tail; int reps; } rep[] = {
        { "", "p 75 94", "p 100 94", 34 },
        { "", "p 75 94, p 75 94, p 75 97", "", 12 },
        { "", "p 75 94, p 75 97", "", 18 },
        { "p 50 94", "p 75 94, p 75 97", "", 17 },
    };
    for (int c = 0; c < (int)(sizeof rep / sizeof rep[0]); c++) {
        char text[512];
        int tl = snprintf(text, sizeof text, "%s", rep[c].head);
        for (int r = 0; r < rep[c].reps; r++)
            tl += snprintf(text + tl, sizeof text - (size_t)tl, "%s%s",
                           tl ? ", " : "", rep[c].unit);
        if (rep[c].tail[0])
            tl += snprintf(text + tl, sizeof text - (size_t)tl, ", %s", rep[c].tail);
        int32_t rx[48], ry[48], ex[48], ey[48];
        int rn = 0, en = 0;
        for (const char *q = text; (q = strchr(q, 'p')) != NULL; q++) {
            int a, b;
            if (sscanf(q, "p %d %d", &a, &b) == 2) {
                rx[rn] = a * 16;
                ry[rn++] = b * 16;
            }
        }
        rx[rn] = 800;
        ry[rn++] = 1504;
        for (int i = 0; i < rn; i++) {
            int nx = (i + 1) % rn;
            if (rx[i] != rx[nx] || ry[i] != ry[nx]) {
                ex[en] = rx[i];
                ey[en++] = ry[i];
            }
        }
        ASSERT_NOT_NULL(mv_world());
        ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
        h = Units_Spawn(MV_DEF_HORSE, 1, 0, 800, 1504);
        ASSERT(h >= 0);
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
        ASSERT_EQ_INT(rn - 1, MissionOrders_Give(h, text));
        MissionScript_Tick();
        int32_t gx = mv_unit(h)->cmd_x, gy = mv_unit(h)->cmd_y;
        int seen = 1, order = gx == ex[0] && gy == ey[0];
        worst = 0;
        at = INT64_MAX;
        for (int t = 0; t < 12000 && seen <= 2 * en; t++) {
            MissionScript_Tick();
            Units_TickEngines();
            const Unit *u = mv_unit(h);
            int64_t d2 = mv_dist2(u, gx, gy);
            if (d2 < at) at = d2;
            if (u->cmd_x != gx || u->cmd_y != gy) {
                if (at > worst) worst = at;
                at = INT64_MAX;
                gx = u->cmd_x;
                gy = u->cmd_y;
                if (gx != ex[seen % en] || gy != ey[seen % en]) order = 0;
                seen++;
            }
        }
        printf("(%d points with repeats: %d of %d stops, worst %.0f px off one) ",
               rn - 1, seen, 2 * en + 1, sqrt((double)worst));
        ASSERT(seen > 2 * en);
        ASSERT_EQ_INT(1, order);
        ASSERT(worst <= 12 * 12);
        MissionScript_End();
        mv_end();
    }
    /* Part way round the 39 points a patrol the player gives is left alone,
     * and a queue cut to one point still goes round. */
    len = 0;
    for (int i = 0; i < LONG; i++)
        len += snprintf(list + len, sizeof list - (size_t)len, "%sp %d %d",
                        i ? ", " : "", lx[i] / 16, ly[i] / 16);
    for (int cut = 0; cut < 3; cut++) {
        int32_t px[4] = { 1000, 800, 1100, 1100 }, py[4] = { 1700, 1504, 1700, 1800 };
        int pn = 4;
        ASSERT_NOT_NULL(mv_world());
        ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
        h = Units_Spawn(MV_DEF_HORSE, 1, 0, 800, 1504);
        ASSERT(h >= 0);
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
        ASSERT_EQ_INT(LONG, MissionOrders_Give(h, list));
        for (int t = 0; t < 1000; t++) {
            MissionScript_Tick();
            Units_TickEngines();
        }
        Unit *w = (Unit *)mv_unit(h);   /* test-only */
        int32_t sx = w->world_x, sy = w->world_y;
        int next = -1, seen = 0, order = 1, mine = 1;
        int32_t gx = w->cmd_x, gy = w->cmd_y;
        for (int i = 0; i <= LONG; i++)
            if ((i < LONG ? lx[i] : 800) == gx && (i < LONG ? ly[i] : 1504) == gy)
                next = i + 1;
        ASSERT(next > 0);
        if (cut == 2) {
            int i = next % (LONG + 1);
            px[0] = i < LONG ? lx[i] : 800;
            py[0] = i < LONG ? ly[i] : 1504;
            px[1] = 1100;
            py[1] = 1800;
            pn = 2;
        }
        if (cut == 1) {
            w->leg_count = 1;
        } else {
            ASSERT(Units_OrderPatrol(h, px[0], py[0]));
            for (int i = 1; i < pn; i++) {
                UnitMoveLeg leg;
                memset(&leg, 0, sizeof leg);
                leg.kind = UNIT_LEG_PATROL;
                leg.x = px[i];
                leg.y = py[i];
                ASSERT(Units_OrderLeg(h, &leg, 1));
            }
        }
        gx = w->cmd_x;
        gy = w->cmd_y;
        worst = 0;
        at = INT64_MAX;
        int legs = w->leg_count;
        for (int t = 0; t < 6000 && seen < LONG + 6; t++) {
            MissionScript_Tick();
            if (cut != 1 && w->leg_count != legs) mine = 0;
            for (int i = 0; cut != 1 && i < w->leg_count; i++) {
                int found = w->legs[i].x == sx && w->legs[i].y == sy;
                for (int k = 0; k < pn; k++)
                    found |= w->legs[i].x == px[k] && w->legs[i].y == py[k];
                if (!found) mine = 0;
            }
            Units_TickEngines();
            int64_t d2 = mv_dist2(w, gx, gy);
            if (d2 < at) at = d2;
            if (w->cmd_x != gx || w->cmd_y != gy) {
                /* The list's route, or the player's points and then the place
                 * the patrol was given from. */
                int i = cut == 1 ? next % (LONG + 1) : (seen + 1) % (pn + 1);
                int32_t ex = i < pn ? px[i] : sx, ey = i < pn ? py[i] : sy;
                if (cut == 1) {
                    ex = i < LONG ? lx[i] : 800;
                    ey = i < LONG ? ly[i] : 1504;
                }
                if (w->cmd_x != ex || w->cmd_y != ey) order = 0;
                if (at > worst) worst = at;
                at = INT64_MAX;
                gx = w->cmd_x;
                gy = w->cmd_y;
                next++;
                seen++;
            }
        }
        if (cut == 1) {
            printf("(cut to one point: %d stops in order %d, worst %.0f px off one) ",
                   seen, order, sqrt((double)worst));
            ASSERT(next > 0);
            ASSERT_EQ_INT(LONG + 6, seen);
            ASSERT_EQ_INT(1, order);
            ASSERT(worst <= 12 * 12);
        } else {
            printf("(the player's patrol: %d stops in order %d) ", seen, order);
            ASSERT_EQ_INT(pn - 1, legs);
            ASSERT_EQ_INT(1, mine);
            ASSERT_EQ_INT(1, order);
            ASSERT(seen >= 2 * (pn + 1));
        }
        MissionScript_End();
        mv_end();
    }
}

/* A ship's patrol sails onto each open point and gives one a tower stands on
 * up well short, as in the original, whose round here takes 52 s at most. */
TEST(a_patrolling_ship_rounds_its_points_and_keeps_off_a_tower_on_one) {
    ASSERT_NOT_NULL(mv_sea());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    /* A five by five tower, placed on the first point as a mission places it. */
    UnitDef *t = (UnitDef *)Units_GetDef(MV_DEF_HUT);   /* test-only */
    t->footprint_x = 5;
    t->footprint_z = 5;
    t->bmcode = 0;
    t->max_water_depth = 255;
    ASSERT_EQ_INT(0, Units_DebugSetYardmap(MV_DEF_HUT, "ooooooooooooooooooooooooo"));
    int32_t tx = 81 * 16, ty = 50 * 16;
    Units_MissionPlacePoint(MV_DEF_HUT, 0, &tx, &ty);
    ASSERT(Units_Spawn(MV_DEF_HUT, 1, 0, tx, ty) >= 0);
    int h = Units_Spawn(MV_DEF_FLAGSHIP, 1, 0, 592, 800);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(3, MissionOrders_Give(h, "p 81 50, p 103 88, p 37 88"));
    static const int32_t px[4] = { 1296, 1648, 592, 592 }, py[4] = { 800, 1408, 1408, 800 };
    int stop = 0, lap_from = 0, lap = 0, refused = 0;
    int64_t at = INT64_MAX, worst = 0, tower = INT64_MAX, gave_up[2] = { 0, 0 };
    for (int k = 0; k < 7200 && stop < 9; k++) {
        MissionScript_Tick();
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        int i = stop % 4;
        int64_t d2 = mv_dist2(u, px[i], py[i]);
        if (d2 < at) at = d2;
        int64_t td2 = mv_dist2(u, tx, ty);
        if (td2 < tower) tower = td2;
        if (u->route_flags & (UNIT_ROUTE_BLOCKED | UNIT_ROUTE_BLOCKED_HARD)) refused++;
        /* On to the next stop when it makes for another place. */
        if (u->cmd_x != px[i] || u->cmd_y != py[i]) {
            if (i == 0 && stop < 8) gave_up[stop / 4] = td2;
            if (i != 0 && at > worst) worst = at;
            if (stop == 4) lap_from = k;
            if (stop == 8) lap = k - lap_from;
            at = INT64_MAX;
            stop++;
        }
    }
    printf("(round in %d ticks, worst %.0f px off an open point, %d refused steps, "
           "turns %.0f and %.0f px from the tower's middle and comes to %.0f) ",
           lap, sqrt((double)worst), refused, sqrt((double)gave_up[0]),
           sqrt((double)gave_up[1]), sqrt((double)tower));
    ASSERT_EQ_INT(9, stop);
    ASSERT(worst <= 8 * 8);
    ASSERT(lap > 0 && lap <= 52 * 60);
    ASSERT_EQ_INT(0, refused);
    for (int a = 0; a < 2; a++)
        ASSERT(gave_up[a] >= 110 * 110 && gave_up[a] <= 150 * 150);
    /* Never nearer than its half width and the tower's, 32 and 40 px. */
    ASSERT(tower > 72 * 72);
    MissionScript_End();
    mv_end();
}

/* A walker's patrol leg to a point a building stands on goes straight at it
 * and is over up against the building, as in the original. */
TEST(a_patrolling_walker_turns_back_at_a_building_on_its_point) {
    ASSERT_NOT_NULL(mv_world());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    /* Nine by nine, placed as a mission places it, the point in its east half. */
    UnitDef *t = (UnitDef *)Units_GetDef(MV_DEF_HUT);   /* test-only */
    t->footprint_x = 9;
    t->footprint_z = 9;
    t->bmcode = 0;
    char yard[82];
    memset(yard, 'o', 81);
    yard[81] = '\0';
    ASSERT_EQ_INT(0, Units_DebugSetYardmap(MV_DEF_HUT, yard));
    int32_t tx = 100 * 16, ty = 94 * 16;
    Units_MissionPlacePoint(MV_DEF_HUT, 0, &tx, &ty);
    ASSERT(Units_Spawn(MV_DEF_HUT, 1, 0, tx, ty) >= 0);
    int h = Units_Spawn(MV_DEF_WALKER, 1, 0, 1100, 1512);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(1, MissionOrders_Give(h, "p 103 94"));
    int legs = 0, refused = 0, built_legs = 0;
    int32_t east = 0, cx = mv_unit(h)->cmd_x, off = 0;
    for (int k = 0; k < 3000; k++) {
        MissionScript_Tick();
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->route_flags & (UNIT_ROUTE_BLOCKED | UNIT_ROUTE_BLOCKED_HARD)) refused++;
        if (u->world_x > east) east = u->world_x;
        if (u->cmd_x != cx) {
            /* The leg to the built on point ends within a step of the face. */
            if (cx == 103 * 16) {
                if (tx - 72 - u->world_x > off) off = tx - 72 - u->world_x;
                built_legs++;
            }
            cx = u->cmd_x;
            legs++;
        }
    }
    printf("(%d legs in 3000 ticks, %d refused steps, as far east as %d px short of "
           "the building's west face, legs on it end at most %d px short) ", legs, refused,
           tx - 72 - east, off);
    ASSERT(legs >= 4);
    ASSERT(built_legs >= 2);
    ASSERT_EQ_INT(0, refused);
    ASSERT(east < tx - 72);
    ASSERT(off <= 12);
    MissionScript_End();
    mv_end();
}

/* A building beside the point's, or a tile off it, met in an earlier 8 px step
 * comes first: the leg is not given up short before it reaches that one. */
TEST(a_patrol_leg_past_a_building_before_the_one_on_its_point_is_searched) {
    static const int32_t at[3] = { 16, -16, -32 };   /* the point, off the far middle */
    for (int ship = 0; ship < 2; ship++) {
        for (int pt = 0; pt < 10; pt++) {
            /* From the west the near building comes first, from the east last. */
            int gap = pt & 1, east = pt >= 6;
            ASSERT_NOT_NULL(ship ? mv_sea() : mv_world());
            UnitDef *t = (UnitDef *)Units_GetDef(MV_DEF_HUT);   /* test-only */
            t->footprint_x = 5;
            t->footprint_z = 5;
            t->bmcode = 0;
            t->max_water_depth = 255;
            ASSERT_EQ_INT(0, Units_DebugSetYardmap(MV_DEF_HUT, "ooooooooooooooooooooooooo"));
            int32_t bx = 100 * 16, by = 94 * 16;
            Units_MissionPlacePoint(MV_DEF_HUT, 0, &bx, &by);
            ASSERT(Units_Spawn(MV_DEF_HUT, 1, 0, bx, by) >= 0);
            ASSERT(Units_Spawn(MV_DEF_HUT, 1, 0, bx - (5 + gap) * 16, by) >= 0);
            int32_t near = bx - (5 + gap) * 16 - 40;
            int32_t px = bx + (east ? at[1 + (pt - 6) / 2] : at[pt / 2]);
            int h = Units_Spawn(ship ? MV_DEF_FLAGSHIP : MV_DEF_WALKER, 1, 0,
                                east ? bx + 700 : bx - 700, by);
            ASSERT(h >= 0);
            Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
            ASSERT(Units_OrderPatrol(h, px, by));
            const Unit *u = mv_unit(h);
            int64_t end = -1;
            int32_t ex = 0, ey = 0;
            for (int k = 0; k < 6000 && end < 0; k++) {
                Units_TickEngines();
                u = mv_unit(h);
                if (u->cmd_x != px) {
                    end = mv_dist2(u, px, by);
                    ex = u->world_x - bx;
                    ey = u->world_y - by;
                }
            }
            printf("(%s from the %s, %d tile gap, point %d px off the far middle: leg ends "
                   "at (%d,%d) from that middle) ", ship ? "ship" : "walker",
                   east ? "east" : "west", gap, px - bx, ex, ey);
            ASSERT(end >= 0);
            if (east) {
                /* Given up on the straight way, short of the east face. */
                ASSERT(ex > 40 && ey >= -8 && ey <= 8);
            } else {
                ASSERT(end < (int64_t)(px - near) * (px - near));
            }
            mv_end();
        }
    }
    /* Three two by two buildings touching in a row, the point on the middle
     * one: met with the others at once, it is given up short head on. */
    ASSERT_NOT_NULL(mv_sea());
    UnitDef *t = (UnitDef *)Units_GetDef(MV_DEF_HUT);   /* test-only */
    t->bmcode = 0;
    t->max_water_depth = 255;
    ASSERT_EQ_INT(0, Units_DebugSetYardmap(MV_DEF_HUT, "oooo"));
    int32_t bx = 100 * 16, by = 94 * 16;
    Units_MissionPlacePoint(MV_DEF_HUT, 0, &bx, &by);
    for (int i = -1; i <= 1; i++)
        ASSERT(Units_Spawn(MV_DEF_HUT, 1, 0, bx + i * 32, by) >= 0);
    int h = Units_Spawn(MV_DEF_FLAGSHIP, 1, 0, bx, by + 700);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderPatrol(h, bx, by));
    const Unit *u = mv_unit(h);
    int64_t end = -1;
    for (int k = 0; k < 6000 && end < 0; k++) {
        Units_TickEngines();
        u = mv_unit(h);
        if (u->cmd_y != by) end = mv_dist2(u, bx, by);
    }
    printf("(ship head on at three in a row: leg ends at (%d,%d) from the point) ",
           u->world_x - bx, u->world_y - by);
    ASSERT(end >= 100 * 100 && u->world_x - bx >= -8 && u->world_x - bx <= 8);
    mv_end();
}

/* A patrol leg given up short at a building on its point keeps its speed, and
 * one searched round another building first stops where its route ends. */
TEST(a_searched_patrol_leg_to_a_built_point_stops_at_its_end) {
    for (int k = 0; k < 4; k++) {
        int before = k & 1;
        ASSERT_NOT_NULL(mv_world());
        UnitDef *t = (UnitDef *)Units_GetDef(MV_DEF_HUT);   /* test-only */
        t->footprint_x = 5;
        t->footprint_z = 5;
        t->bmcode = 0;
        ASSERT_EQ_INT(0, Units_DebugSetYardmap(MV_DEF_HUT, "ooooooooooooooooooooooooo"));
        int32_t bx = 100 * 16, by = 94 * 16;
        Units_MissionPlacePoint(MV_DEF_HUT, 0, &bx, &by);
        ASSERT(Units_Spawn(MV_DEF_HUT, 1, 0, bx, by) >= 0);
        if (before) ASSERT(Units_Spawn(MV_DEF_HUT, 1, 0, bx - 9 * 16, by) >= 0);
        int h = Units_Spawn(k < 2 ? MV_DEF_WALKER : MV_DEF_HORSE, 1, 0, bx - 600, by);
        ASSERT(h >= 0);
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
        ASSERT(Units_OrderPatrol(h, bx + 16, by));
        const Unit *u = mv_unit(h);
        float speed = -1.0f;
        for (int n = 0; n < 6000 && speed < 0.0f; n++) {
            Units_TickEngines();
            u = mv_unit(h);
            if (u->cmd_x != bx + 16) speed = u->cur_speed_ppt;
        }
        printf("(%s%s: %.2f px a tick as the leg ends) ", k < 2 ? "walker" : "horseman",
               before ? ", another building first" : "", (double)speed);
        if (before) ASSERT(speed == 0.0f);
        else ASSERT(speed > 0.0f);
        mv_end();
    }
}

/* The Dark Priest from units/tarpries.fbi, a flying builder, and a two
 * tile frame for it that takes 30 s. */
enum { MV_PRIEST = MV_DEF_COUNT, MV_PRIEST_COUNT };
static int mv_add_priest(void) {
    UnitDef defs[MV_PRIEST_COUNT];
    for (int i = 0; i < MV_DEF_COUNT; i++) defs[i] = *Units_GetDef(i);
    UnitDef *d = &defs[MV_PRIEST];
    mv_fill_def(d, "TESTPRIES", "", 5.0f, 4000);
    strncpy(d->category, "TEST BUILDER", sizeof(d->category) - 1);
    d->acceleration = 0.15f;
    d->brake_rate = 0.25f;
    d->turn_rate = 500.0f;
    d->turn_in_place_rate = 750.0f;
    d->footprint_x = 3;
    d->footprint_z = 3;
    d->can_fly = 1;
    d->cruise_alt = 50;
    d->max_water_depth = 0;
    d->min_water_depth = -10000;
    d->cap_flags |= UNIT_CAP_BUILDER;
    d->worker_time = 10.0f;
    d->build_distance = 200;
    defs[MV_DEF_HUT].buildtime = 300.0f;
    if (Units_DebugSetDefs(defs, MV_PRIEST_COUNT) != MV_PRIEST_COUNT) return -1;
    static const uint32_t ret[] = { 0x10065000u };
    static const char *const names[] = { "BeginFlight", "BeginLanding" };
    static const uint32_t offsets[] = { 0, 0 };
    if (Units_DebugSetDefScript(MV_PRIEST, ret, 1, names, offsets, 2) != 0)
        return -1;
    GameWorld *w = World_Get();
    Economy_AdjustCaps(&w->economy, 1, 1000000, 0.0f);
    Economy_Earn(&w->economy, 1, 1000000);
    return MV_PRIEST;
}

/* A flying builder crowded at its work steps out of the crowd and then
 * goes on building (legacy:31765, legacy:31887-31914), so the frame is
 * finished and the builder never flies onto it. */
TEST(a_crowded_flying_builder_steps_out_and_builds_on) {
    ASSERT_NOT_NULL(mv_world());
    int priest = mv_add_priest();
    ASSERT(priest >= 0);
    int pr = Units_Spawn(priest, 1, 0, 1500, 1500);
    ASSERT(pr >= 0);
    Units_DebugSetAggro(pr, UNIT_AGGRO_PASSIVE);
    int frame = Units_BeginBuildingForUnit(pr, MV_DEF_HUT, 1640, 1500);
    ASSERT(frame >= 0);
    int crowded = 0, stepped = 0, done_at = -1;
    int64_t nearest2 = INT64_MAX;
    for (int t = 0; t < 4800 && done_at < 0; t++) {
        Unit *u = (Unit *)mv_unit(pr);   /* test-only mutation */
        if (!crowded && t > 600 && u->anim_state == UNIT_ANIM_BUILDING) {
            u->air_crowd = 10;
            crowded = 1;
        }
        Units_TickEngines();
        u = (Unit *)mv_unit(pr);
        if (u->air_mode == UNIT_AIR_STEP) stepped = 1;
        int64_t d2 = mv_dist2(u, 1640, 1500);
        if (crowded && d2 < nearest2) nearest2 = d2;
        if (!mv_unit(frame)->under_construction) done_at = t;
    }
    printf("(stepped out %d, came within %.0f px of the frame, frame done "
           "at %d) ", stepped, sqrt((double)nearest2), done_at);
    ASSERT_EQ_INT(1, stepped);
    ASSERT(done_at > 0);
    ASSERT(nearest2 > 48 * 48);
    mv_end();
}

/* ── ships, flyers and walkers, from the screen suite (#545) ───────── */

/* A step refused by a unit in the way banks no distance: the sub-pixel
 * offset keeps its fraction only, or a unit pressed against another
 * lurches or hops through it when the way clears. */
TEST(a_refused_step_banks_no_distance) {
    ASSERT_NOT_NULL(mv_world());
    /* The knight's three tiles meet the swordsman's two 40 px east. */
    int k = Units_Spawn(MV_DEF_KNIGHT, 1, 0, 1500, 1500);
    int b = Units_Spawn(MV_DEF_WALKER, 1, 0, 1540, 1500);
    ASSERT(k >= 0 && b >= 0);
    Units_CommandMoveUnit(k, 1900, 1500);
    int pressed = 0;
    float worst = 0.0f;
    for (int t = 0; t < 40; t++) {
        Units_TickEngines();
        float sx = 0.0f, sy = 0.0f;
        Units_DebugSubpixel(k, &sx, &sy);
        if (fabsf(sx) > worst) worst = fabsf(sx);
        const Unit *u = mv_unit(k);
        if (u->blocked_ticks > 0 && u->cur_speed_ppt > 0.0f) pressed++;
    }
    printf("(pressed %d ticks, worst sub-pixel %.2f) ", pressed, (double)worst);
    /* Held at speed long enough that a banked step would pass a pixel. */
    ASSERT(pressed >= 3);
    ASSERT(worst < 1.0f);
    mv_end();
}

/* A Killed that asks for the plain corpse: it writes 1 to its second
 * argument, which the engine reads back as the corpse type. */
static const uint32_t g_mv_killed[] = {
    0x10021001u, 1u, 0x10023002u, 1u, 0x10065000u,
};

/* A ship that is killed leaves the wreck its FBI names, on the water
 * where it went down, and the wreck is drawn at the sea surface, not on
 * the sea bed. Issue #223: it was vanishing with nothing left. */
TEST(a_ship_that_dies_leaves_its_wreck) {
    GameWorld *w = mv_sea();
    ASSERT_NOT_NULL(w);
    /* The galley's wreck from features/corpses/arawar_dead.tdf. */
    FeatureDef fd;
    memset(&fd, 0, sizeof fd);
    strncpy(fd.name, "TESTWRECK", sizeof fd.name - 1);
    strncpy(fd.category, "corpse", sizeof fd.category - 1);
    strncpy(fd.object, "testwreck", sizeof fd.object - 1);
    fd.footprint_x = 4;
    fd.footprint_z = 4;
    fd.blocking = 1;
    fd.reclaimable = 1;
    fd.is_building = 1;
    fd.damage = 3840;
    ASSERT_EQ_INT(1, Features_DebugSetDefs(&fd, 1));
    UnitDef *gd = (UnitDef *)Units_GetDef(MV_DEF_GALLEY);   /* test-only */
    strncpy(gd->corpse, "TESTWRECK", sizeof gd->corpse - 1);
    static const char *const names[] = { "Killed" };
    static const uint32_t offsets[] = { 0 };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(MV_DEF_GALLEY, g_mv_killed, 5,
                                             names, offsets, 1));
    int h = Units_Spawn(MV_DEF_GALLEY, 1, 0, 1500, 1500);
    ASSERT(h >= 0);
    int32_t sx = mv_unit(h)->world_x, sy = mv_unit(h)->world_y;
    int before = w->feature_count;
    ASSERT_EQ_INT(1, Units_ScriptKill(h));
    for (int i = 0; i < 1200; i++) {
        Units_TickEngines();
        if (mv_unit(h)->alive != UNIT_ALIVE_ACTIVE &&
            w->feature_count != before) break;
    }
    int found = -1;
    for (int i = 0; i < w->feature_count && found < 0; i++) {
        int32_t cx, cy;
        if (w->features[i].global_idx != 0) continue;
        if (Features_InstanceCentre(w, i, &cx, &cy) != 0) continue;
        if (labs((long)(cx - sx)) <= 64 && labs((long)(cy - sy)) <= 64) found = i;
    }
    int sea = w->water_height;
    int bed = Terrain_SampleHeight(w, sx, sy);
    int drawn = found >= 0 ? Units_DebugCorpseDrawHeight(found) : -1;
    printf("(features %d -> %d, wreck %d, bed %d sea %d drawn %d) ", before,
           w->feature_count, found, bed, sea, drawn);
    ASSERT(found >= 0);
    ASSERT(bed < sea);
    ASSERT_EQ_INT(sea, drawn);
    mv_end();
    Features_FreeAll();
}

/* The dragon with a flight script: BeginFlight starts a flap loop that
 * runs while the last setSFXoccupy it was told says airborne (5). */
enum { MV_FLAP_DRAG = MV_DEF_COUNT, MV_FLAP_COUNT };
static int mv_add_flapper(void) {
    UnitDef defs[MV_FLAP_COUNT];
    for (int i = 0; i < MV_DEF_COUNT; i++) defs[i] = *Units_GetDef(i);
    mv_fill_flyer(&defs[MV_FLAP_DRAG], "TESTDRAG", 0, 0);
    if (Units_DebugSetDefs(defs, MV_FLAP_COUNT) != MV_FLAP_COUNT) return -1;
    static const uint32_t code[] = {
        0x10061000u, 2u, 0u, 0x10065000u,             /* BeginFlight: start Flap */
        0x10021002u, 0u, 0x10023004u, 0u, 0x10065000u, /* setSFXoccupy: keep it */
        0x10021004u, 0u, 0x10021001u, 5u, 0x10055000u, /* Flap: while kept == 5 */
        0x10066000u, 38u,
        0x10021001u, 32768u, 0x10021001u, 8192u, 0x10002000u, 0u, 0u,
        0x10011000u, 0u, 0u,                          /* turn up, wait */
        0x10021001u, 32768u, 0x10021001u, 57344u, 0x10002000u, 0u, 0u,
        0x10011000u, 0u, 0u,                          /* turn down, wait */
        0x10064000u, 9u, 0x10065000u,                 /* again, or done */
    };
    static const char *const names[] = { "BeginFlight", "setSFXoccupy", "Flap" };
    static const uint32_t offsets[] = { 0, 4, 9 };
    static const char *const pieces[] = { "wingl1" };
    if (Units_DebugSetDefScript(MV_FLAP_DRAG, code, 39, names, offsets, 3) != 0)
        return -1;
    if (Units_DebugSetDefScriptPieces(MV_FLAP_DRAG, pieces, 1) != 0) return -1;
    /* The kept state is the script's one static. */
    Units_GetDef(MV_FLAP_DRAG)->cob_script->num_static_vars = 1;
    return MV_FLAP_DRAG;
}

/* How far the wing turns over n ticks, every axis, each step wrapped. */
static int64_t mv_wing_travel(int h, int ticks) {
    int32_t last[3], rot[3];
    Units_DebugSnapshotPieces(h, last, NULL, 1);
    int64_t travel = 0;
    for (int t = 0; t < ticks; t++) {
        Units_TickEngines();
        Units_DebugSnapshotPieces(h, rot, NULL, 1);
        for (int a = 0; a < 3; a++) {
            int32_t d = (rot[a] - last[a]) & 0xffff;
            if (d >= 0x8000) d -= 0x10000;
            travel += d < 0 ? -d : d;
            last[a] = rot[a];
        }
    }
    return travel;
}

/* A flyer on land is told 1, not the airborne 5 (legacy:185079-185112).
 * One order takes it up through BeginFlight, arrival lands it through
 * BeginLanding, and the 1 it is told on the ground ends its flap loop. */
TEST(flyer_takes_off_flaps_and_lands) {
    ASSERT_NOT_NULL(mv_world());
    int def = mv_add_flapper();
    ASSERT(def >= 0);
    const UnitDef *dd = Units_GetDef(def);
    ASSERT(dd->can_fly);
    ASSERT(dd->cruise_alt > 0);
    int h = Units_Spawn(def, 1, 0, 1000, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(1, Units_DebugPieceCount(h));
    mv_run(5);
    ASSERT_EQ_INT(1, (int)mv_unit(h)->sfx_occupy);
    ASSERT_EQ_INT(0, (int)mv_unit(h)->flying);
    ASSERT_EQ_INT(0, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_FLIGHT));

    /* One order: the take-off edge, then the climb. */
    ASSERT(Units_OrderMove(h, 1900, 1500));
    Units_TickEngines();
    ASSERT_EQ_INT(1, (int)mv_unit(h)->flying);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_FLIGHT));
    int climbed = 0;
    for (int i = 0; i < 900 && !climbed; i++) {
        Units_TickEngines();
        climbed = mv_unit(h)->flight_alt >= (float)dd->cruise_alt;
    }
    ASSERT(climbed);
    ASSERT_EQ_INT(5, (int)mv_unit(h)->sfx_occupy);
    int64_t flight_travel = mv_wing_travel(h, 120);
    ASSERT(flight_travel > 0);

    /* Arrival: the landing edge and the descent. */
    int idle = 0;
    for (int i = 0; i < 4000 && !idle; i++) {
        Units_TickEngines();
        idle = mv_unit(h)->cmd_kind == UNIT_CMD_NONE && !mv_unit(h)->flying;
    }
    ASSERT(idle);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING));
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_FLIGHT));
    /* Not a transport: no EndTransport (legacy:24298). */
    ASSERT_EQ_INT(0, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_END_TRANSPORT));
    int landed = 0;
    for (int i = 0; i < 900 && !landed; i++) {
        Units_TickEngines();
        landed = mv_unit(h)->flight_alt <= 0.0f;
    }
    ASSERT(landed);

    /* Down and told so, the flap loop has ended and the wing is still. */
    mv_run(600);
    ASSERT_EQ_INT(1, (int)mv_unit(h)->sfx_occupy);
    int64_t ground_travel = mv_wing_travel(h, 120);
    printf("(wing travel per 2 s: flight %lld, ground %lld) ",
           (long long)flight_travel, (long long)ground_travel);
    ASSERT(ground_travel * 4 < flight_travel);
    ASSERT_EQ_INT(0, (int)mv_unit(h)->flying);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_FLIGHT));
    mv_end();
}

/* ── a coast ── */

#define MV_COAST_TX 120     /* the coast's first dry corner column */
#define MV_COAST_Y  1500    /* the row the coast cases sail and drop on */

/* GROUND2 and GROUND3 as gamedata/moveinfo.tdf and the loader's
 * defaults for the keys they leave out give them, footprints kept. */
static void mv_ground_class(MoveClassDef *c) {
    c->max_water_depth = 20;
    c->bad_max_water_depth = 20;
    c->min_water_depth = -10000;
    c->bad_min_water_depth = -10000;
    c->max_slope = 30;
    c->bad_slope = 15;
    c->max_water_slope = 30;
    c->bad_water_slope = 15;
}

/* The sea world, dry from corner column MV_COAST_TX east, with its
 * walkers in GROUND2 and the War Galley floating at the waterline of
 * units/arawar.fbi. */
static GameWorld *mv_coast(void) {
    GameWorld *w = mv_sea();
    if (!w) return NULL;
    for (int y = 0; y < w->tnt.height_h; y++)
        for (int x = MV_COAST_TX; x < w->tnt.height_w; x++)
            w->tnt.heightmap[y * w->tnt.height_w + x] = MV_ISLAND;
    mv_ground_class(&w->moveinfo.classes[0]);
    UnitDef *gd = (UnitDef *)Units_GetDef(MV_DEF_GALLEY);   /* test-only */
    gd->floater = 1;
    gd->waterline = 1;
    TAK_PathCacheReset();
    return w;
}

/* The War Galley's cannon from units/arawar.fbi, fired from a turret 12 px
 * over the water that its QueryWeapon1 names. The one piece model is
 * allocated, so the def frees it as it frees a bake. */
static int mv_galley_cannon(void) {
    UnitDef *d = (UnitDef *)Units_GetDef(MV_DEF_GALLEY);   /* test-only */
    UnitWeapon *wp = &d->weapons[0];
    memset(wp, 0, sizeof(*wp));
    d->num_weapons = 1;
    strncpy(wp->name, "TESTCANNON", sizeof(wp->name) - 1);
    strncpy(wp->type, "Ballistic", sizeof(wp->type) - 1);
    wp->is_gravity = 1;
    wp->velocity_pps = 420;
    wp->range = 485;
    wp->damage = 1088;
    wp->area_of_effect = 60;
    wp->aim_tolerance = 1024;
    wp->no_air_weapon = 1;
    wp->reload_ticks = 144;
    wp->burst_rate_ticks = 1;
    wp->gravity_adjust = 1.0f;
    wp->explosion_idx = -1;
    wp->water_explosion_idx = -1;
    wp->shadow_sprite = -1;
    wp->rain_sprite = -1;
    for (int k = 0; k < 3; k++) wp->radius_sprite[k] = -1;
    wp->emit_ticks = 20;
    static const uint32_t code[] = { 0x10021001u, 0u, 0x10023002u, 0u, 0x10065000u };
    static const char *const names[] = { "QueryWeapon1" };
    static const uint32_t offsets[] = { 0 };
    static const char *const pieces[] = { "turret" };
    if (Units_DebugSetDefScript(MV_DEF_GALLEY, code, 5, names, offsets, 1) != 0 ||
        Units_DebugSetDefScriptPieces(MV_DEF_GALLEY, pieces, 1) != 0) return -1;
    UnitMesh *m = (UnitMesh *)tak_calloc(1, sizeof(UnitMesh));
    if (!m) return -1;
    d->mesh_per_color[0] = m;
    m->positions = (float *)tak_calloc(9, sizeof(float));
    m->uvs = (float *)tak_calloc(6, sizeof(float));
    m->colors = (uint32_t *)tak_calloc(3, sizeof(uint32_t));
    m->indices = (uint16_t *)tak_calloc(3, sizeof(uint16_t));
    m->vert_node_idx = (uint16_t *)tak_calloc(3, sizeof(uint16_t));
    m->tri_seq = (uint32_t *)tak_calloc(1, sizeof(uint32_t));
    if (!m->positions || !m->uvs || !m->colors || !m->indices ||
        !m->vert_node_idx || !m->tri_seq) return -1;
    m->indices[1] = 1;
    m->indices[2] = 2;
    m->vert_count = 3;
    m->tri_count = 1;
    m->node_count = 1;
    m->nodes[0].parent = -1;
    strncpy(m->nodes[0].name, "turret", sizeof(m->nodes[0].name) - 1);
    m->nodes[0].offset[1] = 12.0f * 65536.0f;
    return 0;
}

/* A galley on an attack order against a soldier standing past its reach
 * inland closes along the water until he is in reach, and hurts him. */
TEST(war_galley_attacks_shore_target) {
    ASSERT_NOT_NULL(mv_coast());
    ASSERT_EQ_INT(0, mv_galley_cannon());
    int range = Units_GetDef(MV_DEF_GALLEY)->weapons[0].range;
    int32_t px = MV_COAST_TX * 16 + 48, py = MV_COAST_Y;
    int galley = Units_Spawn(MV_DEF_GALLEY, 1, 0, px - (range + 96), py);
    int prey = Units_Spawn(MV_DEF_WALKER, 2, 1, px, py);
    ASSERT(galley >= 0 && prey >= 0);
    Units_DebugSetAggro(prey, UNIT_AGGRO_PASSIVE);
    ASSERT(mv_dist2(mv_unit(galley), px, py) > (int64_t)range * range);
    Units_CommandAttackUnit(galley, prey);
    int hp0 = mv_unit(prey)->health, hurt = 0, t = 0;
    for (; t < 2400 && !hurt; t++) {
        Units_TickEngines();
        const Unit *p = mv_unit(prey);
        hurt = p->health < hp0 || p->alive != UNIT_ALIVE_ACTIVE;
    }
    const Unit *g = mv_unit(galley);
    printf("(hurt after %d ticks, galley %.0f px off) ", t,
           sqrt((double)mv_dist2(g, px, py)));
    ASSERT(hurt);
    mv_end();
}

/* The coast with a War Galley a transport, in deep water 216 px west of
 * a soldier on dry ground, loaded through the real order. pts holds the
 * galley, the soldier, and deep water 560 px west of the soldier. */
static void mv_galley_carries(void) {
    UnitDef *gd = (UnitDef *)Units_GetDef(MV_DEF_GALLEY);   /* test-only */
    gd->cap_flags |= UNIT_CAP_TRANSPORT;
    gd->transport_capacity = 18;
    gd->transport_size = 16;
    gd->transport_size_capacity = 72;
    gd->transport_distance = 300;
}

static int mv_coast_loaded(int *ship, int *rider, int32_t pts[6]) {
    if (!mv_coast()) return 0;
    mv_galley_carries();
    pts[2] = MV_COAST_TX * 16 + 24;
    pts[3] = MV_COAST_Y;
    pts[0] = pts[2] - 216;
    pts[1] = MV_COAST_Y;
    pts[4] = pts[2] - 560;
    pts[5] = MV_COAST_Y;
    if (!Units_CanSetDownAt(MV_DEF_WALKER, pts[2], pts[3])) return 0;
    *ship = Units_Spawn(MV_DEF_GALLEY, 1, 0, pts[0], pts[1]);
    *rider = Units_Spawn(MV_DEF_WALKER, 1, 0, pts[2], pts[3]);
    if (*ship < 0 || *rider < 0) return 0;
    Units_DebugSetAggro(*ship, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(*rider, UNIT_AGGRO_PASSIVE);
    int one[1] = { *ship };
    if (Units_OrderLoadGroup(one, 1, *rider, 0) < 1) return 0;
    for (int i = 0; i < 400; i++) {
        Units_TickEngines();
        if (mv_unit(*rider)->alive == UNIT_ALIVE_TRANSPORTED) return 1;
    }
    return 0;
}

/* Deep water 64 px round (x, y), where the galley floats. */
static int mv_deep(const GameWorld *w, int32_t x, int32_t y) {
    for (int oy = -2; oy <= 2; oy++)
        for (int ox = -2; ox <= 2; ox++)
            if (w->water_height - Terrain_SampleHeight(w, x + ox * 16, y + oy * 16) < 25)
                return 0;
    return 1;
}

/* In reach the original drops from where the ship floats: it never
 * sails toward the point or lines up on it (legacy:14521-14542). */
TEST(unload_in_range_does_not_move_the_ship) {
    int ship = -1, rider = -1;
    int32_t pts[6];
    ASSERT(mv_coast_loaded(&ship, &rider, pts));
    ASSERT(mv_deep(World_Get(), pts[0], pts[1]));
    int32_t sx = mv_unit(ship)->world_x, sy = mv_unit(ship)->world_y;
    ASSERT(Units_OrderUnload(ship, pts[2], pts[3]));
    int moved = 0, dropped = 0;
    for (int i = 0; i < 240 && !dropped; i++) {
        Units_TickEngines();
        const Unit *u = mv_unit(ship);
        if (u->anim_state == UNIT_ANIM_MOVING || abs(u->world_x - sx) > 1 ||
            abs(u->world_y - sy) > 1) moved = 1;
        dropped = mv_unit(rider)->alive == UNIT_ALIVE_ACTIVE;
    }
    ASSERT_EQ_INT(0, moved);
    ASSERT(dropped);
    ASSERT(abs(mv_unit(rider)->world_x - pts[2]) <= 1);
    ASSERT(abs(mv_unit(rider)->world_y - pts[3]) <= 1);
    mv_end();
}

/* Out of reach the ship closes only to transportdistance less 34, 266
 * px for a war galley, then drops from there (legacy:14532). */
TEST(unload_out_of_range_stops_at_transport_distance) {
    int ship = -1, rider = -1;
    int32_t pts[6];
    ASSERT(mv_coast_loaded(&ship, &rider, pts));
    ASSERT(Units_OrderMove(ship, pts[4], pts[5]));
    for (int i = 0; i < 1500 && mv_unit(ship)->cmd_kind != UNIT_CMD_NONE; i++)
        Units_TickEngines();
    ASSERT(mv_dist2(mv_unit(ship), pts[2], pts[3]) >= (int64_t)450 * 450);
    ASSERT(Units_OrderUnload(ship, pts[2], pts[3]));
    int dropped = 0;
    int64_t d2 = 0;
    int32_t vel = -1;
    for (int i = 0; i < 1500 && !dropped; i++) {
        Units_TickEngines();
        dropped = mv_unit(rider)->alive == UNIT_ALIVE_ACTIVE;
        d2 = mv_dist2(mv_unit(ship), pts[2], pts[3]);
        vel = mv_unit(ship)->velocity;
    }
    printf("(dropped %d from %.0f px) ", dropped, sqrt((double)d2));
    ASSERT(dropped);
    ASSERT(d2 >= 220 * 220);
    ASSERT(d2 <= 300 * 300);
    ASSERT_EQ_INT(0, vel);
    mv_end();
}

/* Deep water under the point: the original refuses the drop, reports
 * the target blocked and keeps the cargo (legacy:14569-14574). */
TEST(unload_into_deep_water_is_refused) {
    int ship = -1, rider = -1;
    int32_t pts[6];
    ASSERT(mv_coast_loaded(&ship, &rider, pts));
    int32_t px = pts[0] - 128, py = pts[1];
    ASSERT(mv_deep(World_Get(), px, py));
    ASSERT(Units_OrderUnload(ship, px, py));
    mv_run(150);
    ASSERT_EQ_INT(UNIT_ALIVE_TRANSPORTED, (int)mv_unit(rider)->alive);
    ASSERT_EQ_INT(1, (int)mv_unit(ship)->cargo_count);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)mv_unit(ship)->cmd_kind);
    mv_end();
}

/* ── a rider and its transport meet ── */

/* A mesa in the sea: a flat top whose west, north and south sides fall 50
 * a tile, which no class climbs, and whose east side is a ramp into the
 * water. The knight is a hover walker, 30 of slope dry and any depth. */
#define MV_MESA_X0   104    /* the top, in corner columns and rows */
#define MV_MESA_X1   136
#define MV_MESA_Y0   80
#define MV_MESA_Y1   112
#define MV_MESA_TOP  220

static GameWorld *mv_mesa(void) {
    GameWorld *w = mv_sea();
    if (!w) return NULL;
    for (int y = 0; y < w->tnt.height_h; y++) {
        for (int x = 0; x < w->tnt.height_w; x++) {
            int kx = x < MV_MESA_X0 ? MV_MESA_X0 - x : 0;
            int ky = y < MV_MESA_Y0 ? MV_MESA_Y0 - y
                   : y > MV_MESA_Y1 ? y - MV_MESA_Y1 : 0;
            int top = x <= MV_MESA_X1 ? MV_MESA_TOP
                    : MV_MESA_TOP - 8 * (x - MV_MESA_X1);
            int h = top - 50 * (kx > ky ? kx : ky);
            if (h > MV_SEABED)
                w->tnt.heightmap[y * w->tnt.height_w + x] = (uint8_t)h;
        }
    }
    MoveClassDef *c = &w->moveinfo.classes[w->moveinfo.count++];
    memset(c, 0, sizeof(*c));
    strncpy(c->name, "TESTHOVER", TAK_MOVEINFO_NAME_MAX - 1);
    c->footprint_x = 2;
    c->footprint_z = 2;
    c->max_slope = 30;
    c->bad_slope = 30;
    c->max_water_slope = 255;
    c->bad_water_slope = 255;
    c->max_water_depth = 10000;
    c->bad_max_water_depth = 10000;
    UnitDef *kd = (UnitDef *)Units_GetDef(MV_DEF_KNIGHT);   /* test-only */
    strncpy(kd->movement_class, "TESTHOVER", sizeof(kd->movement_class) - 1);
    kd->can_hover = 1;
    kd->upright = 1;
    mv_galley_carries();
    TAK_PathCacheReset();
    return w;
}

/* A galley ordered to load a rider d px east of it. Ticks to aboard, or
 * -1, and how far past d the two were ever apart. */
static int mv_meet(int rider_def, int32_t rx, int32_t ry, int d, int *grew) {
    int ship = Units_Spawn(MV_DEF_GALLEY, 1, 0, rx - d, ry);
    int rider = Units_Spawn(rider_def, 1, 0, rx, ry);
    if (ship < 0 || rider < 0) return -1;
    int one[1] = { ship };
    if (Units_OrderLoadGroup(one, 1, rider, 0) < 1) return -1;
    *grew = 0;
    for (int t = 1; t <= 3600; t++) {
        Units_TickEngines();
        const Unit *r = mv_unit(rider), *s = mv_unit(ship);
        if (r->alive == UNIT_ALIVE_TRANSPORTED) return t;
        int over = (int)sqrt((double)mv_dist2(r, s->world_x, s->world_y)) - d;
        if (over > *grew) *grew = over;
        if (s->cmd_kind != UNIT_CMD_LOAD) break;
    }
    return -1;
}

/* A hover walker on the mesa goes to the edge nearest its ship and is
 * taken from there, never setting out down the ramp away from the ship.
 * With a radius the edge is outside of, it then takes the long way round. */
TEST(a_rider_cut_off_from_its_ship_never_walks_off_and_gets_aboard) {
    ASSERT_NOT_NULL(mv_mesa());
    int grew = 0;
    int t = mv_meet(MV_DEF_KNIGHT, (MV_MESA_X0 + 24) * 16,
                    (MV_MESA_Y0 + MV_MESA_Y1) * 8, 900, &grew);
    printf("(aboard after %d ticks, never over %d px further off) ", t, grew);
    ASSERT(t > 0);
    ASSERT(grew <= 16);
    mv_end();
    ASSERT_NOT_NULL(mv_mesa());
    ((UnitDef *)Units_GetDef(MV_DEF_GALLEY))->transport_distance = 100;
    t = mv_meet(MV_DEF_KNIGHT, (MV_MESA_X0 + 24) * 16,
                (MV_MESA_Y0 + MV_MESA_Y1) * 8, 900, &grew);
    printf("(the long way, aboard after %d ticks) ", t);
    ASSERT(t > 0);
    mv_end();
    /* A transport that cannot move has no long way to fall back on: its
     * rider takes that way from the start. */
    ASSERT_NOT_NULL(mv_mesa());
    UnitDef *gd = (UnitDef *)Units_GetDef(MV_DEF_GALLEY);   /* test-only */
    gd->transport_distance = 100;
    gd->max_velocity = 0.0f;
    {
        int32_t kx = (MV_MESA_X0 + 24) * 16, ky = (MV_MESA_Y0 + MV_MESA_Y1) * 8;
        /* The rider first, so the ship finds it already walking. */
        int rider = Units_Spawn(MV_DEF_KNIGHT, 1, 0, kx, ky);
        int ship = Units_Spawn(MV_DEF_GALLEY, 1, 0, kx - 900, ky);
        ASSERT_EQ_INT(1, Units_OrderLoadList(ship, &rider, 1, 0));
        for (t = 1; t <= 6000; t++) {
            Units_TickEngines();
            if (mv_unit(rider)->alive == UNIT_ALIVE_TRANSPORTED) break;
            if (mv_unit(ship)->cmd_kind != UNIT_CMD_LOAD) break;
        }
        printf("(to a ship that cannot move, aboard after %d ticks, at %d,%d) ",
               t, mv_unit(rider)->world_x, mv_unit(rider)->world_y);
        ASSERT_EQ_INT(UNIT_ALIVE_TRANSPORTED, (int)mv_unit(rider)->alive);
    }
    mv_end();
    /* Behind a walker on a pillar of a wider top, which no ship comes in
     * reach of and which it cannot leave, the rider's own steps never take
     * it back off from the ship by more than the bound, wherever that goes. */
    GameWorld *w = mv_mesa();
    ASSERT_NOT_NULL(w);
    int px = MV_MESA_X0 + 16, py = (MV_MESA_Y0 + MV_MESA_Y1) / 2;
    for (int y = MV_MESA_Y0 - 24; y <= MV_MESA_Y1 + 24; y++)
        for (int x = MV_MESA_X0; x <= MV_MESA_X1; x++)
            w->tnt.heightmap[y * w->tnt.height_w + x] = MV_MESA_TOP;
    for (int y = py - 2; y <= py + 2; y++)
        for (int x = px - 2; x <= px + 2; x++)
            w->tnt.heightmap[y * w->tnt.height_w + x] = 255;
    TAK_PathCacheReset();
    int32_t rx = px * 16, ry = py * 16 - 100;
    int ship = Units_Spawn(MV_DEF_GALLEY, 1, 0, rx - 900, ry);
    int list[2] = { Units_Spawn(MV_DEF_WALKER, 1, 0, px * 16, py * 16),
                    Units_Spawn(MV_DEF_KNIGHT, 1, 0, rx, ry) };
    ASSERT_EQ_INT(2, Units_OrderLoadList(ship, list, 2, 0));
    double off = 0.0, low = 0.0, most = 0.0;
    for (t = 1; t <= 6000; t++) {
        Unit was = *mv_unit(list[1]);
        Units_TickEngines();
        const Unit *r = mv_unit(list[1]), *s = mv_unit(ship);
        if (r->alive == UNIT_ALIVE_TRANSPORTED) break;
        off += sqrt((double)mv_dist2(r, s->world_x, s->world_y)) -
               sqrt((double)mv_dist2(&was, s->world_x, s->world_y));
        if (off < low) low = off;
        if (off - low > most) most = off - low;
    }
    printf("(behind a stuck one, aboard after %d ticks, never over %d px) ", t,
           (int)most);
    ASSERT_EQ_INT(UNIT_ALIVE_TRANSPORTED, (int)mv_unit(list[1])->alive);
    ASSERT(most <= 64.0);
    mv_end();
}

/* A rider held where it stands, by a spike beside it and a crowd pressing
 * onto its spot, keeps its speed up as it pushes. The galley's walk given
 * up out of reach starts the long way, and the pickup ends either way. */
TEST(a_rider_held_in_place_does_not_hold_its_transport) {
    GameWorld *w = mv_mesa();
    ASSERT_NOT_NULL(w);
    ((UnitDef *)Units_GetDef(MV_DEF_GALLEY))->transport_distance = 100;
    int kx = MV_MESA_X1 - 1, ky = (MV_MESA_Y0 + MV_MESA_Y1) / 2;
    w->tnt.heightmap[(ky - 1) * w->tnt.height_w + kx - 1] = 255;
    TAK_PathCacheReset();
    int32_t rx = kx * 16, ry = ky * 16;
    int rider = Units_Spawn(MV_DEF_KNIGHT, 1, 0, rx, ry);
    int ship = Units_Spawn(MV_DEF_GALLEY, 1, 0, rx - 900, ry);
    for (int i = 0; i < 8; i++) {
        int h = Units_Spawn(MV_DEF_WALKER, 1, 0, rx - 64 + (i % 4) * 32,
                            ry + (i < 4 ? -64 : 64));
        Units_OrderMove(h, rx, ry);
    }
    ASSERT_EQ_INT(1, Units_OrderLoadList(ship, &rider, 1, 0));
    int t, lifted = 0, pushing = 0;
    for (t = 1; t <= 6000; t++) {
        Units_TickEngines();
        const Unit *r = mv_unit(rider), *s = mv_unit(ship);
        if (r->alive == UNIT_ALIVE_TRANSPORTED || s->cmd_kind != UNIT_CMD_LOAD)
            break;
        if (r->velocity != 0) pushing++;
        /* XFER_LONG_WAY in units.c: the bound is off for this pickup. */
        if (!lifted && (s->xfer_wait & 0x80)) lifted = t;
    }
    printf("(pushing %d of %d ticks, long way from %d, the pickup ends at %d) ",
           pushing, t - 1, lifted, t);
    ASSERT(pushing >= (t - 1) * 9 / 10);
    ASSERT(lifted > 0);
    ASSERT(t <= 6000);
    mv_end();
}

/* ── the narrow band (#60) ── */

/* A band of land with deep water north and a cliff south. Its east end
 * joins a field on the north shore, so the way to a goal across the bay
 * is east, round the head of the bay and back west. */
#define MV_BAND_T0X     40      /* region, top left in 16 px tiles */
#define MV_BAND_T0Y     40
#define MV_BAND_TW      80
#define MV_BAND_TH      44
#define MV_BAND_SHORE   10      /* last corner row of the north field */
#define MV_BAND_BAY      8      /* water rows between the field and the band */
#define MV_BAND_NECK    60      /* local column where the band meets the field */
#define MV_BAND_LAND    80
#define MV_BAND_ROCK   180
#define MV_BAND_SEA     60
#define MV_BAND_ROW0    (MV_BAND_SHORE + 1 + MV_BAND_BAY)

static int mv_band_corner(int cx, int cy, int width, int align) {
    int lx = cx - MV_BAND_T0X, ly = cy - MV_BAND_T0Y;
    int row0 = MV_BAND_ROW0 + align;
    if (lx < 2 || lx > MV_BAND_TW - 2 || ly < 2 || ly > MV_BAND_TH - 2)
        return MV_BAND_ROCK + ((cx + cy) & 1) * 60;   /* closed border */
    if (ly <= MV_BAND_SHORE) return MV_BAND_LAND;     /* the north field */
    if (ly < row0) return lx >= MV_BAND_NECK ? MV_BAND_LAND : 0;  /* the bay */
    if (ly <= row0 + width) return MV_BAND_LAND;      /* the band */
    return MV_BAND_ROCK + ((cx + cy) & 1) * 60;       /* the cliff */
}

/* The monarch, a black knight and a trooper from units/tarnecro.fbi,
 * tarblack.fbi and tartroop.fbi: GROUND2, GROUND3 and GROUND2. */
enum { MV_BAND_NECRO = MV_DEF_COUNT, MV_BAND_BLACK, MV_BAND_TROOP,
       MV_BAND_DEFS };

static void mv_band_walker(UnitDef *d, const char *name, const char *mclass,
                           float velocity, float turn) {
    mv_fill_def(d, name, mclass, velocity, 2000);
    d->acceleration = 10.0f;
    d->brake_rate = 10.0f;
    d->turn_rate = turn;
    d->turn_in_place_rate = turn;
    d->upright = 1;
}

/* One row: a unit of def in the middle of the band's west end, friends
 * of fdef beside it, sent to the field across the bay. */
#define MV_BAND_GRINDING 0
#define MV_BAND_ARRIVED  1
#define MV_BAND_ENDED    2
static int mv_band_case(const char *label, int width, int align, int def,
                        int fdef, int friends, int ticks) {
    GameWorld *w = mv_world();
    if (!w) return -1;
    UnitDef defs[MV_BAND_DEFS];
    for (int i = 0; i < MV_DEF_COUNT; i++) defs[i] = *Units_GetDef(i);
    mv_band_walker(&defs[MV_BAND_NECRO], "TESTNECRO", "TESTSMALL", 1.5f, 2600.0f);
    mv_band_walker(&defs[MV_BAND_BLACK], "TESTBLACK", "TESTBIG", 2.9f, 1500.0f);
    mv_band_walker(&defs[MV_BAND_TROOP], "TESTTROOP", "TESTSMALL", 1.15f, 2200.0f);
    if (Units_DebugSetDefs(defs, MV_BAND_DEFS) != MV_BAND_DEFS) { mv_end(); return -1; }
    mv_ground_class(&w->moveinfo.classes[0]);
    mv_ground_class(&w->moveinfo.classes[1]);
    w->water_height = MV_BAND_SEA;
    for (int cy = MV_BAND_T0Y; cy <= MV_BAND_T0Y + MV_BAND_TH; cy++)
        for (int cx = MV_BAND_T0X; cx <= MV_BAND_T0X + MV_BAND_TW; cx++)
            w->tnt.heightmap[(size_t)cy * w->tnt.height_w + cx] =
                (uint8_t)mv_band_corner(cx, cy, width, align);
    TAK_PathCacheReset();
    int row0 = MV_BAND_T0Y + MV_BAND_ROW0 + align;
    int32_t sx = (MV_BAND_T0X + 10) * 16 + 8, sy = row0 * 16 + width * 8;
    int32_t gx = sx, gy = (MV_BAND_T0Y + MV_BAND_SHORE / 2) * 16 + 8;
    int h = Units_Spawn(def, 1, 0, sx, sy);
    if (h < 0) { mv_end(); return -1; }
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    /* Friends stand beside him along the band, one to each side. */
    for (int i = 0; i < friends; i++) {
        int32_t fx = sx + ((i & 1) ? 48 : -48) * (i / 2 + 1);
        int f = Units_Spawn(fdef, 1, 0, fx, sy);
        if (f >= 0) Units_DebugSetAggro(f, UNIT_AGGRO_PASSIVE);
    }
    Units_CommandMoveUnit(h, gx, gy);
    int arrived = -1;
    for (int t = 0; t < ticks && arrived < 0; t++) {
        Units_TickEngines();
        if (mv_dist2(mv_unit(h), gx, gy) <= (int64_t)96 * 96) arrived = t;
    }
    const Unit *u = mv_unit(h);
    int outcome = arrived >= 0 ? MV_BAND_ARRIVED
                : u->cmd_kind == UNIT_CMD_NONE ? MV_BAND_ENDED : MV_BAND_GRINDING;
    printf("\n      %-22s arrived at %d, ended %d, at %d,%d", label, arrived,
           u->cmd_kind == UNIT_CMD_NONE, u->world_x, u->world_y);
    mv_end();
    return outcome;
}

/* The narrow band report (#60), one row per ground. Offset and three tile
 * rows split width from the 32 px search grid, one tile hangs half of him
 * over the water, and the trooper shows none of it is about the monarch. */
TEST(a_unit_on_a_band_is_never_stuck) {
    static const struct {
        const char *label; int tiles, offset, def, friend_def, friends, arrives;
    } rows[] = {
        { "wide band",            4, 0, MV_BAND_NECRO, -1,            0, 1 },
        { "narrow band",          2, 0, MV_BAND_NECRO, -1,            0, 1 },
        { "offset band",          3, 1, MV_BAND_NECRO, -1,            0, 1 },
        { "three tile band",      3, 0, MV_BAND_NECRO, -1,            0, 1 },
        /* He cannot pass two escorts on a band a tile wider than a body, nor in
         * the original (legacy:191265-191388), so he need only end the order. */
        { "with friends",         3, 0, MV_BAND_NECRO, MV_BAND_BLACK, 2, 0 },
        { "narrow band, trooper", 2, 0, MV_BAND_TROOP, -1,            0, 1 },
        { "one tile band",        1, 0, MV_BAND_NECRO, -1,            0, 1 },
    };
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        int got = mv_band_case(rows[i].label, rows[i].tiles, rows[i].offset,
                               rows[i].def, rows[i].friend_def,
                               rows[i].friends, 9000);
        ASSERT(got >= 0);
        if (rows[i].arrives) ASSERT_EQ_INT(MV_BAND_ARRIVED, got);
        else ASSERT(got != MV_BAND_GRINDING);
    }
    printf("\n      ");
}

/* ── features in the walkable tests ── */

/* A hundred two cell rocks in a grid over the flat world. Returns the
 * count placed. */
static int mv_rocks(GameWorld *w) {
    FeatureDef fd;
    memset(&fd, 0, sizeof fd);
    strncpy(fd.name, "TESTROCK", sizeof fd.name - 1);
    strncpy(fd.category, "rocks", sizeof fd.category - 1);
    fd.footprint_x = 2;
    fd.footprint_z = 2;
    fd.blocking = 1;
    fd.indestructible = 1;
    if (Features_DebugSetDefs(&fd, 1) != 1) return 0;
    int n = 0;
    for (int j = 0; j < 10; j++)
        for (int i = 0; i < 10; i++) {
            int tx = 10 + i * 17 + (j & 1) * 5, tz = 10 + j * 17;
            if (Features_AddInstance(w, 0, tx, tz, tx * 16 + 16, tz * 16 + 16,
                                     0, -1) >= 0) n++;
        }
    return n;
}

/* A route cache rebuild tests each feature once, not once a tile, and its
 * fill answers as the point test does. A build site search stamps its area
 * once, the stamp answers as the list does, and a search costs one pass. */
TEST(a_route_cache_rebuild_tests_each_feature_once) {
    GameWorld *w = mv_world();
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_INT(100, mv_rocks(w));
    ASSERT(w->feature_count > 64);
    const UnitDef *def = Units_GetDef(MV_DEF_WALKER);
    const MoveClassDef *mc = TAK_MoveInfo_Find(&w->moveinfo, def->movement_class);
    ASSERT_NOT_NULL(mc);
    int tw = (w->map_pixels_w + 15) / 16, th = (w->map_pixels_h + 15) / 16;
    long tiles = (long)tw * th;

    /* The one pass fill against the point test, tile by tile. */
    uint8_t *fill = (uint8_t *)malloc((size_t)tw * (size_t)th);
    ASSERT_NOT_NULL(fill);
    int slope = mc->max_slope > 0 ? (int)mc->max_slope : def->max_slope;
    Terrain_WalkableTiles(w, slope, fill, tw, th);
    long differ = 0, shut = 0;
    for (int ty = 0; ty < th; ty++)
        for (int tx = 0; tx < tw; tx++) {
            int point = Terrain_IsWalkable(w, tx * 16 + 8, ty * 16 + 8, slope);
            if (point != (int)fill[ty * tw + tx]) differ++;
            if (!point) shut++;
        }
    free(fill);
    ASSERT(shut > 0);
    ASSERT_EQ_INT(0, (int)differ);

    TAK_PathCacheReset();
    uint64_t before = Terrain_DebugFeatureTests();
    int bits = 0, clear = 0;
    TAK_PathDebugCellOpen(w, mc, def->max_slope, 4, 4, &bits, &clear);
    uint64_t rebuild = Terrain_DebugFeatureTests() - before;
    ASSERT(rebuild > 0);
    ASSERT(rebuild < (uint64_t)tiles);
    ASSERT(rebuild <= 2u * (uint64_t)w->feature_count);

    /* The stamp and the list on every tile of a wide area, at the tile
     * centres and the corners either side of a tile edge. */
    int32_t ax0 = 64, ay0 = 64, ax1 = 64 + 2000, ay1 = 64 + 2000;
    static const int probe[3] = { 0, 8, 15 };
    enum { MV_AREA = 125 };
    static uint8_t stamped[MV_AREA * MV_AREA * 3];
    long asked = 0, sdiffer = 0, sshut = 0;
    Terrain_BlockingBegin(w, ax0, ay0, ax1, ay1);
    for (int32_t y = ay0, r = 0; y < ay1; y += 16, r++)
        for (int32_t x = ax0, c = 0; x < ax1; x += 16, c++)
            for (int k = 0; k < 3; k++)
                stamped[(r * MV_AREA + c) * 3 + k] = (uint8_t)Terrain_IsWalkable(
                    w, x + probe[k], y + probe[(k + 1) % 3], 12);
    Terrain_BlockingEnd();
    for (int32_t y = ay0, r = 0; y < ay1; y += 16, r++)
        for (int32_t x = ax0, c = 0; x < ax1; x += 16, c++)
            for (int k = 0; k < 3; k++) {
                int listed = Terrain_IsWalkable(w, x + probe[k],
                                                y + probe[(k + 1) % 3], 12);
                asked++;
                if (listed != stamped[(r * MV_AREA + c) * 3 + k]) sdiffer++;
                if (!listed) sshut++;
            }
    ASSERT(sshut > 0);
    ASSERT_EQ_INT(0, (int)sdiffer);

    /* A search for the largest thing the builder makes, six cells square
     * here. The second run finds the route caches warm, so only the
     * ground is counted. */
    ((UnitDef *)Units_GetDef(MV_DEF_HUT))->footprint_x = 6;   /* test-only */
    ((UnitDef *)Units_GetDef(MV_DEF_HUT))->footprint_z = 6;
    int b = Units_Spawn(MV_DEF_BUILDER, 1, 0, 1500, 1500);
    ASSERT(b >= 0);
    Units_DebugSetAggro(b, UNIT_AGGRO_PASSIVE);
    int32_t sx = 0, sy = 0;
    TAK_AI_DebugFindSite(b, MV_DEF_HUT, &sx, &sy);
    before = Terrain_DebugFeatureTests();
    int found = TAK_AI_DebugFindSite(b, MV_DEF_HUT, &sx, &sy);
    uint64_t search = Terrain_DebugFeatureTests() - before;
    printf("(%d features, %ld tiles: rebuild %lu tests, %ld points %ld shut, "
           "site found %d at %d,%d for %lu tests) ", w->feature_count, tiles,
           (unsigned long)rebuild, asked, sshut, found, sx, sy,
           (unsigned long)search);
    ASSERT_EQ_INT(1, found);
    ASSERT(search <= 2u * (uint64_t)w->feature_count);
    mv_end();
    Features_FreeAll();
}

/* A flyer sent from rest to a point 30, 60, 90, 135 and 180 degrees off
 * its facing hooks round onto it: it flies the way it faces, its way never
 * more than 15 degrees off its facing, gaining speed as it comes round
 * with no dip, from when the point is a quarter turn off, and ends on the
 * point. Seen in the original on dragons: one pushes off at an angle to
 * the point and turns into it, always accelerating (D-051). The Black
 * Dragon's rates, units/tardrag.fbi. */
TEST(a_flyer_hooks_round_onto_a_point_off_its_facing) {
    static const float ang[5] = { 30.0f, 60.0f, 90.0f, 135.0f, 180.0f };
    float slip = 0.0f, dip = 0.0f, wide = 0.0f, at60 = 9.0f;
    int64_t worst_end = 0;
    for (int k = 0; k < 5; k++) {
        ASSERT_NOT_NULL(mv_world());
        int w = mv_add_harpy();
        UnitDef *d = (UnitDef *)Units_GetDef(w);   /* test-only */
        d->max_velocity = 9.0f; d->acceleration = 0.2f; d->brake_rate = 0.15f;
        d->turn_rate = 400.0f; d->turn_in_place_rate = 600.0f;
        int h = Units_Spawn(w, 1, 0, 1500, 1500);
        ASSERT(h >= 0);
        Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
        ((Unit *)mv_unit(h))->heading = 0.0f;   /* test-only: facing north */
        float a = ang[k] * 0.0174533f;
        const Unit *u = mv_unit(h);
        int32_t gx = u->world_x + (int32_t)(900.0f * sinf(a));
        int32_t gy = u->world_y - (int32_t)(900.0f * cosf(a));
        float px = (float)u->world_x + u->subpixel_x, py = (float)u->world_y + u->subpixel_y;
        ASSERT(Units_OrderMove(h, gx, gy));
        float was = 0.0f;
        int64_t end2 = INT64_MAX;
        for (int t = 0; t < 1800; t++) {
            Units_TickEngines();
            u = mv_unit(h);
            float x = (float)u->world_x + u->subpixel_x, y = (float)u->world_y + u->subpixel_y;
            float sx = x - px, sy = y - py;
            px = x; py = y;
            float step = sqrtf(sx * sx + sy * sy);
            int64_t d2 = mv_dist2(u, gx, gy);
            if (d2 < end2) end2 = d2;
            /* How far it swings out from the line it began on. */
            float out = fabsf((x - 1500.0f) * cosf(a) + (y - 1500.0f) * sinf(a));
            if (out > wide) wide = out;
            if (!u->flying || d2 < 300 * 300) { was = 0.0f; continue; }
            if (step > 0.3f) {
                float off = fabsf(remainderf(atan2f(sx, -sy) - u->heading, 6.2831853f));
                if (off > slip) slip = off;
            }
            if (was - u->cur_speed_ppt > dip) dip = was - u->cur_speed_ppt;
            was = u->cur_speed_ppt;
            /* Its speed with the point 55 to 60 degrees off its facing,
             * in the turns that begin further off than that. */
            float to = fabsf(remainderf(atan2f((float)gx - x, -((float)gy - y)) - u->heading,
                                        6.2831853f));
            if (k >= 2 && to > 0.96f && to < 1.05f && u->cur_speed_ppt < at60)
                at60 = u->cur_speed_ppt;
        }
        if (end2 > worst_end) worst_end = end2;
        mv_end();
    }
    printf("(its way at most %.0f degrees off its facing, biggest loss of speed in a "
           "tick %.3f px, at least %.2f of 4.50 px a tick with its point 60 degrees off, "
           "swings %.0f px wide at most, ends %.0f px from its point) ",
           (double)slip * 57.29578, (double)dip, (double)at60, (double)wide,
           sqrt((double)worst_end));
    /* Its turning speed is 0.99 px a tick. */
    ASSERT(at60 > 1.2f && at60 < 4.5f);
    ASSERT(slip < 0.35f);
    ASSERT(dip < 0.01f);
    ASSERT(worst_end <= 12 * 12);
}

/* The Black Dragon's rates flying at the map's west edge and sent back: its
 * turn carries it nearly to the edge, which alone bounds a flyer
 * (legacy:226359-226375), and it comes round onto its point (D-051). */
TEST(a_flyer_turning_at_the_maps_edge_slides_along_its_rim) {
    ASSERT_NOT_NULL(mv_world());
    int w = mv_add_harpy();
    ASSERT(w >= 0);
    UnitDef *d = (UnitDef *)Units_GetDef(w);   /* test-only */
    d->max_velocity = 9.0f; d->acceleration = 0.2f; d->brake_rate = 0.15f;
    d->turn_rate = 400.0f; d->turn_in_place_rate = 600.0f;
    int h = Units_Spawn(w, 1, 0, 1700, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ((Unit *)mv_unit(h))->heading = 4.7123890f;   /* test-only: facing west */
    ASSERT(Units_OrderMove(h, 0, 1500));
    for (int t = 0; t < 2000 && mv_unit(h)->world_x >= 110; t++) Units_TickEngines();
    float in = mv_unit(h)->cur_speed_ppt;
    ASSERT(Units_OrderMove(h, 1700, 1500));
    int32_t least = mv_unit(h)->world_x;
    int back = -1;
    for (int t = 0; t < 2400 && back < 0; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->world_x < least) least = u->world_x;
        if (mv_dist2(u, 1700, 1500) <= 12 * 12) back = t;
    }
    printf("(in at %.2f px a tick, least x %d, back after %d ticks) ", (double)in, least, back);
    ASSERT(in >= 1.8f);
    ASSERT(least >= 0 && least < 32);
    ASSERT(back >= 0);
    /* Sent to a point off the map, it ends its move on the edge. */
    ASSERT(Units_OrderMove(h, -40, 1500));
    int done = -1, at = -1;
    for (int t = 0; t < 2400 && done < 0; t++) {
        Units_TickEngines();
        if (mv_unit(h)->cmd_kind != UNIT_CMD_MOVE) { done = t; at = mv_unit(h)->world_x; }
    }
    printf("(a point off the map: move ends after %d ticks at x %d) ", done, at);
    ASSERT(done >= 0);
    ASSERT(at >= 0 && at <= 8);
    /* Sent at the play area's east and south edges, its speed carries it
     * past the border, where the original's flyers go too, and it comes
     * back (legacy:224660-224661, legacy:226359-226375). */
    static const int32_t edge[2][2] = { { 3030, 1500 }, { 1700, 2935 } };
    for (int k = 0; k < 2; k++) {
        ASSERT(Units_OrderMove(h, 1700, 1500));
        for (int t = 0; t < 2400 && mv_dist2(mv_unit(h), 1700, 1500) > 12 * 12; t++)
            Units_TickEngines();
        ASSERT(Units_OrderMove(h, edge[k][0], edge[k][1]));
        int32_t far = 0;
        for (int t = 0; t < 2400 && mv_unit(h)->cmd_kind == UNIT_CMD_MOVE; t++) {
            Units_TickEngines();
            int32_t p = k ? mv_unit(h)->world_y : mv_unit(h)->world_x;
            if (p > far) far = p;
        }
        ASSERT(Units_OrderMove(h, 1700, 1500));
        back = -1;
        for (int t = 0; t < 2400 && back < 0; t++) {
            Units_TickEngines();
            const Unit *u = mv_unit(h);
            int32_t p = k ? u->world_y : u->world_x;
            if (p > far) far = p;
            if (mv_dist2(u, 1700, 1500) <= 12 * 12) back = t;
        }
        printf("(%s: out to %d, back after %d ticks) ", k ? "south" : "east", far, back);
        ASSERT(far > (k ? MV_TILES * 16 - 128 : MV_TILES * 16 - 32));
        ASSERT(far < MV_TILES * 16);
        ASSERT(back >= 0);
    }
    mv_end();
}

/* The Wisp from units/zonflies.fbi on queued points turning 45 then 90
 * degrees to its right: it turns onto each from its ring, keeps more of
 * its speed through the gentler turn, and is drawn rolled into its
 * turns (D-051). */
TEST(a_flyer_cuts_its_queued_corners_at_speed) {
    ASSERT_NOT_NULL(mv_world());
    int wisp = mv_add_harpy();
    ASSERT(wisp >= 0);
    UnitDef *d = (UnitDef *)Units_GetDef(wisp);   /* test-only */
    d->max_velocity = 4.0f;
    d->acceleration = 0.5f;
    d->brake_rate = 0.25f;
    d->turn_rate = 1000.0f;
    d->bank_scale = 1.0f;
    int h = Units_Spawn(wisp, 1, 0, 1000, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    static const int32_t wx[3] = { 1400, 1683, 1400 }, wy[3] = { 1500, 1783, 2066 };
    for (int k = 0; k < 3; k++) {
        UnitMoveLeg leg;
        memset(&leg, 0, sizeof leg);
        leg.x = wx[k];
        leg.y = wy[k];
        leg.kind = UNIT_LEG_MOVE;
        ASSERT_EQ_INT(1, Units_OrderMoveLeg(h, &leg, k > 0));
    }
    int64_t best[2] = { INT64_MAX, INT64_MAX };
    float slowest[2] = { 1e9f, 1e9f }, top = 0.0f, bank_hi = 0.0f, bank_lo = 0.0f;
    float slip = 0.0f;
    for (int t = 0; t < 1800; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->cur_speed_ppt > top) top = u->cur_speed_ppt;
        /* How far its course lies off its facing by its corners. */
        float off = fabsf(remainderf((float)u->course * (6.2831853f / 65536.0f) - u->heading,
                                     6.2831853f));
        if (u->flying && u->cur_speed_ppt > 1.0f && off > slip &&
            (mv_dist2(u, wx[0], wy[0]) <= 160 * 160 || mv_dist2(u, wx[1], wy[1]) <= 160 * 160))
            slip = off;
        float bank = Units_DrawRoll(u);
        if (mv_dist2(u, wx[0], wy[0]) <= 160 * 160 || mv_dist2(u, wx[1], wy[1]) <= 160 * 160) {
            if (bank > bank_hi) bank_hi = bank;
            if (bank < bank_lo) bank_lo = bank;
        }
        for (int k = 0; k < 2; k++) {
            int64_t d2 = mv_dist2(u, wx[k], wy[k]);
            if (d2 < best[k]) best[k] = d2;
            if (u->flying && d2 <= 160 * 160 && u->cur_speed_ppt < slowest[k])
                slowest[k] = u->cur_speed_ppt;
        }
    }
    printf("(nearest %.0f and %.0f px, slowest by them %.2f and %.2f of %.2f, "
           "its course at most %.0f degrees off its facing, banked %.0f to %.0f "
           "degrees) ",
           sqrt((double)best[0]), sqrt((double)best[1]),
           (double)slowest[0], (double)slowest[1], (double)top, (double)slip * 57.29578,
           (double)bank_lo * 57.29578, (double)bank_hi * 57.29578);
    ASSERT(slip < 0.35f);
    ASSERT(top >= 1.9f);
    ASSERT(best[0] <= 150 * 150 && best[1] <= 150 * 150);
    /* It hooks round both corners from its ring, carrying most of its
     * speed, and the sharper costs it more. */
    ASSERT(slowest[0] >= top * 0.9f);
    ASSERT(slowest[1] >= top * 0.65f && slowest[1] < slowest[0]);
    /* Both corners turn it right: it rolls that way, and the other way
     * only by a small correction. */
    ASSERT(bank_hi >= 0.25f && bank_hi <= 0.57f);
    ASSERT(bank_lo >= -0.1f);
    mv_end();
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    TEST_SUITE("Movement without game data");
    RUN(a_move_order_ends_at_its_point);
    RUN(a_click_sends_the_unit_to_the_ground_under_the_pointer);
    RUN(a_marquee_takes_the_units_it_is_drawn_over);
    RUN(a_walker_crosses_open_ground);
    RUN(a_script_that_walks_itself_runs_the_only_walk);
    RUN(unit_walks_around_a_wall_of_friendly_units);
    RUN(units_do_not_stack_on_one_another);
    RUN(two_units_walking_into_each_other_give_way);
    RUN(two_files_of_units_walk_through_each_other);
    RUN(a_line_abreast_holds_its_lane);
    RUN(a_unit_that_covers_ground_without_closing_on_its_goal_climbs_the_ladder);
    RUN(a_builder_that_cannot_reach_its_site_gives_the_build_up);
    RUN(a_near_blocked_unit_holds_its_line);
    RUN(a_wide_unit_walks_a_corridor_its_own_width);
    RUN(ground_the_map_marks_impassable_is_walked_round);
    RUN(a_walker_takes_the_multiplier_of_the_ground_it_is_on);
    RUN(a_tick_opens_a_bounded_number_of_cells_on_route_searches);
    RUN(a_group_sent_to_one_place_sets_out_together);
    RUN(a_frame_whose_builder_is_not_closing_frees_the_site);
    RUN(a_builder_walking_a_long_way_keeps_its_frame);
    TEST_SUITE("Ships");
    RUN(ships_sent_to_one_place_keep_their_hulls_apart);
    RUN(a_shipyard_launches_ship_after_ship);
    RUN(a_shipyard_builds_past_an_idle_ship_on_its_pad);
    RUN(a_shipyard_tests_its_pad_with_the_rolled_hull);
    RUN(a_shipyard_leaves_a_ship_parked_by_its_rally_point_alone);
    RUN(a_loaded_world_sees_the_ships_a_running_one_does);
    RUN(two_ships_caught_bow_to_bow_get_past_each_other);
    RUN(a_shipyard_in_a_corner_launches_its_whole_queue);
    RUN(a_ship_sails_round_a_ship_standing_in_its_way);
    RUN(a_fast_ship_goes_by_a_slow_one_ahead);
    RUN(a_ship_held_with_no_way_round_goes_through);
    RUN(a_ship_held_before_a_wide_sea_goes_through);
    RUN(a_ship_whose_tick_ran_out_of_searches_still_goes_through);
    RUN(a_held_ship_keeps_its_hold_through_orders_given_again);
    RUN(a_ship_put_aboard_lets_go_of_its_hold);
    RUN(a_ship_walking_back_to_its_post_keeps_its_hold);
    RUN(a_held_ship_that_stops_lets_go_of_its_hold);
    RUN(a_ship_mending_another_does_not_swing_round);
    RUN(a_skiff_bow_to_bow_with_a_ship_mends_it);
    RUN(a_fleet_sails_a_narrow_strait);
    RUN(a_ground_crowd_packs_as_it_did);
    TEST_SUITE("Flyers");
    RUN(flyers_sent_to_one_place_do_not_stack);
    RUN(flyers_without_flight_scripts_part_and_land);
    RUN(a_flyer_taken_over_in_the_air_is_still_up);
    RUN(a_patrolling_flock_spreads_out);
    RUN(flyers_side_by_side_step_apart);
    RUN(a_flyer_lands_clear_and_holds_its_ground);
    RUN(the_landing_test_is_the_originals);
    RUN(a_flyer_left_over_open_sea_stays_up);
    RUN(a_flyer_stopped_off_the_shore_lands_on_the_island);
    RUN(a_flyer_stopped_over_land_lands_where_it_is);
    RUN(a_flyer_keeps_its_height_over_a_step_in_the_ground);
    RUN(a_landing_flyer_is_in_the_air_until_it_is_down);
    RUN(the_landing_search_repeats_exactly);
    RUN(a_flyer_cruises_over_the_sea_not_the_sea_floor);
    RUN(a_ship_is_drawn_at_its_waterline_not_on_the_sea_floor);
    RUN(a_building_on_a_water_yard_floats_at_its_waterline);
    RUN(a_unit_under_the_sea_tells_its_script_it_is_in_water);
    RUN(a_flyer_never_lands_on_sea_it_had_not_explored);
    RUN(a_crowded_flying_builder_steps_out_and_builds_on);
    TEST_SUITE("Hover attack");
    RUN(a_hover_flock_spreads_round_a_still_target);
    RUN(a_hover_attacker_holds_its_bearing_off_a_ground_point);
    RUN(a_hover_attacker_fires_as_it_flies);
    RUN(a_crowded_hover_attacker_steps_out_far_and_gives_up);
    RUN(a_hover_attacker_flies_round_a_target_its_shots_do_not_hurt);
    RUN(a_walker_does_not_push_a_hover_attacker_back);
    RUN(a_flyer_without_hoverattack_attacks_in_runs);
    RUN(a_flyer_on_an_attack_run_stays_on_the_map);
    RUN(a_dropped_shot_falls_onto_its_aim);
    RUN(a_patrolling_flyer_carries_its_speed_round_its_points);
    RUN(a_flyer_hooks_round_onto_a_point_off_its_facing);
    RUN(a_flyer_turning_at_the_maps_edge_slides_along_its_rim);
    RUN(a_flyer_cuts_its_queued_corners_at_speed);
    RUN(a_mission_list_takes_a_flyer_through_its_moves);
    RUN(a_mission_lists_moves_keep_what_the_player_queues);
    RUN(a_mission_lists_patrol_is_one_route_round_its_start);
    RUN(a_patrolling_ship_rounds_its_points_and_keeps_off_a_tower_on_one);
    RUN(a_patrolling_walker_turns_back_at_a_building_on_its_point);
    RUN(a_patrol_leg_past_a_building_before_the_one_on_its_point_is_searched);
    RUN(a_searched_patrol_leg_to_a_built_point_stops_at_its_end);
    TEST_SUITE("State hash");
    RUN(a_repeated_run_hashes_the_same);
    RUN(a_cold_planner_hashes_the_same);
    TEST_SUITE("From the screen suite");
    RUN(a_refused_step_banks_no_distance);
    RUN(a_ship_that_dies_leaves_its_wreck);
    RUN(flyer_takes_off_flaps_and_lands);
    RUN(war_galley_attacks_shore_target);
    RUN(unload_in_range_does_not_move_the_ship);
    RUN(unload_out_of_range_stops_at_transport_distance);
    RUN(unload_into_deep_water_is_refused);
    RUN(a_rider_cut_off_from_its_ship_never_walks_off_and_gets_aboard);
    RUN(a_rider_held_in_place_does_not_hold_its_transport);
    RUN(a_unit_on_a_band_is_never_stuck);
    RUN(a_route_cache_rebuild_tests_each_feature_once);
    TEST_REPORT();
}
