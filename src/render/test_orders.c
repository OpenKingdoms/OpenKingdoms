/*
 * test_orders.c -- factory build queues, rally points, Shift queued
 * orders and turned gates, with no game data.
 *
 * The harness is test_build_facing's flat world with synthetic defs: a
 * walking builder, a soldier, a barracks that trains it, a gate and a
 * hall. Nothing here has a script, so a barracks trains on its own
 * centre and every product walks out from there.
 */

#include "test_framework.h"
#include "tak_ai.h"
#include "tak_battle_config.h"
#include "tak_command_exec.h"
#include "tak_command_queue.h"
#include "tak_commands.h"
#include "tak_economy.h"
#include "tak_features.h"
#include "tak_fog.h"
#include "tak_hud.h"
#include "tak_cob.h"
#include "tak_cob_vm.h"
#include "tak_ingame.h"
#include "tak_ingame_keys.h"
#include "tak_memory.h"
#include "tak_minimap.h"
#include "tak_mission_script.h"
#include "tak_moveinfo.h"
#include "tak_net_protocol.h"
#include "tak_occupancy.h"
#include "tak_order_overlay.h"
#include "tak_platform.h"
#include "tak_pathing.h"
#include "tak_terrain.h"
#include "tak_tnt.h"
#include "tak_ui.h"
#include "tak_unit.h"
#include "tak_gibs.h"
#include "tak_world.h"

#include <SDL.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#define OQ_TILES  128
#define OQ_GROUND 64

enum { OQ_BUILDER = 0, OQ_SOLDIER, OQ_ARCHER, OQ_BARRACKS, OQ_HELPER, OQ_GATE,
       OQ_HALL, OQ_BOW, OQ_CANNON, OQ_FLYER, OQ_LIMITED, OQ_SPY, OQ_KING,
       OQ_CARRIER, OQ_WALL, OQ_DEF_COUNT };

static void oq_fill(UnitDef *d, const char *name, float velocity, int fx, int fz) {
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
    d->selfd_countdown = 2;   /* a file without the line */
}

static GameWorld *oq_world(void) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.line_of_sight = 0;
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return NULL;
    GameWorld *w = World_Get();
    if (!w) return NULL;
    w->map_pixels_w = OQ_TILES * 16;
    w->map_pixels_h = OQ_TILES * 16;
    w->viewport_w = 640;
    w->viewport_h = 480;
    w->water_height = 0;
    w->tnt.width_tiles = OQ_TILES;
    w->tnt.height_tiles = OQ_TILES;
    w->tnt.height_w = OQ_TILES + 1;
    w->tnt.height_h = OQ_TILES + 1;
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    w->tnt.heightmap = (uint8_t *)tak_malloc(hn);
    if (!w->tnt.heightmap) return NULL;
    memset(w->tnt.heightmap, OQ_GROUND, hn);
    memset(&w->moveinfo, 0, sizeof(w->moveinfo));
    w->moveinfo.count = 1;
    strncpy(w->moveinfo.classes[0].name, "TESTSMALL", TAK_MOVEINFO_NAME_MAX - 1);
    w->moveinfo.classes[0].footprint_x = 1;
    w->moveinfo.classes[0].footprint_z = 1;
    w->moveinfo.classes[0].max_slope = 30;
    if (!Occ_Ensure(w)) return NULL;
    TAK_PathCacheReset();
    World_MarkLoaded();

    UnitDef defs[OQ_DEF_COUNT];
    oq_fill(&defs[OQ_BUILDER], "TESTBUILD", 1.4f, 1, 1);
    defs[OQ_BUILDER].cap_flags |= UNIT_CAP_BUILDER;
    defs[OQ_BUILDER].worker_time = 60.0f;
    defs[OQ_BUILDER].build_distance = 32;
    oq_fill(&defs[OQ_SOLDIER], "TESTSWORD", 1.4f, 1, 1);
    oq_fill(&defs[OQ_ARCHER], "TESTBOW", 1.4f, 1, 1);
    /* Three hit points a tick on a soldier: one every 100 ticks. */
    oq_fill(&defs[OQ_BARRACKS], "TESTBARRACK", 0.0f, 4, 4);
    defs[OQ_BARRACKS].cap_flags |= UNIT_CAP_BUILDER;
    defs[OQ_BARRACKS].worker_time = 60.0f;
    /* Finishes a soldier twenty times faster than a slow barracks. */
    oq_fill(&defs[OQ_HELPER], "TESTHELP", 1.4f, 1, 1);
    defs[OQ_HELPER].cap_flags |= UNIT_CAP_BUILDER;
    defs[OQ_HELPER].worker_time = 1200.0f;
    defs[OQ_HELPER].build_distance = 64;
    oq_fill(&defs[OQ_GATE], "TESTGATE", 0.0f, 14, 4);
    defs[OQ_GATE].is_gate = 1;
    defs[OQ_GATE].onoffable = 1;
    oq_fill(&defs[OQ_HALL], "TESTHALL", 0.0f, 3, 1);
    /* Armed: a bow that takes flyers and a cannon that cannot. */
    oq_fill(&defs[OQ_BOW], "TESTLONGBOW", 1.4f, 1, 1);
    defs[OQ_BOW].num_weapons = 1;
    defs[OQ_BOW].weapons[0].range = 400;
    defs[OQ_BOW].weapons[0].damage = 10;
    oq_fill(&defs[OQ_CANNON], "TESTCANNON", 1.4f, 1, 1);
    defs[OQ_CANNON].num_weapons = 1;
    defs[OQ_CANNON].weapons[0].range = 400;
    defs[OQ_CANNON].weapons[0].damage = 10;
    defs[OQ_CANNON].weapons[0].no_air_weapon = 1;
    oq_fill(&defs[OQ_FLYER], "TESTFLYER", 2.0f, 1, 1);
    defs[OQ_FLYER].can_fly = 1;
    defs[OQ_FLYER].cruise_alt = 120;
    /* A builder held to its own list, as every builder but a monarch is. */
    oq_fill(&defs[OQ_LIMITED], "TESTMAGE", 1.4f, 1, 1);
    defs[OQ_LIMITED].cap_flags |= UNIT_CAP_BUILDER;
    defs[OQ_LIMITED].worker_time = 60.0f;
    defs[OQ_LIMITED].build_distance = 32;
    defs[OQ_LIMITED].builder_limited = 1;
    /* The Aramon assassin's cloak: 10 mana a second in, 14 out still
     * and 21 moving, found at 80. */
    oq_fill(&defs[OQ_SPY], "TESTSPY", 1.4f, 1, 1);
    defs[OQ_SPY].max_health = 30000;
    defs[OQ_SPY].num_weapons = 1;
    defs[OQ_SPY].weapons[0].range = 400;
    defs[OQ_SPY].weapons[0].damage = 10;
    defs[OQ_SPY].max_mana = 1000;
    defs[OQ_SPY].mana_recharge_per_sec = 10.0f;
    defs[OQ_SPY].cloak_cost_per_sec = 14.0f;
    defs[OQ_SPY].cloak_cost_moving_per_sec = 21.0f;
    defs[OQ_SPY].min_cloak_distance = 80;
    defs[OQ_SPY].cap_flags |= UNIT_CAP_CLOAK;
    oq_fill(&defs[OQ_KING], "TESTKING", 1.4f, 1, 1);
    oq_fill(&defs[OQ_CARRIER], "TESTBARGE", 1.4f, 2, 2);
    defs[OQ_CARRIER].cap_flags |= UNIT_CAP_TRANSPORT;
    defs[OQ_CARRIER].transport_capacity = 4;
    oq_fill(&defs[OQ_WALL], "TESTWALL", 0.0f, 2, 2);
    defs[OQ_WALL].is_feature = 1;
    strcpy(defs[OQ_WALL].category, "TEST WALL");
    /* FBI category lines, for the select keys. */
    strcpy(defs[OQ_BUILDER].category, "TEST BUILDER");
    strcpy(defs[OQ_HELPER].category, "TEST BUILDER");
    strcpy(defs[OQ_SOLDIER].category, "TEST MELEE ATTACK");
    strcpy(defs[OQ_BOW].category, "TEST ATTACK BALLISTIC");
    strcpy(defs[OQ_BARRACKS].category, "TEST FACTORY");
    strcpy(defs[OQ_KING].category, "TEST Monarch");
    if (Units_DebugSetDefs(defs, OQ_DEF_COUNT) != OQ_DEF_COUNT) return NULL;
    if (Units_DebugSetYardmap(OQ_BARRACKS, "oooooooooooooooo") != 0) return NULL;
    /* The shipped gates' yard: walls at each end, the doorway between. */
    if (Units_DebugSetYardmap(OQ_GATE, "ooooccccccoooo ooooccccccoooo "
                                       "ooooccccccoooo ooooccccccoooo") != 0)
        return NULL;
    if (Units_DebugSetYardmap(OQ_HALL, "ooo") != 0) return NULL;
    Economy_AdjustCaps(&w->economy, 1, 1000000, 0.0f);
    Economy_Earn(&w->economy, 1, 1000000);
    Units_SetLocalPlayer(1);
    TAK_CmdQueue_Reset(0);
    return w;
}

static void oq_end(void) {
    Units_SelectSingle(-1);
    HUD_ClearCommandMode();
    Units_ClearInstances();
    Features_FreeAll();
    World_End(NULL);
    TAK_PathCacheReset();
    TAK_CmdQueue_Reset(0);
}

static const Unit *oq_unit(int handle) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    return (handle >= 0 && handle < count) ? &units[handle] : NULL;
}

static void oq_ticks(int n) {
    for (int t = 0; t < n; t++) {
        TAK_CmdQueue_Run();
        Units_TickEngines();
    }
}

/* Finished units of def the player has, frames not counted. */
static int oq_count(int def) {
    int count = 0, n = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].def_idx == def &&
            !units[i].under_construction && units[i].player_id == 1) n++;
    return n;
}

/* One command from seat 1 for one unit, as a client sends it. */
static int oq_command(int type, int unit, int32_t x, int32_t y, int target,
                      int def, int arg) {
    TAK_GameCommand cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = (uint8_t)type;
    cmd.seat = 1;
    cmd.target_x = x;
    cmd.target_y = y;
    cmd.target_unit_id = target >= 0 ? Units_GetStableId(target) : 0u;
    cmd.build_type_id = (uint16_t)(def < 0 ? 0 : def);
    cmd.arg = (uint16_t)arg;
    cmd.unit_ids[cmd.unit_count++] = Units_GetStableId(unit);
    return TAK_CommandExec_Apply(&cmd);
}

static int oq_dist(int a, int32_t x, int32_t y) {
    int64_t dx = (int64_t)oq_unit(a)->world_x - x;
    int64_t dy = (int64_t)oq_unit(a)->world_y - y;
    return (int)SDL_sqrt((double)(dx * dx + dy * dy));
}

/* Ticks until the builder's frame is up, which it is once the builder
 * reaches the site. */
static int oq_frame_up(int builder) {
    for (int t = 0; t < 900 && oq_unit(builder)->build_target < 0 &&
                    oq_unit(builder)->cmd_kind == UNIT_CMD_BUILD; t++)
        oq_ticks(1);
    return oq_unit(builder)->build_target;
}

#define OQ_CX (60 * 16)
#define OQ_CY (60 * 16)

static int oq_barracks(void) {
    return Units_Spawn(OQ_BARRACKS, 1, 0, OQ_CX, OQ_CY);
}

/* ── production never stalls ──────────────────────────────────────── */

/* Patrol on a barracks is where its soldiers patrol to (manual section
 * III), and the training goes on. */
TEST(a_barracks_trains_on_after_a_patrol_order) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    for (int k = 0; k < 3; k++) ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    oq_ticks(30);
    ASSERT_EQ_INT(1, Units_OrderPatrol(b, OQ_CX + 300, OQ_CY));
    oq_ticks(600);
    ASSERT_EQ_INT(3, oq_count(OQ_SOLDIER));
    oq_end();
}

/* Stop halts what a barracks holds for its soldiers, never its training. */
TEST(a_barracks_trains_on_after_stop) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    for (int k = 0; k < 3; k++) ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    oq_ticks(30);
    Units_OrderStop(b);
    oq_ticks(600);
    ASSERT_EQ_INT(3, oq_count(OQ_SOLDIER));
    oq_end();
}

/* A barracks cannot follow anyone, so a guard order leaves it training. */
TEST(a_barracks_trains_on_after_a_guard_order) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    int friend_ = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 200, OQ_CY);
    for (int k = 0; k < 2; k++) ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    oq_ticks(30);
    Units_OrderGuard(b, friend_);
    oq_ticks(400);
    ASSERT_EQ_INT(3, oq_count(OQ_SOLDIER));
    oq_end();
}

/* At the unit limit a barracks waits with its queue, as the original
 * does, and trains the rest once there is room again. */
TEST(a_barracks_at_the_unit_limit_waits_and_goes_on) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int b = oq_barracks();
    w->cfg.units_per_side = 3;
    for (int k = 0; k < 3; k++) ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    oq_ticks(500);
    ASSERT_EQ_INT(2, oq_count(OQ_SOLDIER));
    int first = -1, count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count && first < 0; i++)
        if (units[i].def_idx == OQ_SOLDIER && units[i].alive == UNIT_ALIVE_ACTIVE)
            first = i;
    ASSERT(first >= 0);
    Units_SetOwner(first, 2, 1);
    oq_ticks(400);
    ASSERT_EQ_INT(2, oq_count(OQ_SOLDIER));
    ASSERT_EQ_INT(0, Units_FactoryQueueCount(b));
    /* A mission's maxunits takes the lobby's place, and its own
     * placements are made past it. */
    w->cfg.units_per_side = 2000;
    w->mission.max_units = 3;
    ASSERT_EQ_INT(2000, Units_SeatUnitCap());
    strcpy(w->mission.path, "missions/test.ota");
    ASSERT_EQ_INT(3, Units_SeatUnitCap());
    ASSERT_EQ_INT(-1, Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 160, OQ_CY));
    ASSERT(Units_SpawnUncapped(OQ_SOLDIER, 1, 0, OQ_CX + 200, OQ_CY) >= 0);
    w->mission.path[0] = 0;
    w->mission.max_units = 0;
    oq_end();
}

/* totalallowed caps a type per seat, the frame on the pad and a mission's
 * placements counted. A run queued below the cap is dropped once it is
 * met, so the queue behind it goes on. */
TEST(a_type_at_its_total_allowed_is_not_made) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    UnitDef *sd = (UnitDef *)Units_GetDef(OQ_SOLDIER);
    sd->total_allowed = 1;   /* test-only */
    ASSERT_EQ_INT(0, Units_TypeCapReached(1, OQ_SOLDIER));
    ASSERT_EQ_INT(0, Units_FactoryAdd(b, OQ_SOLDIER, 3, 0));
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_ARCHER));
    ASSERT(oq_unit(b)->build_target >= 0);
    ASSERT_EQ_INT(1, Units_TypeCapReached(1, OQ_SOLDIER));
    oq_ticks(3000);
    ASSERT_EQ_INT(1, oq_count(OQ_SOLDIER));
    ASSERT_EQ_INT(1, oq_count(OQ_ARCHER));
    ASSERT_EQ_INT(0, Units_FactoryQueueCount(b));
    ASSERT_EQ_INT(1, Units_TypeCapReached(1, OQ_SOLDIER));
    ASSERT_EQ_INT(-1, Units_FactoryEnqueue(b, OQ_SOLDIER));
    ASSERT_EQ_INT(-1, Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 200, OQ_CY));
    ASSERT(Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 200, OQ_CY + 200) >= 0);
    ASSERT_EQ_INT(-1, Units_SpawnUncapped(OQ_SOLDIER, 1, 0, OQ_CX + 260, OQ_CY));
    /* A cap of 0 or below allows none. */
    sd->total_allowed = -1;
    ASSERT_EQ_INT(1, Units_TypeCapReached(2, OQ_SOLDIER));
    sd->total_allowed = 0;
    oq_end();
}

/* ── rally points ─────────────────────────────────────────────────── */

/* A soldier a builder finished still goes to the barracks' rally
 * point, as the original hands every product its factory's orders. */
TEST(a_soldier_another_builder_finished_goes_to_the_rally_point) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    Units_FactorySetRally(b, OQ_CX + 400, OQ_CY + 200);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    int frame = oq_unit(b)->build_target;
    ASSERT(frame >= 0);
    int helper = Units_Spawn(OQ_HELPER, 1, 0, OQ_CX + 64, OQ_CY);
    ASSERT_EQ_INT(1, Units_OrderRepair(helper, frame));
    for (int t = 0; t < 200 && oq_unit(frame)->under_construction; t++) oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(frame)->under_construction);
    oq_ticks(2);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, (int)oq_unit(frame)->cmd_kind);
    ASSERT_EQ_INT(OQ_CX + 400, oq_unit(frame)->cmd_x);
    ASSERT_EQ_INT(OQ_CY + 200, oq_unit(frame)->cmd_y);
    oq_end();
}

/* The rally takes a patrol too, and Shift adds standing orders the
 * soldiers carry on with. */
TEST(a_soldier_carries_the_barracks_standing_orders) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, b, OQ_CX + 200, OQ_CY, -1, -1, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_PATROL, b, OQ_CX + 200, OQ_CY + 200, -1, -1,
                                TAK_CMD_ARG_QUEUE));
    UnitOrderView v[4];
    ASSERT_EQ_INT(2, Units_OrdersOf(b, v, 4));
    ASSERT_EQ_INT(UNIT_LEG_MOVE, v[0].kind);
    ASSERT_EQ_INT(1, v[0].rally);
    ASSERT_EQ_INT(UNIT_LEG_PATROL, v[1].kind);
    ASSERT_EQ_INT(OQ_CY + 200, v[1].y);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    int s = oq_unit(b)->build_target;
    for (int t = 0; t < 200 && oq_unit(s)->under_construction; t++) oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, (int)oq_unit(s)->cmd_kind);
    ASSERT_EQ_INT(1, (int)oq_unit(s)->leg_count);
    ASSERT_EQ_INT(UNIT_LEG_PATROL, oq_unit(s)->legs[0].kind);
    for (int t = 0; t < 900 && oq_unit(s)->cmd_kind != UNIT_CMD_PATROL; t++) oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_PATROL, (int)oq_unit(s)->cmd_kind);
    /* Stop drops them again and leaves the queue be. */
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_STOP, b, 0, 0, -1, -1, 0));
    ASSERT_EQ_INT(0, Units_OrdersOf(b, v, 4));
    oq_end();
}

/* ── the build buttons ────────────────────────────────────────────── */

/* Shift adds five and takes five off, and a click the last queued one
 * first and the one in training last (legacy:181826-181862). */
TEST(shift_adds_five_and_a_right_click_takes_the_last_first) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_ENQUEUE, b, 0, 0, -1, OQ_SOLDIER, 5));
    ASSERT_EQ_INT(5, Units_FactoryQueuedCountForDef(b, OQ_SOLDIER));
    ASSERT_EQ_INT(4, Units_FactoryQueueCount(b));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_ENQUEUE, b, 0, 0, -1, OQ_ARCHER, 1));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_ENQUEUE, b, 0, 0, -1, OQ_SOLDIER, 0));
    ASSERT_EQ_INT(6, Units_FactoryQueuedCountForDef(b, OQ_SOLDIER));
    ASSERT_EQ_INT(3, (int)oq_unit(b)->prod_queue_len);
    /* Five off: the one at the back, then four of the run before it. */
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_DEQUEUE, b, 0, 0, -1, OQ_SOLDIER, 5));
    ASSERT_EQ_INT(1, Units_FactoryQueuedCountForDef(b, OQ_SOLDIER));
    ASSERT_EQ_INT(1, Units_FactoryQueuedCountForDef(b, OQ_ARCHER));
    int frame = oq_unit(b)->build_target;
    ASSERT_EQ_INT(OQ_SOLDIER, (int)oq_unit(frame)->def_idx);
    /* The last soldier is the one in training, and the archer starts. */
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_DEQUEUE, b, 0, 0, -1, OQ_SOLDIER, 1));
    ASSERT_EQ_INT(0, Units_FactoryQueuedCountForDef(b, OQ_SOLDIER));
    ASSERT_EQ_INT(OQ_ARCHER, (int)oq_unit(oq_unit(b)->build_target)->def_idx);
    ASSERT_EQ_INT(0, Units_FactoryQueueCount(b));
    oq_end();
}

/* Ctrl trains one def without end, which nothing can go behind, and a
 * click takes every one of it off (manual section IV). */
TEST(ctrl_trains_without_end_until_a_click_cancels_it) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_ENQUEUE, b, 0, 0, -1, OQ_ARCHER, 1));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_ENQUEUE, b, 0, 0, -1, OQ_SOLDIER,
                                TAK_FACTORY_ALL));
    ASSERT_EQ_INT(OQ_SOLDIER, Units_FactoryRepeatOf(b));
    char label[8];
    ASSERT_EQ_INT(1, HUD_QueueBadgeText(b, OQ_SOLDIER, label, sizeof label));
    ASSERT_EQ_STR("+++", label);
    ASSERT_EQ_INT(1, HUD_QueueBadgeText(b, OQ_ARCHER, label, sizeof label));
    ASSERT_EQ_STR("1", label);
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_FACTORY_ENQUEUE, b, 0, 0, -1, OQ_ARCHER, 1));
    oq_ticks(620);
    ASSERT_EQ_INT(1, oq_count(OQ_ARCHER));
    ASSERT(oq_count(OQ_SOLDIER) >= 4);
    ASSERT_EQ_INT(OQ_SOLDIER, Units_FactoryRepeatOf(b));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_DEQUEUE, b, 0, 0, -1, OQ_SOLDIER, 1));
    ASSERT_EQ_INT(-1, Units_FactoryRepeatOf(b));
    ASSERT_EQ_INT(0, Units_FactoryQueuedCountForDef(b, OQ_SOLDIER));
    ASSERT_EQ_INT(0, HUD_QueueBadgeText(b, OQ_SOLDIER, label, sizeof label));
    oq_end();
}

/* The held keys pick the count a build button sends. */
TEST(the_held_keys_choose_how_many_a_build_button_sends) {
    uint8_t keys[SDL_NUM_SCANCODES] = { 0 };
    ASSERT_EQ_INT(1, (int)HUD_BuildCountFor(HUD_HeldKeys(keys)));
    keys[SDL_SCANCODE_RSHIFT] = 1;
    ASSERT_EQ_INT(5, (int)HUD_BuildCountFor(HUD_HeldKeys(keys)));
    keys[SDL_SCANCODE_LCTRL] = 1;
    ASSERT_EQ_INT((int)TAK_FACTORY_ALL, (int)HUD_BuildCountFor(HUD_HeldKeys(keys)));
    keys[SDL_SCANCODE_RSHIFT] = 0;
    ASSERT_EQ_INT((int)TAK_FACTORY_ALL, (int)HUD_BuildCountFor(HUD_HeldKeys(keys)));
    /* A modifier state still holding a Shift no key holds sends one. */
    SDL_SetModState(KMOD_LSHIFT);
    ASSERT_EQ_INT(1, (int)HUD_BuildCountArg());
    SDL_SetModState(KMOD_NONE);
}

/* ── a barracks still being built ─────────────────────────────────── */

/* The original never lets a frame take an order. With the remaster's
 * allowance a barracks still going up takes a queue and trains it once
 * it is finished, and every other order is still refused. */
TEST(an_unfinished_barracks_holds_a_queue_only_when_allowed) {
    ASSERT_NOT_NULL(oq_world());
    int builder = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 120, OQ_CY);
    int b = Units_BeginBuildingForUnit(builder, OQ_BARRACKS, OQ_CX, OQ_CY);
    ASSERT(b >= 0);
    ASSERT_EQ_INT(1, (int)oq_unit(b)->under_construction);
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_FACTORY_ENQUEUE, b, 0, 0, -1, OQ_SOLDIER, 1));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_ENQUEUE, b, 0, 0, -1, OQ_SOLDIER,
                                2 | TAK_FACTORY_UNFINISHED));
    ASSERT_EQ_INT(2, Units_FactoryQueueCount(b));
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_MOVE, b, OQ_CX + 300, OQ_CY, -1, -1, 0));
    oq_command(TAK_CMD_RALLY, b, OQ_CX + 300, OQ_CY, -1, -1, 0);
    ASSERT_EQ_INT(0, (int)oq_unit(b)->rally_set);
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_STOP, b, 0, 0, -1, -1, 0));
    for (int t = 0; t < 900 && oq_unit(b)->under_construction; t++) oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(b)->under_construction);
    ASSERT_EQ_INT(0, oq_count(OQ_SOLDIER));
    oq_ticks(300);
    ASSERT_EQ_INT(2, oq_count(OQ_SOLDIER));
    oq_end();
}

/* ── Shift queued orders ──────────────────────────────────────────── */

/* A move with Shift waits behind the one in hand, and the read of a
 * unit's orders lists both. */
TEST(a_shift_move_waits_behind_the_move_in_hand) {
    ASSERT_NOT_NULL(oq_world());
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, s, OQ_CX + 160, OQ_CY, -1, -1, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, s, OQ_CX + 160, OQ_CY + 160, -1, -1,
                                TAK_CMD_ARG_QUEUE));
    UnitOrderView v[4];
    ASSERT_EQ_INT(2, Units_OrdersOf(s, v, 4));
    ASSERT_EQ_INT(0, v[0].queued);
    ASSERT_EQ_INT(1, v[1].queued);
    ASSERT_EQ_INT(OQ_CY + 160, v[1].y);
    for (int t = 0; t < 900 && Units_OrdersOf(s, NULL, 0) > 0; t++) oq_ticks(1);
    ASSERT_EQ_INT(0, Units_OrdersOf(s, NULL, 0));
    ASSERT(oq_unit(s)->world_y > OQ_CY + 140);
    /* Without Shift an order replaces the queue. */
    oq_command(TAK_CMD_MOVE, s, OQ_CX, OQ_CY, -1, -1, 0);
    oq_command(TAK_CMD_MOVE, s, OQ_CX + 64, OQ_CY, -1, -1, TAK_CMD_ARG_QUEUE);
    oq_command(TAK_CMD_MOVE, s, OQ_CX + 32, OQ_CY + 32, -1, -1, 0);
    ASSERT_EQ_INT(1, Units_OrdersOf(s, NULL, 0));
    oq_end();
}

/* A builder given two buildings with Shift puts up the second once the
 * first is done, and its frame appears only then. */
TEST(a_shift_build_starts_when_the_one_before_is_done) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1, OQ_HALL, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 72, -1, OQ_HALL,
                                1 | TAK_CMD_ARG_QUEUE));
    UnitOrderView v[4];
    ASSERT_EQ_INT(2, Units_OrdersOf(bd, v, 4));
    ASSERT_EQ_INT(UNIT_LEG_BUILD, v[1].kind);
    ASSERT_EQ_INT(OQ_HALL, v[1].def);
    ASSERT_EQ_INT(1, v[1].facing);
    ASSERT_EQ_INT(0, oq_count(OQ_HALL));
    ASSERT(oq_frame_up(bd) >= 0);
    int count = 0, frames = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++) frames += units[i].def_idx == OQ_HALL;
    ASSERT_EQ_INT(1, frames);
    oq_ticks(1200);
    ASSERT_EQ_INT(2, oq_count(OQ_HALL));
    oq_end();
}

static int32_t oq_drawn_y(GameWorld *w, int32_t x, int32_t y, float up);

/* Ticks until the walker is within 12 px of a point, or 0. */
static int oq_reach(int h, int32_t x, int32_t y, int max) {
    for (int t = 1; t <= max; t++) {
        oq_ticks(1);
        if (oq_unit(h)->cmd_kind != UNIT_CMD_PATROL) return 0;
        if (oq_dist(h, x, y) <= 12) return t;
    }
    return 0;
}

/* Patrol points given with Shift make one route, walked round and round
 * through its start. A plain patrol click loops from the unit's spot, even
 * to a point it cannot stand on (#34, legacy:11565, legacy:9664-9682). */
