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
       MV_DEF_SKIFF, MV_DEF_MANOWAR, MV_DEF_YARD, MV_DEF_SEA_COUNT };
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

/* A flat world with an occupancy layer, two move classes and two
 * synthetic defs. A sea world is the same under water deep enough to
 * sail, with the game's water classes and ships besides. Returns NULL
 * if anything could not be built. */
static GameWorld *mv_world_with(int sea) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.line_of_sight = 0;
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return NULL;
    GameWorld *w = World_Get();
    if (!w) return NULL;
    w->map_pixels_w = MV_TILES * 16;
    w->map_pixels_h = MV_TILES * 16;
    w->viewport_w = 640;
    w->viewport_h = 480;
    w->water_height = sea ? MV_WATER : 0;
    w->tnt.width_tiles = MV_TILES;
    w->tnt.height_tiles = MV_TILES;
    w->tnt.height_w = MV_TILES + 1;
    w->tnt.height_h = MV_TILES + 1;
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
     * of War (docs/notes/2026-10-02-ship-hulls.md). */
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
 * rung, the one that ends an order nothing can serve, was never
 * reached. Measured on the unfixed mover: after 3000 ticks the order
 * was still live, the unit had paced 2023 px, was no closer to the
 * goal than the 345 px it started at, and the ladder had reset three
 * times and never climbed past its first rung of four.
 */
#define MV_POCKET_TICKS 3000