TEST(shift_patrol_points_make_one_route) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_PATROL, s, OQ_CX + 160, OQ_CY, -1, -1, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_PATROL, s, OQ_CX + 160, OQ_CY + 160, -1, -1,
                                TAK_CMD_ARG_QUEUE));
    UnitOrderView v[4];
    ASSERT_EQ_INT(3, Units_OrdersOf(s, v, 4));
    ASSERT_EQ_INT(OQ_CY + 160, v[1].y);
    ASSERT_EQ_INT(1, v[2].back);
    ASSERT_EQ_INT(OQ_CX, v[2].x);
    /* Each corner in turn: out east, then south, then home. */
    int seen_south = 0, seen_home = 0;
    for (int t = 0; t < 2400 && !seen_home; t++) {
        oq_ticks(1);
        const Unit *u = oq_unit(s);
        if (u->cmd_x == OQ_CX + 160 && u->cmd_y == OQ_CY + 160) seen_south = 1;
        if (seen_south && u->cmd_x == OQ_CX && u->cmd_y == OQ_CY) seen_home = 1;
    }
    ASSERT_EQ_INT(1, seen_home);
    ASSERT_EQ_INT(UNIT_CMD_PATROL, (int)oq_unit(s)->cmd_kind);
    ASSERT_EQ_INT(3, Units_OrdersOf(s, NULL, 0));
    /* A long route keeps every point the queue has room for. */
    for (int i = 0; i < UNIT_MOVE_LEGS_MAX - 1; i++)
        ASSERT_EQ_INT(1, oq_command(TAK_CMD_PATROL, s, OQ_CX + 8 * i, OQ_CY - 200,
                                    -1, -1, TAK_CMD_ARG_QUEUE));
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_PATROL, s, OQ_CX, OQ_CY - 300, -1, -1,
                                TAK_CMD_ARG_QUEUE));
    ASSERT_EQ_INT(UNIT_MOVE_LEGS_MAX + 2, Units_OrdersOf(s, NULL, 0));
    ASSERT(UNIT_MOVE_LEGS_MAX >= 32);
    Units_DebugRemove(s);

    /* Selected by a click where it is drawn, then Patrol armed and the
     * ground clicked where it is drawn. The order carries the ground. */
    const int32_t ax = OQ_CX - 400, ay = OQ_CY + 300, bx = ax + 192, by = ay;
    int p = Units_Spawn(OQ_SOLDIER, 1, 0, ax, ay);
    ASSERT(p >= 0);
    Units_SelectSingle(-1);
    InGame_WorldClick(ax, oq_drawn_y(w, ax, ay, 0.0f), 0);
    int n_sel = 0;
    const int *sel = Units_GetSelection(&n_sel);
    ASSERT_EQ_INT(1, n_sel);
    ASSERT_EQ_INT(p, sel[0]);
    HUD_SetCommandMode(HUD_CMD_PATROL);
    InGame_WorldClick(bx, oq_drawn_y(w, bx, by, 0.0f), 0);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_PATROL, (int)oq_unit(p)->cmd_kind);
    ASSERT_EQ_INT(bx, oq_unit(p)->cmd_x);
    ASSERT_EQ_INT(by, oq_unit(p)->cmd_y);
    ASSERT_EQ_INT(ax, oq_unit(p)->patrol_x);
    ASSERT_EQ_INT(ay, oq_unit(p)->patrol_y);
    /* Out, back and out again, the order standing the whole way. */
    int to_b = oq_reach(p, bx, by, 2000);
    int to_a = to_b ? oq_reach(p, ax, ay, 2000) : 0;
    int again = to_a ? oq_reach(p, bx, by, 2000) : 0;
    printf("(patrol legs %d %d %d) ", to_b, to_a, again);
    ASSERT(to_b > 0 && to_a > 0 && again > 0);
    ASSERT_EQ_INT(UNIT_CMD_PATROL, (int)oq_unit(p)->cmd_kind);

    /* To a rock it cannot stand on, the leg ends at the nearest cell the
     * route allows and the loop runs on from there. */
    FeatureDef rock;
    memset(&rock, 0, sizeof rock);
    strncpy(rock.name, "TESTROCK", sizeof(rock.name) - 1);
    rock.footprint_x = 4;
    rock.footprint_z = 4;
    rock.blocking = 1;
    ASSERT_EQ_INT(1, Features_DebugSetDefs(&rock, 1));
    const int32_t a2x = oq_unit(p)->world_x, a2y = oq_unit(p)->world_y;
    const int rx = a2x / 16 + 8, rz = a2y / 16 - 2;
    const int32_t cx = rx * 16 + 32, cy = rz * 16 + 32;
    ASSERT(Features_AddInstance(w, 0, rx, rz, cx, cy, 0, -1) >= 0);
    ASSERT_EQ_INT(0, Units_CanStandAt(p, cx, cy));
    Units_SelectSingle(p);
    HUD_SetCommandMode(HUD_CMD_PATROL);
    InGame_WorldClick(cx, oq_drawn_y(w, cx, cy, 0.0f), 0);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_PATROL, (int)oq_unit(p)->cmd_kind);
    ASSERT_EQ_INT(cx, oq_unit(p)->cmd_x);
    ASSERT_EQ_INT(cy, oq_unit(p)->cmd_y);
    ASSERT_EQ_INT(a2x, oq_unit(p)->patrol_x);
    ASSERT_EQ_INT(a2y, oq_unit(p)->patrol_y);
    int best = 1 << 30, leg_done = 0, home = 0, out_again = 0;
    for (int t = 1; t <= 4000 && !out_again; t++) {
        oq_ticks(1);
        const Unit *u = oq_unit(p);
        if (u->cmd_kind != UNIT_CMD_PATROL) break;
        int d = oq_dist(p, cx, cy);
        if (d < best) best = d;
        int heading_home = u->cmd_x == a2x && u->cmd_y == a2y;
        if (!leg_done && heading_home) leg_done = t;
        else if (leg_done && !home && oq_dist(p, a2x, a2y) <= 12) home = t;
        else if (home && !heading_home) out_again = t;
    }
    printf("(rock leg done %d at best %d px, home %d, out again %d) ",
           leg_done, best, home, out_again);
    ASSERT(leg_done > 0);
    ASSERT(best <= 64);
    ASSERT(home > leg_done);
    ASSERT(out_again > home);
    ASSERT_EQ_INT(UNIT_CMD_PATROL, (int)oq_unit(p)->cmd_kind);
    oq_end();
}

/* A click with Shift held queues and keeps the order armed for the next
 * one, as the original does (legacy:243648). */
TEST(a_shift_click_queues_and_keeps_the_order_armed) {
    ASSERT_NOT_NULL(oq_world());
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    Units_SelectSingle(s);
    HUD_SetCommandMode(HUD_CMD_PATROL);
    InGame_WorldClickOn(OQ_CX + 160, OQ_CY, -1, 1);
    ASSERT_EQ_INT(HUD_CMD_PATROL, HUD_GetCommandMode());
    InGame_WorldClickOn(OQ_CX + 160, OQ_CY + 160, -1, 1);
    oq_ticks(1);
    ASSERT_EQ_INT(3, Units_OrdersOf(s, NULL, 0));
    InGame_WorldClickOn(OQ_CX - 160, OQ_CY, -1, 0);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    oq_ticks(1);
    ASSERT_EQ_INT(2, Units_OrdersOf(s, NULL, 0));
    /* A plain ground click with Shift is a queued move. */
    InGame_WorldClickOn(OQ_CX, OQ_CY + 300, -1, 1);
    oq_ticks(1);
    UnitOrderView v[4];
    ASSERT_EQ_INT(3, Units_OrdersOf(s, v, 4));
    oq_end();
}

/* A click the view has already judged open ground is never taken for
 * the unit standing beside it. */
TEST(a_click_on_open_ground_beside_a_unit_moves) {
    ASSERT_NOT_NULL(oq_world());
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int other = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 200, OQ_CY);
    Units_SelectSingle(s);
    InGame_WorldClickOn(OQ_CX + 230, OQ_CY, -1, 0);
    oq_ticks(1);
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    ASSERT_EQ_INT(1, n);
    ASSERT_EQ_INT(s, sel[0]);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, (int)oq_unit(s)->cmd_kind);
    (void)other;
    oq_end();
}

/* ── gates ────────────────────────────────────────────────────────── */

/* A gate turns like any building, and its doorway turns with it: turned
 * a quarter, the cells that open run north to south. */
TEST(a_gate_turns_and_its_doorway_turns_with_it) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    ASSERT_EQ_INT(1, Units_DefCanTurn(OQ_GATE));
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 200, OQ_CY);
    int32_t x = OQ_CX, y = OQ_CY;
    Units_SnapBuildSiteFacing(OQ_GATE, 1, &x, &y);
    ASSERT_EQ_INT(1, Units_IsBuildSiteClearFacing(OQ_GATE, x, y, 1));
    int g = Units_BeginBuildingForUnitFacing(bd, OQ_GATE, x, y, 1);
    ASSERT(g >= 0);
    ASSERT_EQ_INT(1, Units_GetFacing(g));
    for (int t = 0; t < 3000 && oq_unit(g)->under_construction; t++) oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(g)->under_construction);
    oq_ticks(40);
    /* Four wide and fourteen long: the doorway is rows four to nine. */
    int tx0 = Occ_TileOf(x - 2 * 16), ty0 = Occ_TileOf(y - 7 * 16);
    for (int col = 0; col < 4; col++) {
        ASSERT_EQ_INT(0, Occ_IsGateTile(w, tx0 + col, ty0 + 2));
        ASSERT_EQ_INT(1, Occ_IsGateTile(w, tx0 + col, ty0 + 6));
        ASSERT_EQ_INT(0, Occ_IsGateTile(w, tx0 + col, ty0 + 11));
    }
    oq_end();
}

/* A client whose orders mean something new says so in its hello. */
TEST(a_client_that_queues_orders_is_kept_from_an_older_room) {
    ASSERT(TAK_ENGINE_BUILD_ID >= 9);
}

/* ── review follow-ups ────────────────────────────────────────────── */

/* A frame or a wall is never selected, as in the original, so a click on
 * one is a click on the ground: with a barracks selected it moves the
 * rally. A finished wall is a feature there, with no dot on the radar. */
TEST(a_frame_or_a_wall_is_never_selected_and_a_click_on_one_is_ground) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 300, OQ_CY);
    int frame = Units_BeginBuildingForUnit(bd, OQ_BARRACKS, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    int n = 0;
    Units_SelectSingle(frame);
    Units_GetSelection(&n);
    ASSERT_EQ_INT(0, n);
    Units_SelectAdd(frame);
    Units_GetSelection(&n);
    ASSERT_EQ_INT(0, n);
    ASSERT_EQ_INT(0, Units_IsSelectable(frame));
    int b = Units_Spawn(OQ_BARRACKS, 1, 0, OQ_CX + 400, OQ_CY);
    Units_SelectSingle(b);
    InGame_WorldClickOn(OQ_CX, OQ_CY, frame, 0);
    oq_ticks(1);
    const int *sel = Units_GetSelection(&n);
    ASSERT_EQ_INT(1, n);
    ASSERT_EQ_INT(b, sel[0]);
    ASSERT_EQ_INT(UNIT_RALLY_MOVE, (int)oq_unit(b)->rally_set);
    /* No box takes a wall, and a soldier clicked onto one walks there. */
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY + 300);
    int wall = Units_Spawn(OQ_WALL, 1, 0, OQ_CX + 96, OQ_CY + 300);
    ASSERT(s >= 0 && wall >= 0);
    ASSERT_EQ_INT(0, Units_IsSelectable(wall));
    ASSERT_EQ_INT(1, Units_SelectInRect(OQ_CX - 60, OQ_CY + 200, OQ_CX + 160, OQ_CY + 400, 0));
    sel = Units_GetSelection(&n);
    ASSERT_EQ_INT(s, sel[0]);
    ASSERT_EQ_INT(HUD_CMD_MOVE, InGame_HoverCursorOn(wall, OQ_CX + 96, OQ_CY + 300));
    InGame_WorldClickOn(OQ_CX + 96, OQ_CY + 300, wall, 0);
    oq_ticks(1);
    sel = Units_GetSelection(&n);
    ASSERT(n == 1 && sel[0] == s);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, (int)oq_unit(s)->cmd_kind);
    /* An enemy's wall is the ground with nothing selected: the plain
     * pointer, and a click keeps an enemy held up to look at. */
    int bow = Units_Spawn(OQ_BOW, 1, 0, OQ_CX - 200, OQ_CY + 500);
    int foe = Units_Spawn(OQ_WALL, 2, 1, OQ_CX, OQ_CY + 500);
    int their = Units_Spawn(OQ_BUILDER, 2, 1, OQ_CX + 200, OQ_CY + 500);
    ASSERT(bow >= 0 && foe >= 0 && their >= 0);
    Units_SelectSingle(-1);
    ASSERT_EQ_INT(HUD_CUR_NORMAL, InGame_HoverCursorOn(foe, OQ_CX, OQ_CY + 500));
    ASSERT_EQ_INT(1, Units_SelectForInspect(their));
    InGame_WorldClickOn(OQ_CX, OQ_CY + 500, foe, 0);
    sel = Units_GetSelection(&n);
    ASSERT(n == 1 && sel[0] == their);
    /* With a bow selected it is still a target (see docs/notes/ui.md). */
    Units_SelectSingle(bow);
    ASSERT_EQ_INT(HUD_CMD_ATTACK, InGame_HoverCursorOn(foe, OQ_CX, OQ_CY + 500));
    InGame_WorldClickOn(OQ_CX, OQ_CY + 500, foe, 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, (int)oq_unit(bow)->cmd_kind);
    ASSERT_EQ_INT(foe, oq_unit(bow)->target);
    /* The radar draws the soldier's dot and none where the wall stands. */
    ASSERT_EQ_INT(0, UI_Init());
    static uint8_t bg[64 * 64];
    memset(bg, 0, sizeof bg);
    w->tnt.ingame_minimap_bg = bg;
    w->tnt.minimap_bg_w = 64;
    w->tnt.minimap_bg_h = 64;
    enum { TW = 128 };
    static uint8_t px[TW * TW * 3];
    ASSERT_EQ_INT(0, Minimap_RenderThumbnail(px, TW, TW));
    uint32_t rgba = Units_GetTeamColorRGBA(0);
    const Unit *su = oq_unit(s), *wu = oq_unit(wall);
    const uint8_t *at_s = px + ((Units_DrawnY(w, su) * TW / World_PlayH(w)) * TW +
                                su->world_x * TW / World_PlayW(w)) * 3;
    const uint8_t *at_w = px + ((Units_DrawnY(w, wu) * TW / World_PlayH(w)) * TW +
                                wu->world_x * TW / World_PlayW(w)) * 3;
    ASSERT_EQ_INT((int)(rgba & 0xFFu), at_s[0]);
    ASSERT_EQ_INT((int)((rgba >> 8) & 0xFFu), at_s[1]);
    ASSERT_EQ_INT((int)((rgba >> 16) & 0xFFu), at_s[2]);
    ASSERT(at_w[0] != at_s[0] || at_w[1] != at_s[1] || at_w[2] != at_s[2]);
    w->tnt.ingame_minimap_bg = NULL;
    UI_Shutdown();
    oq_end();
}

/* A click beside a soldier, off its box, is a click on the ground: the
 * original picks a unit by its drawn box and nothing near it. */
TEST(a_click_beside_a_soldier_moves_the_rally) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 200, OQ_CY + 200);
    ASSERT(s >= 0);
    Units_SelectSingle(b);
    /* Where the soldier is drawn, lifted by half the ground's height. */
    int32_t sy = OQ_CY + 200 -
                 (int32_t)((float)Terrain_SampleHeight(World_Get(), OQ_CX + 200, OQ_CY + 200) *
                           Units_GetTanTilt());
    InGame_WorldClick(OQ_CX + 230, sy, 0);
    oq_ticks(1);
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    ASSERT_EQ_INT(1, n);
    ASSERT_EQ_INT(b, sel[0]);
    ASSERT_EQ_INT(UNIT_RALLY_MOVE, (int)oq_unit(b)->rally_set);
    /* On the soldier itself the click still selects it. */
    InGame_WorldClick(OQ_CX + 200, sy, 0);
    sel = Units_GetSelection(&n);
    ASSERT_EQ_INT(1, n);
    ASSERT_EQ_INT(s, sel[0]);
    oq_end();
}

/* A barracks trains units. A building on its queue could never start
 * and would hold up everything behind it. */
TEST(a_barracks_refuses_a_building_on_its_queue) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    ASSERT_EQ_INT(-1, Units_FactoryAdd(b, OQ_HALL, 1, 0));
    ASSERT_EQ_INT(0, Units_FactoryQueuedCountForDef(b, OQ_HALL));
    oq_end();
}

/* A soldier lost on the pad is not trained again: the original counts
 * a run down when its unit is done or its frame is lost
 * (legacy:9293-9303, 9524-9527). The lost frame holds the pad until it
 * decays, and the next waits for that. */
TEST(a_soldier_lost_on_the_pad_is_not_trained_again) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    ASSERT_EQ_INT(0, Units_FactoryAdd(b, OQ_SOLDIER, 3, 0));
    oq_ticks(20);
    int frame = oq_unit(b)->build_target;
    ASSERT(frame >= 0);
    Units_SetOwner(frame, 2, 1);
    oq_ticks(1600);
    ASSERT_EQ_INT(2, oq_count(OQ_SOLDIER));
    ASSERT_EQ_INT(0, Units_FactoryQueueCount(b));
    oq_end();
}

/* Soldiers trained with no orders step off to spots of their own round
 * the barracks rather than piling on one, and the next goes up only once
 * the pad is clear
 * (legacy:9694-9711, legacy:13813-13879, legacy:9363-9382). */
TEST(soldiers_with_no_orders_step_off_to_spots_of_their_own) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    ASSERT_EQ_INT(0, Units_FactoryAdd(b, OQ_SOLDIER, 6, 0));
    oq_ticks(3000);
    int h[8], n = 0, count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count && n < 8; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].def_idx == OQ_SOLDIER)
            h[n++] = i;
    int close = 0, on_pad = 0;
    for (int i = 0; i < n; i++) {
        const Unit *a = oq_unit(h[i]);
        if (abs(a->world_x - OQ_CX) < 40 && abs(a->world_y - OQ_CY) < 40) on_pad++;
        for (int j = i + 1; j < n; j++) {
            const Unit *c = oq_unit(h[j]);
            if (abs(a->world_x - c->world_x) < 12 && abs(a->world_y - c->world_y) < 12)
                close++;
        }
    }
    oq_end();
    printf("(%d trained, %d pairs within 12 px, %d on the pad) ", n, close, on_pad);
    ASSERT_EQ_INT(6, n);
    ASSERT_EQ_INT(0, close);
    ASSERT_EQ_INT(0, on_pad);
}

/* A drag with the broom clears every tree in the box, one after the
 * other, and leaves the one outside it (legacy:238755-238767,
 * legacy:12880-12927). */
TEST(a_drag_with_the_broom_clears_the_box) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    FeatureDef fd;
    memset(&fd, 0, sizeof fd);
    strncpy(fd.name, "TESTTREE", sizeof(fd.name) - 1);
    strncpy(fd.category, "trees", sizeof(fd.category) - 1);
    fd.footprint_x = 1;
    fd.footprint_z = 1;
    fd.height = 60;
    fd.blocking = 1;
    fd.reclaimable = 1;
    fd.damage = 100;
    ASSERT_EQ_INT(1, Features_DebugSetDefs(&fd, 1));
    static const int cells[5][2] = { {70, 60}, {72, 60}, {70, 62}, {72, 62}, {90, 60} };
    for (int k = 0; k < 5; k++)
        ASSERT(Features_AddInstance(w, 0, cells[k][0], cells[k][1],
                                    cells[k][0] * 16 + 8, cells[k][1] * 16 + 8,
                                    0, -1) >= 0);
    ((UnitDef *)Units_GetDef(OQ_BUILDER))->cap_flags |= UNIT_CAP_RECLAIM;
    int b = Units_Spawn(OQ_BUILDER, 1, 0, 66 * 16, 61 * 16);
    ASSERT(b >= 0);
    Units_SelectSingle(b);
    HUD_SetCommandMode(HUD_CMD_CLEAR);
    InGame_WorldDrag(68 * 16, oq_drawn_y(w, 68 * 16, 58 * 16, 0.0f),
                     75 * 16, oq_drawn_y(w, 75 * 16, 64 * 16, 0.0f), 0);
    int left = 5, at = -1;
    for (int t = 0; t < 12000 && left > 1; t++) {
        oq_ticks(1);
        left = w->feature_count;
        at = t;
    }
    int outside = w->feature_count == 1 && w->features[0].tile_x == 90;
    oq_end();
    printf("(%d left after %d ticks) ", left, at);
    ASSERT_EQ_INT(1, left);
    ASSERT_EQ_INT(1, outside);
}

/* A queued order carries a def only when it is a building, so what a
 * save keeps is what the hash counts. */
TEST(a_queued_move_carries_no_def) {
    ASSERT_NOT_NULL(oq_world());
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    oq_command(TAK_CMD_MOVE, s, OQ_CX + 200, OQ_CY, -1, -1, 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, s, OQ_CX, OQ_CY + 200, -1, OQ_HALL,
                                TAK_CMD_ARG_QUEUE | 3));
    ASSERT_EQ_INT(1, (int)oq_unit(s)->leg_count);
    ASSERT_EQ_INT(0, oq_unit(s)->legs[0].def);
    ASSERT_EQ_INT(0, oq_unit(s)->legs[0].facing);
    oq_end();
}

/* Ctrl changes the order in hand and keeps the queue behind it (manual
 * section IV). */
TEST(ctrl_changes_the_order_in_hand_and_keeps_the_queue) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1, OQ_HALL, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 72, -1, OQ_HALL,
                                TAK_CMD_ARG_QUEUE));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, bd, OQ_CX - 200, OQ_CY, -1, -1,
                                TAK_CMD_ARG_KEEP));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(1, (int)oq_unit(bd)->leg_count);
    ASSERT_EQ_INT(UNIT_LEG_BUILD, oq_unit(bd)->legs[0].kind);
    /* Without Ctrl the queue goes with it. */
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, bd, OQ_CX - 100, OQ_CY, -1, -1, 0));
    ASSERT_EQ_INT(0, (int)oq_unit(bd)->leg_count);
    oq_end();
}

/* A frame taken off by a cancel lifts its cells with it, so the site is
 * free again at once. */
TEST(a_cancelled_frame_frees_its_site) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1, OQ_HALL, 0));
    ASSERT(oq_frame_up(bd) >= 0);
    int tx = (OQ_CX + 8) / 16, ty = (OQ_CY + 8) / 16;
    ASSERT(Occ_QueryTileStatic(World_Get(), tx, ty, 2) != 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_CANCEL, bd, 0, 0, -1, -1, 0));
    ASSERT_EQ_INT(0, Occ_QueryTileStatic(World_Get(), tx, ty, 2));
    ASSERT_EQ_INT(1, Units_IsBuildSiteClear(OQ_HALL, OQ_CX + 8, OQ_CY + 8));
    oq_end();
}

/* A move queued behind patrol points stays behind them, and the route
 * still comes back through the point it started from. */
TEST(a_move_queued_after_a_patrol_keeps_the_route_whole) {
    ASSERT_NOT_NULL(oq_world());
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    oq_command(TAK_CMD_PATROL, s, OQ_CX + 160, OQ_CY, -1, -1, 0);
    oq_command(TAK_CMD_PATROL, s, OQ_CX + 160, OQ_CY + 160, -1, -1, TAK_CMD_ARG_QUEUE);
    oq_command(TAK_CMD_MOVE, s, OQ_CX - 300, OQ_CY, -1, -1, TAK_CMD_ARG_QUEUE);
    int seen_south = 0, seen_home = 0;
    for (int t = 0; t < 2400 && !seen_home; t++) {
        oq_ticks(1);
        const Unit *u = oq_unit(s);
        if (u->cmd_x == OQ_CX + 160 && u->cmd_y == OQ_CY + 160) seen_south = 1;
        if (seen_south && u->cmd_x == OQ_CX && u->cmd_y == OQ_CY) seen_home = 1;
    }
    ASSERT_EQ_INT(1, seen_home);
    const Unit *u = oq_unit(s);
    ASSERT_EQ_INT(UNIT_LEG_MOVE, u->legs[u->leg_count - 1].kind);
    ASSERT_EQ_INT(OQ_CX - 300, u->legs[u->leg_count - 1].x);
    oq_end();
}

/* Shift on your own frame with a builder selected queues the help. */
TEST(a_shift_click_on_a_frame_queues_the_help) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 300, OQ_CY);
    int other = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 200, OQ_CY + 100);
    int frame = Units_BeginBuildingForUnit(other, OQ_HALL, OQ_CX + 8, OQ_CY + 8);
    ASSERT(frame >= 0);
    oq_command(TAK_CMD_MOVE, bd, OQ_CX - 500, OQ_CY, -1, -1, 0);
    Units_SelectSingle(bd);
    InGame_WorldClickOn(OQ_CX + 8, OQ_CY + 8, frame, IG_CLICK_SHIFT);
    oq_ticks(1);
    ASSERT_EQ_INT(1, (int)oq_unit(bd)->leg_count);
    ASSERT_EQ_INT(UNIT_LEG_REPAIR, oq_unit(bd)->legs[0].kind);
    oq_end();
}

/* ── several builders on one frame ────────────────────────────────── */

/* Ticks a hall frame takes with n builders of workertime 60 at it from
 * the start, and the mana it took. */
static int oq_build_hall_with(int n, double *spent) {
    GameWorld *w = oq_world();
    if (!w) return -1;
    int b0 = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 50, OQ_CY);
    int b1 = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 50, OQ_CY);
    int frame = Units_BeginBuildingForUnit(b0, OQ_HALL, OQ_CX, OQ_CY);
    if (frame < 0) { oq_end(); return -1; }
    if (n > 1 && Units_OrderRepair(b1, frame) != 1) { oq_end(); return -1; }
    double was = w->economy.players[0].spent_total;
    int t = 0;
    while (t < 2000 && oq_unit(frame)->under_construction) { oq_ticks(1); t++; }
    *spent = w->economy.players[0].spent_total - was;
    oq_end();
    return t;
}

/* Each builder adds its own workertime, so two finish in half the time,
 * and the frame costs its buildcost however many work on it: the drain
 * doubles and the total stays (legacy:39451-39505). */
TEST(two_builders_finish_a_frame_in_half_the_time_for_the_same_mana) {
    double one_spent = 0.0, two_spent = 0.0;
    int one = oq_build_hall_with(1, &one_spent);
    int two = oq_build_hall_with(2, &two_spent);
    printf("(one builder %d ticks %.1f mana, two %d ticks %.1f mana) ",
           one, one_spent, two, two_spent);
    ASSERT(one > 0 && one < 2000);
    ASSERT(two > 0);
    ASSERT(two * 2 >= one - 2 && two * 2 <= one + 2);
    ASSERT(one_spent >= 98.0 && one_spent <= 102.0);
    ASSERT(two_spent >= one_spent - 2.0 && two_spent <= one_spent + 2.0);
}

/* A monarch is not limited to its list, so it helps a frame it could not
 * start, a soldier in a barracks among them (legacy:233569-233572). */
TEST(a_monarch_helps_a_frame_it_could_not_start) {
    ASSERT_NOT_NULL(oq_world());
    const int hall = OQ_HALL;
    Units_DebugSetBuildables(OQ_BUILDER, &hall, 1);
    int b = oq_barracks();
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    int frame = oq_unit(b)->build_target;
    ASSERT(frame >= 0);
    int king = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 50, OQ_CY);
    ASSERT_EQ_INT(1, Units_CanHelpBuild(king, frame));
    ASSERT_EQ_INT(1, Units_OrderRepair(king, frame));
    /* The barracks alone takes 100 ticks, with the help about 50. */
    int t = 0;
    while (t < 200 && oq_unit(frame)->under_construction) { oq_ticks(1); t++; }
    printf("(%d ticks) ", t);
    ASSERT(t <= 70);
    oq_end();
}

/* A limited builder helps only the types on its own build list, so a
 * mage builder walks past a barracks soldier (legacy:233569-233572). */
TEST(a_limited_builder_does_not_help_a_frame_off_its_list) {
    ASSERT_NOT_NULL(oq_world());
    const int hall = OQ_HALL;
    Units_DebugSetBuildables(OQ_LIMITED, &hall, 1);
    int b = oq_barracks();
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    int frame = oq_unit(b)->build_target;
    ASSERT(frame >= 0);
    int mage = Units_Spawn(OQ_LIMITED, 1, 0, OQ_CX + 70, OQ_CY);
    ASSERT_EQ_INT(0, Units_CanHelpBuild(mage, frame));
    ASSERT_EQ_INT(0, Units_OrderRepair(mage, frame));
    oq_command(TAK_CMD_REPAIR, mage, OQ_CX, OQ_CY, frame, -1, 0);
    oq_command(TAK_CMD_REPAIR, mage, OQ_CX, OQ_CY, frame, -1, TAK_CMD_ARG_QUEUE);
    oq_ticks(1);
    ASSERT(oq_unit(mage)->cmd_kind != UNIT_CMD_BUILD);
    ASSERT_EQ_INT(0, (int)oq_unit(mage)->leg_count);
    oq_end();
}

/* The same builder helps a type its list holds. */
TEST(a_limited_builder_helps_a_frame_on_its_list) {
    ASSERT_NOT_NULL(oq_world());
    const int hall = OQ_HALL;
    Units_DebugSetBuildables(OQ_LIMITED, &hall, 1);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 50, OQ_CY);
    int frame = Units_BeginBuildingForUnit(bd, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    int mage = Units_Spawn(OQ_LIMITED, 1, 0, OQ_CX + 50, OQ_CY);
    ASSERT_EQ_INT(1, Units_OrderRepair(mage, frame));
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(mage)->cmd_kind);
    ASSERT_EQ_INT(frame, (int)oq_unit(mage)->build_target);
    oq_end();
}

/* Only the frame's owner helps build it: the original compares the
 * players, so an ally's frame is no help (legacy:233564). */
TEST(a_builder_does_not_help_an_allys_frame) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    w->allied[1][2] = w->allied[2][1] = 1;
    int theirs = Units_Spawn(OQ_BUILDER, 2, 1, OQ_CX - 50, OQ_CY);
    int frame = Units_BeginBuildingForUnit(theirs, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    int mine = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 50, OQ_CY);
    ASSERT_EQ_INT(0, Units_OrderRepair(mine, frame));
    oq_command(TAK_CMD_REPAIR, mine, OQ_CX, OQ_CY, frame, -1, TAK_CMD_ARG_QUEUE);
    oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(mine)->leg_count);
    oq_end();
}

/* The hammer shows over your own frame only when a selected unit could
 * help build it (legacy:186541-186545). */
TEST(the_hammer_shows_only_for_a_helper_that_could_build_it) {
    ASSERT_NOT_NULL(oq_world());
    const int hall = OQ_HALL;
    Units_DebugSetBuildables(OQ_LIMITED, &hall, 1);
    int b = oq_barracks();
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    int frame = oq_unit(b)->build_target;
    ASSERT(frame >= 0);
    int king = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 300, OQ_CY);
    int mage = Units_Spawn(OQ_LIMITED, 1, 0, OQ_CX + 300, OQ_CY + 60);
    Units_SelectSingle(king);
    ASSERT_EQ_INT(HUD_CMD_HEAL, InGame_HoverCursorOn(frame, OQ_CX, OQ_CY));
    Units_SelectSingle(mage);
    ASSERT(InGame_HoverCursorOn(frame, OQ_CX, OQ_CY) != HUD_CMD_HEAL);
    oq_end();
}

/* The heal cursor shows over a damaged unit at peace with us that a
 * selected walker could mend, an ally's too, and never for a building
 * that builds (legacy:186541-186545, legacy:233526-233553). */
TEST(the_heal_cursor_shows_over_a_damaged_unit_a_walker_could_mend) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    w->allied[1][2] = w->allied[2][1] = 1;
    int b = Units_Spawn(OQ_BARRACKS, 1, 0, OQ_CX - 300, OQ_CY);
    int king = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 300, OQ_CY);
    int mine = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int ally = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 60, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 3, 2, OQ_CX + 120, OQ_CY);
    ASSERT(b >= 0 && king >= 0 && mine >= 0 && ally >= 0 && foe >= 0);
    Units_SelectSingle(king);
    ASSERT(InGame_HoverCursorOn(mine, OQ_CX, OQ_CY) != HUD_CMD_HEAL);
    Units_SetHealthPercent(mine, 50);
    Units_SetHealthPercent(ally, 50);
    Units_SetHealthPercent(foe, 50);
    ASSERT_EQ_INT(HUD_CMD_HEAL, InGame_HoverCursorOn(mine, OQ_CX, OQ_CY));
    ASSERT_EQ_INT(HUD_CMD_HEAL, InGame_HoverCursorOn(ally, OQ_CX + 60, OQ_CY));
    ASSERT(InGame_HoverCursorOn(foe, OQ_CX + 120, OQ_CY) != HUD_CMD_HEAL);
    Units_SelectSingle(b);
    ASSERT(InGame_HoverCursorOn(mine, OQ_CX, OQ_CY) != HUD_CMD_HEAL);
    oq_end();
}

/* A frame is never selected, so with nobody to help it the cursor is
 * the ground's, a move for a walker, and not the select hand
 * (legacy:186553, 186603). */
TEST(a_frame_nobody_selected_can_help_shows_no_select_hand) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 50, OQ_CY);
    int frame = Units_BeginBuildingForUnit(bd, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 300, OQ_CY);
    Units_SelectSingle(s);
    ASSERT_EQ_INT(HUD_CMD_MOVE, InGame_HoverCursorOn(frame, OQ_CX, OQ_CY));
    Units_SelectSingle(-1);
    ASSERT_EQ_INT(HUD_CUR_NORMAL, InGame_HoverCursorOn(frame, OQ_CX, OQ_CY));
    oq_end();
}

/* A click on your own frame orders each unit for itself: a builder that
 * can help joins the work and a soldier walks to the spot
 * (legacy:238458-238660). */
TEST(a_click_on_a_frame_sends_the_helpers_and_walks_the_rest) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 50, OQ_CY);
    int frame = Units_BeginBuildingForUnit(bd, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    int helper = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 300, OQ_CY);
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 300, OQ_CY + 60);
    Units_SelectSingle(helper);
    Units_SelectAdd(s);
    InGame_WorldClickOn(OQ_CX, OQ_CY, frame, 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(helper)->cmd_kind);
    ASSERT_EQ_INT(frame, (int)oq_unit(helper)->build_target);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, (int)oq_unit(s)->cmd_kind);
    oq_end();
}

/* A guard joins the work on the frame the builder it guards builds,
 * and guards it again once the frame is done (legacy:14157-14216). */
TEST(a_guard_helps_its_builder_build_and_guards_again) {
    double spent = 0.0;
    int alone = oq_build_hall_with(1, &spent);
    ASSERT(alone > 0 && alone < 2000);
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 50, OQ_CY);
    int guard = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 50, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_GUARD, guard, OQ_CX, OQ_CY, bd, -1, 0));
    int frame = Units_BeginBuildingForUnit(bd, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(guard)->cmd_kind);
    ASSERT_EQ_INT(frame, (int)oq_unit(guard)->build_target);
    int t = 1;
    while (t < 2000 && oq_unit(frame)->under_construction) { oq_ticks(1); t++; }
    printf("(alone %d ticks, guarded %d) ", alone, t);
    ASSERT(t * 4 < alone * 3);
    oq_ticks(2);
    ASSERT_EQ_INT(UNIT_CMD_GUARD, (int)oq_unit(guard)->cmd_kind);
    ASSERT_EQ_INT(bd, (int)oq_unit(guard)->target);
    oq_end();
}

/* A guard mends the unit it guards when that is damaged, joins the
 * repair its charge is at, and guards again after each
 * (legacy:14100-14155, legacy:14217-14255). */
TEST(a_guard_mends_its_charge_and_joins_its_repairs) {
    ASSERT_NOT_NULL(oq_world());
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int guard = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 40, OQ_CY);
    ASSERT(s >= 0 && guard >= 0);
    Units_SetHealthPercent(s, 50);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_GUARD, guard, OQ_CX, OQ_CY, s, -1, 0));
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_REPAIR, (int)oq_unit(guard)->cmd_kind);
    ASSERT_EQ_INT(s, (int)oq_unit(guard)->target);
    int t = 0;
    while (t < 3000 && oq_unit(s)->health < oq_unit(s)->max_health) { oq_ticks(1); t++; }
    oq_ticks(2);
    ASSERT_EQ_INT(oq_unit(s)->max_health, oq_unit(s)->health);
    ASSERT_EQ_INT(UNIT_CMD_GUARD, (int)oq_unit(guard)->cmd_kind);
    ASSERT_EQ_INT(s, (int)oq_unit(guard)->target);

    int hall = Units_Spawn(OQ_HALL, 1, 0, OQ_CX, OQ_CY + 200);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 60, OQ_CY + 230);
    int helper = Units_Spawn(OQ_HELPER, 1, 0, OQ_CX + 60, OQ_CY + 230);
    ASSERT(hall >= 0 && bd >= 0 && helper >= 0);
    Units_SetHealthPercent(hall, 50);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_GUARD, helper, OQ_CX, OQ_CY, bd, -1, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_REPAIR, bd, OQ_CX, OQ_CY, hall, -1, 0));
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_REPAIR, (int)oq_unit(helper)->cmd_kind);
    ASSERT_EQ_INT(hall, (int)oq_unit(helper)->target);
    oq_end();
}

/* A guard keeps five cells and its own footprint off its charge's
 * footprint, a hall's three cells here (legacy:14011-14022). */
TEST(a_guard_keeps_its_distance_from_a_building) {
    ASSERT_NOT_NULL(oq_world());
    int hall = Units_Spawn(OQ_HALL, 1, 0, OQ_CX, OQ_CY);
    int g = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 500, OQ_CY);
    ASSERT(hall >= 0 && g >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_GUARD, g, OQ_CX, OQ_CY, hall, -1, 0));
    oq_ticks(1500);
    int32_t d = oq_unit(g)->world_x - OQ_CX;
    printf("(stands %d px off) ", d);
    ASSERT(d >= 130 && d <= 144);
    oq_end();
}

static void oq_chord(int mods, int key);

/* A Killed, and a Dying that holds for a moment. */
static const uint32_t OQ_KILLED_DYING[] = {
    0x10022000u, 0x10022000u, 0x10022000u,         /* Killed's arguments */
    0x10021001u, 0u, 0x10065000u,                  /* return 0 */
    /* Dying at 6 */
    0x10022000u, 0x10021001u, 100u, 0x10013000u,   /* sleep 100 */
    0x10021001u, 0u, 0x10065000u
};

/* Ctrl+D ends any unit of yours, a building too, two seconds and up to
 * fourteen frames on, counted as your loss, and Ctrl+D again before
 * then calls it off (legacy:122248-122294, legacy:9056-9088). It whites
 * out and runs neither Killed nor Dying (legacy:233787-233792). A start
 * asks first, Escape says no and Enter yes, which is our own addition. */
TEST(ctrl_d_self_destructs_a_building_and_again_calls_it_off) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    static const char *const names[] = { "Killed", "Dying" };
    static const uint32_t offsets[] = { 0, 6 };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(OQ_HALL, OQ_KILLED_DYING,
                                             (int)(sizeof OQ_KILLED_DYING / 4),
                                             names, offsets, 2));
    int features = w->feature_count;
    int hall = Units_Spawn(OQ_HALL, 1, 0, OQ_CX, OQ_CY);
    int kept = Units_Spawn(OQ_HALL, 1, 0, OQ_CX + 200, OQ_CY);
    ASSERT(hall >= 0 && kept >= 0);
    Units_SelectSingle(hall);
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_D);
    oq_ticks(10);
    ASSERT_EQ_INT(0, Units_SelfDestructing(hall));
    oq_chord(0, SDL_SCANCODE_ESCAPE);
    oq_ticks(10);
    ASSERT_EQ_INT(0, Units_SelfDestructing(hall));
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_D);
    oq_chord(0, SDL_SCANCODE_RETURN);
    oq_ticks(119);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(hall)->alive);
    int t = 0;
    while (t < 30 && oq_unit(hall)->alive == UNIT_ALIVE_ACTIVE) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(UNIT_ALIVE_DYING, (int)oq_unit(hall)->alive);
    ASSERT_EQ_INT(1, (int)oq_unit(hall)->magic_death);
    ASSERT_EQ_INT(0, Cob_AliveThreadCount(oq_unit(hall)->cob));
    ASSERT_EQ_INT(1, (int)w->stats[1].losses);
    /* The fade took its first step on the tick the unit went. */
    oq_ticks(UNIT_MAGIC_DEATH_TICKS - 2);
    ASSERT_EQ_INT(UNIT_ALIVE_DYING, (int)oq_unit(hall)->alive);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, (int)oq_unit(hall)->alive);
    ASSERT_EQ_INT(features, w->feature_count);
    Units_SelectSingle(kept);
    oq_chord(IG_CLICK_CTRL | IG_CLICK_SHIFT, SDL_SCANCODE_D);
    oq_chord(0, SDL_SCANCODE_RETURN);
    oq_ticks(60);
    ASSERT_EQ_INT(1, Units_SelfDestructing(kept));
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_D);
    oq_ticks(200);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(kept)->alive);
    oq_end();
}

static float oq_mana(int h) {
    float cur = 0.0f, max = 0.0f;
    Units_GetMana(h, &cur, &max);
    return cur;
}

/* The cloak (legacy:8700-8736, legacy:9757-9779, legacy:206815). Ordered
 * on from the sidebar, a unit with mana hides from the other side and
 * pays cloakcost less its recharge. An enemy it sees inside
 * mincloakdistance brings it out for three seconds (legacy:208655-208673),
 * a shot of its own for twenty (legacy:245900-245905), and an enemy
 * shooting at it lets go once it hides (legacy:11010-11013). */
TEST(a_cloaked_unit_hides_until_an_enemy_comes_near_or_it_fires) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int spy = Units_Spawn(OQ_SPY, 1, 0, OQ_CX, OQ_CY);
    int foe = Units_Spawn(OQ_BOW, 2, 1, OQ_CX + 200, OQ_CY);
    ASSERT(spy >= 0 && foe >= 0);
    Units_DebugSetAggro(spy, UNIT_AGGRO_PASSIVE);
    Units_DebugSetMana(spy, 500.0f);
    Units_SelectSingle(spy);
    ASSERT_EQ_INT(0, Units_SelectedCloakState());
    for (int t = 0; t < 120 && oq_unit(foe)->target != spy; t++) oq_ticks(1);
    ASSERT_EQ_INT(1, Units_SideSees(2, spy));
    ASSERT_EQ_INT(spy, (int)oq_unit(foe)->target);

    ASSERT_EQ_INT(1, HUD_TriggerCommand(HUD_CMD_CLOAK_ON));
    oq_ticks(2);
    ASSERT_EQ_INT(1, Units_SelectedCloakState());
    ASSERT_EQ_INT(1, (int)oq_unit(spy)->cloaked);
    ASSERT_EQ_INT(0, Units_SideSees(2, spy));
    ASSERT_EQ_INT(1, Units_SideSees(1, spy));
    oq_ticks(2);
    ASSERT_EQ_INT(-1, (int)oq_unit(foe)->target);
    /* Four a second, 14 out and 10 in. */
    float m0 = oq_mana(spy);
    oq_ticks(60);
    float spent = m0 - oq_mana(spy);
    ASSERT(spent > 3.9f && spent < 4.1f);

    /* Found inside 80, out for 180 ticks after it goes. */
    int near = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 60, OQ_CY);
    ASSERT(near >= 0);
    Units_DebugSetAggro(near, UNIT_AGGRO_PASSIVE);
    oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(spy)->cloaked);
    ASSERT_EQ_INT(1, Units_SideSees(2, spy));
    /* It changes sides, so nothing hostile is near any more. */
    Units_SetOwner(near, 1, 0);
    oq_ticks(170);
    ASSERT_EQ_INT(0, (int)oq_unit(spy)->cloaked);
    oq_ticks(20);
    ASSERT_EQ_INT(1, (int)oq_unit(spy)->cloaked);

    /* A shot of its own brings it out for 1200 ticks. */
    int prey = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 150, OQ_CY);
    ASSERT(prey >= 0);
    ASSERT_EQ_INT(1, Units_OrderAttack(spy, prey));
    for (int t = 0; t < 200 && oq_unit(spy)->cloaked; t++) oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(spy)->cloaked);
    ASSERT(oq_unit(spy)->cloak_wait > 1100);

    /* Off again from the sidebar, and it stays off. */
    ASSERT_EQ_INT(1, HUD_TriggerCommand(HUD_CMD_CLOAK_OFF));
    oq_ticks(2);
    ASSERT_EQ_INT(0, Units_SelectedCloakState());
    oq_end();
}

/* Short of the cost it comes out and waits three seconds before it
 * tries again (legacy:8724-8731). */
TEST(a_cloak_short_of_mana_comes_out_and_waits) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int spy = Units_Spawn(OQ_SPY, 1, 0, OQ_CX, OQ_CY);
    ASSERT(spy >= 0);
    Units_DebugSetMana(spy, 0.0f);
    ASSERT_EQ_INT(1, Units_OrderCloak(spy, 1));
    oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(spy)->cloaked);
    ASSERT_EQ_INT(180, (int)oq_unit(spy)->cloak_wait);
    oq_ticks(181);
    ASSERT_EQ_INT(1, (int)oq_unit(spy)->cloaked);
    oq_end();
}

/* ── a builder walks to its site as a move does ────────────────────── */

/* A ridge too steep to climb, x cells 60 to 63 and y cells 30 to 90,
 * between x cell 40 and x cell 84. */
static void oq_ridge(GameWorld *w) {
    for (int y = 30; y <= 90; y++)
        for (int x = 60; x <= 63; x++)
            w->tnt.heightmap[y * w->tnt.height_w + x] = 250;
    TAK_PathCacheReset();
}

#define OQ_SITE_X (84 * 16)
#define OQ_SITE_Y (60 * 16)

/* Ticks until h stands within r px of the site, or -1. */
static int oq_ticks_to_site(int h, int r, int max) {
    for (int t = 0; t < max; t++) {
        oq_ticks(1);
        const Unit *u = oq_unit(h);
        int64_t dx = u->world_x - OQ_SITE_X, dy = u->world_y - OQ_SITE_Y;
        if (dx * dx + dy * dy <= (int64_t)r * r) return t + 1;
    }
    return -1;
}

/* Sent to build behind a ridge, a builder takes the route round it and
 * gets there about as soon as a plain move to the same spot. The walker
 * steers by its route, and the builder turns to the site only once it
 * is there. */
TEST(a_builder_goes_round_a_ridge_as_a_move_does) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_ridge(w);
    int mover = Units_Spawn(OQ_BUILDER, 1, 0, 40 * 16, OQ_SITE_Y);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, mover, OQ_SITE_X, OQ_SITE_Y, -1, -1, 0));
    /* The hall's half diagonal and a margin, then the build distance. */
    int reach = 37 + 32;
    int move_ticks = oq_ticks_to_site(mover, reach, 5400);
    oq_end();

    w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_ridge(w);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, 40 * 16, OQ_SITE_Y);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_SITE_X, OQ_SITE_Y, -1, OQ_HALL, 0));
    int build_ticks = oq_ticks_to_site(bd, reach, 5400);
    int kind = oq_unit(bd)->cmd_kind;
    oq_end();
    printf("[move %d ticks, build %d ticks] ", move_ticks, build_ticks);
    ASSERT(move_ticks > 0);
    ASSERT(build_ticks > 0);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, kind);
    ASSERT(build_ticks <= move_ticks + move_ticks / 4);
}

/* A repair behind the ridge is walked the same way. */
TEST(a_repairer_goes_round_a_ridge_as_a_move_does) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_ridge(w);
    int mover = Units_Spawn(OQ_BUILDER, 1, 0, 40 * 16, OQ_SITE_Y);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, mover, OQ_SITE_X, OQ_SITE_Y, -1, -1, 0));
    int reach = 37 + 32;
    int move_ticks = oq_ticks_to_site(mover, reach, 5400);
    oq_end();

    w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_ridge(w);
    int hall = Units_Spawn(OQ_HALL, 1, 0, OQ_SITE_X, OQ_SITE_Y);
    ASSERT(hall >= 0);
    ((Unit *)oq_unit(hall))->health = 100;
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, 40 * 16, OQ_SITE_Y);
    ASSERT_EQ_INT(1, Units_OrderRepair(bd, hall));
    int repair_ticks = oq_ticks_to_site(bd, reach, 5400);
    int kind = oq_unit(bd)->cmd_kind;
    oq_end();
    printf("[move %d ticks, repair %d ticks] ", move_ticks, repair_ticks);
    ASSERT(repair_ticks > 0);
    ASSERT_EQ_INT(UNIT_CMD_REPAIR, kind);
    ASSERT(repair_ticks <= move_ticks + move_ticks / 4);
}

/* A pocket open to the west only, x cells 20 to 63 and y cells 40 to
 * 80, with the builder in its east end and the site east of it. */
static void oq_pocket(GameWorld *w) {
    for (int y = 40; y <= 80; y++)
        for (int x = 20; x <= 63; x++) {
            int wall = x >= 60 || y <= 43 || y >= 77;
            if (wall) w->tnt.heightmap[y * w->tnt.height_w + x] = 250;
        }
    TAK_PathCacheReset();
}

/* The way out of the pocket leads away from the site for longer than a
 * frame's ten seconds of grace, and the builder walking it still holds
 * its frame: it is closing along its route. */
TEST(a_builder_walking_out_of_a_pocket_keeps_its_frame) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_pocket(w);
    int mover = Units_Spawn(OQ_BUILDER, 1, 0, 55 * 16, OQ_SITE_Y);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, mover, OQ_SITE_X, OQ_SITE_Y, -1, -1, 0));
    int reach = 37 + 32;
    int move_ticks = oq_ticks_to_site(mover, reach, 9000);
    oq_end();

    w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_pocket(w);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, 55 * 16, OQ_SITE_Y);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_SITE_X, OQ_SITE_Y, -1, OQ_HALL, 0));
    int build_ticks = oq_ticks_to_site(bd, reach, 9000);
    int kind = oq_unit(bd)->cmd_kind;
    oq_end();
    printf("[move %d ticks, build %d ticks] ", move_ticks, build_ticks);
    ASSERT(move_ticks > 600);
    ASSERT(build_ticks > 0);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, kind);
    ASSERT(build_ticks <= move_ticks + move_ticks / 4);
}

/* A row of halls either side of cell (60, 60), leaving a gap there. */
static void oq_row(void) {
    for (int k = 1; k <= 12; k++) {
        Units_Spawn(OQ_HALL, 1, 0, (60 + 3 * k) * 16 + 8, 60 * 16 + 8);
        Units_Spawn(OQ_HALL, 1, 0, (60 - 3 * k) * 16 + 8, 60 * 16 + 8);
    }
    TAK_PathCacheReset();
}

/* A builder sent to close a gap in a row works from its own side of the
 * row, from the south as from the north, rather than walking round the
 * row to whatever open ground lies nearest the site's centre. */
TEST(a_builder_closes_a_gap_in_a_row_from_its_own_side) {
    int32_t sx = 60 * 16 + 8, sy = 60 * 16 + 8;
    int ticks[2] = { -1, -1 };
    for (int side = 0; side < 2; side++) {
        GameWorld *w = oq_world();
        ASSERT_NOT_NULL(w);
        oq_row();
        int32_t by = side == 0 ? sy + 160 : sy - 160;
        int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx, by);
        ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_HALL, 0));
        for (int t = 0; t < 1800 && ticks[side] < 0; t++) {
            oq_ticks(1);
            const Unit *u = oq_unit(bd);
            if (u->anim_state == UNIT_ANIM_BUILDING &&
                (side == 0 ? u->world_y > sy : u->world_y < sy))
                ticks[side] = t + 1;
        }
        oq_end();
    }
    printf("[from the south %d ticks, from the north %d] ", ticks[0], ticks[1]);
    ASSERT(ticks[0] > 0 && ticks[0] <= 600);
    ASSERT(ticks[1] > 0 && ticks[1] <= 600);
}

/* ── a builder's build buttons ────────────────────────────────────── */

static int oq_legs_of(int unit, int kind, int def) {
    const Unit *u = oq_unit(unit);
    int n = 0;
    for (int k = 0; k < u->leg_count; k++)
        n += u->legs[k].kind == kind && (def < 0 || u->legs[k].def == def);
    return n;
}

/* A builder with halls, a barracks and a move queued behind the hall in
 * hand. */
static int oq_busy_builder(int *frame) {
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1, OQ_HALL, 0);
    *frame = oq_frame_up(bd);
    const int q = TAK_CMD_ARG_QUEUE;
    oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 72, -1, OQ_HALL, q);
    oq_command(TAK_CMD_BUILD, bd, OQ_CX + 300, OQ_CY + 8, -1, OQ_BARRACKS, q);
    oq_command(TAK_CMD_MOVE, bd, OQ_CX, OQ_CY + 300, -1, -1, q);
    oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 136, -1, OQ_HALL, q | 1);
    oq_command(TAK_CMD_BUILD, bd, OQ_CX + 72, OQ_CY + 72, -1, OQ_HALL, q);
    return bd;
}

/* The dequeue takes a walking builder's build orders of the def from the
 * head, the one in hand first, and every one for the Ctrl count. The
 * builder stops and its frame stays up (legacy:150067-150093,
 * 181838-181866, 180806-180826). */
TEST(a_dequeue_takes_a_builders_build_orders_of_the_def) {
    ASSERT_NOT_NULL(oq_world());
    int frame = -1;
    int bd = oq_busy_builder(&frame);
    ASSERT(frame >= 0);
    ASSERT_EQ_INT(5, (int)oq_unit(bd)->leg_count);
    ASSERT_EQ_INT(3, Units_QueuedBuildCountForDef(bd, OQ_HALL));
    ASSERT_EQ_INT(4, Units_BuildOrderCountForDef(bd, OQ_HALL));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_DEQUEUE, bd, 0, 0, -1, OQ_HALL, 1));
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(-1, (int)oq_unit(bd)->build_target);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(frame)->alive);
    ASSERT_EQ_INT(5, (int)oq_unit(bd)->leg_count);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_DEQUEUE, bd, 0, 0, -1, OQ_HALL, 1));
    ASSERT_EQ_INT(2, Units_QueuedBuildCountForDef(bd, OQ_HALL));
    ASSERT_EQ_INT(OQ_CX + 8, oq_unit(bd)->legs[2].x);
    ASSERT_EQ_INT(OQ_CY + 136, oq_unit(bd)->legs[2].y);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_FACTORY_DEQUEUE, bd, 0, 0, -1, OQ_HALL,
                                TAK_FACTORY_ALL));
    ASSERT_EQ_INT(0, Units_BuildOrderCountForDef(bd, OQ_HALL));
    ASSERT_EQ_INT(2, (int)oq_unit(bd)->leg_count);
    ASSERT_EQ_INT(OQ_BARRACKS, oq_unit(bd)->legs[0].def);
    ASSERT_EQ_INT(UNIT_LEG_MOVE, oq_unit(bd)->legs[1].kind);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(frame)->alive);
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_FACTORY_DEQUEUE, bd, 0, 0, -1, OQ_HALL,
                                TAK_FACTORY_ALL));
    oq_end();
}

/* A right click on a walking builder's button goes out as a command that
 * takes every build order of that kind, the hall in hand with the queued
 * ones, and nothing else. The builder goes on to its next order and the
 * hall's frame stays where it is. */
TEST(a_right_click_on_a_builders_button_drops_that_kind) {
    ASSERT_NOT_NULL(oq_world());
    int frame = -1;
    int bd = oq_busy_builder(&frame);
    Units_SelectSingle(bd);
    SDL_SetModState(KMOD_NONE);
    ASSERT_EQ_INT(1, HUD_BuildButtonRightClick(OQ_HALL));
    ASSERT_EQ_INT(3, Units_QueuedBuildCountForDef(bd, OQ_HALL));
    ASSERT_EQ_INT(frame, (int)oq_unit(bd)->build_target);
    oq_ticks(1);
    ASSERT_EQ_INT(0, Units_BuildOrderCountForDef(bd, OQ_HALL));
    ASSERT_EQ_INT(1, oq_legs_of(bd, UNIT_LEG_MOVE, -1));
    ASSERT(oq_unit(bd)->build_target != frame);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(frame)->alive);
    ASSERT_EQ_INT(1, (int)oq_unit(frame)->under_construction);
    /* Nothing of that kind left, so nothing goes out. */
    ASSERT_EQ_INT(0, HUD_BuildButtonRightClick(OQ_HALL));
    ASSERT_EQ_INT(1, Units_BuildOrderCountForDef(bd, OQ_BARRACKS));
    ASSERT_EQ_INT(1, HUD_BuildButtonRightClick(OQ_BARRACKS));
    oq_ticks(1);
    ASSERT_EQ_INT(0, Units_BuildOrderCountForDef(bd, OQ_BARRACKS));
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(frame)->alive);
    /* A group sent with one click drops the kind with one click. */
    int other = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY + 64);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, other, OQ_CX + 8, OQ_CY + 200, -1,
                                OQ_HALL, TAK_CMD_ARG_QUEUE));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 200, -1,
                                OQ_HALL, TAK_CMD_ARG_QUEUE));
    Units_SelectSingle(bd);
    Units_SelectAdd(other);
    ASSERT_EQ_INT(1, HUD_BuildButtonRightClick(OQ_HALL));
    oq_ticks(1);
    ASSERT_EQ_INT(0, Units_BuildOrderCountForDef(bd, OQ_HALL));
    ASSERT_EQ_INT(0, Units_BuildOrderCountForDef(other, OQ_HALL));
    oq_end();
}

/* A builder with only a hall in hand: the right click drops the order and
 * the builder stops. Its frame stays on the map, not taken off and not
 * paid back (legacy:181838-181866, 180806-180826). */
TEST(a_right_click_drops_the_hall_in_hand_and_leaves_its_frame) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1,
                                OQ_HALL, 0));
    int frame = oq_frame_up(bd);
    ASSERT(frame >= 0);
    ASSERT_EQ_INT(0, (int)oq_unit(bd)->leg_count);
    oq_ticks(30);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    int32_t fx = oq_unit(frame)->world_x, fy = oq_unit(frame)->world_y;
    Units_SelectSingle(bd);
    SDL_SetModState(KMOD_NONE);
    ASSERT_EQ_INT(1, HUD_BuildButtonRightClick(OQ_HALL));
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(-1, (int)oq_unit(bd)->build_target);
    int32_t hp = oq_unit(frame)->health;
    oq_ticks(30);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(frame)->alive);
    ASSERT_EQ_INT(1, (int)oq_unit(frame)->under_construction);
    ASSERT_EQ_INT(fx, oq_unit(frame)->world_x);
    ASSERT_EQ_INT(fy, oq_unit(frame)->world_y);
    ASSERT(oq_unit(frame)->health <= hp);
    ASSERT_EQ_INT(0, HUD_BuildButtonRightClick(OQ_HALL));
    oq_end();
}

/* A frame is one before its Create runs, as in the original, so a Create
 * that waits on BUILD_PERCENT_LEFT holds its pose until it is finished. */
TEST(a_frames_create_waits_until_it_is_finished) {
    ASSERT_NOT_NULL(oq_world());
    static const uint32_t code[] = {
        0x10021001u, 17u, 0x10042000u,                 /* BUILD_PERCENT_LEFT */
        0x10066000u, 10u,                              /* while it is not 0 */
        0x10021001u, 100u, 0x10013000u,                /* sleep 100 */
        0x10064000u, 0u,
        0x10021001u, 0u, 0x10065000u,                  /* return 0 */
    };
    static const char *const names[] = { "Create" };
    static const uint32_t offsets[] = { 0 };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(OQ_HALL, code, 13, names,
                                             offsets, 1));
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    int f = Units_BeginBuildingForUnit(bd, OQ_HALL, OQ_CX + 8, OQ_CY + 8);
    ASSERT(f >= 0);
    ASSERT_EQ_INT(1, Cob_AliveThreadCount(oq_unit(f)->cob));
    oq_ticks(60);
    ASSERT_EQ_INT(1, (int)oq_unit(f)->under_construction);
    ASSERT_EQ_INT(1, Cob_AliveThreadCount(oq_unit(f)->cob));
    for (int t = 0; t < 3000 && oq_unit(f)->under_construction; t++) oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(f)->under_construction);
    oq_ticks(60);
    ASSERT_EQ_INT(0, Cob_AliveThreadCount(oq_unit(f)->cob));
    oq_end();
}

/* ── the Shift overlay ────────────────────────────────────────────── */

/* A move in hand, then an attack, a building, a move, two patrol points
 * and a move queued: a line through each with its own marker, a ghost
 * for the building, and the route closing back through where the
 * patrol began. The move after the patrol is never reached. */