TEST(a_unit_that_covers_ground_without_closing_on_its_goal_gives_up) {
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
    /* So the ladder climbed all four rungs and ended the order. The
     * two resets it took on the way are the mover really getting
     * further along its route than it ever had, which is progress and
     * is meant to start the ladder over. There can only ever be a
     * bounded number of those, because the best way left to walk only
     * ever falls. */
    ASSERT_EQ_INT(4, max_esc);
    ASSERT(resets <= 4);
    ASSERT(ended > 0);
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

/* How far two hulls run into each other, 0 when they are clear. */
static float mv_hull_overlap(const Unit *a, const Unit *b) {
    float a0x, a0y, a1x, a1y, ar, b0x, b0y, b1x, b1y, br;
    mv_hull_line(a, &a0x, &a0y, &a1x, &a1y, &ar);
    mv_hull_line(b, &b0x, &b0y, &b1x, &b1y, &br);
    float d = mv_seg_dist(a0x, a0y, a1x, a1y, b0x, b0y, b1x, b1y);
    float o = ar + br - d;
    return o > 0.0f ? o : 0.0f;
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

/* A ship parked near the rally point is no business of the yard's while
 * its products sail past it (M-012). */
TEST(a_shipyard_leaves_a_ship_parked_by_its_rally_point_alone) {
    ASSERT_NOT_NULL(mv_sea());
    int32_t yx = 1536, yy = 1536;
    int yard = Units_Spawn(MV_DEF_YARD, 1, 0, yx, yy);
    int parked = Units_Spawn(MV_DEF_GALLEY, 1, 0, yx + 150, yy + 450);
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

/* The tick by which n Harpies sent to one point are all down, -1 when
 * they are not by tick 9000. */
static int mv_flock_down_at(int n) {
    if (!mv_world()) return -1;
    int harpy = mv_add_harpy();
    if (harpy < 0) return -1;
    int h[30];
    if (n > 30) n = 30;
    for (int i = 0; i < n; i++) {
        h[i] = Units_Spawn(harpy, 1, 0, 1000 + (i % 5) * 48, 1500 + (i / 5) * 48);
        if (h[i] < 0) return -1;
        Units_DebugSetAggro(h[i], UNIT_AGGRO_PASSIVE);
    }
    for (int i = 0; i < n; i++) Units_OrderMove(h[i], 2000, 1600);
    int down = -1;
    for (int t = 0; t < 9000 && down < 0; t++) {
        Units_TickEngines();
        int up = 0;
        for (int i = 0; i < n; i++) {
            const Unit *u = mv_unit(h[i]);
            up += u->flying || u->flight_alt > 0.0f;
        }
        if (!up && t > 60) down = t;
    }
    mv_end();
    return down;
}

/* M-017: a flock gives its point up for the ring once the crowd steps it
 * out there. Making for the point alone, ten took 2134 ticks, twenty 4218. */
TEST(a_flock_sent_to_one_point_settles_quickly) {
    int ten = mv_flock_down_at(10), twenty = mv_flock_down_at(20);
    printf("(ten down at tick %d, twenty at %d) ", ten, twenty);
    ASSERT(ten > 0 && ten <= 1700);
    ASSERT(twenty > 0 && twenty <= 2200);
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
    /* The footprint must stop short of the last column. */
    ASSERT_EQ_INT(1, Units_DebugCanLandAt(drag, 187 * 16 + 32, 1504));
    ASSERT_EQ_INT(0, Units_DebugCanLandAt(drag, 188 * 16 + 32, 1504));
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
        if (!stopped && u->flying && u->flight_alt >= 150.0f) {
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

/* BeginLanding starts the descent (legacy:24302), and setSFXoccupy says
 * 5 until the flyer is down: the script's landing loop runs on that 5. */
TEST(a_landing_flyer_is_in_the_air_until_it_is_down) {
    ASSERT_NOT_NULL(mv_island());
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2300, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, 2900, 1500);
    int stopped = 0, descent = 0, not_air = 0, down = 0, began = -1;
    float began_at = -1.0f;
    for (int t = 0; t < 4000 && !down; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (!stopped && u->flying && u->flight_alt >= 150.0f) {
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
    printf("(landing began %.0f px up, %d of %d descent ticks not in the air) ",
           (double)began_at, not_air, descent);
    ASSERT(down);
    ASSERT_EQ_INT(1, began);
    ASSERT(began_at > 100.0f);
    ASSERT(descent > 0);
    ASSERT_EQ_INT(0, not_air);
    /* Down on dry ground it is told 1. */
    ASSERT_EQ_INT(1, (int)u->sfx_occupy);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(h, UNIT_SCRIPT_EV_BEGIN_LANDING));
    mv_end();
}

/* The tick a flyer that has flown comes down, -1 when not by tick 4000. */
static int mv_flyer_down_at(int h) {
    int flew = 0;
    for (int t = 0; t < 4000; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->flying) flew = 1;
        if (flew && !u->flying && u->flight_alt <= 0.0f) return t;
    }
    return -1;
}

/* A lone flyer sent to a point over clear ground comes down on the point,
 * as the original's was seen to (docs/notes/2026-10-04-air-traffic.md). */
TEST(a_flyer_sent_to_a_point_comes_down_on_it) {
    ASSERT_NOT_NULL(mv_island());
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2300, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    int32_t gx = 2800, gy = 1500;
    Units_OrderMove(h, gx, gy);
    int landed_at = mv_flyer_down_at(h);
    const Unit *u = mv_unit(h);
    printf("(down at tick %d, %.0f px from the point) ", landed_at,
           sqrt((double)mv_dist2(u, gx, gy)));
    ASSERT(landed_at >= 0);
    ASSERT_EQ_INT(UNIT_CMD_NONE, u->cmd_kind);
    ASSERT(mv_dist2(u, gx, gy) <= (int64_t)32 * 32);
    mv_end();
}

/* M-017: one try at the point per order. A flyer that gave its point up
 * and is sent on by the computer's own move tries the new point. */
TEST(a_flyer_sent_on_after_giving_its_point_up_tries_the_new_one) {
    ASSERT_NOT_NULL(mv_island());
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2300, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_OrderMove(h, 2500, 1500);
    for (int t = 0; t < 60 && !mv_unit(h)->air_band; t++) Units_TickEngines();
    ASSERT(mv_unit(h)->air_band != 0);
    /* As the crowd would have it. */
    ((Unit *)mv_unit(h))->air_band |= UNIT_AIR_BAND_RING;
    int32_t gx = 2900, gy = 1500;
    Units_CommandMoveUnit(h, gx, gy);
    int landed_at = mv_flyer_down_at(h);
    const Unit *u = mv_unit(h);
    printf("(down at tick %d, %.0f px from the new point) ", landed_at,
           sqrt((double)mv_dist2(u, gx, gy)));
    ASSERT(landed_at >= 0);
    ASSERT(mv_dist2(u, gx, gy) <= (int64_t)32 * 32);
    mv_end();
}

/* A flyer on queued points goes over each and slows there, as the
 * original's was seen to (docs/notes/2026-10-04-air-traffic.md). */
TEST(a_flyer_on_queued_points_slows_at_each) {
    ASSERT_NOT_NULL(mv_island());
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2300, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    static const int32_t wx[3] = { 2550, 2550, 2800 }, wy[3] = { 1500, 1800, 1800 };
    for (int k = 0; k < 3; k++) {
        UnitMoveLeg leg;
        memset(&leg, 0, sizeof leg);
        leg.x = wx[k];
        leg.y = wy[k];
        leg.kind = UNIT_LEG_MOVE;
        ASSERT_EQ_INT(1, Units_OrderMoveLeg(h, &leg, k > 0));
    }
    int64_t best[3] = { INT64_MAX, INT64_MAX, INT64_MAX };
    float slowest[3] = { 1e9f, 1e9f, 1e9f }, top = 0.0f;
    for (int t = 0; t < 3000; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->cur_speed_ppt > top) top = u->cur_speed_ppt;
        for (int k = 0; k < 3; k++) {
            int64_t d2 = mv_dist2(u, wx[k], wy[k]);
            if (d2 < best[k]) best[k] = d2;
            if (u->flying && d2 <= 24 * 24 && u->cur_speed_ppt < slowest[k])
                slowest[k] = u->cur_speed_ppt;
        }
    }
    printf("(nearest %.0f, %.0f and %.0f px, slowest there %.2f, %.2f and "
           "%.2f of %.2f) ", sqrt((double)best[0]), sqrt((double)best[1]),
           sqrt((double)best[2]), (double)slowest[0], (double)slowest[1],
           (double)slowest[2], (double)top);
    for (int k = 0; k < 3; k++) {
        ASSERT(best[k] <= 12 * 12);
        /* Well under its cruise, whether or not it comes to a stop. */
        ASSERT(slowest[k] <= top * 0.5f);
    }
    mv_end();
}

/* The Wisp from units/zonflies.fbi on queued points turning 45 then 90
 * degrees to its right: seen in the original, it is down to about half
 * its speed over the first and all but stopped over the second, goes
 * over each, and is drawn rolled into its turns
 * (docs/notes/2026-11-15-flyers-slow-for-a-corner.md). */
TEST(a_flyer_slows_for_a_queued_corner_by_its_turn) {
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
    for (int t = 0; t < 1800; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->cur_speed_ppt > top) top = u->cur_speed_ppt;
        float bank = Units_DrawRoll(u);
        if (mv_dist2(u, wx[0], wy[0]) <= 80 * 80 || mv_dist2(u, wx[1], wy[1]) <= 80 * 80) {
            if (bank > bank_hi) bank_hi = bank;
            if (bank < bank_lo) bank_lo = bank;
        }
        for (int k = 0; k < 2; k++) {
            int64_t d2 = mv_dist2(u, wx[k], wy[k]);
            if (d2 < best[k]) best[k] = d2;
            if (u->flying && d2 <= 32 * 32 && u->cur_speed_ppt < slowest[k])
                slowest[k] = u->cur_speed_ppt;
        }
    }
    printf("(nearest %.0f and %.0f px, slowest there %.2f and %.2f of %.2f, "
           "banked %.0f to %.0f degrees) ",
           sqrt((double)best[0]), sqrt((double)best[1]),
           (double)slowest[0], (double)slowest[1], (double)top,
           (double)bank_lo * 57.29578, (double)bank_hi * 57.29578);
    ASSERT(top >= 1.9f);
    ASSERT(best[0] <= 16 * 16 && best[1] <= 12 * 12);
    ASSERT(slowest[0] >= top * 0.35f && slowest[0] <= top * 0.7f);
    ASSERT(slowest[1] <= top * 0.2f);
    /* Both corners turn it right: it rolls that way, and the other way
     * only by a small correction. */
    ASSERT(bank_hi >= 0.35f && bank_hi <= 0.8f);
    ASSERT(bank_lo >= -0.1f);
    mv_end();
}

/* The route flyer's turninplacerate, and the ticks it hung in the air:
 * flying with a speed and moving under half of it. */
static float g_mv_route_tip;
static int g_mv_route_hung;

/* A flyer of the given rates flown from (1000, 1500) over n queued points:
 * how near it came to each, in px. -1 if it could not be set up. */
static int mv_route_nearest(float speed, float accel, float brake, float turn,
                            const int32_t *wx, const int32_t *wy, int n,
                            int ticks, double *nearest) {
    if (!mv_world()) return -1;
    int fly = mv_add_harpy();
    if (fly < 0) { mv_end(); return -1; }
    UnitDef *d = (UnitDef *)Units_GetDef(fly);   /* test-only */
    d->max_velocity = speed;
    d->acceleration = accel;
    d->brake_rate = brake;
    d->turn_rate = turn;
    d->turn_in_place_rate = g_mv_route_tip;
    g_mv_route_hung = 0;
    int h = Units_Spawn(fly, 1, 0, 1000, 1500);
    if (h < 0) { mv_end(); return -1; }
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    for (int k = 0; k < n; k++) {
        UnitMoveLeg leg;
        memset(&leg, 0, sizeof leg);
        leg.x = wx[k];
        leg.y = wy[k];
        leg.kind = UNIT_LEG_MOVE;
        if (Units_OrderMoveLeg(h, &leg, k > 0) != 1) { mv_end(); return -1; }
    }
    int64_t best[8];
    for (int k = 0; k < n; k++) best[k] = INT64_MAX;
    float px = 0.0f, py = 0.0f;
    for (int t = 0; t < ticks; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        float x = (float)u->world_x + u->subpixel_x, y = (float)u->world_y + u->subpixel_y;
        if (t > 0 && u->flying && u->cur_speed_ppt > 0.0f &&
            fabsf(x - px) + fabsf(y - py) < 0.5f * u->cur_speed_ppt) g_mv_route_hung++;
        px = x;
        py = y;
        for (int k = 0; k < n; k++) {
            int64_t d2 = mv_dist2(u, wx[k], wy[k]);
            if (d2 < best[k]) best[k] = d2;
        }
    }
    for (int k = 0; k < n; k++) nearest[k] = sqrt((double)best[k]);
    mv_end();
    return 0;
}

/* Every queued point is flown to, whatever the turn on to the next: out
 * and back, a box and a zigzag, for a Wisp (units/zonflies.fbi) and a
 * Dirigible (units/verball.fbi). A slow turner may start a gentle
 * turn short and cut inside it, never a sharp one. */
TEST(a_flyer_flies_to_every_queued_point_of_its_route) {
    static const int32_t back_x[2] = { 1600, 1000 }, back_y[2] = { 1500, 1500 };
    static const int32_t box_x[4] = { 1500, 1500, 1000, 1000 };
    static const int32_t box_y[4] = { 1500, 2000, 2000, 1500 };
    static const int32_t zig_x[3] = { 1400, 1500, 1900 }, zig_y[3] = { 1500, 1900, 1500 };
    static const float rate[2][4] = { { 4.0f, 0.5f, 0.25f, 1000.0f },
                                      { 1.5f, 0.1f, 0.075f, 100.0f } };
    static const char *who[2] = { "Wisp", "Dirigible" };
    for (int f = 0; f < 2; f++) {
        double back[2], box[4], zig[3];
        ASSERT_EQ_INT(0, mv_route_nearest(rate[f][0], rate[f][1], rate[f][2], rate[f][3],
                                          back_x, back_y, 2, 4000, back));
        ASSERT_EQ_INT(0, mv_route_nearest(rate[f][0], rate[f][1], rate[f][2], rate[f][3],
                                          box_x, box_y, 4, 9000, box));
        ASSERT_EQ_INT(0, mv_route_nearest(rate[f][0], rate[f][1], rate[f][2], rate[f][3],
                                          zig_x, zig_y, 3, 6000, zig));
        printf("\n    %s: out and back %.0f, %.0f; box %.0f, %.0f, %.0f, %.0f; "
               "zigzag %.0f, %.0f, %.0f px", who[f], back[0], back[1],
               box[0], box[1], box[2], box[3], zig[0], zig[1], zig[2]);
        /* A reversal and the zigzag's sharp turn go over the point. */
        ASSERT(back[0] <= 12.0 && back[1] <= 12.0);
        ASSERT(zig[1] <= 12.0);
        /* A quarter turn is cut by no more than the turning circle allows. */
        for (int k = 0; k < 4; k++) ASSERT(box[k] <= (f ? 40.0 : 12.0));
        ASSERT(zig[0] <= 40.0 && zig[2] <= 12.0);
    }
    printf("\n    ");
}

/* A fast flyer over short queued legs, which its move's hold of 5 to 14
 * frames outlasts, never hangs still at speed at a point, and a corner
 * costs it no tick standing. A turninplacerate well above its turnrate
 * tightens the circle it cuts a corner on. */
TEST(a_flyer_never_hangs_at_a_queued_point) {
    static const int32_t hop_x[3] = { 1700, 1760, 1760 }, hop_y[3] = { 1500, 1500, 1900 };
    static const int32_t box_x[4] = { 1500, 1500, 1000, 1000 };
    static const int32_t box_y[4] = { 1500, 2000, 2000, 1500 };
    double hop[3], box[4], tight[4];
    g_mv_route_tip = 0.0f;
    ASSERT_EQ_INT(0, mv_route_nearest(8.1f, 0.3f, 0.2f, 400.0f, hop_x, hop_y, 3, 2000, hop));
    int hop_hung = g_mv_route_hung;
    ASSERT_EQ_INT(0, mv_route_nearest(4.2f, 0.25f, 0.2f, 300.0f, box_x, box_y, 4, 6000, box));
    int box_hung = g_mv_route_hung;
    g_mv_route_tip = 900.0f;
    ASSERT_EQ_INT(0, mv_route_nearest(4.2f, 0.25f, 0.2f, 300.0f, box_x, box_y, 4, 6000, tight));
    int tight_hung = g_mv_route_hung;
    g_mv_route_tip = 0.0f;
    printf("(short legs %.0f, %.0f, %.0f px, hung %d ticks; box corners %.0f to %.0f, "
           "with turninplacerate 900 %.0f to %.0f, hung %d and %d) ",
           hop[0], hop[1], hop[2], hop_hung, box[1], box[2], tight[1], tight[2],
           box_hung, tight_hung);
    ASSERT_EQ_INT(0, hop_hung);
    ASSERT_EQ_INT(0, box_hung);
    ASSERT_EQ_INT(0, tight_hung);
    for (int k = 0; k < 3; k++) ASSERT(hop[k] <= 40.0);
    for (int k = 1; k < 3; k++) ASSERT(tight[k] <= box[k] + 1.0);
}

/* The Wisp from units/zonflies.fbi at full speed sent back the way it
 * came: seen in the original, it sheds 4.1 px a frame to 0.9 within 8
 * frames, comes round all but on the spot at up to its turninplacerate,
 * and banks about 40 degrees, levelling out slowly after
 * (docs/notes/2026-11-15-flyers-slow-for-a-corner.md,
 * docs/notes/2026-11-15-flyers-bank-into-a-turn.md). */
TEST(a_flyer_sent_back_comes_round_nearly_on_the_spot) {
    ASSERT_NOT_NULL(mv_world());
    int wisp = mv_add_harpy();
    ASSERT(wisp >= 0);
    UnitDef *d = (UnitDef *)Units_GetDef(wisp);   /* test-only */
    d->max_velocity = 4.0f;
    d->acceleration = 0.5f;
    d->brake_rate = 0.25f;
    d->turn_rate = 1000.0f;
    d->turn_in_place_rate = 1500.0f;
    d->bank_scale = 1.0f;
    int h = Units_Spawn(wisp, 1, 0, 1000, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_CommandMoveUnit(h, 2200, 1500);
    for (int t = 0; t < 600 && !(mv_unit(h)->world_x > 1500 && mv_unit(h)->cur_speed_ppt >= 1.95f); t++)
        Units_TickEngines();
    ASSERT(mv_unit(h)->cur_speed_ppt >= 1.95f);
    int32_t x0 = mv_unit(h)->world_x;
    Units_CommandMoveUnit(h, 1000, 1500);
    int32_t far = x0;
    int shed = -1, round = -1;
    float peak = 0.0f, after = 0.0f;
    for (int t = 1; t <= 180; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->world_x > far) far = u->world_x;
        if (shed < 0 && u->cur_speed_ppt <= 0.5f) shed = t;
        if (round < 0 && sinf(u->heading) < -0.95f) round = t;
        float bank = fabsf(Units_DrawRoll(u));
        if (bank > peak) peak = bank;
        if (round > 0 && t == round + 24) after = bank;
    }
    printf("(down to 1 px a frame in %d ticks, round in %d, %d px on past "
           "where it was sent back, banked %.0f degrees and %.0f 0.4 s "
           "after) ", shed, round, far - x0, (double)peak * 57.29578,
           (double)after * 57.29578);
    ASSERT(shed > 0 && shed <= 24);
    ASSERT(round > 0 && round <= 60);
    ASSERT(far - x0 <= 40);
    /* The original's reversals hold about 40 degrees and are still half
     * way over 13 to 16 frames after. */
    ASSERT(peak >= 0.59f && peak <= 0.81f);
    ASSERT(after >= peak * 0.25f && after <= peak * 0.8f);
    mv_end();
}

/* Sent again to where it gave its point up, by the computer's same move
 * or once it is down, a flyer keeps to its ring and does not fly back. */
TEST(a_flyer_sent_again_where_it_gave_up_keeps_its_ring) {
    ASSERT_NOT_NULL(mv_island());
    int h = Units_Spawn(MV_FLY_DRAG, 1, 0, 2300, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    int32_t gx = 2800, gy = 1500;
    Units_CommandMoveUnit(h, gx, gy);
    for (int t = 0; t < 60 && !mv_unit(h)->air_band; t++) Units_TickEngines();
    ASSERT(mv_unit(h)->air_band != 0);
    /* As the crowd would have it. */
    ((Unit *)mv_unit(h))->air_band |= UNIT_AIR_BAND_RING;
    int flew = 0, down = -1;
    for (int t = 0; t < 4000 && down < 0; t++) {
        if (t % 30 == 0 && mv_unit(h)->cmd_kind == UNIT_CMD_MOVE)
            Units_CommandMoveUnit(h, gx, gy);
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->flying) flew = 1;
        if (flew && !u->flying && u->flight_alt <= 0.0f) down = t;
    }
    ASSERT(down >= 0);
    int32_t lx = mv_unit(h)->world_x, ly = mv_unit(h)->world_y;
    int64_t short2 = mv_dist2(mv_unit(h), gx, gy);
    int64_t strayed2 = 0;
    for (int t = 0; t < 1200; t++) {
        if (t % 120 == 0 && mv_unit(h)->cmd_kind == UNIT_CMD_NONE)
            Units_CommandMoveUnit(h, gx, gy);
        Units_TickEngines();
        int64_t d2 = mv_dist2(mv_unit(h), lx, ly);
        if (d2 > strayed2) strayed2 = d2;
    }
    mv_run(600);
    printf("(down %.0f px short, strayed %.0f px from where it landed) ",
           sqrt((double)short2), sqrt((double)strayed2));
    ASSERT(short2 >= (int64_t)64 * 64);
    /* A hop where it is, as before M-017, and no flight back to the point. */
    ASSERT(strayed2 <= (int64_t)48 * 48);
    ASSERT_EQ_INT(0, (int)mv_unit(h)->flying);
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
    ((UnitDef *)Units_GetDef(MV_FLY_DRAG))->sight_distance = 230;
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
    ASSERT(near2 >= 185 * 185);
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
        if (u->anim_state == UNIT_ANIM_MOVING && u->cur_speed_ppt > 0.0f)
            on_the_move++;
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

/* A Dirigible from units/verball.fbi on attack runs: it reaches its
 * top speed on each pass and all but stops to come round between them,
 * as the original's does, down to 0.02 and 0.06 of its speed
 * (2026-11-15-flyers-slow-for-a-corner.md). */
TEST(a_flyer_on_an_attack_run_slows_to_come_round) {
    ASSERT_NOT_NULL(mv_world());
    int ball = mv_add_dirigible(0);
    ASSERT(ball >= 0);
    UnitDef *d = (UnitDef *)Units_GetDef(ball);   /* test-only */
    d->max_velocity = 1.5f;
    d->acceleration = 0.1f;
    d->brake_rate = 0.075f;
    d->turn_rate = 100.0f;
    int h = Units_Spawn(ball, 1, 0, 2100, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderAttackGround(h, 1500, 1500));
    float top = 0.0f, low = 1e9f, turned = 0.0f, last = mv_unit(h)->heading;
    for (int t = 0; t < 7200; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->cur_speed_ppt > top) top = u->cur_speed_ppt;
        if (t < 1200) { last = u->heading; continue; }
        if (u->cur_speed_ppt < low) low = u->cur_speed_ppt;
        turned += fabsf(remainderf(u->heading - last, 6.2831853f));
        last = u->heading;
    }
    printf("(top %.2f, slowest %.2f px a tick after 20 s, turned %.1f turns) ",
           (double)top, (double)low, (double)(turned / 6.2831853f));
    ASSERT(turned > 3.14159265f);
    ASSERT(top >= 0.74f);
    ASSERT(low <= top * 0.15f);
    mv_end();
}

/* A Dirigible from units/verball.fbi at full speed sent off a quarter
 * turn: seen in the original, it swings round at about 0.4 of its speed,
 * where the walker's rule all but stopped it (#506). */
TEST(a_slow_flyer_keeps_its_way_through_a_quarter_turn) {
    ASSERT_NOT_NULL(mv_world());
    int ball = mv_add_dirigible(0);
    ASSERT(ball >= 0);
    UnitDef *d = (UnitDef *)Units_GetDef(ball);   /* test-only */
    d->max_velocity = 1.5f;
    d->acceleration = 0.1f;
    d->brake_rate = 0.075f;
    d->turn_rate = 100.0f;
    int h = Units_Spawn(ball, 1, 0, 800, 1200);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    Units_CommandMoveUnit(h, 2800, 1200);
    for (int t = 0; t < 1200 && !(mv_unit(h)->world_x > 1200 && mv_unit(h)->cur_speed_ppt >= 0.74f); t++)
        Units_TickEngines();
    ASSERT(mv_unit(h)->cur_speed_ppt >= 0.74f);
    float top = mv_unit(h)->cur_speed_ppt, slowest = top;
    Units_CommandMoveUnit(h, mv_unit(h)->world_x, 2400);
    int round = -1;
    for (int t = 1; t <= 1200 && round < 0; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->cur_speed_ppt < slowest) slowest = u->cur_speed_ppt;
        if (cosf(u->heading) < -0.985f) round = t;
    }
    printf("(round in %d ticks, slowest %.2f of %.2f px a tick) ", round,
           (double)slowest, (double)top);
    ASSERT(round > 0);
    ASSERT(slowest >= top * 0.25f && slowest <= top * 0.5f);
    mv_end();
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

/* The Wisp from units/zonflies.fbi patrolling to a point with a second
 * queued 45 degrees on: it turns for the second 128 px short of the
 * first (D-049) and keeps about half its speed through the turn, as on a
 * queued move. */
TEST(a_patrolling_flyer_slows_for_a_queued_point_by_its_turn) {
    ASSERT_NOT_NULL(mv_world());
    int wisp = mv_add_harpy();
    ASSERT(wisp >= 0);
    UnitDef *d = (UnitDef *)Units_GetDef(wisp);   /* test-only */
    d->max_velocity = 4.0f;
    d->acceleration = 0.5f;
    d->brake_rate = 0.25f;
    d->turn_rate = 1000.0f;
    d->turn_in_place_rate = 1500.0f;
    int h = Units_Spawn(wisp, 1, 0, 800, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderPatrol(h, 1400, 1500));
    UnitMoveLeg leg;
    memset(&leg, 0, sizeof leg);
    leg.kind = UNIT_LEG_PATROL;
    leg.x = 1683;
    leg.y = 1783;
    ASSERT(Units_OrderLeg(h, &leg, 1));
    float top = 0.0f, slowest = 1e9f;
    int went_on = 0;
    for (int t = 0; t < 900; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (u->cur_speed_ppt > top) top = u->cur_speed_ppt;
        if (mv_dist2(u, 1400, 1500) <= 200 * 200 && u->cur_speed_ppt < slowest)
            slowest = u->cur_speed_ppt;
        if (u->world_y > 1600) went_on = 1;
    }
    printf("(top %.2f, slowest by the first point %.2f, on to the second %d) ",
           (double)top, (double)slowest, went_on);
    ASSERT(went_on);
    ASSERT(slowest >= top * 0.35f && slowest <= top * 0.7f);
    mv_end();
}

/* A flyer's patrol leg ends within 128 px of its point (legacy:26275,
 * D-049) and it slows for the turn there as on queued moves, seen in the
 * original's Dirigible: between two points it all but stops to come
 * round, never quite still, and makes its top speed between them. */
TEST(a_patrolling_flyer_slows_round_its_points) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    /* The Parrot's flight from units/verpar.fbi. */
    UnitDef *d = (UnitDef *)Units_GetDef(harpy);   /* test-only */
    d->max_velocity = 5.0f;
    d->acceleration = 0.2f;
    d->brake_rate = 0.15f;
    d->turn_rate = 1200.0f;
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
    ASSERT(top >= 2.4f);
    ASSERT(low > 0.0f && low <= top * 0.15f);
    mv_end();
}

/* A patrol between points 100 px apart, nearer than the 128 px its legs
 * end at, still flies each leg under way and turns at each point, not
 * crawling the whole leg at its corner speed. */
TEST(a_flyer_on_a_short_patrol_flies_its_legs) {
    ASSERT_NOT_NULL(mv_world());
    int harpy = mv_add_harpy();
    ASSERT(harpy >= 0);
    /* The Gargoyle's rates are about these. */
    UnitDef *d = (UnitDef *)Units_GetDef(harpy);   /* test-only */
    d->max_velocity = 3.9f;
    d->acceleration = 0.2f;
    d->brake_rate = 0.15f;
    d->turn_rate = 600.0f;
    int h = Units_Spawn(harpy, 1, 0, 1000, 1500);
    ASSERT(h >= 0);
    Units_DebugSetAggro(h, UNIT_AGGRO_PASSIVE);
    ASSERT(Units_OrderPatrol(h, 1100, 1500));
    float top = d->max_velocity * 0.5f, fastest = 0.0f;
    int turns = 0, east = 1;
    for (int t = 0; t < 3600; t++) {
        Units_TickEngines();
        const Unit *u = mv_unit(h);
        if (t >= 300 && u->cur_speed_ppt > fastest) fastest = u->cur_speed_ppt;
        int now_east = u->cmd_x > 1050;
        if (now_east != east) { turns++; east = now_east; }
    }
    printf("(fastest %.2f of %.2f after 5 s, %d legs in 60 s) ", fastest, top, turns);
    ASSERT(fastest >= top * 0.3f);
    ASSERT(turns >= 10);
    mv_end();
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

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    TEST_SUITE("Movement without game data");
    RUN(a_move_order_ends_at_its_point);
    RUN(a_click_sends_the_unit_to_the_ground_under_the_pointer);
    RUN(a_marquee_takes_the_units_it_is_drawn_over);
    RUN(a_walker_crosses_open_ground);
    RUN(unit_walks_around_a_wall_of_friendly_units);
    RUN(units_do_not_stack_on_one_another);
    RUN(two_units_walking_into_each_other_give_way);
    RUN(two_files_of_units_walk_through_each_other);
    RUN(a_line_abreast_holds_its_lane);
    RUN(a_unit_that_covers_ground_without_closing_on_its_goal_gives_up);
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
    RUN(a_shipyard_leaves_a_ship_parked_by_its_rally_point_alone);
    RUN(a_loaded_world_sees_the_ships_a_running_one_does);
    RUN(a_fleet_sails_a_narrow_strait);
    RUN(a_ground_crowd_packs_as_it_did);
    TEST_SUITE("Flyers");
    RUN(flyers_sent_to_one_place_do_not_stack);
    RUN(a_flock_sent_to_one_point_settles_quickly);
    RUN(flyers_without_flight_scripts_part_and_land);
    RUN(a_flyer_taken_over_in_the_air_is_still_up);
    RUN(a_patrolling_flock_spreads_out);
    RUN(flyers_side_by_side_step_apart);
    RUN(a_flyer_lands_clear_and_holds_its_ground);
    RUN(the_landing_test_is_the_originals);
    RUN(a_flyer_left_over_open_sea_stays_up);
    RUN(a_flyer_stopped_off_the_shore_lands_on_the_island);
    RUN(a_flyer_stopped_over_land_lands_where_it_is);
    RUN(a_landing_flyer_is_in_the_air_until_it_is_down);
    RUN(a_flyer_sent_to_a_point_comes_down_on_it);
    RUN(a_flyer_sent_on_after_giving_its_point_up_tries_the_new_one);
    RUN(a_flyer_on_queued_points_slows_at_each);
    RUN(a_flyer_slows_for_a_queued_corner_by_its_turn);
    RUN(a_flyer_flies_to_every_queued_point_of_its_route);
    RUN(a_flyer_never_hangs_at_a_queued_point);
    RUN(a_flyer_sent_back_comes_round_nearly_on_the_spot);
    RUN(a_flyer_sent_again_where_it_gave_up_keeps_its_ring);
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
    RUN(a_flyer_on_an_attack_run_slows_to_come_round);
    RUN(a_slow_flyer_keeps_its_way_through_a_quarter_turn);
    RUN(a_dropped_shot_falls_onto_its_aim);
    RUN(a_patrolling_flyer_slows_for_a_queued_point_by_its_turn);
    RUN(a_patrolling_flyer_slows_round_its_points);
    RUN(a_flyer_on_a_short_patrol_flies_its_legs);
    TEST_SUITE("State hash");
    RUN(a_repeated_run_hashes_the_same);
    RUN(a_cold_planner_hashes_the_same);
    TEST_REPORT();
}