TEST(the_shift_overlay_plans_a_mixed_queue) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 400, OQ_CY);
    const int q = TAK_CMD_ARG_QUEUE;
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, bd, OQ_CX + 100, OQ_CY, -1, -1, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_ATTACK, bd, OQ_CX + 390, OQ_CY + 10, foe, -1, q));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 72, -1, OQ_HALL,
                                q | 1));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, bd, OQ_CX - 100, OQ_CY, -1, -1, q));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_PATROL, bd, OQ_CX - 100, OQ_CY + 200, -1, -1, q));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_PATROL, bd, OQ_CX + 100, OQ_CY + 200, -1, -1, q));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, bd, OQ_CX, OQ_CY + 500, -1, -1, q));
    OrderStop st[ORDER_OVERLAY_STOPS_MAX];
    ASSERT_EQ_INT(7, OrderOverlay_Plan(bd, st, ORDER_OVERLAY_STOPS_MAX));
    ASSERT_EQ_INT(ORDER_MARK_MOVE, st[0].mark);
    ASSERT_EQ_INT(0, st[0].queued);
    ASSERT_EQ_INT(OQ_CX + 100, st[0].x);
    ASSERT_EQ_INT(ORDER_MARK_ATTACK, st[1].mark);
    ASSERT_EQ_INT(foe, st[1].target);
    ASSERT_EQ_INT(OQ_CX + 400, st[1].x);
    ASSERT_EQ_INT(ORDER_MARK_BUILD, st[2].mark);
    ASSERT_EQ_INT(1, st[2].ghost);
    ASSERT_EQ_INT(OQ_HALL, st[2].def);
    ASSERT_EQ_INT(1, st[2].facing);
    ASSERT_EQ_INT(OQ_CY + 72, st[2].y);
    ASSERT_EQ_INT(ORDER_MARK_MOVE, st[3].mark);
    ASSERT_EQ_INT(1, st[3].queued);
    ASSERT_EQ_INT(ORDER_MARK_PATROL, st[4].mark);
    ASSERT_EQ_INT(ORDER_MARK_PATROL, st[5].mark);
    ASSERT_EQ_INT(OQ_CX + 100, st[5].x);
    ASSERT_EQ_INT(ORDER_MARK_NONE, st[6].mark);
    ASSERT_EQ_INT(OQ_CX - 100, st[6].x);
    ASSERT_EQ_INT(OQ_CY, st[6].y);
    for (int i = 0; i < 7; i++)
        if (i != 2) ASSERT_EQ_INT(0, st[i].ghost);
    oq_end();
}

/* A patrol in hand comes back through the point it started from and
 * round to its first point again. With one point it just goes back. */
TEST(a_patrol_in_hand_closes_through_its_start) {
    ASSERT_NOT_NULL(oq_world());
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    OrderStop st[ORDER_OVERLAY_STOPS_MAX];
    ASSERT_EQ_INT(0, OrderOverlay_Plan(s, st, ORDER_OVERLAY_STOPS_MAX));
    oq_command(TAK_CMD_PATROL, s, OQ_CX + 160, OQ_CY, -1, -1, 0);
    ASSERT_EQ_INT(2, OrderOverlay_Plan(s, st, ORDER_OVERLAY_STOPS_MAX));
    ASSERT_EQ_INT(ORDER_MARK_PATROL, st[1].mark);
    ASSERT_EQ_INT(OQ_CX, st[1].x);
    oq_command(TAK_CMD_PATROL, s, OQ_CX + 160, OQ_CY + 160, -1, -1, TAK_CMD_ARG_QUEUE);
    ASSERT_EQ_INT(4, OrderOverlay_Plan(s, st, ORDER_OVERLAY_STOPS_MAX));
    ASSERT_EQ_INT(OQ_CY + 160, st[1].y);
    ASSERT_EQ_INT(ORDER_MARK_PATROL, st[2].mark);
    ASSERT_EQ_INT(OQ_CX, st[2].x);
    ASSERT_EQ_INT(OQ_CY, st[2].y);
    ASSERT_EQ_INT(ORDER_MARK_NONE, st[3].mark);
    ASSERT_EQ_INT(OQ_CX + 160, st[3].x);
    ASSERT_EQ_INT(OQ_CY, st[3].y);
    oq_end();
}

/* A barracks shows its rally point and the standing orders behind it,
 * a patrol route closing back at the rally. */
TEST(the_shift_overlay_shows_a_barracks_rally) {
    ASSERT_NOT_NULL(oq_world());
    int b = oq_barracks();
    OrderStop st[ORDER_OVERLAY_STOPS_MAX];
    ASSERT_EQ_INT(0, OrderOverlay_Plan(b, st, ORDER_OVERLAY_STOPS_MAX));
    const int q = TAK_CMD_ARG_QUEUE;
    oq_command(TAK_CMD_MOVE, b, OQ_CX + 200, OQ_CY, -1, -1, 0);
    oq_command(TAK_CMD_PATROL, b, OQ_CX + 200, OQ_CY + 200, -1, -1, q);
    oq_command(TAK_CMD_PATROL, b, OQ_CX + 400, OQ_CY + 200, -1, -1, q);
    ASSERT_EQ_INT(4, OrderOverlay_Plan(b, st, ORDER_OVERLAY_STOPS_MAX));
    ASSERT_EQ_INT(ORDER_MARK_RALLY, st[0].mark);
    ASSERT_EQ_INT(OQ_CX + 200, st[0].x);
    ASSERT_EQ_INT(ORDER_MARK_PATROL, st[1].mark);
    ASSERT_EQ_INT(ORDER_MARK_PATROL, st[2].mark);
    ASSERT_EQ_INT(ORDER_MARK_NONE, st[3].mark);
    ASSERT_EQ_INT(OQ_CX + 200, st[3].x);
    ASSERT_EQ_INT(OQ_CY, st[3].y);
    oq_end();
}

/* A target in the fog gives no position away: the attack in hand is
 * left out and a queued one shows where it was ordered. */
TEST(the_shift_overlay_hides_where_an_unseen_target_is) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 1200, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_ATTACK, s, OQ_CX + 1200, OQ_CY, foe, -1, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_ATTACK, s, OQ_CX + 1190, OQ_CY + 10, foe, -1,
                                TAK_CMD_ARG_QUEUE));
    OrderStop st[ORDER_OVERLAY_STOPS_MAX];
    ASSERT_EQ_INT(2, OrderOverlay_Plan(s, st, ORDER_OVERLAY_STOPS_MAX));
    ASSERT_EQ_INT(foe, st[1].target);
    ASSERT_EQ_INT(OQ_CX + 1200, st[1].x);
    w->cfg.line_of_sight = 1;
    ASSERT_EQ_INT(0, Fog_Init(w));
    ASSERT_EQ_INT(1, OrderOverlay_Plan(s, st, ORDER_OVERLAY_STOPS_MAX));
    ASSERT_EQ_INT(-1, st[0].target);
    ASSERT_EQ_INT(OQ_CX + 1190, st[0].x);
    ASSERT_EQ_INT(OQ_CY + 10, st[0].y);
    oq_end();
}

/* A target dying in the fog gives its spot away no more than a live
 * one does: the attack in hand on it is left out. */
TEST(the_shift_overlay_hides_a_dying_target_in_the_fog) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 1200, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_ATTACK, s, OQ_CX + 1200, OQ_CY, foe, -1, 0));
    OrderStop st[ORDER_OVERLAY_STOPS_MAX];
    ASSERT_EQ_INT(1, OrderOverlay_Plan(s, st, ORDER_OVERLAY_STOPS_MAX));
    ((Unit *)oq_unit(foe))->alive = UNIT_ALIVE_DYING;
    ASSERT_EQ_INT(1, OrderOverlay_Plan(s, st, ORDER_OVERLAY_STOPS_MAX));
    ASSERT_EQ_INT(foe, st[0].target);
    w->cfg.line_of_sight = 1;
    ASSERT_EQ_INT(0, Fog_Init(w));
    ASSERT_EQ_INT(0, OrderOverlay_Plan(s, st, ORDER_OVERLAY_STOPS_MAX));
    ((Unit *)oq_unit(foe))->alive = UNIT_ALIVE_ACTIVE;
    oq_end();
}

/* A one piece model and a Create that returns, for the preview cache. */
static float    g_oq_pos[9] = { 0, 0, 0, 8, 0, 0, 0, 0, 8 };
static float    g_oq_uv[6];
static uint32_t g_oq_col[3] = { 0xff808080u, 0xff808080u, 0xff808080u };
static uint16_t g_oq_idx[3] = { 0, 1, 2 };
static uint16_t g_oq_node[3];
static uint32_t g_oq_seq[1];
static UnitMesh g_oq_mesh;
static uint32_t g_oq_code[] = { 0x10065000u };   /* RETURN */
static uint32_t g_oq_offsets[1];
static char     g_oq_create[] = "Create";
static char     g_oq_base[] = "base";
static char    *g_oq_script_names[1] = { g_oq_create };
static char    *g_oq_piece_names[1] = { g_oq_base };
static CobScript g_oq_script;

static void oq_ghost_models(int on) {
    memset(&g_oq_mesh, 0, sizeof g_oq_mesh);
    g_oq_mesh.positions = g_oq_pos;
    g_oq_mesh.uvs = g_oq_uv;
    g_oq_mesh.colors = g_oq_col;
    g_oq_mesh.indices = g_oq_idx;
    g_oq_mesh.vert_node_idx = g_oq_node;
    g_oq_mesh.tri_seq = g_oq_seq;
    g_oq_mesh.vert_count = 3;
    g_oq_mesh.tri_count = 1;
    g_oq_mesh.node_count = 1;
    g_oq_mesh.nodes[0].parent = -1;
    strncpy(g_oq_mesh.nodes[0].name, "base", sizeof g_oq_mesh.nodes[0].name - 1);
    memset(&g_oq_script, 0, sizeof g_oq_script);
    g_oq_script.version = 6;
    g_oq_script.code = g_oq_code;
    g_oq_script.num_code_words = 1;
    g_oq_script.script_names = g_oq_script_names;
    g_oq_script.script_offsets = g_oq_offsets;
    g_oq_script.num_scripts = 1;
    g_oq_script.num_pieces = 1;
    g_oq_script.piece_names = g_oq_piece_names;
    for (int d = 0; d < OQ_DEF_COUNT; d++) {
        UnitDef *def = (UnitDef *)Units_GetDef(d);
        def->cob_script = on ? &g_oq_script : NULL;
        for (int c = 0; c < 12; c++) def->mesh_per_color[c] = on ? &g_oq_mesh : NULL;
    }
}

/* More queued ghosts in a frame than the preview cache holds, each its
 * own (def, colour): a frame settles no more than its budget and the
 * rest wait. The overlay's own worst case fits the cache, so once
 * every preview is made a frame settles none. */
TEST(queued_ghosts_settle_a_bounded_number_a_frame) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_ghost_models(1);
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, 320, 240, 32,
                                                       SDL_PIXELFORMAT_ARGB8888);
    ASSERT_NOT_NULL(surf);
    SDL_Renderer *r = SDL_CreateSoftwareRenderer(surf);
    ASSERT_NOT_NULL(r);
    TAK_Platform plat;
    memset(&plat, 0, sizeof plat);
    plat.renderer = r;
    w->cam_x = OQ_CX - 160;
    w->cam_y = OQ_CY - 120;
    const int pairs = OQ_DEF_COUNT * 12;
    ASSERT(pairs > UNITS_GHOSTS_QUEUED_MAX + 8);
    for (int frame = 0; frame < 60; frame++) {
        uint32_t before = Units_DebugGhostSettles();
        Units_GhostFrameBegin();
        for (int k = 0; k < pairs; k++)
            Units_RenderBuildGhostFacing(&plat, w, k % OQ_DEF_COUNT, k / OQ_DEF_COUNT,
                                         OQ_CX, OQ_CY, 110, UNITS_GHOST_QUEUED, 0);
        ASSERT(Units_DebugGhostSettles() - before <= UNITS_GHOST_SETTLES_PER_FRAME);
    }
    int settled_last = 1;
    for (int frame = 0; frame < UNITS_GHOSTS_QUEUED_MAX; frame++) {
        uint32_t before = Units_DebugGhostSettles();
        Units_GhostFrameBegin();
        for (int k = 0; k < UNITS_GHOSTS_QUEUED_MAX; k++)
            Units_RenderBuildGhostFacing(&plat, w, k % OQ_DEF_COUNT, k / OQ_DEF_COUNT,
                                         OQ_CX, OQ_CY, 110, UNITS_GHOST_QUEUED, 0);
        settled_last = (int)(Units_DebugGhostSettles() - before);
        ASSERT(settled_last <= UNITS_GHOST_SETTLES_PER_FRAME);
    }
    ASSERT_EQ_INT(0, settled_last);
    /* The placement cursor is never kept waiting. */
    uint32_t before = Units_DebugGhostSettles();
    Units_GhostFrameBegin();
    ASSERT(Units_DefCanTurn(OQ_GATE));
    for (int facing = 1; facing <= 3; facing++)
        Units_RenderBuildGhostFacing(&plat, w, OQ_GATE, 0, OQ_CX, OQ_CY + 64,
                                     110, 1, facing);
    ASSERT(UNITS_GHOST_SETTLES_PER_FRAME < 3);
    ASSERT_EQ_INT(3, (int)(Units_DebugGhostSettles() - before));
    SDL_DestroyRenderer(r);
    SDL_FreeSurface(surf);
    oq_ghost_models(0);
    oq_end();
}

static int oq_lit_pixels(SDL_Surface *surf) {
    int lit = 0;
    for (int y = 0; y < surf->h; y++) {
        const uint32_t *row = (const uint32_t *)((const uint8_t *)surf->pixels +
                                                 (size_t)y * (size_t)surf->pitch);
        for (int x = 0; x < surf->w; x++) lit += (row[x] & 0x00ffffffu) != 0;
    }
    return lit;
}

/* Nothing is drawn without Shift, and with it a selected unit's route
 * is. Another player's unit shows nothing even with Shift. */
TEST(the_shift_overlay_draws_only_while_shift_is_held) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX - 100, OQ_CY);
    oq_command(TAK_CMD_MOVE, s, OQ_CX + 100, OQ_CY, -1, -1, 0);
    oq_command(TAK_CMD_MOVE, s, OQ_CX + 100, OQ_CY + 100, -1, -1, TAK_CMD_ARG_QUEUE);
    Units_OrderMove(foe, OQ_CX - 200, OQ_CY);
    w->cam_x = OQ_CX - 320;
    w->cam_y = OQ_CY - 240;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, 640, 480, 32,
                                                       SDL_PIXELFORMAT_ARGB8888);
    ASSERT_NOT_NULL(surf);
    SDL_Renderer *r = SDL_CreateSoftwareRenderer(surf);
    ASSERT_NOT_NULL(r);
    TAK_Platform plat;
    memset(&plat, 0, sizeof plat);
    plat.renderer = r;
    Units_SelectSingle(s);

    OrderOverlay_SetShift(0);
    ASSERT_EQ_INT(0, OrderOverlay_Draw(w, &plat));
    SDL_RenderFlush(r);
    ASSERT_EQ_INT(0, oq_lit_pixels(surf));

    OrderOverlay_SetShift(1);
    ASSERT_EQ_INT(2, OrderOverlay_Draw(w, &plat));
    SDL_RenderFlush(r);
    ASSERT(oq_lit_pixels(surf) > 100);

    SDL_FillRect(surf, NULL, 0);
    Units_SelectSingle(foe);
    ASSERT_EQ_INT(0, OrderOverlay_Draw(w, &plat));
    SDL_RenderFlush(r);
    ASSERT_EQ_INT(0, oq_lit_pixels(surf));

    /* A builder in focus, the one selected or the one under the pointer,
     * shows every builder of yours' buildings (legacy:238278-238350). */
    const int hall = OQ_HALL;
    Units_DebugSetBuildables(OQ_BUILDER, &hall, 1);
    int b[3];
    for (int k = 0; k < 3; k++) {
        b[k] = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 120 + 120 * k, OQ_CY + 60);
        ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, b[k], OQ_CX - 120 + 120 * k,
                                    OQ_CY + 150, -1, OQ_HALL, 0));
    }
    int theirs = Units_Spawn(OQ_BUILDER, 2, 1, OQ_CX, OQ_CY - 60);
    ASSERT_EQ_INT(1, Units_OrderBuild(theirs, OQ_HALL, OQ_CX, OQ_CY - 150, 0, 0));
    Units_SelectSingle(b[0]);
    OrderOverlay_Draw(w, &plat);
    ASSERT_EQ_INT(3, OrderOverlay_DebugGhosts());
    Units_SelectSingle(s);
    OrderOverlay_Draw(w, &plat);
    ASSERT_EQ_INT(0, OrderOverlay_DebugGhosts());
    OrderOverlay_SetHover(b[2]);
    OrderOverlay_Draw(w, &plat);
    ASSERT_EQ_INT(3, OrderOverlay_DebugGhosts());
    OrderOverlay_SetHover(-1);
    Units_SelectSingle(b[0]);
    Units_SelectAdd(b[1]);
    OrderOverlay_Draw(w, &plat);
    ASSERT_EQ_INT(2, OrderOverlay_DebugGhosts());

    OrderOverlay_SetShift(0);
    SDL_DestroyRenderer(r);
    SDL_FreeSurface(surf);
    oq_end();
}

/* A flyer in the air, as its takeoff leaves it (test-only mutation). */
static void oq_lift(int h, int flying) {
    Unit *u = (Unit *)oq_unit(h);
    u->flight_alt = 120.0f;
    u->flying = (uint8_t)flying;
}

/* Where a point draws: lifted up the map by its height (legacy:197689). */
static int32_t oq_drawn_y(GameWorld *w, int32_t x, int32_t y, float up) {
    float h = (float)Terrain_SampleHeight(w, x, y) + up;
    return y - (int32_t)(h * Units_GetTanTilt());
}

/* A flyer is drawn up at its height, and both views pick it there and
 * not on the ground under it. The original lifts the pick box by the
 * unit's own height (legacy:237815-237922). */
TEST(a_flyer_is_picked_where_it_is_drawn_in_both_views) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int f = Units_Spawn(OQ_FLYER, 2, 1, OQ_CX, OQ_CY);
    ASSERT(f >= 0);
    oq_lift(f, 1);
    ASSERT_EQ_INT(f, Units_PickAt(OQ_CX, oq_drawn_y(w, OQ_CX, OQ_CY, 120.0f), 0));
    ASSERT(Units_PickAt(OQ_CX, oq_drawn_y(w, OQ_CX, OQ_CY, 0.0f), 0) != f);

    /* The 3D view: a ray from an eye up and to the south, at the body
     * and at the ground under it. */
    float g = (float)Terrain_SampleHeight(w, OQ_CX, OQ_CY);
    const float eye[3] = { (float)OQ_CX, g + 900.0f, (float)OQ_CY + 500.0f };
    const float body[3] = { (float)OQ_CX, g + 136.0f, (float)OQ_CY };
    const float under[3] = { (float)OQ_CX, g, (float)OQ_CY };
    float d[3];
    for (int k = 0; k < 3; k++) d[k] = body[k] - eye[k];
    ASSERT_EQ_INT(f, Units_PickRay(eye, d));
    for (int k = 0; k < 3; k++) d[k] = under[k] - eye[k];
    ASSERT(Units_PickRay(eye, d) != f);
    oq_end();
}

/* Over an enemy flyer the cursor, and what a click sends, are each
 * selected unit's own answer (legacy:238791-238838,
 * legacy:186135-186330, legacy:186914-186960). A bow takes a flyer in
 * the air and a noairweapon cannon cannot, so the cannon alone shows
 * the too far cursor and is given nothing, and a builder with no
 * weapon walks to the ground the pointer is over. */
TEST(only_a_weapon_that_can_take_a_flyer_attacks_it) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int f = Units_Spawn(OQ_FLYER, 2, 1, OQ_CX, OQ_CY);
    int bow = Units_Spawn(OQ_BOW, 1, 0, OQ_CX - 200, OQ_CY + 100);
    int can = Units_Spawn(OQ_CANNON, 1, 0, OQ_CX - 160, OQ_CY + 100);
    int bld = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 120, OQ_CY + 100);
    ASSERT(f >= 0 && bow >= 0 && can >= 0 && bld >= 0);
    const int32_t y = oq_drawn_y(w, OQ_CX, OQ_CY, 120.0f);

    oq_lift(f, 1);
    Units_SelectSingle(can);
    ASSERT_EQ_INT(HUD_CUR_TOOFAR, InGame_HoverCursorAt(OQ_CX, y));
    ASSERT_EQ_INT(1, Units_OrderMove(can, OQ_CX - 400, OQ_CY + 400));
    InGame_WorldClickOn(OQ_CX, y, Units_PickAt(OQ_CX, y, 0), 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(can)->cmd_kind);
    ASSERT_EQ_INT(OQ_CX - 400, oq_unit(can)->cmd_x);

    oq_lift(f, 1);
    Units_SelectSingle(bow);
    Units_SelectAdd(can);
    Units_SelectAdd(bld);
    ASSERT_EQ_INT(HUD_CMD_ATTACK, InGame_HoverCursorAt(OQ_CX, y));
    InGame_WorldClickOn(OQ_CX, y, Units_PickAt(OQ_CX, y, 0), 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, oq_unit(bow)->cmd_kind);
    ASSERT_EQ_INT(f, oq_unit(bow)->target);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(can)->cmd_kind);
    ASSERT_EQ_INT(OQ_CX - 400, oq_unit(can)->cmd_x);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(bld)->cmd_kind);
    ASSERT(abs(oq_unit(bld)->cmd_x - OQ_CX) <= 16);

    /* An armed attack order sends the bow and not the cannon either. */
    oq_lift(f, 1);
    ASSERT_EQ_INT(1, Units_OrderMove(bow, OQ_CX - 300, OQ_CY + 300));
    Units_SelectSingle(can);
    HUD_SetCommandMode(HUD_CMD_ATTACK);
    ASSERT_EQ_INT(HUD_CUR_TOOFAR,
                  InGame_CommandCursorAt(HUD_CMD_ATTACK, OQ_CX, y));
    Units_SelectAdd(bow);
    ASSERT_EQ_INT(HUD_CMD_ATTACK,
                  InGame_CommandCursorAt(HUD_CMD_ATTACK, OQ_CX, y));
    InGame_WorldClickOn(OQ_CX, y, Units_PickAt(OQ_CX, y, 0), 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, oq_unit(bow)->cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(can)->cmd_kind);

    /* On the ground it is a ground target the cannon takes. */
    oq_lift(f, 0);
    Units_SelectSingle(can);
    ASSERT_EQ_INT(HUD_CMD_ATTACK, InGame_HoverCursorAt(OQ_CX, y));

    /* With nothing selected a click on it picks it for a look, and a
     * flyer of your own is selected where it is drawn. */
    oq_lift(f, 1);
    Units_SelectSingle(-1);
    InGame_WorldClickOn(OQ_CX, y, Units_PickAt(OQ_CX, y, 0), 0);
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    ASSERT_EQ_INT(1, n);
    ASSERT_EQ_INT(f, sel[0]);
    int mine = Units_Spawn(OQ_FLYER, 1, 0, OQ_CX + 300, OQ_CY);
    ASSERT(mine >= 0);
    oq_lift(mine, 1);
    const int32_t my = oq_drawn_y(w, OQ_CX + 300, OQ_CY, 120.0f);
    InGame_WorldClickOn(OQ_CX + 300, my, Units_PickAt(OQ_CX + 300, my, 0), 0);
    sel = Units_GetSelection(&n);
    ASSERT_EQ_INT(1, n);
    ASSERT_EQ_INT(mine, sel[0]);

    /* A flyer at rest is a surface target, as the original tests the
     * target's movement mode and not its type (#35). The cannon's shots
     * land on one set down and holding its fire. */
    int rest = Units_Spawn(OQ_FLYER, 2, 1, OQ_CX - 160, OQ_CY + 400);
    ASSERT(rest >= 0);
    Units_DebugSetAggro(rest, UNIT_AGGRO_PASSIVE);
    Units_DebugSetAggro(bow, UNIT_AGGRO_PASSIVE);   /* only the cannon shoots */
    ASSERT_EQ_INT(0, (int)oq_unit(rest)->flying);
    ASSERT_EQ_INT(1, Units_OrderAttack(can, rest));
    int hp0 = oq_unit(rest)->health, hurt = 0;
    for (int t = 0; t < 600 && !hurt; t++) {
        oq_ticks(1);
        ASSERT_EQ_INT(0, (int)oq_unit(rest)->flying);
        hurt = oq_unit(rest)->health < hp0 || oq_unit(rest)->alive != UNIT_ALIVE_ACTIVE;
    }
    printf("(resting flyer hit %d, cannon cmd %d) ", hurt, (int)oq_unit(can)->cmd_kind);
    ASSERT(hurt);
    oq_end();
}

/* ── the select keys ───────────────────────────────────────────── */

/* One press of a key with Ctrl or Shift held, then every key up. */
static void oq_chord(int mods, int key) {
    InGame_DebugKeyChord(mods, key);
    InGame_DebugKeyFrame(0, NULL);
}

static int oq_selected(int handle) {
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    for (int i = 0; i < n; i++)
        if (sel[i] == handle) return 1;
    return 0;
}

static int oq_selection_count(void) {
    int n = 0;
    Units_GetSelection(&n);
    return n;
}

/* Ctrl+Z adds every finished unit of yours of a type the selection
 * holds, anywhere on the map, and drops none (Keys.TDF CTRL_Z and
 * CTRLSHIFT_Z, legacy:237389-237448). */
TEST(ctrl_z_selects_every_unit_of_a_type_the_selection_holds) {
    ASSERT_NOT_NULL(oq_world());
    int a = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int far = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 900, OQ_CY + 700);
    int bow = Units_Spawn(OQ_BOW, 1, 0, OQ_CX + 40, OQ_CY);
    int builder = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 40, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 80, OQ_CY);
    int hall = Units_Spawn(OQ_HALL, 1, 0, OQ_CX, OQ_CY + 200);
    int frame = Units_BeginBuildingForUnit(builder, OQ_HALL, OQ_CX + 200, OQ_CY + 200);
    ASSERT(a >= 0 && far >= 0 && bow >= 0 && foe >= 0 && hall >= 0 && frame >= 0);
    Units_SelectSingle(a);
    Units_SelectAdd(hall);
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_Z);
    ASSERT(oq_selected(a) && oq_selected(far) && oq_selected(hall));
    ASSERT(!oq_selected(bow) && !oq_selected(builder) && !oq_selected(foe));
    ASSERT(!oq_selected(frame));
    ASSERT_EQ_INT(3, oq_selection_count());
    /* Shift leaves it the same command, and the plain Z is no key. */
    Units_SelectSingle(bow);
    oq_chord(IG_CLICK_CTRL | IG_CLICK_SHIFT, SDL_SCANCODE_Z);
    ASSERT_EQ_INT(1, oq_selection_count());
    Units_SelectSingle(a);
    oq_chord(0, SDL_SCANCODE_Z);
    ASSERT_EQ_INT(1, oq_selection_count());
    /* An enemy held up to look at names no type of yours. */
    Units_SelectForInspect(foe);
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_Z);
    ASSERT_EQ_INT(1, oq_selection_count());
    ASSERT(oq_selected(foe));
    oq_end();
}

/* Ctrl with a letter picks a category from the FBI's category line in
 * place of the selection, Shift adds it, and Ctrl+A takes every unit
 * of yours (Keys.TDF CTRL_B, CTRLSHIFT_E, CTRL_A). */
TEST(ctrl_letters_select_by_category_and_ctrl_a_takes_all) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int builder = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 40, OQ_CY);
    int helper = Units_Spawn(OQ_HELPER, 1, 0, OQ_CX - 80, OQ_CY);
    int sword = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int bow = Units_Spawn(OQ_BOW, 1, 0, OQ_CX + 40, OQ_CY);
    int barracks = Units_Spawn(OQ_BARRACKS, 1, 0, OQ_CX, OQ_CY + 300);
    int foe = Units_Spawn(OQ_BUILDER, 2, 1, OQ_CX + 80, OQ_CY);
    ASSERT(builder >= 0 && helper >= 0 && sword >= 0 && bow >= 0 && barracks >= 0 && foe >= 0);
    int32_t cam_x = w->cam_x, cam_y = w->cam_y;
    Units_SelectSingle(bow);
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_B);
    ASSERT_EQ_INT(2, oq_selection_count());
    ASSERT(oq_selected(builder) && oq_selected(helper));
    oq_chord(IG_CLICK_CTRL | IG_CLICK_SHIFT, SDL_SCANCODE_E);
    ASSERT_EQ_INT(3, oq_selection_count());
    ASSERT(oq_selected(sword));
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_F);
    ASSERT_EQ_INT(1, oq_selection_count());
    ASSERT(oq_selected(barracks));
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_A);
    ASSERT_EQ_INT(5, oq_selection_count());
    ASSERT(!oq_selected(foe));
    /* Ctrl holds W, A, S and D off the camera. */
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_W);
    ASSERT_EQ_INT(cam_x, w->cam_x);
    ASSERT_EQ_INT(cam_y, w->cam_y);
    ASSERT_EQ_INT(2, oq_selection_count());
    oq_end();
}

/* M held on a box drag takes everything in it but your monarch, with
 * Shift too. Ctrl+M still takes the monarch and a plain M arms Move. */
TEST(m_on_a_box_drag_leaves_the_monarch_out) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int32_t cam_x = w->cam_x, cam_y = w->cam_y;
    int king = Units_Spawn(OQ_KING, 1, 0, OQ_CX, OQ_CY);
    int sword = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 40, OQ_CY);
    int bow = Units_Spawn(OQ_BOW, 1, 0, OQ_CX - 40, OQ_CY);
    int away = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 600, OQ_CY);
    ASSERT(king >= 0 && sword >= 0 && bow >= 0 && away >= 0);
    int32_t y0 = oq_drawn_y(w, OQ_CX, OQ_CY - 60, 0.0f);
    int32_t y1 = oq_drawn_y(w, OQ_CX, OQ_CY + 60, 0.0f);
    InGame_WorldDrag(OQ_CX - 100, y0, OQ_CX + 100, y1, IG_DRAG_NO_MONARCH);
    ASSERT_EQ_INT(2, oq_selection_count());
    ASSERT(oq_selected(sword) && oq_selected(bow) && !oq_selected(king));
    /* Shift adds the box and keeps what was held before. */
    Units_SelectSingle(away);
    InGame_WorldDrag(OQ_CX - 100, y0, OQ_CX + 100, y1,
                     IG_CLICK_SHIFT | IG_DRAG_NO_MONARCH);
    ASSERT_EQ_INT(3, oq_selection_count());
    ASSERT(oq_selected(away) && !oq_selected(king));
    InGame_WorldDrag(OQ_CX - 100, y0, OQ_CX + 100, y1, 0);
    ASSERT_EQ_INT(3, oq_selection_count());
    ASSERT(oq_selected(king));
    /* M with Shift is the box key, with Ctrl or Alt it is not. */
    uint8_t keys[SDL_NUM_SCANCODES];
    memset(keys, 0, sizeof keys);
    keys[SDL_SCANCODE_M] = 1;
    ASSERT_EQ_INT(1, InGame_BoxSkipsMonarchKey(keys));
    keys[SDL_SCANCODE_LSHIFT] = 1;
    ASSERT_EQ_INT(1, InGame_BoxSkipsMonarchKey(keys));
    keys[SDL_SCANCODE_LCTRL] = 1;
    ASSERT_EQ_INT(0, InGame_BoxSkipsMonarchKey(keys));
    keys[SDL_SCANCODE_LCTRL] = 0;
    keys[SDL_SCANCODE_RALT] = 1;
    ASSERT_EQ_INT(0, InGame_BoxSkipsMonarchKey(keys));
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_M);
    ASSERT_EQ_INT(1, oq_selection_count());
    ASSERT(oq_selected(king));
    oq_chord(0, SDL_SCANCODE_M);
    ASSERT_EQ_INT(1, oq_selection_count());
    ASSERT_EQ_INT(HUD_CMD_MOVE, HUD_GetCommandMode());
    ASSERT_EQ_INT(cam_x, w->cam_x);
    ASSERT_EQ_INT(cam_y, w->cam_y);
    oq_end();
}

/* Ctrl+Shift with a digit adds the group to the selection, where Ctrl
 * alone files a new one (Keys.TDF CTRLSHIFT_1, RetrieveSquadAdd). */
TEST(ctrl_shift_digit_adds_a_group_to_the_selection) {
    ASSERT_NOT_NULL(oq_world());
    int a = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int b = Units_Spawn(OQ_BOW, 1, 0, OQ_CX + 40, OQ_CY);
    ASSERT(a >= 0 && b >= 0);
    Units_SelectSingle(a);
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_1);
    Units_SelectSingle(b);
    oq_chord(IG_CLICK_CTRL | IG_CLICK_SHIFT, SDL_SCANCODE_1);
    ASSERT_EQ_INT(2, oq_selection_count());
    ASSERT(oq_selected(a) && oq_selected(b));
    oq_chord(0, SDL_SCANCODE_1);
    ASSERT_EQ_INT(1, oq_selection_count());
    ASSERT(oq_selected(a));
    oq_end();
}

/* Ctrl+U takes your units in the view in place of the selection
 * (Keys.TDF CTRL_U, legacy:237503-237545). */
TEST(ctrl_u_selects_your_units_in_the_view) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    w->cam_x = OQ_CX - w->viewport_w / 2;
    w->cam_y = OQ_CY - w->viewport_h / 2;
    int seen = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int away = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 900, OQ_CY + 700);
    int foe = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 40, OQ_CY);
    ASSERT(seen >= 0 && away >= 0 && foe >= 0);
    Units_SelectSingle(away);
    oq_chord(IG_CLICK_CTRL, SDL_SCANCODE_U);
    ASSERT_EQ_INT(1, oq_selection_count());
    ASSERT(oq_selected(seen));
    oq_end();
}

/* ── a walking builder's summons without end ──────────────────────── */

/* Frames of def under construction at (x, y). */
static int oq_frames_of_at(int def, int32_t x, int32_t y) {
    int count = 0, n = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++)
        n += units[i].alive == UNIT_ALIVE_ACTIVE && units[i].def_idx == def &&
             units[i].under_construction && units[i].world_x == x &&
             units[i].world_y == y;
    return n;
}

/* Ticks until the frame is done, at most limit. */
static void oq_until_done(int frame, int limit) {
    for (int t = 0; t < limit && oq_unit(frame)->under_construction; t++)
        oq_ticks(1);
}

/* Ctrl on a walking builder's button for a unit, then a click: the unit
 * is summoned there without end, each one stepping off the spot, and the
 * button reads +++ (legacy:150077-150084, 39237, 12272-12315). */
TEST(ctrl_on_a_builders_unit_button_summons_without_end) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    Units_SelectSingle(bd);
    HUD_BeginBuildPlacementRepeat(OQ_SOLDIER, 1);
    ASSERT_EQ_INT(1, HUD_BuildPlacementRepeats());
    InGame_WorldClickOn(OQ_CX + 8, OQ_CY + 8, -1, 0);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    oq_ticks(1);
    int first = oq_frame_up(bd);
    ASSERT(first >= 0);
    int32_t sx = oq_unit(first)->world_x, sy = oq_unit(first)->world_y;
    char label[8];
    ASSERT_EQ_INT(1, HUD_QueueBadgeText(bd, OQ_SOLDIER, label, sizeof label));
    ASSERT_EQ_STR("+++", label);
    oq_until_done(first, 300);
    ASSERT_EQ_INT(0, (int)oq_unit(first)->under_construction);
    /* At least 32 px off: one cell of footprint and one roll. */
    ASSERT_EQ_INT(UNIT_CMD_MOVE, (int)oq_unit(first)->cmd_kind);
    int32_t dx = oq_unit(first)->cmd_x - sx, dy = oq_unit(first)->cmd_y - sy;
    ASSERT(dx * dx + dy * dy >= 32 * 32);
    ASSERT(dx * dx + dy * dy <= 3 * 128 * 3 * 128);
    for (int t = 0; t < 900 && oq_frames_of_at(OQ_SOLDIER, sx, sy) == 0; t++)
        oq_ticks(1);
    ASSERT_EQ_INT(1, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    oq_ticks(900);
    fprintf(stderr, "  soldiers=%d builder cmd=%d\n", oq_count(OQ_SOLDIER),
            (int)oq_unit(bd)->cmd_kind);
    ASSERT(oq_count(OQ_SOLDIER) >= 4);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(OQ_SOLDIER, Units_FactoryRepeatOf(bd));
    ASSERT_EQ_INT(1, HUD_QueueBadgeText(bd, OQ_SOLDIER, label, sizeof label));
    ASSERT_EQ_STR("+++", label);
    oq_end();
}

/* Ctrl still held at the placing click is no Ctrl-click: the summons
 * replaces what the builder holds, queue and all (legacy:39177-39180). */
TEST(ctrl_through_both_clicks_summons_without_end) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, bd, OQ_CX - 300, OQ_CY, -1, -1, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, bd, OQ_CX - 300, OQ_CY + 200, -1, -1,
                                TAK_CMD_ARG_QUEUE));
    Units_SelectSingle(bd);
    HUD_BeginBuildPlacementRepeat(OQ_SOLDIER, 1);
    InGame_WorldClickOn(OQ_CX + 8, OQ_CY + 8, -1, IG_CLICK_CTRL);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(1, (int)oq_unit(bd)->build_endless);
    ASSERT_EQ_INT(0, (int)oq_unit(bd)->leg_count);
    oq_ticks(900);
    fprintf(stderr, "  soldiers=%d builder cmd=%d\n", oq_count(OQ_SOLDIER),
            (int)oq_unit(bd)->cmd_kind);
    ASSERT(oq_count(OQ_SOLDIER) >= 3);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    oq_end();
}

/* With Shift the summons queues and the placement still ends after the
 * one click (legacy:242531-242540). Nothing Shift places goes behind it,
 * a building (legacy:39208-39219) or a move (legacy:238562-238574). */
TEST(a_shift_click_queues_a_summons_and_nothing_goes_behind_it) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 104, -1,
                                OQ_HALL, 0));
    Units_SelectSingle(bd);
    HUD_BeginBuildPlacementRepeat(OQ_SOLDIER, 1);
    InGame_WorldClickOn(OQ_CX + 8, OQ_CY + 8, -1, IG_CLICK_SHIFT);
    ASSERT_EQ_INT(HUD_CMD_NONE, HUD_GetCommandMode());
    oq_ticks(1);
    ASSERT_EQ_INT(1, oq_legs_of(bd, UNIT_LEG_BUILD, OQ_SOLDIER));
    ASSERT_EQ_INT(1, (int)oq_unit(bd)->legs[0].endless);
    ASSERT_EQ_INT(OQ_SOLDIER, Units_FactoryRepeatOf(bd));
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 200, OQ_CY + 8, -1,
                                OQ_HALL, TAK_CMD_ARG_QUEUE));
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_MOVE, bd, OQ_CX, OQ_CY + 300, -1, -1,
                                TAK_CMD_ARG_QUEUE));
    ASSERT_EQ_INT(1, (int)oq_unit(bd)->leg_count);
    oq_ticks(1500);
    ASSERT_EQ_INT(1, oq_count(OQ_HALL));
    ASSERT(oq_count(OQ_SOLDIER) >= 2);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(1, (int)oq_unit(bd)->build_endless);
    oq_end();
}

/* A right click on the button ends the summons and leaves the frame in
 * hand standing (legacy:150087-150093, 181838-181866). */
TEST(a_right_click_ends_a_summons_without_end) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1,
                                OQ_SOLDIER, TAK_CMD_ARG_ENDLESS));
    oq_until_done(oq_frame_up(bd), 300);
    for (int t = 0; t < 600 && oq_unit(bd)->build_target < 0; t++) oq_ticks(1);
    int frame = oq_unit(bd)->build_target;
    ASSERT(frame >= 0);
    Units_SelectSingle(bd);
    SDL_SetModState(KMOD_NONE);
    ASSERT_EQ_INT(1, HUD_BuildButtonRightClick(OQ_SOLDIER));
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(-1, Units_FactoryRepeatOf(bd));
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(frame)->alive);
    int made = oq_count(OQ_SOLDIER);
    oq_ticks(600);
    ASSERT_EQ_INT(made, oq_count(OQ_SOLDIER));
    char label[8];
    ASSERT_EQ_INT(0, HUD_QueueBadgeText(bd, OQ_SOLDIER, label, sizeof label));
    oq_end();
}

/* A unit on the spot is waited for and the next goes up once it leaves,
 * while a building there ends the order (legacy:12088-12124). */
TEST(a_summons_waits_for_a_unit_on_its_spot_and_ends_on_a_building) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1,
                                OQ_SOLDIER, TAK_CMD_ARG_ENDLESS));
    int first = oq_frame_up(bd);
    int32_t sx = oq_unit(first)->world_x, sy = oq_unit(first)->world_y;
    oq_until_done(first, 300);
    int blocker = Units_Spawn(OQ_ARCHER, 1, 0, sx, sy);
    ASSERT(blocker >= 0);
    oq_ticks(200);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    ASSERT(oq_unit(bd)->build_tries > 0);
    ASSERT_EQ_INT(1, Units_OrderMove(blocker, sx + 200, sy));
    for (int t = 0; t < 200 && oq_frames_of_at(OQ_SOLDIER, sx, sy) == 0; t++)
        oq_ticks(1);
    ASSERT_EQ_INT(1, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    oq_until_done(oq_unit(bd)->build_target, 300);
    ASSERT(Units_Spawn(OQ_HALL, 1, 0, sx, sy) >= 0);
    oq_ticks(10);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(-1, Units_FactoryRepeatOf(bd));
    oq_end();
}

/* A unit that stays on the spot ends the summons once 30 looks, ten
 * frames apart, have gone by (legacy:12097-12124). */
TEST(a_summons_gives_up_on_a_spot_a_unit_keeps) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1,
                                OQ_SOLDIER, TAK_CMD_ARG_ENDLESS));
    int first = oq_frame_up(bd);
    int32_t sx = oq_unit(first)->world_x, sy = oq_unit(first)->world_y;
    oq_until_done(first, 300);
    ASSERT(Units_Spawn(OQ_ARCHER, 1, 0, sx, sy) >= 0);
    oq_ticks(30 * 20);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    oq_ticks(2 * 20 + 4);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    oq_end();
}

/* A Harpy: a flyer with the flight pair, so it takes off and lands.
 * Returns its def index or -1. */
static int oq_add_harpy(void) {
    UnitDef defs[OQ_DEF_COUNT + 1];
    for (int i = 0; i < OQ_DEF_COUNT; i++) defs[i] = *Units_GetDef(i);
    UnitDef *d = &defs[OQ_DEF_COUNT];
    oq_fill(d, "TESTHARPY", 3.5f, 2, 2);
    d->movement_class[0] = '\0';
    d->acceleration = 0.25f;
    d->brake_rate = 0.25f;
    d->turn_rate = 300.0f;
    d->can_fly = 1;
    d->cruise_alt = 200;
    if (Units_DebugSetDefs(defs, OQ_DEF_COUNT + 1) != OQ_DEF_COUNT + 1) return -1;
    static const uint32_t ret[] = { 0x10065000u };
    static const char *const names[] = { "BeginFlight", "BeginLanding" };
    static const uint32_t offsets[] = { 0, 0 };
    if (Units_DebugSetDefScript(OQ_DEF_COUNT, ret, 1, names, offsets, 2) != 0)
        return -1;
    return OQ_DEF_COUNT;
}

/* Harpies summoned without end. One done flies off the spot to its
 * short step's point. In the air it holds no ground cell, so the next
 * frame goes up under it at once and the order goes on
 * (legacy:12088-12124, 12272-12315, 25066-25110, 219134-219147). */
TEST(a_summons_of_flyers_goes_on_without_end) {
    ASSERT_NOT_NULL(oq_world());
    int harpy = oq_add_harpy();
    ASSERT(harpy >= 0);
    ASSERT_EQ_INT(1, Units_DefCanRepeat(harpy));
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    ASSERT(bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 8, -1,
                                harpy, TAK_CMD_ARG_ENDLESS));
    int made = 0, gap = 0, worst_gap = 0, framed = 1;
    for (int t = 0; t < 9000; t++) {
        oq_ticks(1);
        int n = oq_count(harpy);
        if (n > made) { made = n; framed = 0; gap = 0; }
        if (!framed) {
            if (oq_unit(bd)->build_target >= 0) framed = 1;
            else if (++gap > worst_gap) worst_gap = gap;
        }
    }
    printf("(%d made, longest wait for the next frame %d ticks) ", made,
           worst_gap);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT(made >= 12);
    ASSERT(worst_gap <= 8);
    oq_end();
}

/* Ctrl means nothing on a building's button, and a command that asks
 * for a building without end gets one (legacy:150077-150084). */
TEST(ctrl_on_a_buildings_button_places_it_once) {
    ASSERT_NOT_NULL(oq_world());
    ASSERT_EQ_INT(0, Units_DefCanRepeat(OQ_HALL));
    ASSERT_EQ_INT(1, Units_DefCanRepeat(OQ_SOLDIER));
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 64, OQ_CY);
    Units_SelectSingle(bd);
    HUD_BeginBuildPlacementRepeat(OQ_HALL, 1);
    ASSERT_EQ_INT(0, HUD_BuildPlacementRepeats());
    InGame_WorldClickOn(OQ_CX + 8, OQ_CY + 8, -1, IG_CLICK_SHIFT);
    ASSERT_EQ_INT(HUD_CMD_PLACE_BUILD, HUD_GetCommandMode());
    HUD_ClearCommandMode();
    oq_ticks(1);
    ASSERT_EQ_INT(0, (int)oq_unit(bd)->build_endless);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, OQ_CX + 8, OQ_CY + 104, -1,
                                OQ_HALL, TAK_CMD_ARG_ENDLESS));
    ASSERT_EQ_INT(0, (int)oq_unit(bd)->build_endless);
    ASSERT_EQ_INT(-1, Units_FactoryRepeatOf(bd));
    oq_end();
}

/* ── summoned units, as Zhon makes its army ───────────────────────── */

/* A def that walks has an open yard (legacy:163272-163292), and the
 * placing test looks for units only under a yard's blocking cells
 * (legacy:218790-218811). A summon goes where a soldier stands and a
 * hall does not. */
TEST(a_summon_is_placed_where_a_soldier_stands) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    ASSERT(Units_Spawn(OQ_SOLDIER, 1, 0, sx, sy) >= 0);
    ASSERT_EQ_INT(0, Units_IsBuildSiteClearFacing(OQ_HALL, sx, sy, 0));
    ASSERT_EQ_INT(1, Units_IsBuildSiteClearFacing(OQ_SOLDIER, sx, sy, 0));
    oq_end();
}

/* The order is taken on the soldier's spot and waits for it to clear
 * (legacy:12088-12115): the frame goes up once the soldier walks off. */
TEST(a_summon_waits_for_the_soldier_on_its_spot) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, sx, sy);
    int b = Units_Spawn(OQ_BUILDER, 1, 0, sx - 120, sy);
    ASSERT(s >= 0 && b >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, b, sx, sy, -1, OQ_SOLDIER, 0));
    oq_ticks(60);
    ASSERT_EQ_INT(0, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    ASSERT_EQ_INT(1, Units_OrderMove(s, sx + 200, sy));
    int framed = 0;
    for (int t = 0; t < 300 && !framed; t++) {
        oq_ticks(1);
        framed = oq_frames_of_at(OQ_SOLDIER, sx, sy);
    }
    ASSERT_EQ_INT(1, framed);
    oq_end();
}

/* A Shift summons on the frame in hand is taken, waits for the unit
 * that frame becomes, and goes up once it walks off
 * (legacy:12088-12124). */
TEST(a_shift_summons_on_the_frame_in_hand_waits_for_it) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int32_t py = oq_drawn_y(w, sx, sy, 0.0f);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 64, sy);
    ASSERT(bd >= 0);
    SDL_SetModState(KMOD_NONE);
    Units_SelectSingle(bd);
    HUD_BeginBuildPlacement(OQ_SOLDIER);
    InGame_WorldClickOn(sx, py, -1, 0);
    oq_ticks(1);
    int first = oq_frame_up(bd);
    ASSERT(first >= 0);
    ASSERT_EQ_INT(1, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    HUD_BeginBuildPlacement(OQ_SOLDIER);
    InGame_WorldClickOn(sx, py, -1, IG_CLICK_SHIFT);
    HUD_ClearCommandMode();
    oq_ticks(1);
    ASSERT_EQ_INT(1, oq_legs_of(bd, UNIT_LEG_BUILD, OQ_SOLDIER));
    oq_until_done(first, 300);
    oq_ticks(2);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_legs_of(bd, UNIT_LEG_BUILD, OQ_SOLDIER));
    oq_ticks(100);
    ASSERT_EQ_INT(0, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(1, Units_OrderMove(first, sx + 200, sy));
    int framed = 0;
    for (int t = 0; t < 200 && !framed; t++) {
        oq_ticks(1);
        framed = oq_frames_of_at(OQ_SOLDIER, sx, sy);
    }
    ASSERT_EQ_INT(1, framed);
    oq_end();
}

/* A plain summons is not moved off when done (legacy:12555-12559), so a
 * second one on its spot gives up once 30 looks, ten frames apart, have
 * gone by (legacy:12097-12116). */
TEST(a_summons_on_a_spot_its_last_one_keeps_gives_up) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 64, sy);
    ASSERT(bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER,
                                TAK_CMD_ARG_QUEUE));
    int first = oq_frame_up(bd);
    ASSERT(first >= 0);
    oq_until_done(first, 300);
    oq_ticks(2);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    oq_ticks(30 * 20);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    oq_ticks(3 * 20);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    ASSERT_EQ_INT(1, oq_count(OQ_SOLDIER));
    oq_end();
}

/* A building's cells refuse a summons at the cursor, and the order ends
 * at once rather than wait (legacy:12088-12098, 218797). */
TEST(a_summons_on_a_building_is_refused_at_once) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    ASSERT(Units_Spawn(OQ_HALL, 1, 0, sx, sy) >= 0);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 120, sy);
    ASSERT(bd >= 0);
    ASSERT_EQ_INT(0, Units_IsBuildSiteClearFacing(OQ_SOLDIER, sx, sy, 0));
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER, 0));
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    oq_end();
}

/* Where a summons waits on units, no frame goes up while any unit stands
 * on its cells. */
TEST(a_summons_frame_never_goes_up_on_a_unit) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int s = Units_Spawn(OQ_ARCHER, 1, 0, sx, sy);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 120, sy);
    ASSERT(s >= 0 && bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER, 0));
    for (int t = 0; t < 400; t++) {
        oq_ticks(1);
        ASSERT_EQ_INT(0, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    }
    /* It walked to the site while it waited. */
    int32_t dx = oq_unit(bd)->world_x - sx, dy = oq_unit(bd)->world_y - sy;
    ASSERT(dx * dx + dy * dy < 100 * 100);
    oq_end();
}

/* The looks are counted once the builder is in reach, so one sent from
 * far off still holds the order when it gets there (legacy:12063-12124). */
TEST(a_summons_from_far_off_counts_its_looks_from_reach) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int s = Units_Spawn(OQ_ARCHER, 1, 0, sx, sy);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx + 1000, sy + 900);
    ASSERT(s >= 0 && bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER, 0));
    oq_ticks(32 * 20 + 40);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    ASSERT_EQ_INT(1, Units_OrderMove(s, sx + 200, sy));
    int framed = 0;
    for (int t = 0; t < 2000 && !framed; t++) {
        oq_ticks(1);
        framed = oq_frames_of_at(OQ_SOLDIER, sx, sy);
    }
    ASSERT_EQ_INT(1, framed);
    oq_end();
}

/* A builder walled off from its held summons does not hold it for ever:
 * the walk gives up as any order's does. */
TEST(a_summons_its_builder_cannot_reach_gives_up) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    for (int y = 56; y <= 64; y++)
        for (int x = 36; x <= 44; x++)
            if (x == 36 || x == 44 || y == 56 || y == 64)
                w->tnt.heightmap[y * w->tnt.height_w + x] = 250;
    TAK_PathCacheReset();
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int s = Units_Spawn(OQ_ARCHER, 1, 0, sx, sy);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, 40 * 16 + 8, 60 * 16 + 8);
    ASSERT(s >= 0 && bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER, 0));
    oq_ticks(60);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    int ended = 0;
    for (int t = 0; t < 1500 && !ended; t++) {
        oq_ticks(1);
        ended = oq_unit(bd)->cmd_kind == UNIT_CMD_NONE;
    }
    ASSERT_EQ_INT(1, ended);
    ASSERT_EQ_INT(0, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    oq_end();
}

static int     g_oq_ghost_valid = -1;
static void oq_ghost(int def, int color, int32_t x, int32_t y, int valid,
                     int facing) {
    (void)def; (void)color; (void)x; (void)y; (void)facing;
    g_oq_ghost_valid = valid;
}

/* The ghost is green for a summons over a soldier and red for a hall
 * there (legacy:218797-218811). */
TEST(the_ghost_of_a_summons_is_green_over_a_soldier) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int32_t py = oq_drawn_y(w, sx, sy, 0.0f);
    ASSERT(Units_Spawn(OQ_ARCHER, 1, 0, sx, sy) >= 0);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 120, sy);
    ASSERT(bd >= 0);
    Units_SelectSingle(bd);
    TAK_Platform plat;
    memset(&plat, 0, sizeof plat);
    plat.renderer = (SDL_Renderer *)&plat;   /* only the hook draws */
    HUD_BuildGhostFn was = HUD_GetBuildGhostHook();
    HUD_SetBuildGhostHook(oq_ghost);
    HUD_BeginBuildPlacement(OQ_SOLDIER);
    HUD_DrawCommandCursor(&plat, 0, 0, sx, py);
    int summons = g_oq_ghost_valid;
    HUD_BeginBuildPlacement(OQ_HALL);
    HUD_DrawCommandCursor(&plat, 0, 0, sx, py);
    int hall = g_oq_ghost_valid;
    HUD_SetBuildGhostHook(was);
    ASSERT_EQ_INT(1, summons);
    ASSERT_EQ_INT(0, hall);
    oq_end();
}

/* A def with a move class takes that class's cells, so a 3x3 walker
 * snaps as 3x3 although its own footprint is unset
 * (legacy:163193-163195). */
TEST(a_summons_snaps_to_its_move_class_footprint) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    w->moveinfo.count = 2;
    strncpy(w->moveinfo.classes[1].name, "TESTBIG", TAK_MOVEINFO_NAME_MAX - 1);
    w->moveinfo.classes[1].footprint_x = 3;
    w->moveinfo.classes[1].footprint_z = 3;
    w->moveinfo.classes[1].max_slope = 30;
    UnitDef *d = (UnitDef *)Units_GetDef(OQ_ARCHER);
    ASSERT_NOT_NULL(d);
    strncpy(d->movement_class, "TESTBIG", sizeof(d->movement_class) - 1);
    d->footprint_x = 0;
    d->footprint_z = 0;
    int32_t x = OQ_CX + 5, y = OQ_CY + 5;
    Units_SnapBuildSite(OQ_ARCHER, &x, &y);
    /* The 3x3 cell block from 59 to 61, centred at 59 * 16 + 24. */
    ASSERT_EQ_INT(59 * 16 + 24, x);
    ASSERT_EQ_INT(59 * 16 + 24, y);
    /* A mission places a walker at its point and a building on the
     * cells, and a script's square is the top-left cell
     * (legacy:169600-169615, legacy:178380-178385, legacy:219464-219481). */
    x = y = 60 * 16;
    Units_MissionPlacePoint(OQ_ARCHER, 0, &x, &y);
    ASSERT_EQ_INT(60 * 16, x);
    Units_MissionPlacePoint(OQ_ARCHER, 1, &x, &y);
    ASSERT_EQ_INT(60 * 16 + 24, x);
    ASSERT_EQ_INT(60 * 16 + 24, y);
    x = y = 60 * 16;
    Units_MissionPlacePoint(OQ_HALL, 0, &x, &y);
    ASSERT_EQ_INT(59 * 16 + 24, x);
    ASSERT_EQ_INT(60 * 16 + 8, y);
    oq_end();
}

/* The computer's site search still keeps off its own army, so it never
 * sets a summons to wait on it. */
TEST(the_computers_summons_site_is_one_no_unit_stands_on) {
    ASSERT_NOT_NULL(oq_world());
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX, OQ_CY);
    ASSERT(bd >= 0);
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    ASSERT_EQ_INT(1, TAK_AI_DebugFindSite(bd, OQ_SOLDIER, &x0, &y0));
    ASSERT(Units_Spawn(OQ_ARCHER, 1, 0, x0, y0) >= 0);
    ASSERT_EQ_INT(1, TAK_AI_DebugFindSite(bd, OQ_SOLDIER, &x1, &y1));
    ASSERT(x1 != x0 || y1 != y0);
    oq_end();
}

/* A flyer in the air holds no ground cells, so a summons and a hall
 * both go under it. Landed, it holds them as a walker does
 * (legacy:218217-218250, 218800-218811, 219130-219137). */
TEST(a_flyer_in_the_air_stands_on_no_site) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int f = Units_Spawn(OQ_FLYER, 1, 0, sx, sy);
    ASSERT(f >= 0);
    oq_lift(f, 1);
    ASSERT_EQ_INT(1, Units_IsBuildSiteFree(OQ_SOLDIER, sx, sy));
    ASSERT_EQ_INT(1, Units_IsBuildSiteClearFacing(OQ_HALL, sx, sy, 0));
    oq_lift(f, 0);
    ASSERT_EQ_INT(0, Units_IsBuildSiteFree(OQ_SOLDIER, sx, sy));
    ASSERT_EQ_INT(0, Units_IsBuildSiteClearFacing(OQ_HALL, sx, sy, 0));
    oq_end();
}

/* A summons under a Harpy in the air goes up at once and does not wait
 * for the flyer to leave. */
TEST(a_summons_under_a_flyer_in_the_air_goes_up_at_once) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int f = Units_Spawn(OQ_FLYER, 1, 0, sx, sy);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 64, sy);
    ASSERT(f >= 0 && bd >= 0);
    oq_lift(f, 1);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER, 0));
    ASSERT(oq_frame_up(bd) >= 0);
    ASSERT_EQ_INT(1, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    ASSERT_EQ_INT(0, (int)oq_unit(bd)->build_held);
    oq_end();
}

/* ── a frame waits for its builder ────────────────────────────────── */

/* Frames of def on the map, whoever's they are. */
static int oq_frames_of(int def) {
    int count = 0, n = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].def_idx == def &&
            units[i].under_construction) n++;
    return n;
}

/* The original has no frame on the ground until the builder stands at
 * the site (legacy:12063-12147), so another builder has nothing to help
 * and the order leaves nothing behind when it is cancelled. */
TEST(a_build_order_puts_up_no_frame_until_its_builder_arrives) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 800, sy);
    int near = Units_Spawn(OQ_HELPER, 1, 0, sx, sy + 60);
    ASSERT(bd >= 0 && near >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_HALL, 0));
    ASSERT_EQ_INT(0, oq_frames_of(OQ_HALL));
    oq_ticks(60);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_frames_of(OQ_HALL));
    ASSERT_EQ_INT(1, Units_IsBuildSiteFree(OQ_HALL, sx, sy));
    /* Called off on the way, the site is as it was. */
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_STOP, bd, 0, 0, -1, -1, 0));
    oq_ticks(5);
    ASSERT_EQ_INT(0, oq_frames_of(OQ_HALL));
    /* Sent again, the frame goes up only once it is in reach: stand back
     * of a 3 by 1 footprint and 32 of its own builddistance. */
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_HALL, 0));
    int t = 0;
    while (t < 2000 && oq_frames_of(OQ_HALL) == 0) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(1, oq_frames_of(OQ_HALL));
    ASSERT(oq_dist(bd, sx, sy) <= 25 + 12 + 32 + 3);
    /* From here anyone may help it, as the original lets them. */
    ASSERT_EQ_INT(bd, Units_FindByStableId(Units_GetStableId(bd)));
    ASSERT(oq_unit(bd)->build_target >= 0);
    ASSERT_EQ_INT(1, Units_OrderRepair(near, oq_unit(bd)->build_target));
    oq_end();
}

/* A site nobody has begun holds nothing. Whoever gets there first raises
 * it, and the other's order ends on the taken site when it arrives. */
TEST(a_site_nobody_has_begun_blocks_nobody) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    Economy_AdjustCaps(&w->economy, 2, 1000000, 0.0f);
    Economy_Earn(&w->economy, 2, 1000000);
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int theirs = Units_Spawn(OQ_BUILDER, 2, 1, sx - 500, sy);
    int mine = Units_Spawn(OQ_BUILDER, 1, 0, sx + 90, sy);
    ASSERT(theirs >= 0 && mine >= 0);
    ASSERT_EQ_INT(1, Units_OrderBuild(theirs, OQ_HALL, sx, sy, 0, 0));
    oq_ticks(10);
    ASSERT_EQ_INT(1, Units_IsBuildSiteFree(OQ_HALL, sx, sy));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, mine, sx, sy, -1, OQ_HALL, 0));
    int t = 0;
    while (t < 200 && oq_frames_of(OQ_HALL) == 0) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(1, oq_frames_of(OQ_HALL));
    int frame = oq_unit(mine)->build_target;
    ASSERT(frame >= 0);
    ASSERT_EQ_INT(1, (int)oq_unit(frame)->player_id);
    for (t = 0; t < 2000 && oq_unit(theirs)->cmd_kind == UNIT_CMD_BUILD; t++)
        oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(theirs)->cmd_kind);
    ASSERT_EQ_INT(1, (int)oq_unit(frame)->player_id);
    oq_end();
}

/* Builders of one player sent to one site raise one frame between them,
 * the others joining it, which is ours. One click orders each builder it
 * names whose own list holds the type (legacy:39198-39256). */
TEST(a_second_builder_sent_to_a_site_joins_the_first) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int first = Units_Spawn(OQ_BUILDER, 1, 0, sx - 90, sy);
    int second = Units_Spawn(OQ_BUILDER, 1, 0, sx + 130, sy);
    ASSERT(first >= 0 && second >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, first, sx, sy, -1, OQ_HALL, 0));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, second, sx, sy, -1, OQ_HALL, 0));
    int t = 0;
    while (t < 2000 && oq_unit(second)->build_target < 0 &&
           oq_unit(second)->cmd_kind == UNIT_CMD_BUILD) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(second)->cmd_kind);
    ASSERT_EQ_INT(oq_unit(first)->build_target, oq_unit(second)->build_target);
    ASSERT_EQ_INT(1, oq_frames_of(OQ_HALL));
    int joined = oq_unit(first)->build_target;

    const int soldier = OQ_SOLDIER, hall = OQ_HALL;
    Units_DebugSetBuildables(OQ_BUILDER, &hall, 1);
    Units_DebugSetBuildables(OQ_HELPER, &soldier, 1);
    Units_DebugSetBuildables(OQ_LIMITED, &soldier, 1);
    int32_t tx = OQ_CX + 8, ty = OQ_CY + 400;
    int b[3];
    TAK_GameCommand cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = TAK_CMD_BUILD;
    cmd.seat = 1;
    cmd.target_x = tx;
    cmd.target_y = ty;
    cmd.build_type_id = OQ_HALL;
    for (int k = 0; k < 3; k++) {
        b[k] = Units_Spawn(OQ_BUILDER, 1, 0, tx - 120 + 120 * k, ty + 150);
        ASSERT(b[k] >= 0);
        cmd.unit_ids[cmd.unit_count++] = Units_GetStableId(b[k]);
    }
    int mage = Units_Spawn(OQ_LIMITED, 1, 0, tx + 200, ty + 150);
    int sword = Units_Spawn(OQ_SOLDIER, 1, 0, tx - 200, ty + 150);
    int king = Units_Spawn(OQ_HELPER, 1, 0, tx + 260, ty + 150);
    ASSERT(mage >= 0 && sword >= 0 && king >= 0);
    cmd.unit_ids[cmd.unit_count++] = Units_GetStableId(mage);
    cmd.unit_ids[cmd.unit_count++] = Units_GetStableId(sword);
    cmd.unit_ids[cmd.unit_count++] = Units_GetStableId(king);
    ASSERT_EQ_INT(3, TAK_CommandExec_Apply(&cmd));
    cmd.target_x = tx + 200;
    cmd.arg = TAK_CMD_ARG_QUEUE;
    ASSERT_EQ_INT(3, TAK_CommandExec_Apply(&cmd));
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(b[k])->cmd_kind);
        ASSERT_EQ_INT(1, (int)oq_unit(b[k])->leg_count);
        ASSERT_EQ_INT(UNIT_LEG_BUILD, (int)oq_unit(b[k])->legs[0].kind);
    }
    ASSERT(oq_unit(mage)->cmd_kind != UNIT_CMD_BUILD);
    ASSERT(oq_unit(sword)->cmd_kind != UNIT_CMD_BUILD);
    ASSERT(oq_unit(king)->cmd_kind != UNIT_CMD_BUILD);
    /* The nearest raises it and the two still walking join it at once. */
    for (t = 0; t < 2000 && oq_unit(b[1])->build_target < 0; t++) oq_ticks(1);
    ASSERT(oq_unit(b[1])->build_target >= 0);
    ASSERT(oq_dist(b[0], tx, ty) > 100 && oq_dist(b[2], tx, ty) > 100);
    ASSERT_EQ_INT(oq_unit(b[1])->build_target, oq_unit(b[0])->build_target);
    ASSERT_EQ_INT(oq_unit(b[1])->build_target, oq_unit(b[2])->build_target);
    ASSERT(oq_unit(b[1])->build_target != joined);
    oq_end();
}

/* A builder told to build on its own feet steps off first, since the
 * frame goes up only where no unit stands (legacy:12088). */
TEST(a_builder_standing_on_its_site_steps_off_to_raise_it) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx, sy);
    ASSERT(bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_HALL, 0));
    int t = 0;
    while (t < 600 && oq_frames_of(OQ_HALL) == 0) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(1, oq_frames_of(OQ_HALL));
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    oq_end();
}

/* A builder wider than the site steps clear of it too. */
TEST(a_wide_builder_standing_on_a_small_site_steps_off_to_raise_it) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    w->moveinfo.count = 2;
    strncpy(w->moveinfo.classes[1].name, "TESTBIG", TAK_MOVEINFO_NAME_MAX - 1);
    w->moveinfo.classes[1].footprint_x = 3;
    w->moveinfo.classes[1].footprint_z = 3;
    w->moveinfo.classes[1].max_slope = 30;
    UnitDef *d = (UnitDef *)Units_GetDef(OQ_BUILDER);
    ASSERT_NOT_NULL(d);
    strncpy(d->movement_class, "TESTBIG", sizeof(d->movement_class) - 1);
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx + 4, sy);
    ASSERT(bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER, 0));
    int t = 0;
    while (t < 600 && oq_frames_of(OQ_SOLDIER) == 0) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(1, oq_frames_of(OQ_SOLDIER));
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    oq_end();
}

/* A soldier on the site is waited for from reach, and the frame goes up
 * when it leaves. One that never leaves ends the order after 30 looks
 * (legacy:12097-12124). */
TEST(a_building_waits_for_a_soldier_on_its_site) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int s = Units_Spawn(OQ_ARCHER, 1, 0, sx, sy);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 100, sy);
    ASSERT(s >= 0 && bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_HALL, 0));
    oq_ticks(120);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_frames_of(OQ_HALL));
    ASSERT_EQ_INT(1, Units_OrderMove(s, sx + 200, sy));
    int t = 0;
    while (t < 200 && oq_frames_of(OQ_HALL) == 0) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(1, oq_frames_of(OQ_HALL));
    oq_end();

    ASSERT_NOT_NULL(oq_world());
    s = Units_Spawn(OQ_ARCHER, 1, 0, sx, sy);
    bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 100, sy);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_HALL, 0));
    oq_ticks(33 * 20 + 60);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_frames_of(OQ_HALL));
    oq_end();
}

/* A walk that ends out of reach of the site drops the order rather than
 * holding it for ever (legacy:12063-12070). */
TEST(a_builder_whose_walk_ends_out_of_reach_drops_the_order) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx - 300, sy);
    ASSERT(bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_HALL, 0));
    Unit *u = (Unit *)oq_unit(bd);
    u->build_gx = sx - 200;
    u->build_gy = sy;
    int t = 0;
    while (t < 900 && oq_unit(bd)->cmd_kind == UNIT_CMD_BUILD) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_frames_of(OQ_HALL));
    oq_end();
}

/* A summons whose spot clears while its builder walks waits for the
 * builder too (legacy:12063-12088). */
TEST(a_summons_is_not_started_from_afar_when_its_spot_clears) {
    ASSERT_NOT_NULL(oq_world());
    int32_t sx = OQ_CX + 8, sy = OQ_CY + 8;
    int s = Units_Spawn(OQ_ARCHER, 1, 0, sx, sy);
    int bd = Units_Spawn(OQ_BUILDER, 1, 0, sx + 1000, sy + 900);
    ASSERT(s >= 0 && bd >= 0);
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_BUILD, bd, sx, sy, -1, OQ_SOLDIER, 0));
    ASSERT_EQ_INT(1, Units_OrderMove(s, sx + 200, sy));
    oq_ticks(120);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, (int)oq_unit(bd)->cmd_kind);
    ASSERT_EQ_INT(0, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    int t = 0;
    while (t < 3000 && !oq_frames_of_at(OQ_SOLDIER, sx, sy)) { oq_ticks(1); t++; }
    ASSERT_EQ_INT(1, oq_frames_of_at(OQ_SOLDIER, sx, sy));
    ASSERT(oq_dist(bd, sx, sy) <= 200);
    oq_end();
}

/* ── the pool and paid work, from the screen suite (#545) ─────────── */

/* One tick the way a battle runs it: the pool summed from the units
 * first (legacy:235842), the units, then the purse. */
static void oq_pool_ticks(GameWorld *w, int n) {
    for (int t = 0; t < n; t++) {
        Units_RecomputeEconomy(w);
        TAK_CmdQueue_Run();
        Units_TickEngines();
        Economy_Tick(&w->economy);
    }
}

/* The death a lethal hit gives, for a unit with no script. */
static void oq_kill(int h) {
    Units_ScriptKill(h);
    for (int t = 0; t < 900 && oq_unit(h)->alive != UNIT_ALIVE_DEAD; t++) oq_ticks(1);
}

/* The pool is the units that hold it. The original sums storage and
 * income over a player's finished units every frame
 * (legacy:235842-235982), so a building given away takes its share with
 * it and one that dies takes it away. */
TEST(the_mana_pool_follows_the_units_that_hold_it) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    /* The pool from units alone: each seat holds a barracks of store. */
    Economy_AdjustCaps(&w->economy, 1, -1000000, 0.0f);
    UnitDef *bd = (UnitDef *)Units_GetDef(OQ_BARRACKS);
    bd->mogrium_storage = 500;
    ASSERT(Units_Spawn(OQ_BARRACKS, 1, 0, OQ_CX - 300, OQ_CY) >= 0);
    ASSERT(Units_Spawn(OQ_BARRACKS, 2, 1, OQ_CX + 300, OQ_CY) >= 0);
    UnitDef *hd = (UnitDef *)Units_GetDef(OQ_HALL);
    hd->mogrium_storage = 100;
    hd->mogrium_income_per_sec = 1.0f;
    oq_pool_ticks(w, 1);
    int32_t cap1 = Economy_GetMaxMana(&w->economy, 1), cap2 = Economy_GetMaxMana(&w->economy, 2);
    int32_t in1 = Economy_GetRegenRate(&w->economy, 1), in2 = Economy_GetRegenRate(&w->economy, 2);
    int h = Units_Spawn(OQ_HALL, 1, 0, OQ_CX, OQ_CY);
    ASSERT(h >= 0);
    oq_pool_ticks(w, 1);
    ASSERT_EQ_INT(cap1 + 100, Economy_GetMaxMana(&w->economy, 1));
    ASSERT_EQ_INT(in1 + 1, Economy_GetRegenRate(&w->economy, 1));
    Units_SetOwner(h, 2, 1);
    oq_pool_ticks(w, 1);
    ASSERT_EQ_INT(cap1, Economy_GetMaxMana(&w->economy, 1));
    ASSERT_EQ_INT(cap2 + 100, Economy_GetMaxMana(&w->economy, 2));
    ASSERT_EQ_INT(in2 + 1, Economy_GetRegenRate(&w->economy, 2));
    oq_kill(h);
    oq_pool_ticks(w, 2);
    ASSERT_EQ_INT(cap1, Economy_GetMaxMana(&w->economy, 1));
    ASSERT_EQ_INT(cap2, Economy_GetMaxMana(&w->economy, 2));
    ASSERT_EQ_INT(in2, Economy_GetRegenRate(&w->economy, 2));
    oq_end();
}

/* A monarch adds to its player's pool only what its death takes back:
 * mogrium storage and income (legacy:226990-226996). Its maxmana is its
 * own reserve, so an expendable monarch that dies leaves no cap behind,
 * and a cap of nothing is 1, as the original floors it (legacy:235969). */
TEST(a_dead_monarch_leaves_no_mana_in_the_pool) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    w->cfg.monarch_expendable = 1;
    Economy_AdjustCaps(&w->economy, 1, -1000000, 0.0f);
    UnitDef *kd = (UnitDef *)Units_GetDef(OQ_KING);
    kd->commander = 1;
    kd->max_mana = 400;
    kd->mana_recharge_per_sec = 10.0f;
    kd->mogrium_storage = 50;
    int king = Units_Spawn(OQ_KING, 1, 0, OQ_CX, OQ_CY);
    ASSERT(king >= 0);
    oq_pool_ticks(w, 1);
    ASSERT_EQ_INT(50, (int)Economy_GetMaxMana(&w->economy, 1));
    Economy_EarnF(&w->economy, 1, 50.0f);
    ASSERT_EQ_INT(50, (int)Economy_GetMana(&w->economy, 1));
    oq_kill(king);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, oq_unit(king)->alive);
    Units_RecomputeEconomy(w);
    Economy_Tick(&w->economy);
    ASSERT_EQ_INT(1, (int)Economy_GetMaxMana(&w->economy, 1));
    ASSERT((int)Economy_GetMana(&w->economy, 1) <= 1);
    oq_end();
}

/* A lodestone earns its income times the site's value only when it
 * covers the whole site, and nothing when it does not
 * (legacy:235900-235945). */
TEST(a_lodestone_earns_from_the_whole_site_or_not_at_all) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    FeatureDef fd;
    memset(&fd, 0, sizeof(fd));
    strcpy(fd.name, "TestPad");
    fd.footprint_x = 2;
    fd.footprint_z = 2;
    fd.sacred_site = 2.0f;
    ASSERT_EQ_INT(1, Features_DebugSetDefs(&fd, 1));
    const int tx = 60, tz = 60;
    ASSERT(Features_AddInstance(w, 0, tx, tz, tx * 16 + 16, tz * 16 + 16, 0, -1) >= 0);
    UnitDef *ld = (UnitDef *)Units_GetDef(OQ_HALL);
    ld->footprint_x = 2;
    ld->footprint_z = 2;
    ld->mogrium_income_per_sec = 5.0f;
    ASSERT_EQ_INT(0, Units_DebugSetYardmap(OQ_HALL, "SSSS"));
    ASSERT_EQ_INT(1, ld->yardmap_sacred);
    oq_pool_ticks(w, 1);
    int32_t in1 = Economy_GetRegenRate(&w->economy, 1);
    int32_t px = tx * 16 + 16, py = tz * 16 + 16;
    int on = Units_Spawn(OQ_HALL, 1, 0, px, py);
    ASSERT(on >= 0);
    oq_pool_ticks(w, 1);
    ASSERT_EQ_INT(in1 + 10, Economy_GetRegenRate(&w->economy, 1));
    oq_kill(on);
    oq_pool_ticks(w, 2);
    ASSERT_EQ_INT(in1, Economy_GetRegenRate(&w->economy, 1));
    /* Half off the site: no income at all. */
    int half = Units_Spawn(OQ_HALL, 1, 0, px + 16, py);
    ASSERT(half >= 0);
    oq_pool_ticks(w, 1);
    ASSERT_EQ_INT(in1, Economy_GetRegenRate(&w->economy, 1));
    oq_end();
}

/* A caster's own mana starts empty and fills at its recharge rate: the
 * original sets it to nothing when the unit is made (legacy:226669,
 * Resource_Init at legacy:8602). */
TEST(a_caster_starts_with_no_mana_of_its_own) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    UnitDef *kd = (UnitDef *)Units_GetDef(OQ_KING);
    kd->max_mana = 400;
    kd->mana_recharge_per_sec = 10.0f;
    int king = Units_Spawn(OQ_KING, 1, 0, OQ_CX, OQ_CY);
    ASSERT(king >= 0);
    oq_ticks(1);
    float cur = -1.0f, max = 0.0f;
    ASSERT_EQ_INT(1, Units_GetMana(king, &cur, &max));
    ASSERT(cur < 2.0f);
    float start = cur;
    oq_ticks(60);
    ASSERT_EQ_INT(1, Units_GetMana(king, &cur, &max));
    printf("(%.2f after a second, from %.2f) ", (double)cur, (double)start);
    ASSERT(fabsf(cur - start - 10.0f) < 0.5f);
    oq_end();
}

/* Finishing a building grows the cap and pays no mana: the original's
 * construction step sets the health and stops (legacy:39499-39503),
 * where ours also added the storage to what the player held. */
TEST(finishing_a_building_raises_the_cap_and_not_the_mana) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    UnitDef *hd = (UnitDef *)Units_GetDef(OQ_HALL);
    hd->mogrium_storage = 100;
    /* A store to pay from while the hall goes up. */
    UnitDef *bd = (UnitDef *)Units_GetDef(OQ_BARRACKS);
    bd->mogrium_storage = 5000;
    ASSERT(Units_Spawn(OQ_BARRACKS, 1, 0, OQ_CX - 300, OQ_CY) >= 0);
    int b = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 50, OQ_CY);
    oq_pool_ticks(w, 1);
    Economy_EarnF(&w->economy, 1, 5000.0f);
    int frame = Units_BeginBuildingForUnit(b, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    int32_t cap0 = Economy_GetMaxMana(&w->economy, 1);
    float worst_jump = 0.0f;
    int done = 0;
    for (int i = 0; i < 20000 && !done; i++) {
        float before = (float)Economy_GetMana(&w->economy, 1);
        oq_pool_ticks(w, 1);
        float jump = (float)Economy_GetMana(&w->economy, 1) - before;
        if (jump > worst_jump) worst_jump = jump;
        done = !oq_unit(frame)->under_construction;
    }
    ASSERT(done);
    oq_pool_ticks(w, 1);
    printf("(cap %d to %d, worst jump %.1f) ", cap0,
           Economy_GetMaxMana(&w->economy, 1), (double)worst_jump);
    ASSERT(worst_jump < 2.0f);
    ASSERT_EQ_INT(cap0 + 100, Economy_GetMaxMana(&w->economy, 1));
    oq_end();
}

/* Ticks until the frame's health rises above where it stood, which is
 * the builder at work on it. */
static int oq_work_starts(int frame) {
    int hp0 = oq_unit(frame)->health;
    for (int t = 0; t < 900; t++) {
        oq_ticks(1);
        if (oq_unit(frame)->health > hp0) return 1;
    }
    return 0;
}

/* A frame left alone holds for a ten second grace (legacy:9634), then
 * loses half a build unit a frame at thirty frames a second
 * (legacy:39534) and pays the mana back, and decays to nothing and
 * leaves the field (legacy:9657). */
TEST(a_frame_left_alone_waits_then_decays_and_pays_back) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    /* A long build, so five seconds of decay is a small part of it. */
    ((UnitDef *)Units_GetDef(OQ_HALL))->buildtime = 1000.0f;
    Economy_SpendAvailable(&w->economy, 1, 500000.0f);
    int b = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 50, OQ_CY);
    int frame = Units_BeginBuildingForUnit(b, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    ASSERT_EQ_INT(1, oq_work_starts(frame));
    Units_SelectSingle(b);
    Units_CommandStopSelected();
    Units_SelectSingle(-1);
    oq_ticks(1);
    Units_SetHealthPercent(frame, 90);
    int hp_before = oq_unit(frame)->health;
    int32_t mana_before = Economy_GetMana(&w->economy, 1);
    oq_ticks(589);
    ASSERT_EQ_INT(hp_before, oq_unit(frame)->health);
    oq_ticks(310);
    /* Five seconds cost 75 build units of the whole. */
    const Unit *u = oq_unit(frame);
    float expect = (float)u->max_health * 75.0f / Units_GetDef(OQ_HALL)->buildtime;
    if (expect > (float)hp_before) expect = (float)hp_before;
    float lost = u->alive == UNIT_ALIVE_ACTIVE ? (float)(hp_before - u->health)
                                               : (float)hp_before;
    printf("(lost %.0f of %.0f expected) ", (double)lost, (double)expect);
    ASSERT(lost > expect * 0.7f);
    ASSERT(lost < expect * 1.3f);
    ASSERT(Economy_GetMana(&w->economy, 1) > mana_before);
    for (int i = 0; i < 40000 && oq_unit(frame)->alive == UNIT_ALIVE_ACTIVE; i++) oq_ticks(1);
    ASSERT(oq_unit(frame)->alive != UNIT_ALIVE_ACTIVE);
    oq_end();
}

/* An empty treasury slows a build, it never cancels one (#24). The
 * original pays what it holds, scales that tick's progress by the share
 * it could pay, and leaves the frame standing (legacy:39483-39496). A
 * frame only rots once nobody is working on it. */
TEST(a_starved_build_slows_but_never_rots) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int b = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 50, OQ_CY);
    int frame = Units_BeginBuildingForUnit(b, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    ASSERT_EQ_INT(1, oq_work_starts(frame));
    Economy_SpendAvailable(&w->economy, 1, 1.0e9f);
    int hp0 = oq_unit(frame)->health;
    for (int i = 0; i < 1200 && oq_unit(frame)->alive == UNIT_ALIVE_ACTIVE; i++) oq_pool_ticks(w, 1);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)oq_unit(frame)->alive);
    ASSERT_EQ_INT(1, (int)oq_unit(frame)->under_construction);
    ASSERT(oq_unit(frame)->health >= hp0);
    /* Pay up and the same frame carries on. */
    Economy_EarnF(&w->economy, 1, 100000.0f);
    for (int i = 0; i < 900 && oq_unit(frame)->health <= hp0; i++) oq_pool_ticks(w, 1);
    ASSERT(oq_unit(frame)->health > hp0);
    oq_end();
}

/* Healing is paid for, over time, like anything else (#44). The original
 * charges the target's cost spread over its build time, and the purse
 * gates the worker's share: empty, the paid repair stops until it can
 * pay again (legacy:39546-39562, legacy:236281-236286). */
TEST(healing_spends_mana_over_time) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    Economy_SpendAvailable(&w->economy, 1, 500000.0f);
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int b = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 24, OQ_CY);
    ASSERT(s >= 0 && b >= 0);
    Units_SetHealthPercent(s, 40);
    int hp0 = oq_unit(s)->health;
    int32_t mana0 = Economy_GetMana(&w->economy, 1);
    ASSERT_EQ_INT(1, Units_OrderRepair(b, s));
    for (int i = 0; i < 1800 && Economy_GetMana(&w->economy, 1) >= mana0; i++) oq_pool_ticks(w, 1);
    ASSERT(oq_unit(s)->health > hp0);
    ASSERT(Economy_GetMana(&w->economy, 1) < mana0);
    Economy_SpendAvailable(&w->economy, 1, 1.0e9f);
    int hp_dry = oq_unit(s)->health;
    oq_pool_ticks(w, 600);
    /* What may carry on is the unit mending itself, which is free. */
    const UnitDef *sd = Units_GetDef(OQ_SOLDIER);
    float self_per_call = (sd->heal_time * 8.0f / 30.0f) / sd->buildtime *
                          (float)oq_unit(s)->max_health;
    int self_only = (int)(self_per_call * (600.0f / 16.0f)) + 2;
    ASSERT(oq_unit(s)->health >= hp_dry);
    ASSERT(oq_unit(s)->health <= hp_dry + self_only);
    oq_end();
}

/* A repair is workertime over the target's buildtime, the build's own
 * divisor (legacy:32674), not healtime. Standing in reach, the work
 * starts at once and keeps that pace to full health. */
TEST(a_builder_repairs_a_swordsman_in_its_build_time) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    UnitDef *sd = (UnitDef *)Units_GetDef(OQ_SOLDIER);
    sd->buildtime = 1000.0f;
    sd->heal_time = 5.0f;
    const UnitDef *pd = Units_GetDef(OQ_BUILDER);
    ASSERT_EQ_INT(0, pd->auras[UNIT_AURA_JOY].radius);
    int s = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int p = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX + 24, OQ_CY);
    ASSERT(s >= 0 && p >= 0);
    int max_hp = oq_unit(s)->max_health;
    Units_SetHealthPercent(s, 0);
    ((Unit *)oq_unit(s))->health = 1;   /* test-only mutation */
    /* The repair share, plus the free self repair the unit does itself. */
    float repair_per_tick = (float)max_hp * pd->worker_time / (sd->buildtime * 60.0f);
    float self_per_call = (sd->heal_time * 8.0f / 30.0f) / sd->buildtime * (float)max_hp;
    float per_tick = repair_per_tick + self_per_call / 16.0f;
    int expect_ticks = (int)((float)(max_hp - 1) / per_tick);
    ASSERT(expect_ticks > 60 && expect_ticks < 60 * 20);
    ASSERT_EQ_INT(1, Units_OrderRepair(p, s));
    ASSERT_EQ_INT(UNIT_CMD_REPAIR, oq_unit(p)->cmd_kind);
    ASSERT_EQ_INT(s, oq_unit(p)->target);
    int ticks = 0;
    while (ticks < 300 && oq_unit(s)->health < 6) { oq_ticks(1); ticks++; }
    ASSERT(ticks > 0 && ticks <= 30);
    /* The pace over a window where nothing clamps. */
    int h0 = oq_unit(s)->health;
    oq_ticks(160);
    ticks += 160;
    ASSERT(oq_unit(s)->health < max_hp);
    ASSERT(fabsf((float)(oq_unit(s)->health - h0) -
                 (160.0f * repair_per_tick + 10.0f * self_per_call)) <= 8.0f);
    while (ticks < expect_ticks * 2 && oq_unit(s)->health < max_hp) { oq_ticks(1); ticks++; }
    ASSERT_EQ_INT(max_hp, oq_unit(s)->health);
    ASSERT(ticks > expect_ticks - expect_ticks / 8);
    ASSERT(ticks < expect_ticks + expect_ticks / 8);
    oq_end();
}

/* A barracks short of mana still trains, only slower: a trickle of a
 * mana a second finishes the soldier, later than a full purse does. */
TEST(a_starved_factory_still_builds_only_slower) {
    int ticks[2] = { -1, -1 };
    for (int pass = 0; pass < 2; pass++) {
        GameWorld *w = oq_world();
        ASSERT_NOT_NULL(w);
        if (pass) Economy_SpendAvailable(&w->economy, 1, 1.0e9f);
        int b = oq_barracks();
        ASSERT(b >= 0);
        ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
        for (int i = 0; i < 90000 && ticks[pass] < 0; i++) {
            if (pass) Economy_EarnF(&w->economy, 1, 1.0f / 60.0f);
            oq_ticks(1);
            if (oq_count(OQ_SOLDIER) > 0) ticks[pass] = i + 1;
        }
        oq_end();
    }
    printf("(rich %d ticks, starved %d) ", ticks[0], ticks[1]);
    ASSERT(ticks[0] > 0);
    ASSERT(ticks[1] > 0);
    ASSERT(ticks[1] > ticks[0] * 2);
}

/* A builder whose frame dies drops the order, walking to it or at work,
 * as the original's build order does on a target it cannot resolve
 * (legacy:12970-12974). A barracks whose product dies starts the next
 * one in its queue, and at the unit limit the next one waits. */
TEST(a_builder_whose_frame_dies_drops_the_order) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    int king = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 400, OQ_CY);
    ASSERT(king >= 0);
    /* Killed while the builder walks to it. */
    int frame = Units_BeginBuildingForUnit(king, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    oq_ticks(2);
    ASSERT(oq_unit(king)->anim_state != UNIT_ANIM_BUILDING);
    ASSERT_EQ_INT(1, Units_ScriptKill(frame));
    oq_ticks(30);
    ASSERT_EQ_INT(UNIT_CMD_NONE, oq_unit(king)->cmd_kind);
    ASSERT_EQ_INT(-1, oq_unit(king)->build_target);
    /* Killed while the builder works on it. */
    frame = Units_BeginBuildingForUnit(king, OQ_HALL, OQ_CX, OQ_CY + 200);
    ASSERT(frame >= 0);
    int at_work = 0;
    for (int t = 0; t < 60 * 30 && !at_work; t += 10) {
        oq_ticks(10);
        at_work = oq_unit(king)->anim_state == UNIT_ANIM_BUILDING;
    }
    ASSERT(at_work);
    ASSERT_EQ_INT(1, Units_ScriptKill(frame));
    oq_ticks(30);
    ASSERT_EQ_INT(UNIT_CMD_NONE, oq_unit(king)->cmd_kind);
    ASSERT_EQ_INT(-1, oq_unit(king)->build_target);
    /* The barracks' first product dies, the second takes its place. */
    int b = oq_barracks();
    ASSERT(b >= 0);
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    ASSERT_EQ_INT(1, Units_FactoryQueueCount(b));
    oq_ticks(2);
    int product = oq_unit(b)->build_target;
    ASSERT(product >= 0);
    ASSERT_EQ_INT(1, Units_ScriptKill(product));
    oq_ticks(30);
    ASSERT_EQ_INT(0, Units_FactoryQueueCount(b));
    ASSERT_EQ_INT(UNIT_CMD_BUILD, oq_unit(b)->cmd_kind);
    int second = oq_unit(b)->build_target;
    ASSERT(second >= 0);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, oq_unit(second)->alive);
    ASSERT_EQ_INT(1, oq_unit(second)->under_construction);
    /* A product with no room keeps its place in the queue. */
    w->cfg.units_per_side = 1;
    ASSERT_EQ_INT(0, Units_FactoryEnqueue(b, OQ_SOLDIER));
    ASSERT_EQ_INT(1, Units_FactoryQueueCount(b));
    ASSERT_EQ_INT(1, Units_ScriptKill(second));
    oq_ticks(30);
    ASSERT_EQ_INT(1, Units_FactoryQueueCount(b));
    ASSERT_EQ_INT(UNIT_CMD_NONE, oq_unit(b)->cmd_kind);
    oq_end();
}

/* An ally's unit is not something to attack. The cursor over one is the
 * select hand, not the sword, and a click on one sends no attack. */
TEST(an_allied_unit_is_not_an_attack_target) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    /* Two seats on one team, and a third on its own. */
    w->cfg.players[0].team = 1;
    w->cfg.players[1].team = 1;
    w->cfg.players[2].team = 2;
    int mine = Units_Spawn(OQ_BOW, 1, 0, OQ_CX, OQ_CY);
    int ally = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 60, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 3, 2, OQ_CX + 120, OQ_CY);
    ASSERT(mine >= 0 && ally >= 0 && foe >= 0);
    /* Holding fire, so only a click can send it at anyone. */
    Units_DebugSetAggro(mine, UNIT_AGGRO_PASSIVE);
    ASSERT_EQ_INT(0, Units_PlayersAreEnemies(1, 2));
    ASSERT_EQ_INT(1, Units_PlayersAreEnemies(1, 3));
    Units_SelectSingle(mine);
    ASSERT_EQ_INT(HUD_CMD_ATTACK, InGame_HoverCursorOn(foe, OQ_CX + 120, OQ_CY));
    ASSERT_EQ_INT(HUD_CUR_SELECT, InGame_HoverCursorOn(ally, OQ_CX + 60, OQ_CY));
    InGame_WorldClickOn(OQ_CX + 60, OQ_CY, ally, 0);
    oq_ticks(1);
    printf("(after click cmd=%d target=%d) ", (int)oq_unit(mine)->cmd_kind,
           (int)oq_unit(mine)->target);
    ASSERT(oq_unit(mine)->cmd_kind != UNIT_CMD_ATTACK);
    /* The ally is inspected instead, and the same click on the foe,
     * with our archer selected again, is an attack. */
    int n_sel = 0;
    const int *sel = Units_GetSelection(&n_sel);
    ASSERT_EQ_INT(1, n_sel);
    ASSERT_EQ_INT(ally, sel[0]);
    Units_SelectSingle(mine);
    InGame_WorldClickOn(OQ_CX + 120, OQ_CY, foe, 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, oq_unit(mine)->cmd_kind);
    ASSERT_EQ_INT(foe, oq_unit(mine)->target);
    oq_end();
}

/* The broom reaches a building of ours and nothing else. An ally's
 * building, an enemy's building and a unit that walks, our own monarch
 * here, are all refused, so the sweep cannot be used as a weapon that pays
 * you the target's build cost. */
TEST(the_sweep_takes_only_a_building_we_own) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    w->allied[1][2] = w->allied[2][1] = 1;
    UnitDef *bd = (UnitDef *)Units_GetDef(OQ_BUILDER);
    bd->cap_flags |= UNIT_CAP_RECLAIM;
    ASSERT(Units_GetDef(OQ_KING)->max_velocity > 0.0f);
    int bh = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX, OQ_CY);
    ASSERT(bh >= 0);
    static const int ring[4][2] = { {128, 0}, {-128, 0}, {0, 128}, {0, -128} };
    static const int seats[4] = { 1, 2, 3, 1 };
    static const int allowed[4] = { 1, 0, 0, 0 };
    int probe[4], took[4] = { 0, 0, 0, 0 };
    for (int k = 0; k < 4; k++) {
        probe[k] = Units_Spawn(k == 3 ? OQ_KING : OQ_HALL, seats[k], seats[k] - 1,
                               OQ_CX + ring[k][0], OQ_CY + ring[k][1]);
        ASSERT(probe[k] >= 0);
    }
    for (int k = 0; k < 4; k++) {
        Units_SelectSingle(bh);
        Units_CommandStopSelected();
        TAK_CmdQueue_Run();
        HUD_SetCommandMode(HUD_CMD_CLEAR);
        InGame_WorldClickOn(OQ_CX + ring[k][0], OQ_CY + ring[k][1], probe[k], 0);
        TAK_CmdQueue_Run();
        took[k] = oq_unit(bh)->cmd_kind == UNIT_CMD_RECLAIM && oq_unit(bh)->target == probe[k];
        printf("(%d: cmd %d target %d) ", k, (int)oq_unit(bh)->cmd_kind,
               (int)oq_unit(bh)->target);
    }
    for (int k = 0; k < 4; k++) ASSERT_EQ_INT(allowed[k], took[k]);
    oq_end();
}

/* ── sweeps, bodies and script edges, from the screen suite (#545) ── */

enum { OQ_TREE = 0, OQ_BODY };

/* A tree that blocks and holds mana, and the soldier's body, which
 * blocks, can be swept or raised and rots in rot frames (0 never). */
static void oq_sweep_defs(int rot) {
    FeatureDef fd[2];
    memset(fd, 0, sizeof fd);
    strncpy(fd[OQ_TREE].name, "TESTTREE", sizeof(fd[0].name) - 1);
    strncpy(fd[OQ_BODY].name, "TESTSWORD_dead", sizeof(fd[0].name) - 1);
    for (int k = 0; k < 2; k++) {
        fd[k].footprint_x = 1;
        fd[k].footprint_z = 1;
        fd[k].blocking = 1;
        fd[k].reclaimable = 1;
    }
    fd[OQ_TREE].damage = 6000;
    fd[OQ_TREE].energy = 250.0f;
    fd[OQ_BODY].damage = 12000;
    fd[OQ_BODY].resurrectable = 1;
    fd[OQ_BODY].decompose_time = rot;
    Features_DebugSetDefs(fd, 2);
    UnitDef *sd = (UnitDef *)Units_GetDef(OQ_SOLDIER);
    strncpy(sd->corpse, "TESTSWORD_dead", sizeof(sd->corpse) - 1);
    ((UnitDef *)Units_GetDef(OQ_BUILDER))->cap_flags |= UNIT_CAP_RECLAIM;
}

/* Whatever feature stands on a cell, or -1. */
static int oq_feature_on(const GameWorld *w, int cell_x, int cell_z) {
    for (int i = 0; i < w->feature_count; i++)
        if ((int)w->features[i].tile_x == cell_x && (int)w->features[i].tile_z == cell_z)
            return i;
    return -1;
}

/* A soldier of the player's killed where it stands, its body left. */
static int oq_body(int player, int32_t x, int32_t y) {
    int h = Units_Spawn(OQ_SOLDIER, player, player - 1, x, y);
    return h >= 0 ? Units_DebugLeaveCorpse(h) : -1;
}

/* A sweep takes a frame for each energy the feature holds, paying it
 * back as it goes, then whites it out and opens the cell when the fade ends
 * (legacy:32288-32320, legacy:32366-32396, legacy:127332). Our own
 * building pays its cost (D-015). */
TEST(reclaim_clears_feature_and_pays_mana) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_sweep_defs(0);
    const int tx = 60, tz = 60;
    const int32_t fx = tx * 16 + 8, fy = tz * 16 + 8;
    ASSERT(Features_AddInstance(w, OQ_TREE, tx, tz, fx, fy, 0, -1) >= 0);
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, fx, fy, 255));
    /* An empty purse, so it holds only what the sweep pays. */
    Economy_SpendAvailable(&w->economy, 1, 1.0e9f);
    ASSERT_EQ_INT(0, Economy_GetMana(&w->economy, 1));
    int b = Units_Spawn(OQ_BUILDER, 1, 0, fx + 192, fy);
    ASSERT(b >= 0);
    Units_SelectSingle(b);
    ASSERT_EQ_INT(1, Units_CommandReclaimFeatureSelected(fx, fy));
    ASSERT_EQ_INT(UNIT_CMD_RECLAIM, oq_unit(b)->cmd_kind);
    ASSERT_EQ_INT(-1, oq_unit(b)->target);
    ASSERT_EQ_INT(tx, oq_unit(b)->reclaim_tile_x);
    /* A frame of the original's for each of its 250 energy, whatever the
     * builder, once it stands at the tree. */
    const FeatureDef *fd = Features_GetByIndex(OQ_TREE);
    const int work = (int)(fd->energy * FEATURE_SWEEP_TICKS_PER_ENERGY);
    int before = w->feature_count, at = 0, gone = 0;
    for (int t = 1; t <= 3000 && !gone; t++) {
        oq_ticks(1);
        if (!at && oq_unit(b)->anim_state == UNIT_ANIM_BUILDING) at = t;
        if (Features_FindReclaimableAt(w, fx, fy) < 0) gone = t;
    }
    int32_t mana = Economy_GetMana(&w->economy, 1);
    printf("(at work %d, gone %d, work %d ticks, paid %d) ", at, gone, work, mana);
    ASSERT(at > 0);
    ASSERT(gone - at >= work - 1);
    ASSERT(gone - at <= work + 1);
    /* Done, it whites out and keeps its cell through the fade, then goes
     * and opens it. */
    ASSERT_EQ_INT(before, w->feature_count);
    ASSERT_EQ_INT(FEATURE_SWEPT_TICKS - 1, Features_InstanceSwept(w, oq_feature_on(w, tx, tz)));
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, fx, fy, 255));
    oq_ticks(FEATURE_SWEPT_TICKS - 2);
    ASSERT_EQ_INT(before, w->feature_count);
    oq_ticks(1);
    ASSERT_EQ_INT(before - 1, w->feature_count);
    ASSERT_EQ_INT(-1, oq_feature_on(w, tx, tz));
    ASSERT_EQ_INT(1, Terrain_IsWalkable(w, fx, fy, 255));
    ASSERT_EQ_INT(UNIT_CMD_NONE, oq_unit(b)->cmd_kind);
    ASSERT_EQ_INT(-1, oq_unit(b)->reclaim_tile_x);
    ASSERT(mana >= (int32_t)(fd->energy * 0.9f));
    ASSERT(mana <= (int32_t)(fd->energy * 1.1f) + 1);

    /* A hall of ours, swept, gives its build cost back. */
    ((UnitDef *)Units_GetDef(OQ_HALL))->build_cost = 400;
    int hall = Units_Spawn(OQ_HALL, 1, 0, fx + 8, fy + 96);
    ASSERT(hall >= 0);
    Economy_SpendAvailable(&w->economy, 1, 1.0e9f);
    Units_SelectSingle(b);
    Units_CommandReclaimSelected(hall);
    ASSERT_EQ_INT(UNIT_CMD_RECLAIM, oq_unit(b)->cmd_kind);
    ASSERT_EQ_INT(hall, oq_unit(b)->target);
    for (int t = 0; t < 6000 && oq_unit(hall)->alive == UNIT_ALIVE_ACTIVE; t++) oq_ticks(1);
    ASSERT(oq_unit(hall)->alive != UNIT_ALIVE_ACTIVE);
    int32_t back = Economy_GetMana(&w->economy, 1);
    printf("(hall gave %d of 400) ", back);
    ASSERT(back >= 340);
    ASSERT(back <= 401);
    oq_end();
}

/* A live unit none of the three named, or -1: the one a raise made. */
static int oq_other_unit(int a, int b, int c) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && i != a && i != b && i != c) return i;
    return -1;
}

/* Each step a sweeper works on a body restarts its rot countdown
 * (legacy:32394), so a body that would rot before the work is done is
 * fresh when the sweep takes it. The shipped bodies hold no energy and
 * go at once, so this one is given some to make the work last. */
TEST(the_sweep_clears_a_corpse_and_keeps_it_from_rotting) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    /* 320 ticks to rot: longer than the walk, shorter than walk and work. */
    const int rot = 160;
    oq_sweep_defs(rot);
    FeatureDef *bd = (FeatureDef *)Features_GetByIndex(OQ_BODY);
    bd->energy = 200.0f;
    /* Room in the purse, so a payment would show. */
    Economy_SpendAvailable(&w->economy, 1, 500000.0f);
    const int tx = 60, tz = 60;
    const int32_t cx = tx * 16 + 8, cy = tz * 16 + 8;
    ASSERT(oq_body(1, cx, cy) >= 0);
    /* A second body nobody touches, the clock the sweep has to beat. */
    ASSERT(oq_body(1, cx, cy + 400) >= 0);
    int ci = oq_feature_on(w, tx, tz);
    ASSERT(ci >= 0);
    ASSERT_EQ_INT(OQ_BODY, (int)w->features[ci].global_idx);
    int32_t fx = 0, fy = 0;
    ASSERT_EQ_INT(0, Features_InstanceCentre(w, ci, &fx, &fy));
    ASSERT_EQ_INT(0, Terrain_IsWalkable(w, cx, cy, 255));
    int b = Units_Spawn(OQ_BUILDER, 1, 0, cx + 192, cy);
    ASSERT(b >= 0);
    Units_SelectSingle(b);
    ASSERT_EQ_INT(1, Units_CommandReclaimFeatureSelected(fx, fy));
    ASSERT_EQ_INT(UNIT_CMD_RECLAIM, oq_unit(b)->cmd_kind);
    ASSERT_EQ_INT(tx, oq_unit(b)->reclaim_tile_x);
    const int work = (int)(bd->energy * FEATURE_SWEEP_TICKS_PER_ENERGY);
    int32_t mana0 = Economy_GetMana(&w->economy, 1);
    int at = 0, swept = 0, gone = 0, left = -1, lone_rots = 0;
    for (int t = 1; t <= 3000 && !gone; t++) {
        oq_ticks(1);
        if (!at && oq_unit(b)->anim_state == UNIT_ANIM_BUILDING) at = t;
        int now = oq_feature_on(w, tx, tz);
        if (now < 0) gone = t;
        else left = Features_InstanceDecomposeTicks(w, now);
        /* The work ends where the fade starts, not where the body goes. */
        if (!swept && now >= 0 && Features_InstanceSwept(w, now)) swept = t;
        int lone = oq_feature_on(w, tx, tz + 25);
        if (!lone_rots && (lone < 0 || Features_InstanceSinkTicks(w, lone) > 0))
            lone_rots = t;
    }
    printf("(at work %d, swept %d, gone %d, work %d, the other rots at %d, %d left) ",
           at, swept, gone, work, lone_rots, left);
    /* Swept, not raised: nobody stands up from the body. */
    ASSERT_EQ_INT(-1, oq_other_unit(b, -1, -1));
    ASSERT(at > 0);
    ASSERT(swept > 0 && gone > swept);
    ASSERT(swept - at >= work - 1);
    ASSERT(lone_rots > at && lone_rots < swept);
    ASSERT(left >= rot * 2 - 2);
    ASSERT_EQ_INT(1, Terrain_IsWalkable(w, cx, cy, 255));
    ASSERT_EQ_INT(UNIT_CMD_NONE, oq_unit(b)->cmd_kind);
    ASSERT_EQ_INT(-1, oq_unit(b)->reclaim_tile_x);
    ASSERT(Economy_GetMana(&w->economy, 1) - mana0 >= 199);

    /* A body with no energy, as every shipped one, is swept the tick the
     * work starts and pays nothing. */
    bd->energy = 0.0f;
    ASSERT(oq_body(1, cx, cy) >= 0);
    ASSERT_EQ_INT(1, Units_CommandReclaimFeatureSelected(fx, fy));
    mana0 = Economy_GetMana(&w->economy, 1);
    at = 0;
    swept = 0;
    for (int t = 1; t <= 600 && !swept; t++) {
        oq_ticks(1);
        if (!at && oq_unit(b)->anim_state == UNIT_ANIM_BUILDING) at = t;
        int now = oq_feature_on(w, tx, tz);
        if (now >= 0 && Features_InstanceSwept(w, now)) swept = t;
    }
    printf("(no energy: at work %d, swept %d) ", at, swept);
    ASSERT(at > 0);
    ASSERT(swept > 0);
    ASSERT(swept - at <= 1);
    ASSERT_EQ_INT(mana0, Economy_GetMana(&w->economy, 1));
    oq_end();
}

/* A body the selection can raise shows the revive cursor, the sweep armed
 * or not, and a plain click raises it (legacy:186695-186735). A unit that
 * cannot raise, no selection or unexplored ground shows none. */
TEST(the_revive_cursor_shows_over_a_body_the_selection_can_raise) {
    GameWorld *w = oq_world();
    ASSERT_NOT_NULL(w);
    oq_sweep_defs(0);
    UnitDef *kd = (UnitDef *)Units_GetDef(OQ_KING);
    kd->cap_flags |= UNIT_CAP_RESURRECT;
    kd->worker_time = 60.0f;
    kd->build_distance = 32;
    const int32_t cx = 60 * 16 + 8, cy = 60 * 16 + 8;
    int raiser = Units_Spawn(OQ_KING, 1, 0, cx + 110, cy);
    int ci = oq_body(2, cx, cy);
    int builder = Units_Spawn(OQ_BUILDER, 1, 0, cx + 110, cy + 60);
    int sword = Units_Spawn(OQ_SOLDIER, 1, 0, cx + 140, cy + 60);
    ASSERT(raiser >= 0 && ci >= 0 && builder >= 0 && sword >= 0);
    int32_t fx = 0, fy = 0;
    ASSERT_EQ_INT(0, Features_InstanceCentre(w, ci, &fx, &fy));
    /* The body is pointed at where it is drawn, lifted by the ground (#106). */
    const int32_t sy = oq_drawn_y(w, fx, fy, 0.0f);
    Units_SelectSingle(-1);
    ASSERT(InGame_HoverCursorAt(fx, sy) != HUD_CUR_REVIVE);
    Units_SelectSingle(raiser);
    ASSERT_EQ_INT(HUD_CUR_REVIVE, InGame_HoverCursorAt(fx, sy));
    ASSERT_EQ_INT(HUD_CUR_REVIVE, InGame_CommandCursorAt(HUD_CMD_CLEAR, fx, sy));
    ASSERT_EQ_INT(HUD_CMD_MOVE, InGame_CommandCursorAt(HUD_CMD_MOVE, fx, sy));

    /* A builder sweeps bodies but cannot raise them, and a soldier
     * clicked there with it walks there. */
    Units_SelectSingle(builder);
    ASSERT_EQ_INT(HUD_CMD_CLEAR, InGame_HoverCursorAt(fx, sy));
    ASSERT_EQ_INT(HUD_CMD_CLEAR, InGame_CommandCursorAt(HUD_CMD_CLEAR, fx, sy));
    Units_SelectAdd(sword);
    InGame_WorldClick(fx, sy, 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_RECLAIM, oq_unit(builder)->cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(sword)->cmd_kind);
    Units_CommandStopSelected();
    oq_ticks(1);
    Units_SelectAdd(raiser);
    ASSERT_EQ_INT(HUD_CUR_REVIVE, InGame_HoverCursorAt(fx, sy));

    /* A raiser of the body's own side sees it the same way. */
    Units_SetOwner(raiser, 2, 1);
    Units_SetLocalPlayer(2);
    Units_SelectSingle(raiser);
    Fog_Update(w, 2);
    ASSERT_EQ_INT(HUD_CUR_REVIVE, InGame_HoverCursorAt(fx, sy));
    Units_SetOwner(raiser, 1, 0);
    Units_SetLocalPlayer(1);

    /* Ground player 1 has not explored hides what lies there. */
    Units_SelectSingle(raiser);
    w->cfg.line_of_sight = 1;
    ASSERT_EQ_INT(0, Fog_Init(w));
    Fog_Update(w, 1);
    ASSERT_NOT_NULL(w->fog_layers[1]);
    ASSERT(w->fog_cell_px > 0);
    /* The body's ground falls on its picture row. */
    int32_t row = fy - Terrain_SampleHeight(w, fx, fy) / 2;
    uint8_t *cell = &w->fog_layers[1][(row / w->fog_cell_px) * w->fog_w + fx / w->fog_cell_px];
    *cell = TAK_FOG_UNEXPLORED;
    ASSERT_EQ_INT(TAK_FOG_UNEXPLORED, Fog_GroundStateAt(w, 1, fx, fy));
    ASSERT(InGame_HoverCursorAt(fx, sy) != HUD_CUR_REVIVE);
    *cell = TAK_FOG_VISIBLE;

    /* A plain click on the body raises it. */
    ASSERT_EQ_INT(HUD_CUR_REVIVE, InGame_HoverCursorAt(fx, sy));
    InGame_WorldClick(fx, sy, 0);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_CMD_RESURRECT, oq_unit(raiser)->cmd_kind);
    int raised = -1;
    for (int t = 0; t < 6000 && raised < 0; t++) {
        oq_ticks(1);
        raised = oq_other_unit(raiser, builder, sword);
    }
    printf("(raised by click as %d) ", raised);
    ASSERT(raised >= 0);
    ASSERT_EQ_INT(OQ_SOLDIER, (int)oq_unit(raised)->def_idx);
    ASSERT_EQ_INT(1, (int)oq_unit(raised)->player_id);
    oq_end();
}

/* Edge entry points run once per edge on a script that has them
 * (docs/notes/2026-09-09-cob-entry-points.md): StartBuilding (legacy:9435),
 * StopBuilding (legacy:236408, legacy:9290), StartMoving and StopMoving. */
TEST(cob_entry_points_fire_once) {
    ASSERT_NOT_NULL(oq_world());
    /* Each entry point returns at once, so its thread ends before the next tick. */
    static const uint32_t ret[] = { 0x10065000u };
    static const char *const edges[] = { "StartBuilding", "StopBuilding",
                                          "StartMoving", "StopMoving" };
    static const uint32_t at[] = { 0, 0, 0, 0 };
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(OQ_BUILDER, ret, 1, edges, at, 4));
    ASSERT_EQ_INT(0, Units_DebugSetDefScript(OQ_SOLDIER, ret, 1, edges, at, 4));
    /* A long build, so a second StartBuilding would have room to fire. */
    ((UnitDef *)Units_GetDef(OQ_HALL))->buildtime = 1000.0f;
    int b = Units_Spawn(OQ_BUILDER, 1, 0, OQ_CX - 200, OQ_CY);
    ASSERT(b >= 0);
    ASSERT_NOT_NULL(oq_unit(b)->cob);
    int frame = Units_BeginBuildingForUnit(b, OQ_HALL, OQ_CX, OQ_CY);
    ASSERT(frame >= 0);
    /* Nothing while it walks to the site. */
    int building = 0, walk = 0;
    for (int t = 0; t < 2400 && !building; t++) {
        oq_ticks(1);
        building = oq_unit(b)->anim_state == UNIT_ANIM_BUILDING;
        if (!building) {
            walk = t + 1;
            ASSERT_EQ_INT(0, Units_DebugScriptEventCount(b, UNIT_SCRIPT_EV_START_BUILDING));
        }
    }
    ASSERT(building);
    ASSERT(walk > 60);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(b, UNIT_SCRIPT_EV_START_BUILDING));
    ASSERT_EQ_INT(0, Units_DebugScriptEventCount(b, UNIT_SCRIPT_EV_STOP_BUILDING));
    oq_ticks(320);
    ASSERT_EQ_INT(UNIT_ANIM_BUILDING, (int)oq_unit(b)->anim_state);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(b, UNIT_SCRIPT_EV_START_BUILDING));
    ASSERT_EQ_INT(0, Units_DebugScriptEventCount(b, UNIT_SCRIPT_EV_STOP_BUILDING));
    /* Run it out: leaving the state fires one StopBuilding. */
    for (int t = 0; t < 7200 && oq_unit(b)->anim_state == UNIT_ANIM_BUILDING; t++)
        oq_ticks(1);
    ASSERT(oq_unit(b)->anim_state != UNIT_ANIM_BUILDING);
    ASSERT_EQ_INT(0, (int)oq_unit(frame)->under_construction);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(b, UNIT_SCRIPT_EV_START_BUILDING));
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(b, UNIT_SCRIPT_EV_STOP_BUILDING));

    /* A fresh walker, so the walk to the site does not count. */
    int m = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 240, OQ_CY + 240);
    ASSERT(m >= 0);
    ASSERT_NOT_NULL(oq_unit(m)->cob);
    oq_ticks(30);
    ASSERT_EQ_INT(0, Units_DebugScriptEventCount(m, UNIT_SCRIPT_EV_START_MOVING));
    Units_CommandMoveUnit(m, OQ_CX + 400, OQ_CY + 240);
    int moved = 0, stopped = 0;
    for (int t = 0; t < 3600 && !stopped; t++) {
        oq_ticks(1);
        if (oq_unit(m)->anim_state == UNIT_ANIM_MOVING) moved = 1;
        else if (moved) stopped = 1;
    }
    ASSERT(moved);
    ASSERT(stopped);
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(m, UNIT_SCRIPT_EV_START_MOVING));
    ASSERT_EQ_INT(1, Units_DebugScriptEventCount(m, UNIT_SCRIPT_EV_STOP_MOVING));
    oq_end();
}

/* Shining Hope's fleet, as seen in the original: a ship on its list's
 * attack takes no order, a stop among them, and keeps the list's target.
 * A Skiff's guard is the player's to end, and its list ends with it. */
TEST(a_mission_list_holds_its_attack_and_lets_a_guard_go) {
    ASSERT_NOT_NULL(oq_world());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int ship = Units_Spawn(OQ_BOW, 1, 0, OQ_CX, OQ_CY);
    int skiff = Units_Spawn(OQ_BOW, 1, 0, OQ_CX + 48, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 600, OQ_CY);
    int other = Units_Spawn(OQ_HELPER, 2, 1, OQ_CX - 300, OQ_CY);
    int barge = Units_Spawn(OQ_CARRIER, 1, 0, OQ_CX - 96, OQ_CY);
    ASSERT(ship >= 0 && skiff >= 0 && foe >= 0 && other >= 0 && barge >= 0);
    MissionOrders_NameUnit("YANKY", ship);
    ASSERT_EQ_INT(2, MissionOrders_Give(ship, "s, a TESTSWORD"));
    ASSERT_EQ_INT(2, MissionOrders_Give(skiff, "s, g YANKY"));
    MissionScript_Tick();
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, oq_unit(ship)->cmd_kind);
    ASSERT_EQ_INT(foe, oq_unit(ship)->target);
    ASSERT_EQ_INT(1, MissionOrders_Locked(ship));
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_STOP, ship, 0, 0, -1, -1, 0));
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_MOVE, ship, OQ_CX, OQ_CY + 200, -1, -1, 0));
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_RALLY, ship, OQ_CX, OQ_CY + 200, -1, -1,
                                TAK_CMD_ARG_QUEUE));
    /* A plain rally only sets the rally point, which is not an order. */
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_RALLY, ship, OQ_CX, OQ_CY + 200, -1, -1, 0));
    /* A pickup would order the ship to board, so the barge takes none. */
    ASSERT_EQ_INT(0, oq_command(TAK_CMD_LOAD, barge, 0, 0, ship, -1, 0));
    ASSERT(oq_unit(barge)->cmd_kind != UNIT_CMD_LOAD);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, oq_unit(ship)->cmd_kind);
    ASSERT_EQ_INT(foe, oq_unit(ship)->target);
    /* A target it took for itself goes back to the list's. */
    ASSERT_EQ_INT(1, Units_OrderAttack(ship, other));
    MissionScript_Tick();
    ASSERT_EQ_INT(foe, oq_unit(ship)->target);
    ASSERT_EQ_INT(UNIT_ATTACK_HELD, oq_unit(ship)->attack_explicit);

    ASSERT_EQ_INT(UNIT_CMD_GUARD, oq_unit(skiff)->cmd_kind);
    ASSERT_EQ_INT(ship, oq_unit(skiff)->target);
    ASSERT_EQ_INT(0, MissionOrders_Locked(skiff));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, skiff, OQ_CX, OQ_CY + 200, -1, -1, 0));
    MissionScript_Tick();
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(skiff)->cmd_kind);
    ASSERT_EQ_INT(0, MissionOrders_Running(skiff));

    /* An attack on a named unit is a plain attack in the original: it takes
     * the player's order, which ends the list. */
    int gun = Units_Spawn(OQ_BOW, 1, 0, OQ_CX, OQ_CY + 96);
    ASSERT(gun >= 0);
    MissionOrders_NameUnit("FOEONE", foe);
    ASSERT_EQ_INT(2, MissionOrders_Give(gun, "s, a FOEONE"));
    MissionScript_Tick();
    ASSERT_EQ_INT(foe, oq_unit(gun)->target);
    ASSERT_EQ_INT(0, MissionOrders_Locked(gun));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, gun, OQ_CX, OQ_CY + 300, -1, -1, 0));
    MissionScript_Tick();
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(gun)->cmd_kind);
    ASSERT_EQ_INT(0, MissionOrders_Running(gun));

    /* With none of the type left the list is done and the ship is the
     * player's. */
    oq_kill(foe);
    MissionScript_Tick();
    ASSERT_EQ_INT(0, MissionOrders_Running(ship));
    ASSERT_EQ_INT(0, MissionOrders_Locked(ship));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_STOP, ship, 0, 0, -1, -1, 0));
    MissionScript_End();
    oq_end();
}

/* A list's guard keeps its unit from the computer player while the
 * charge lives. Once the charge is gone, before the guard or during it,
 * the unit is the computer's again. */
static void oq_list_guard_0(void) {
    ASSERT_NOT_NULL(oq_world());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int early = Units_Spawn(OQ_BOW, 2, 1, OQ_CX, OQ_CY);
    int late = Units_Spawn(OQ_BOW, 2, 1, OQ_CX, OQ_CY + 64);
    int gone = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 48, OQ_CY);
    int gate = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 48, OQ_CY + 64);
    ASSERT(early >= 0 && late >= 0 && gone >= 0 && gate >= 0);
    MissionOrders_NameUnit("GONE", gone);
    MissionOrders_NameUnit("GATE", gate);
    ASSERT_EQ_INT(1, MissionOrders_Give(early, "g GONE"));
    ASSERT_EQ_INT(1, MissionOrders_Give(late, "g GATE"));
    oq_kill(gone);
    MissionScript_Tick();
    ASSERT_EQ_INT(0, MissionOrders_Running(early));
    ASSERT_EQ_INT(0, MissionOrders_Holds(early));

    ASSERT_EQ_INT(UNIT_CMD_GUARD, oq_unit(late)->cmd_kind);
    oq_ticks(60);
    MissionScript_Tick();
    ASSERT_EQ_INT(1, MissionOrders_Holds(late));
    oq_kill(gate);
    MissionScript_Tick();
    ASSERT_EQ_INT(0, MissionOrders_Running(late));
    ASSERT_EQ_INT(0, MissionOrders_Holds(late));
    MissionScript_End();
    oq_end();
}

/* With its charge gone a guard's list goes on to its next step, held until
 * the list ends. A patrol after it keeps the unit, and a list given over a
 * guard leaves no hold behind. */
static void oq_list_guard_1(void) {
    ASSERT_NOT_NULL(oq_world());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int mover = Units_Spawn(OQ_BOW, 2, 1, OQ_CX, OQ_CY);
    int walker = Units_Spawn(OQ_BOW, 2, 1, OQ_CX, OQ_CY + 64);
    int swapped = Units_Spawn(OQ_BOW, 2, 1, OQ_CX, OQ_CY - 64);
    int gone = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 48, OQ_CY);
    int gate = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 48, OQ_CY - 64);
    ASSERT(mover >= 0 && walker >= 0 && swapped >= 0 && gone >= 0 && gate >= 0);
    MissionOrders_NameUnit("GONE", gone);
    MissionOrders_NameUnit("GATE", gate);
    ASSERT_EQ_INT(2, MissionOrders_Give(mover, "g GONE, m 64 60"));
    ASSERT_EQ_INT(3, MissionOrders_Give(walker, "g GONE, p 60 66, p 64 66"));
    ASSERT_EQ_INT(1, MissionOrders_Give(swapped, "g GATE"));
    MissionScript_Tick();
    ASSERT_EQ_INT(UNIT_CMD_GUARD, oq_unit(mover)->cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_GUARD, oq_unit(swapped)->cmd_kind);
    ASSERT_EQ_INT(1, MissionOrders_Give(swapped, "w 1"));

    oq_kill(gone);
    MissionScript_Tick();
    ASSERT_EQ_INT(1, MissionOrders_Running(mover));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(mover)->cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_PATROL, oq_unit(walker)->cmd_kind);
    int t = 0;
    for (; t < 1200 && (MissionOrders_Running(mover) ||
                        MissionOrders_Running(swapped)); t++) {
        if (MissionOrders_Running(mover))
            ASSERT_EQ_INT(1, MissionOrders_Holds(mover));
        oq_ticks(1);
        MissionScript_Tick();
    }
    ASSERT(t < 1200);
    ASSERT_EQ_INT(0, MissionOrders_Running(swapped));
    ASSERT_EQ_INT(0, MissionOrders_Holds(swapped));
    ASSERT_EQ_INT(0, MissionOrders_Holds(mover));
    ASSERT_EQ_INT(0, MissionOrders_Running(walker));
    ASSERT_EQ_INT(1, MissionOrders_Holds(walker));
    MissionScript_End();
    oq_end();
}

/* A guard that fights an enemy for its charge is still on its guard,
 * so the list keeps it from the computer player. */
static void oq_list_guard_2(void) {
    ASSERT_NOT_NULL(oq_world());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int guard = Units_Spawn(OQ_BOW, 2, 1, OQ_CX, OQ_CY);
    int gate = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX + 48, OQ_CY);
    int foe = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 200, OQ_CY);
    ASSERT(guard >= 0 && gate >= 0 && foe >= 0);
    MissionOrders_NameUnit("GATE", gate);
    ASSERT_EQ_INT(1, MissionOrders_Give(guard, "g GATE"));
    int fought = 0;
    for (int t = 0; t < 120; t++) {
        MissionScript_Tick();
        oq_ticks(1);
        if (oq_unit(guard)->cmd_kind == UNIT_CMD_ATTACK) fought = 1;
        ASSERT_EQ_INT(1, MissionOrders_Holds(guard));
    }
    ASSERT(fought);
    ASSERT_EQ_INT(1, MissionOrders_Running(guard));
    /* With the fight over it guards its charge again. */
    oq_kill(foe);
    for (int t = 0; t < 120; t++) {
        MissionScript_Tick();
        oq_ticks(1);
    }
    ASSERT_EQ_INT(UNIT_CMD_GUARD, oq_unit(guard)->cmd_kind);
    ASSERT_EQ_INT(gate, oq_unit(guard)->target);
    ASSERT_EQ_INT(1, MissionOrders_Holds(guard));
    MissionScript_End();
    oq_end();
}

/* An order that replaces the guard ends the list: a Ctrl order or a guard
 * of another unit. A Shift order waits behind the guard and a
 * front-of-queue one takes the guard up again after it, so the list holds,
 * a front-of-queue guard of another unit or two of them included. */
static void oq_list_guard_3(void) {
    ASSERT_NOT_NULL(oq_world());
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int yanky = Units_Spawn(OQ_BOW, 1, 0, OQ_CX, OQ_CY);
    int queued = Units_Spawn(OQ_BOW, 1, 0, OQ_CX + 48, OQ_CY);
    int front = Units_Spawn(OQ_BOW, 1, 0, OQ_CX - 48, OQ_CY);
    int kept = Units_Spawn(OQ_BOW, 1, 0, OQ_CX, OQ_CY - 48);
    int other = Units_Spawn(OQ_BOW, 1, 0, OQ_CX, OQ_CY + 48);
    int ahead = Units_Spawn(OQ_BOW, 1, 0, OQ_CX + 48, OQ_CY + 48);
    int twice = Units_Spawn(OQ_BOW, 1, 0, OQ_CX - 48, OQ_CY + 48);
    int buddy = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX - 96, OQ_CY);
    int pal = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 96, OQ_CY);
    ASSERT(yanky >= 0 && queued >= 0 && front >= 0 && kept >= 0 &&
           other >= 0 && ahead >= 0 && twice >= 0 && buddy >= 0 && pal >= 0);
    MissionOrders_NameUnit("YANKY", yanky);
    int guards[6] = { queued, front, kept, other, ahead, twice };
    for (int k = 0; k < 6; k++)
        ASSERT_EQ_INT(2, MissionOrders_Give(guards[k], "s, g YANKY"));
    MissionScript_Tick();
    for (int k = 0; k < 6; k++)
        ASSERT_EQ_INT(UNIT_CMD_GUARD, oq_unit(guards[k])->cmd_kind);
    const uint16_t ahead_arg = TAK_CMD_ARG_QUEUE | TAK_CMD_ARG_FRONT;
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_GUARD, ahead, 0, 0, buddy, -1, ahead_arg));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_GUARD, twice, 0, 0, buddy, -1, ahead_arg));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_GUARD, twice, 0, 0, pal, -1, ahead_arg));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, queued, OQ_CX, OQ_CY + 200, -1, -1,
                                TAK_CMD_ARG_QUEUE));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, front, OQ_CX, OQ_CY + 200, -1, -1,
                                TAK_CMD_ARG_QUEUE | TAK_CMD_ARG_FRONT));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_MOVE, kept, OQ_CX, OQ_CY + 200, -1, -1,
                                TAK_CMD_ARG_KEEP));
    ASSERT_EQ_INT(1, oq_command(TAK_CMD_GUARD, other, 0, 0, buddy, -1, 0));
    MissionScript_Tick();
    ASSERT_EQ_INT(UNIT_CMD_GUARD, oq_unit(queued)->cmd_kind);
    ASSERT_EQ_INT(1, MissionOrders_Running(queued));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(front)->cmd_kind);
    ASSERT_EQ_INT(1, MissionOrders_Running(front));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, oq_unit(kept)->cmd_kind);
    ASSERT_EQ_INT(0, MissionOrders_Running(kept));
    ASSERT_EQ_INT(0, MissionOrders_Running(other));
    ASSERT_EQ_INT(buddy, oq_unit(other)->target);
    ASSERT_EQ_INT(buddy, oq_unit(ahead)->target);
    ASSERT_EQ_INT(1, MissionOrders_Running(ahead));
    ASSERT_EQ_INT(pal, oq_unit(twice)->target);
    ASSERT_EQ_INT(UNIT_LEG_GUARD, oq_unit(twice)->legs[0].kind);
    ASSERT_EQ_INT(1, MissionOrders_Running(twice));
    MissionScript_End();
    oq_end();
}

/* A list's guard holds its unit while the charge lives and gives it back
 * once the charge is gone, a fight for the charge keeps it, and an order
 * that replaces the guard ends the list (legacy:228536-228553). */
TEST(a_list_guard_holds_while_its_charge_lives) {
    oq_list_guard_0();
    if (!_tf_current_failed) oq_list_guard_1();
    if (!_tf_current_failed) oq_list_guard_2();
    if (!_tf_current_failed) oq_list_guard_3();
}

/* A Killed that writes the death type it heard back as its corpse type,
 * and a HitByWeapon that keeps its four arguments in statics 0 to 3. */
static const uint32_t OQ_ECHO_SCRIPTS[] = {
    0x10022000u, 0x10022000u, 0x10022000u,
    0x10021002u, 2u, 0x10023002u, 1u,
    0x10021001u, 0u, 0x10065000u,
    0x10022000u, 0x10022000u, 0x10022000u, 0x10022000u,
    0x10021002u, 0u, 0x10023004u, 0u,  0x10021002u, 1u, 0x10023004u, 1u,
    0x10021002u, 2u, 0x10023004u, 2u,  0x10021002u, 3u, 0x10023004u, 3u,
    0x10021001u, 0u, 0x10065000u
};

static int oq_echo_scripts(int def) {
    static const char *const names[] = { "Killed", "HitByWeapon" };
    static const uint32_t offsets[] = { 0, 10 };
    int rc = Units_DebugSetDefScript(def, OQ_ECHO_SCRIPTS,
                                     (int)(sizeof OQ_ECHO_SCRIPTS / 4), names, offsets, 2);
    if (rc == 0) ((UnitDef *)Units_GetDef(def))->cob_script->num_static_vars = 4;   /* test-only */
    return rc;
}

/* The killing weapon's damagetype is the death type the scripts hear:
 * an explosion 3, fire 2, any other weapon 1 (legacy:250385-250402,
 * legacy:227142), and a death with no weapon 0. A frame killed so ends
 * at once. A hit that leaves the unit standing runs HitByWeapon with the
 * class, 400 toward the shot in the unit's frame in 256 steps, and the
 * damage (legacy:233822-233826, legacy:245338-245341). */
TEST(a_kill_tells_the_scripts_the_weapons_damage_type) {
    ASSERT_EQ_INT(UNIT_DEATH_CAUSE_EXPLOSION, Units_DeathCauseOf("Explosion"));
    ASSERT_EQ_INT(UNIT_DEATH_CAUSE_WEAPON, Units_DeathCauseOf("monster"));
    ASSERT_EQ_INT(UNIT_DEATH_CAUSE_NONE, Units_DeathCauseOf(NULL));
    ASSERT_NOT_NULL(oq_world());
    ASSERT_EQ_INT(0, oq_echo_scripts(OQ_SOLDIER));
    int a = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX, OQ_CY);
    int b = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 40, OQ_CY);
    int c = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 80, OQ_CY);
    int d = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 120, OQ_CY);
    int e = Units_Spawn(OQ_SOLDIER, 1, 0, OQ_CX + 160, OQ_CY);
    ASSERT(a >= 0 && b >= 0 && c >= 0 && d >= 0 && e >= 0);
    ((Unit *)oq_unit(d))->under_construction = 1;
    ASSERT_EQ_INT(a, Units_DebugKillHandleBy(a, "explosion"));
    ASSERT_EQ_INT(b, Units_DebugKillHandleBy(b, "fire"));
    ASSERT_EQ_INT(c, Units_DebugKillHandleBy(c, ""));
    ASSERT_EQ_INT(d, Units_DebugKillHandleBy(d, ""));
    ASSERT_EQ_INT(e, Units_DebugKillHandle(e));
    ASSERT_EQ_INT(3, (int)oq_unit(a)->corpse_type);
    ASSERT_EQ_INT(2, (int)oq_unit(b)->corpse_type);
    ASSERT_EQ_INT(1, (int)oq_unit(c)->corpse_type);
    ASSERT_EQ_INT(0, (int)oq_unit(e)->corpse_type);
    oq_ticks(1);
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, oq_unit(d)->alive);
    /* A fire shot from the south east that leaves its target standing. */
    UnitWeapon *wp = &((UnitDef *)Units_GetDef(OQ_CANNON))->weapons[0];   /* test-only */
    wp->damage = 40;
    wp->death_cause = UNIT_DEATH_CAUSE_FIRE;
    int foe = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX, OQ_CY + 300);
    int gun = Units_Spawn(OQ_CANNON, 1, 0, OQ_CX + 96, OQ_CY + 396);
    ASSERT(gun >= 0 && foe >= 0);
    ((Unit *)oq_unit(foe))->heading = 2.5f;   /* off every axis */
    Units_DebugSetAggro(gun, UNIT_AGGRO_PASSIVE);
    int hp = oq_unit(foe)->health;
    ASSERT_EQ_INT(1, Units_DebugFireAt(gun, 0, foe));
    for (int t = 0; t < 600 && oq_unit(foe)->health == hp; t++) oq_ticks(1);
    oq_ticks(1);
    const int32_t *s = oq_unit(foe)->cob->static_vars;
    ASSERT_NOT_NULL(s);
    ASSERT_EQ_INT(UNIT_DEATH_CAUSE_FIRE, s[0]);
    /* The way to the shot less the heading is step 133 of 256, give or
     * take the spot on the body the shot struck. */
    ASSERT(s[1] >= -398 && s[1] <= -396);
    ASSERT(s[2] >= -59 && s[2] <= -39);
    ASSERT_EQ_INT(hp - oq_unit(foe)->health, s[3]);
    /* A shot carries its weapon's type to the kill. */
    wp->damage = 1000;
    wp->death_cause = UNIT_DEATH_CAUSE_EXPLOSION;
    ASSERT_EQ_INT(1, Units_DebugFireAt(gun, 0, foe));
    for (int t = 0; t < 600 && oq_unit(foe)->alive == UNIT_ALIVE_ACTIVE; t++) oq_ticks(1);
    ASSERT_EQ_INT(UNIT_DEATH_CAUSE_EXPLOSION, (int)oq_unit(foe)->corpse_type);
    oq_end();
}

/* A body for a thrown piece: a torso with one face and a point with
 * none. Allocated, so the def frees it as it frees a bake. */
static int oq_gib_body(int def) {
    UnitDef *d = (UnitDef *)Units_GetDef(def);   /* test-only */
    UnitMesh *m = (UnitMesh *)tak_calloc(1, sizeof(UnitMesh));
    if (!d || !m) return -1;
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
    m->node_count = 2;
    m->nodes[0].parent = -1;
    strncpy(m->nodes[0].name, "torso", sizeof(m->nodes[0].name) - 1);
    m->nodes[1].parent = 0;
    strncpy(m->nodes[1].name, "emit", sizeof(m->nodes[1].name) - 1);
    return 0;
}

static int oq_stains(void) {
    int n = 0, count = 0;
    const GibStain *s = Gibs_Stains(&n, NULL);
    for (int i = 0; i < n; i++)
        if (s[i].argb) count++;
    return count;
}

static int oq_specks(void) {
    int n = 0, count = 0;
    const GibSpeck *g = Gibs_Specks(&n);
    for (int i = 0; i < n; i++)
        if (g[i].alive) count++;
    return count;
}

/* Pieces in the air, and the first one's height. */
static int oq_pieces(int *out_height) {
    int n = 0, count = 0;
    const GibPiece *p = Gibs_Pieces(&n);
    for (int i = 0; i < n; i++) {
        if (!p[i].alive) continue;
        if (out_height && count == 0) *out_height = (int)floorf(p[i].h);
        count++;
    }
    return count;
}

/* A QueryBlood that names the second piece. */
static uint32_t  g_oq_blood_code[] = { 0x10021001u, 1u, 0x10023002u, 0u, 0x10065000u };
static uint32_t  g_oq_blood_offsets[1];
static char      g_oq_query[] = "QueryBlood", g_oq_torso[] = "torso", g_oq_emit[] = "emit";
static char     *g_oq_blood_names[1] = { g_oq_query };
static char     *g_oq_blood_pieces[2] = { g_oq_torso, g_oq_emit };
static CobScript g_oq_blood_script;

static void oq_blood_script(int def) {
    memset(&g_oq_blood_script, 0, sizeof g_oq_blood_script);
    g_oq_blood_script.version = 6;
    g_oq_blood_script.code = g_oq_blood_code;
    g_oq_blood_script.num_code_words = 5;
    g_oq_blood_script.script_names = g_oq_blood_names;
    g_oq_blood_script.script_offsets = g_oq_blood_offsets;
    g_oq_blood_script.num_scripts = 1;
    g_oq_blood_script.num_pieces = 2;
    g_oq_blood_script.piece_names = g_oq_blood_pieces;
    ((UnitDef *)Units_GetDef(def))->cob_script = &g_oq_blood_script;   /* test-only */
}

/* An EXPLODE without bit 32 throws its piece, which falls to the ground
 * under it and goes there, from a flyer too. A piece kept to its picture
 * or with no faces throws nothing. Only a unit whose script answers
 * QueryBlood bleeds, in its three colours, and each speck stains the
 * ground (legacy:126192-126203). */
TEST(a_thrown_piece_falls_to_the_ground_and_its_blood_stains_it) {
    uint8_t rgb[3] = { 9, 9, 9 };
    ASSERT_EQ_INT(1, Gibs_ParseColor("  50,130 , 999", rgb));
    ASSERT(rgb[0] == 50 && rgb[1] == 130 && rgb[2] == 255);
    ASSERT_EQ_INT(0, Gibs_ParseColor("160 35", rgb));
    ASSERT_NOT_NULL(oq_world());
    static const uint8_t reds[3][3] = { { 160, 35, 0 }, { 170, 40, 0 }, { 180, 30, 5 } };
    memcpy(((UnitDef *)Units_GetDef(OQ_ARCHER))->blood_rgb, reds, sizeof reds);   /* test-only */
    oq_blood_script(OQ_ARCHER);
    ASSERT_EQ_INT(0, oq_gib_body(OQ_SOLDIER));
    ASSERT_EQ_INT(0, oq_gib_body(OQ_ARCHER));
    int v = Units_Spawn(OQ_SOLDIER, 2, 1, OQ_CX, OQ_CY);
    int red = Units_Spawn(OQ_ARCHER, 2, 1, OQ_CX + 200, OQ_CY);
    ASSERT(v >= 0 && red >= 0);
    ((Unit *)oq_unit(v))->flight_alt = 150.0f;   /* test-only */
    Units_DebugExplode(v, 0, 32);
    Units_DebugExplode(v, 1, 0);
    ASSERT_EQ_INT(0, oq_pieces(NULL));
    Units_DebugExplode(v, 0, 0);
    int h = 0, last = 0, t = 0;
    ASSERT_EQ_INT(1, oq_pieces(&h));
    ASSERT(h >= OQ_GROUND + 150);
    ASSERT_EQ_INT(0, oq_specks());
    for (; t < 600 && oq_pieces(&h) == 1; t++) {
        last = h;
        oq_ticks(1);
    }
    /* A fall of 150 px takes 98 ticks with no throw up at all. */
    ASSERT(t >= 98 && t < 200);
    ASSERT(last >= OQ_GROUND && last < OQ_GROUND + 8);
    Units_DebugExplode(red, 0, 0);
    const int sp = oq_specks();
    ASSERT(sp >= 10 && sp <= 14);
    oq_ticks(120);
    ASSERT_EQ_INT(0, oq_specks());
    ASSERT_EQ_INT(sp, oq_stains());
    int n = 0;
    const GibStain *s = Gibs_Stains(&n, NULL);
    for (int i = 0; i < n; i++) {
        if (!s[i].argb) continue;
        ASSERT_EQ_INT(OQ_GROUND, s[i].height);
        ASSERT(s[i].argb == 0xffa02300u || s[i].argb == 0xffaa2800u ||
               s[i].argb == 0xffb41e05u);
    }
    ((UnitDef *)Units_GetDef(OQ_ARCHER))->cob_script = NULL;   /* test-only */
    oq_end();
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    SDL_Init(0);
    TEST_SUITE("Build queues, rally points and queued orders");
    RUN(a_barracks_trains_on_after_a_patrol_order);
    RUN(a_barracks_trains_on_after_stop);
    RUN(a_barracks_trains_on_after_a_guard_order);
    RUN(a_barracks_at_the_unit_limit_waits_and_goes_on);
    RUN(a_type_at_its_total_allowed_is_not_made);
    RUN(a_soldier_another_builder_finished_goes_to_the_rally_point);
    RUN(a_soldier_carries_the_barracks_standing_orders);
    RUN(shift_adds_five_and_a_right_click_takes_the_last_first);
    RUN(ctrl_trains_without_end_until_a_click_cancels_it);
    RUN(the_held_keys_choose_how_many_a_build_button_sends);
    RUN(an_unfinished_barracks_holds_a_queue_only_when_allowed);
    RUN(a_shift_move_waits_behind_the_move_in_hand);
    RUN(a_shift_build_starts_when_the_one_before_is_done);
    RUN(shift_patrol_points_make_one_route);
    RUN(a_shift_click_queues_and_keeps_the_order_armed);
    RUN(a_click_on_open_ground_beside_a_unit_moves);
    RUN(a_gate_turns_and_its_doorway_turns_with_it);
    RUN(a_client_that_queues_orders_is_kept_from_an_older_room);
    RUN(a_frame_or_a_wall_is_never_selected_and_a_click_on_one_is_ground);
    RUN(a_click_beside_a_soldier_moves_the_rally);
    RUN(a_barracks_refuses_a_building_on_its_queue);
    RUN(a_soldier_lost_on_the_pad_is_not_trained_again);
    RUN(soldiers_with_no_orders_step_off_to_spots_of_their_own);
    RUN(a_drag_with_the_broom_clears_the_box);
    RUN(a_queued_move_carries_no_def);
    RUN(ctrl_changes_the_order_in_hand_and_keeps_the_queue);
    RUN(a_cancelled_frame_frees_its_site);
    RUN(a_move_queued_after_a_patrol_keeps_the_route_whole);
    RUN(a_shift_click_on_a_frame_queues_the_help);
    RUN(two_builders_finish_a_frame_in_half_the_time_for_the_same_mana);
    RUN(a_monarch_helps_a_frame_it_could_not_start);
    RUN(a_limited_builder_does_not_help_a_frame_off_its_list);
    RUN(a_limited_builder_helps_a_frame_on_its_list);
    RUN(a_builder_does_not_help_an_allys_frame);
    RUN(the_hammer_shows_only_for_a_helper_that_could_build_it);
    RUN(the_heal_cursor_shows_over_a_damaged_unit_a_walker_could_mend);
    RUN(a_frame_nobody_selected_can_help_shows_no_select_hand);
    RUN(a_click_on_a_frame_sends_the_helpers_and_walks_the_rest);
    RUN(a_guard_helps_its_builder_build_and_guards_again);
    RUN(a_guard_mends_its_charge_and_joins_its_repairs);
    RUN(a_guard_keeps_its_distance_from_a_building);
    RUN(ctrl_d_self_destructs_a_building_and_again_calls_it_off);
    RUN(a_cloaked_unit_hides_until_an_enemy_comes_near_or_it_fires);
    RUN(a_cloak_short_of_mana_comes_out_and_waits);
    RUN(a_builder_goes_round_a_ridge_as_a_move_does);
    RUN(a_repairer_goes_round_a_ridge_as_a_move_does);
    RUN(a_builder_walking_out_of_a_pocket_keeps_its_frame);
    RUN(a_builder_closes_a_gap_in_a_row_from_its_own_side);
    RUN(a_dequeue_takes_a_builders_build_orders_of_the_def);
    RUN(a_right_click_on_a_builders_button_drops_that_kind);
    RUN(a_right_click_drops_the_hall_in_hand_and_leaves_its_frame);
    RUN(a_frames_create_waits_until_it_is_finished);
    RUN(the_shift_overlay_plans_a_mixed_queue);
    RUN(a_patrol_in_hand_closes_through_its_start);
    RUN(the_shift_overlay_shows_a_barracks_rally);
    RUN(the_shift_overlay_hides_where_an_unseen_target_is);
    RUN(the_shift_overlay_draws_only_while_shift_is_held);
    RUN(the_shift_overlay_hides_a_dying_target_in_the_fog);
    RUN(queued_ghosts_settle_a_bounded_number_a_frame);
    RUN(a_flyer_is_picked_where_it_is_drawn_in_both_views);
    RUN(only_a_weapon_that_can_take_a_flyer_attacks_it);
    RUN(ctrl_z_selects_every_unit_of_a_type_the_selection_holds);
    RUN(ctrl_letters_select_by_category_and_ctrl_a_takes_all);
    RUN(m_on_a_box_drag_leaves_the_monarch_out);
    RUN(ctrl_shift_digit_adds_a_group_to_the_selection);
    RUN(ctrl_u_selects_your_units_in_the_view);
    RUN(ctrl_on_a_builders_unit_button_summons_without_end);
    RUN(ctrl_through_both_clicks_summons_without_end);
    RUN(a_shift_click_queues_a_summons_and_nothing_goes_behind_it);
    RUN(a_right_click_ends_a_summons_without_end);
    RUN(a_summons_waits_for_a_unit_on_its_spot_and_ends_on_a_building);
    RUN(a_summons_gives_up_on_a_spot_a_unit_keeps);
    RUN(a_summons_of_flyers_goes_on_without_end);
    RUN(ctrl_on_a_buildings_button_places_it_once);
    RUN(a_summon_is_placed_where_a_soldier_stands);
    RUN(a_summon_waits_for_the_soldier_on_its_spot);
    RUN(a_shift_summons_on_the_frame_in_hand_waits_for_it);
    RUN(a_summons_on_a_spot_its_last_one_keeps_gives_up);
    RUN(a_summons_on_a_building_is_refused_at_once);
    RUN(a_summons_frame_never_goes_up_on_a_unit);
    RUN(a_summons_from_far_off_counts_its_looks_from_reach);
    RUN(a_summons_its_builder_cannot_reach_gives_up);
    RUN(the_ghost_of_a_summons_is_green_over_a_soldier);
    RUN(a_summons_snaps_to_its_move_class_footprint);
    RUN(the_computers_summons_site_is_one_no_unit_stands_on);
    RUN(a_flyer_in_the_air_stands_on_no_site);
    RUN(a_summons_under_a_flyer_in_the_air_goes_up_at_once);
    RUN(a_build_order_puts_up_no_frame_until_its_builder_arrives);
    RUN(a_site_nobody_has_begun_blocks_nobody);
    RUN(a_second_builder_sent_to_a_site_joins_the_first);
    RUN(a_builder_standing_on_its_site_steps_off_to_raise_it);
    RUN(a_wide_builder_standing_on_a_small_site_steps_off_to_raise_it);
    RUN(a_building_waits_for_a_soldier_on_its_site);
    RUN(a_builder_whose_walk_ends_out_of_reach_drops_the_order);
    RUN(a_summons_is_not_started_from_afar_when_its_spot_clears);
    RUN(the_mana_pool_follows_the_units_that_hold_it);
    RUN(a_dead_monarch_leaves_no_mana_in_the_pool);
    RUN(a_lodestone_earns_from_the_whole_site_or_not_at_all);
    RUN(a_caster_starts_with_no_mana_of_its_own);
    RUN(finishing_a_building_raises_the_cap_and_not_the_mana);
    RUN(a_frame_left_alone_waits_then_decays_and_pays_back);
    RUN(a_starved_build_slows_but_never_rots);
    RUN(healing_spends_mana_over_time);
    RUN(a_builder_repairs_a_swordsman_in_its_build_time);
    RUN(a_starved_factory_still_builds_only_slower);
    RUN(a_builder_whose_frame_dies_drops_the_order);
    RUN(an_allied_unit_is_not_an_attack_target);
    RUN(the_sweep_takes_only_a_building_we_own);
    RUN(reclaim_clears_feature_and_pays_mana);
    RUN(the_sweep_clears_a_corpse_and_keeps_it_from_rotting);
    RUN(the_revive_cursor_shows_over_a_body_the_selection_can_raise);
    RUN(cob_entry_points_fire_once);
    RUN(a_mission_list_holds_its_attack_and_lets_a_guard_go);
    RUN(a_list_guard_holds_while_its_charge_lives);
    RUN(a_kill_tells_the_scripts_the_weapons_damage_type);
    RUN(a_thrown_piece_falls_to_the_ground_and_its_blood_stains_it);
    TEST_REPORT();
}
