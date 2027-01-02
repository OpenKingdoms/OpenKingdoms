/*
 * test_mission_script.c -- a mission's order lists and its map script,
 * against a unit store of the test's own.
 *
 * With no argument it needs nothing but itself. With --data it loads
 * the first mission's script from the install and plays it.
 */

#include "test_framework.h"
#include "tak_mission_script.h"
#include "tak_cob.h"
#include "tak_cob_vm.h"
#include "tak_hpi.h"
#include "tak_memory.h"
#include "tak_sim_hash.h"
#include "tak_unit.h"
#include "tak_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef TAK_GAME_DIR
#define TAK_GAME_DIR "C:/GOG Games/Total Annihilation Kingdoms"
#endif
#ifndef TAK_DATA_DIR
#define TAK_DATA_DIR "data/extracted"
#endif

/* ── the unit store ───────────────────────────────────────────────── */

#define MOCK_DEFS  32
#define MOCK_UNITS 96

static UnitDef g_defs[MOCK_DEFS];
static int g_def_count;
static Unit g_units[MOCK_UNITS];
static int g_unit_count;
static uint32_t g_next_id;
static int g_move_calls, g_attack_calls, g_patrol_calls, g_kill_calls, g_selfd_calls;
static int g_leg_calls, g_last_leg_kind, g_ground_calls;
static int32_t g_last_leg_x, g_last_leg_y;
static int32_t g_leg_x[8], g_leg_y[8];   /* the legs given, in order */
static int g_last_move_handle, g_last_attack_handle, g_last_attack_target;
static int32_t g_last_move_x, g_last_move_y;
static int g_factory_orders, g_factory_left;

static void mock_reset(void) {
    memset(g_defs, 0, sizeof(g_defs));
    memset(g_units, 0, sizeof(g_units));
    g_def_count = g_unit_count = 0;
    g_next_id = 1;
    g_move_calls = g_attack_calls = g_patrol_calls = g_kill_calls = g_selfd_calls = 0;
    g_leg_calls = g_last_leg_kind = g_ground_calls = 0;
    g_last_leg_x = g_last_leg_y = 0;
    memset(g_leg_x, 0, sizeof g_leg_x);
    memset(g_leg_y, 0, sizeof g_leg_y);
    g_last_move_handle = g_last_attack_handle = g_last_attack_target = -1;
    g_factory_orders = 0;
    g_factory_left = 0;
}

static int mock_def(const char *name, float speed) {
    if (g_def_count >= MOCK_DEFS) { fputs("mock def store is full", stderr); exit(1); }
    UnitDef *d = &g_defs[g_def_count];
    strncpy(d->unitname, name, sizeof(d->unitname) - 1);
    d->max_velocity = speed;
    return g_def_count++;
}

const Unit *Units_GetActive(int *out_count) {
    if (out_count) *out_count = g_unit_count;
    return g_units;
}

int Units_FindDefByName(const char *unitname) {
    for (int i = 0; i < g_def_count; i++) {
        if (tak_stricmp(g_defs[i].unitname, unitname) == 0) return i;
    }
    return -1;
}

const UnitDef *Units_GetDef(int idx) {
    return (idx >= 0 && idx < g_def_count) ? &g_defs[idx] : NULL;
}

int Units_PlayerColorIndex(int player_id) {
    return player_id > 0 ? player_id - 1 : 0;
}

int Units_Spawn(int def_idx, int player_id, int team_color_idx,
                int32_t world_x, int32_t world_y) {
    (void)team_color_idx;
    if (g_unit_count >= MOCK_UNITS) { fputs("mock unit store is full", stderr); exit(1); }
    Unit *u = &g_units[g_unit_count];
    memset(u, 0, sizeof(*u));
    u->stable_id = g_next_id++;
    u->def_idx = (uint16_t)def_idx;
    u->player_id = (uint8_t)player_id;
    u->world_x = world_x;
    u->world_y = world_y;
    u->health = u->max_health = 100;
    u->alive = UNIT_ALIVE_ACTIVE;
    u->aggro_mode = UNIT_AGGRO_OFFENSIVE;
    u->target = -1;
    return g_unit_count++;
}

int Units_OrderMove(int handle, int32_t x, int32_t y) {
    g_move_calls++;
    g_last_move_handle = handle;
    g_last_move_x = x;
    g_last_move_y = y;
    g_units[handle].cmd_kind = UNIT_CMD_MOVE;
    g_units[handle].cmd_x = x;
    g_units[handle].cmd_y = y;
    return 1;
}

static int g_hunt_calls;
static int32_t g_hunt_x, g_hunt_y;

int Units_OrderHunt(int handle, int32_t x, int32_t y) {
    g_hunt_calls++;
    g_hunt_x = x;
    g_hunt_y = y;
    g_units[handle].cmd_kind = UNIT_CMD_PATROL;
    return 1;
}

int Units_OrderPatrol(int handle, int32_t x, int32_t y) {
    g_patrol_calls++;
    if (g_units[handle].under_construction) return 0;
    g_units[handle].cmd_kind = UNIT_CMD_PATROL;
    g_units[handle].cmd_x = x;
    g_units[handle].cmd_y = y;
    return 1;
}

int Units_OrderLeg(int handle, const UnitMoveLeg *leg, int queued) {
    (void)queued;
    g_leg_calls++;
    if (g_units[handle].under_construction) return 0;
    g_last_leg_kind = leg->kind;
    g_last_leg_x = leg->x;
    g_last_leg_y = leg->y;
    if (g_leg_calls <= 8) {
        g_leg_x[g_leg_calls - 1] = leg->x;
        g_leg_y[g_leg_calls - 1] = leg->y;
    }
    return 1;
}

int Units_OrderUnload(int handle, int32_t x, int32_t y) {
    return Units_OrderMove(handle, x, y);
}

int Units_OrderAttackGround(int handle, int32_t x, int32_t y) {
    if (g_defs[g_units[handle].def_idx].num_weapons <= 0) return 0;
    g_ground_calls++;
    g_units[handle].cmd_kind = UNIT_CMD_ATTACK_GROUND;
    g_units[handle].cmd_x = x;
    g_units[handle].cmd_y = y;
    return 1;
}

int Units_OrderAttackHeld(int handle, int target) {
    g_attack_calls++;
    g_last_attack_handle = handle;
    g_last_attack_target = target;
    g_units[handle].cmd_kind = UNIT_CMD_ATTACK;
    g_units[handle].target = (int16_t)target;
    g_units[handle].attack_explicit = UNIT_ATTACK_HELD;
    return 1;
}

int Units_OrderGuard(int handle, int target) {
    g_units[handle].cmd_kind = UNIT_CMD_GUARD;
    g_units[handle].target = (int16_t)target;
    return 1;
}

int Units_OrderSetAggro(int handle, int aggro_mode) {
    g_units[handle].aggro_mode = (uint8_t)aggro_mode;
    return 1;
}

int Units_OrderCloak(int handle, int on) {
    g_units[handle].cloak_want = (uint8_t)(on != 0);
    return 1;
}

int Units_BoardAtOnce(int rider, int carrier) {
    g_units[rider].alive = UNIT_ALIVE_TRANSPORTED;
    g_units[rider].carried_by = (int16_t)carrier;
    return 1;
}

int Units_CanAttackTarget(int handle, int target) {
    (void)handle; (void)target;
    return 1;
}

/* Seat 10 is a mission's neutral seat: an enemy no seat fights. A
 * cloaked unit is seen by its own side alone. */
int Units_PlayersAreEnemies(int a, int b) { return a != b; }
int Units_HoldsFireOn(int a, int b) { return a != b && b == 10; }
int Units_SideSees(int player_id, int handle) {
    return !g_units[handle].cloaked || g_units[handle].player_id == player_id;
}

/* Every footprint is 2x2 here and no building comes up. */
void Units_MissionPlacePoint(int def_idx, int corner, int32_t *x, int32_t *y) {
    (void)def_idx;
    if (corner) { *x += 16; *y += 16; }
}

int Units_FactoryEnqueue(int factory, int def) {
    (void)factory; (void)def;
    g_factory_orders++;
    return 0;
}

/* What is still to make of a run. */
int Units_FactoryQueuedCountForDef(int factory, int def) {
    (void)factory; (void)def;
    return g_factory_left;
}

int Units_OrderBuild(int builder, int def, int32_t x, int32_t y, int facing,
                     int endless) {
    (void)def; (void)x; (void)y; (void)facing; (void)endless;
    g_units[builder].cmd_kind = UNIT_CMD_BUILD;
    return 1;
}

int Units_DebugKillHandle(int handle) {
    g_kill_calls++;
    g_units[handle].alive = UNIT_ALIVE_DEAD;
    return 0;
}

int Units_SelfDestructNow(int handle) {
    g_selfd_calls++;
    if (g_units[handle].under_construction) return -1;
    g_units[handle].alive = UNIT_ALIVE_DEAD;
    return handle;
}

void Units_SetHealthPercent(int handle, int pct) {
    g_units[handle].health = g_units[handle].max_health * pct / 100;
}

int Units_GetMana(int handle, float *cur, float *max) {
    (void)handle;
    if (cur) *cur = 0.0f;
    if (max) *max = 0.0f;
    return 0;
}

void Units_DebugSetMana(int handle, float value) { (void)handle; (void)value; }

int Units_SetAttackPercent(int handle, int pct) { g_units[handle].attack_pct = (uint16_t)pct; return 1; }
int Units_SetArmorPercent(int handle, int pct) { g_units[handle].armor_pct = (uint16_t)pct; return 1; }

int Units_Capture(int handle, int player_id) {
    g_units[handle].player_id = (uint8_t)player_id;
    return handle;
}

int Units_IsUnderConstruction(int handle) { (void)handle; return 0; }

/* The unit gets where it was going, or its target dies, as the engine
 * would have it after a while. */
static void mock_arrive(int handle) {
    Unit *u = &g_units[handle];
    if (u->cmd_kind == UNIT_CMD_MOVE) {
        u->world_x = u->cmd_x;
        u->world_y = u->cmd_y;
    }
    u->cmd_kind = UNIT_CMD_NONE;
}

static void ticks(int n) {
    for (int i = 0; i < n; i++) MissionScript_Tick();
}

/* ── order lists ──────────────────────────────────────────────────── */

TEST(a_list_is_worked_through_one_order_at_a_time) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int u = Units_Spawn(sword, 2, 1, 100, 100);
    ASSERT_EQ_INT(3, MissionOrders_Give(u, "w 2, m 10 20, o 1, m 30 40,"));
    ASSERT_EQ_INT(1, MissionOrders_Running(u));
    /* The computer player may not use it while the list runs, nor may
     * its player select it (legacy:228749). */
    ASSERT_EQ_INT(1, MissionOrders_Holds(u));
    ASSERT_EQ_INT(0, MissionOrders_Selectable(u));
    /* o 1 is the standing orders, set as the list is read. */
    ASSERT_EQ_INT(UNIT_AGGRO_DEFENSIVE, (int)g_units[u].aggro_mode);

    /* Two seconds of nothing. */
    ticks(119);
    ASSERT_EQ_INT(0, g_move_calls);
    ticks(2);
    ASSERT_EQ_INT(1, g_move_calls);
    ASSERT_EQ_INT(160, g_last_move_x);
    ASSERT_EQ_INT(320, g_last_move_y);
    /* The move after it goes queued behind it, and the list waits until
     * the unit takes that one up, so it never stops at the point (D-018). */
    ASSERT_EQ_INT(1, g_leg_calls);
    ASSERT_EQ_INT(UNIT_LEG_MOVE, g_last_leg_kind);
    ASSERT_EQ_INT(480, g_last_leg_x);
    ASSERT_EQ_INT(640, g_last_leg_y);
    ticks(300);
    ASSERT_EQ_INT(1, g_move_calls);
    g_units[u].cmd_x = 480;
    g_units[u].cmd_y = 640;
    ticks(2);
    ASSERT_EQ_INT(1, g_leg_calls);
    /* The unit is whose it was. */
    ASSERT_EQ_INT(2, (int)g_units[u].player_id);
    /* The move it took up is not given again, which would clear its queue. */
    ASSERT_EQ_INT(1, g_move_calls);
    mock_arrive(u);
    ticks(2);
    ASSERT_EQ_INT(0, MissionOrders_Running(u));
    ASSERT_EQ_INT(0, MissionOrders_Holds(u));
    ASSERT_EQ_INT(1, MissionOrders_Selectable(u));
    ASSERT_EQ_INT(3, MissionOrders_DebugDone());

    /* Standing orders alone take nothing. A patrol or a self destruct
     * keeps the unit for good, and an `s` gives it back
     * (legacy:228755-228765, legacy:8911). */
    int v = Units_Spawn(sword, 2, 1, 300, 100);
    ASSERT_EQ_INT(0, MissionOrders_Give(v, "o 2"));
    ASSERT_EQ_INT(0, MissionOrders_Holds(v));
    ASSERT_EQ_INT(1, MissionOrders_Give(v, "p 5 5"));
    ticks(2);
    ASSERT_EQ_INT(0, MissionOrders_Running(v));
    ASSERT_EQ_INT(1, MissionOrders_Holds(v));
    ASSERT_EQ_INT(0, MissionOrders_Selectable(v));
    /* And through a save. */
    unsigned size = MissionScript_SaveSize();
    unsigned char *blob = (unsigned char *)malloc(size);
    ASSERT_NOT_NULL(blob);
    MissionScript_SaveState(blob);
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    ASSERT_EQ_INT(0, MissionOrders_Holds(v));
    ASSERT_EQ_INT(0, MissionScript_LoadState(blob, size));
    free(blob);
    ASSERT_EQ_INT(1, MissionOrders_Holds(v));
    ASSERT_EQ_INT(0, MissionOrders_Selectable(v));
    ASSERT_EQ_INT(2, MissionOrders_Give(v, "w 1, s"));
    ticks(30);
    ASSERT_EQ_INT(1, MissionOrders_Holds(v));
    ticks(40);
    ASSERT_EQ_INT(0, MissionOrders_Holds(v));
    ASSERT_EQ_INT(1, MissionOrders_Selectable(v));
    /* An `s` first hands the unit to its player at once, as a script's
     * giants are given theirs, though the computer still waits for the
     * list's end (D-018). And through a save. */
    ASSERT_EQ_INT(2, MissionOrders_Give(v, "s, m 50 50"));
    ASSERT_EQ_INT(0, MissionOrders_Selectable(v));
    ticks(1);
    ASSERT_EQ_INT(1, MissionOrders_Holds(v));
    ASSERT_EQ_INT(1, MissionOrders_Selectable(v));
    size = MissionScript_SaveSize();
    blob = (unsigned char *)malloc(size);
    ASSERT_NOT_NULL(blob);
    MissionScript_SaveState(blob);
    ASSERT_EQ_INT(0, MissionScript_LoadState(blob, size));
    free(blob);
    ASSERT_EQ_INT(1, MissionOrders_Selectable(v));
    mock_arrive(v);
    ticks(2);

    /* A factory's run lasts until it is made, and the next waits for it
     * (legacy:9323-9328). */
    int keep = Units_Spawn(mock_def("ARAKEEP", 0.0f), 2, 1, 600, 600);
    ASSERT_EQ_INT(2, MissionOrders_Give(keep, "b ARASWORD 2, b ARASWORD 1"));
    g_factory_left = 1;
    ticks(3);
    ASSERT_EQ_INT(2, g_factory_orders);
    ASSERT_EQ_INT(1, MissionOrders_Holds(keep));
    g_factory_left = 0;
    ticks(3);
    ASSERT_EQ_INT(3, g_factory_orders);
    ASSERT_EQ_INT(0, MissionOrders_Holds(keep));

    /* A `d` is the self destruct's death, not a blow's (legacy:228524).
     * A frame refuses it, or a patrol of one point or more, and the list
     * lets the frame go. */
    int sd = Units_Spawn(sword, 2, 1, 400, 100);
    int fr[3];
    for (int k = 0; k < 3; k++) {
        fr[k] = Units_Spawn(sword, 2, 1, 400, 300 + 200 * k);
        g_units[fr[k]].under_construction = 1;
    }
    int kills = g_kill_calls;
    ASSERT_EQ_INT(2, MissionOrders_Give(sd, "w 1, d"));
    ASSERT_EQ_INT(2, MissionOrders_Give(fr[0], "w 1, d"));
    ASSERT_EQ_INT(1, MissionOrders_Give(fr[1], "p 20 20"));
    ASSERT_EQ_INT(2, MissionOrders_Give(fr[2], "p 20 20, p 30 30"));
    ticks(80);
    ASSERT_EQ_INT(2, g_selfd_calls);
    ASSERT_EQ_INT(kills, g_kill_calls);
    ASSERT_EQ_INT(UNIT_ALIVE_ACTIVE, (int)g_units[fr[0]].alive);
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(UNIT_CMD_NONE, (int)g_units[fr[k]].cmd_kind);
        ASSERT_EQ_INT(0, MissionOrders_Running(fr[k]));
        ASSERT_EQ_INT(0, MissionOrders_Holds(fr[k]));
    }
    MissionScript_End();
}

TEST(a_wait_ends_early_when_an_enemy_comes_near) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int guard = Units_Spawn(sword, 2, 1, 1600, 1600);
    int foe = Units_Spawn(sword, 1, 0, 100, 100);
    int friend_ = Units_Spawn(sword, 2, 1, 1600, 1616);
    (void)friend_;
    ASSERT_EQ_INT(2, MissionOrders_Give(guard, "w 3600 30, m 5 5"));
    /* A neutral seat's unit, and an enemy its side cannot see, are
     * nothing to it (legacy:20511-20520). */
    int deer = Units_Spawn(sword, 10, 9, 1600 + 64, 1600);
    int spy = Units_Spawn(sword, 1, 0, 1600, 1600 + 64);
    g_units[spy].cloaked = 1;
    ticks(600);
    ASSERT_EQ_INT(0, g_move_calls);
    g_units[deer].alive = UNIT_ALIVE_DEAD;
    g_units[spy].alive = UNIT_ALIVE_DEAD;
    /* Thirty squares is 480 pixels. */
    g_units[foe].world_x = 1600 - 600;
    g_units[foe].world_y = 1600;
    ticks(60);
    ASSERT_EQ_INT(0, g_move_calls);
    g_units[foe].world_x = 1600 - 400;
    ticks(16);
    ASSERT_EQ_INT(1, g_move_calls);
    ASSERT_EQ_INT(guard, g_last_move_handle);
    MissionScript_End();
}

/* `ma` is an attack move, seen in the original: it heads for its point, a
 * run of them goes in sequence, and the unit is handed back at the end. */
TEST(an_ma_order_is_an_attack_move_to_its_point) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int u = Units_Spawn(sword, 2, 1, 100, 100);
    g_hunt_calls = 0;
    MissionOrders_Give(u, "ma 63 46, ma 146 104,");
    ticks(1);
    ASSERT_EQ_INT(0, g_move_calls);
    ASSERT_EQ_INT(1, g_hunt_calls);
    ASSERT_EQ_INT(63 * 16, g_hunt_x);
    ASSERT_EQ_INT(46 * 16, g_hunt_y);
    /* Idle a tick after a repair on the way is not the end of the step. */
    g_units[u].cmd_kind = UNIT_CMD_NONE;
    g_units[u].post_set = UNIT_POST_WORK;
    ticks(2);
    ASSERT_EQ_INT(1, g_hunt_calls);
    g_units[u].post_set = UNIT_POST_NONE;
    ticks(2);
    ASSERT_EQ_INT(2, g_hunt_calls);
    ASSERT_EQ_INT(146 * 16, g_hunt_x);
    ASSERT_EQ_INT(104 * 16, g_hunt_y);
    mock_arrive(u);
    ticks(2);
    ASSERT_EQ_INT(0, MissionOrders_Running(u));
    ASSERT_EQ_INT(0, MissionOrders_Holds(u));
    MissionScript_End();
}

TEST(an_attack_on_a_type_hunts_every_one_of_it) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    int zombie = mock_def("TARZOM", 1.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int u = Units_Spawn(sword, 1, 0, 0, 0);
    int far_one = Units_Spawn(zombie, 2, 1, 900, 0);
    int near_one = Units_Spawn(zombie, 2, 1, 300, 0);
    int own = Units_Spawn(zombie, 1, 0, 10, 0);
    ASSERT_EQ_INT(2, MissionOrders_Give(u, "a TARZOM, m 1 1"));
    ticks(1);
    ASSERT_EQ_INT(near_one, g_last_attack_target);
    g_units[near_one].alive = UNIT_ALIVE_DEAD;
    mock_arrive(u);
    ticks(1);
    ASSERT_EQ_INT(far_one, g_last_attack_target);
    ASSERT_EQ_INT(0, g_move_calls);
    g_units[far_one].alive = UNIT_ALIVE_DEAD;
    mock_arrive(u);
    ticks(2);
    /* None left, its own side's never counted, and the list goes on. */
    ASSERT_EQ_INT(2, g_attack_calls);
    ASSERT_EQ_INT(1, g_move_calls);
    /* A place is fired on. A unit with no weapon skips it. */
    g_defs[sword].num_weapons = 1;
    g_defs[zombie].num_weapons = 0;
    ASSERT_EQ_INT(1, MissionOrders_Give(u, "a 10 20"));
    ASSERT_EQ_INT(2, MissionOrders_Give(own, "a 10 20, m 2 2"));
    ticks(2);
    ASSERT_EQ_INT(1, g_ground_calls);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK_GROUND, g_units[u].cmd_kind);
    ASSERT_EQ_INT(10 * 16, g_units[u].cmd_x);
    /* Once it has fired on a place it is the mission's for good
     * (legacy:228367, legacy:228671). */
    g_units[u].cmd_kind = UNIT_CMD_NONE;
    ticks(2);
    ASSERT_EQ_INT(0, MissionOrders_Running(u));
    ASSERT_EQ_INT(1, MissionOrders_Holds(u));
    ASSERT_EQ_INT(own, g_last_move_handle);
    ASSERT_EQ_INT(2 * 16, g_last_move_x);
    g_defs[sword].num_weapons = 0;
    MissionScript_End();
}

TEST(a_wait_for_attack_ends_when_the_named_unit_is_hurt) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int lord = Units_Spawn(sword, 2, 1, 0, 0);
    int guard = Units_Spawn(sword, 2, 1, 50, 0);
    MissionOrders_NameUnit("buri", lord);
    ASSERT_EQ_INT(2, MissionOrders_Give(guard, "wa buri, m 9 9"));
    ticks(200);
    ASSERT_EQ_INT(0, g_move_calls);
    g_units[lord].health -= 10;
    ticks(2);
    ASSERT_EQ_INT(1, g_move_calls);

    /* With no name it is the unit itself. */
    int lone = Units_Spawn(sword, 2, 1, 500, 0);
    ASSERT_EQ_INT(2, MissionOrders_Give(lone, "wa, m 7 7"));
    ticks(100);
    ASSERT_EQ_INT(1, g_move_calls);
    g_units[lone].health -= 1;
    ticks(2);
    ASSERT_EQ_INT(2, g_move_calls);
    ASSERT_EQ_INT(lone, g_last_move_handle);
    MissionScript_End();
}

/* A run of patrol points goes on the unit at once as one queued patrol,
 * as in the original, and the list gives it nothing after that (D-018). */
TEST(a_patrol_of_several_points_is_queued_on_the_unit_at_once) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int u = Units_Spawn(sword, 2, 1, 0, 0);
    ASSERT_EQ_INT(3, MissionOrders_Give(u, "p 10 0, p 10 10, p 0 10"));
    ticks(1);
    ASSERT_EQ_INT(1, g_patrol_calls);
    ASSERT_EQ_INT(160, g_units[u].cmd_x);
    ASSERT_EQ_INT(0, g_units[u].cmd_y);
    ASSERT_EQ_INT(2, g_leg_calls);
    ASSERT_EQ_INT(UNIT_LEG_PATROL, g_last_leg_kind);
    ASSERT_EQ_INT(160, g_leg_x[0]);
    ASSERT_EQ_INT(160, g_leg_y[0]);
    ASSERT_EQ_INT(0, g_leg_x[1]);
    ASSERT_EQ_INT(160, g_leg_y[1]);
    /* The route is the unit's from here: on a point or turning for the
     * next, it is given no order again. The list still holds it. */
    ASSERT_EQ_INT(0, MissionOrders_Running(u));
    ASSERT_EQ_INT(1, MissionOrders_Holds(u));
    g_units[u].world_x = 160;
    ticks(2);
    g_units[u].cmd_y = 160;
    g_units[u].world_y = 160;
    ticks(2);
    ASSERT_EQ_INT(1, g_patrol_calls);
    ASSERT_EQ_INT(2, g_leg_calls);
    /* A point the list repeats is queued as often as it is written. */
    int v = Units_Spawn(sword, 2, 1, 0, 0);
    ASSERT_EQ_INT(4, MissionOrders_Give(v, "p 10 0, p 20 0, p 20 0, p 30 0"));
    ticks(1);
    ASSERT_EQ_INT(2, g_patrol_calls);
    ASSERT_EQ_INT(5, g_leg_calls);
    ASSERT_EQ_INT(320, g_leg_x[2]);
    ASSERT_EQ_INT(320, g_leg_x[3]);
    ASSERT_EQ_INT(480, g_leg_x[4]);
    MissionScript_End();
}

/* ── the map script ───────────────────────────────────────────────── */

#define OP_PUSHC   0x10021001u
#define OP_PUSHL   0x10021002u
#define OP_PUSHS   0x10021004u
#define OP_ALLOC   0x10022000u
#define OP_POPS    0x10023004u
#define OP_POP     0x10024000u
#define OP_EQ      0x10055000u
#define OP_JF      0x10066000u
#define OP_RET     0x10065000u
#define OP_CMD     0x10073000u
#define OP_SET     0x10082000u
#define OP_GETARGS 0x10043000u

/* Start makes a hero and a box, a unit in the box brings a zombie with
 * orders, and the hero's death loses the mission: the shape of the
 * first mission's own script. */
static uint32_t g_code[] = {
    /* Start(where) */
    /*  0 */ OP_PUSHC, 0, OP_PUSHC, 72, OP_PUSHC, 172, OP_CMD, 0, 3, OP_POPS, 0,
    /* 11 */ OP_PUSHC, 3, OP_PUSHC, 10, OP_PUSHC, 10, OP_PUSHC, 20, OP_PUSHC, 20,
    /* 21 */ OP_CMD, 1, 5, OP_POP,
    /* 25 */ OP_PUSHC, 30, OP_PUSHS, 0, OP_PUSHC, 0, OP_PUSHC, 0, OP_PUSHC, 0,
    /* 35 */ OP_GETARGS, OP_POPS, 1,
    /* 38 */ OP_RET,
    /* TriggerHit(trigger, unit, player) */
    /* 39 */ OP_ALLOC, OP_ALLOC, OP_ALLOC,
    /* 42 */ OP_PUSHL, 2, OP_PUSHC, 0, OP_EQ, OP_JF, 67,
    /* 49 */ OP_PUSHC, 1, OP_PUSHC, 15, OP_PUSHC, 15, OP_CMD, 2, 3, OP_POPS, 2,
    /* 60 */ OP_PUSHS, 2, OP_CMD, 3, 1, OP_POP,
    /* 66 */ OP_RET,
    /* 67 */ OP_RET,
    /* UnitDestroyed(unit) */
    /* 68 */ OP_ALLOC,
    /* 69 */ OP_PUSHL, 0, OP_PUSHS, 0, OP_EQ, OP_JF, 81,
    /* 76 */ OP_PUSHC, 2, OP_PUSHC, 0, OP_SET,
    /* 81 */ OP_RET,
};

static void fabricate(CobScript *s) {
    static char *names[] = { "Start", "TriggerHit", "UnitDestroyed" };
    static uint32_t offsets[] = { 0, 39, 68 };
    static char *commands[] = { "create NPCEMEN", "SetTrigger", "create TARZOM",
                                "SetMission w 1, a NPCEMEN" };
    memset(s, 0, sizeof(*s));
    s->version = 6;
    s->num_static_vars = 3;
    s->code = g_code;
    s->num_code_words = (uint32_t)(sizeof(g_code) / sizeof(g_code[0]));
    s->script_names = names;
    s->script_offsets = offsets;
    s->num_scripts = 3;
    s->sound_names = commands;
    s->num_sound_names = 4;
}

TEST(a_map_script_creates_triggers_orders_and_calls_the_mission) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    int emen = mock_def("NPCEMEN", 1.0f);
    int zombie = mock_def("TARZOM", 1.0f);
    CobScript s;
    fabricate(&s);
    ASSERT_EQ_INT(0, MissionScript_BeginWith(&s, 1, 0));
    ASSERT_EQ_INT(1, MissionScript_HasScript());
    int mine = Units_Spawn(sword, 1, 0, 800, 800);
    ticks(1);

    /* Start: the hero for the first seat with the top-left cell of his
     * footprint at 72,172 (legacy:178380-178385), whose number the
     * script keeps, and a box from 10,10 to 20,20. */
    ASSERT_EQ_INT(2, g_unit_count);
    ASSERT_EQ_INT(emen, (int)g_units[1].def_idx);
    ASSERT_EQ_INT(1, (int)g_units[1].player_id);
    ASSERT_EQ_INT(72 * 16 + 16, g_units[1].world_x);
    ASSERT_EQ_INT(172 * 16 + 16, g_units[1].world_y);
    int32_t kept = 0, type = 0;
    ASSERT_EQ_INT(1, MissionScript_DebugStatic(0, &kept));
    ASSERT_EQ_INT(2, kept);
    /* A query with arguments takes its port first (legacy:306687). */
    ASSERT_EQ_INT(1, MissionScript_DebugStatic(1, &type));
    ASSERT_EQ_INT(emen + 1, type);
    int x, z, x2, z2, r;
    ASSERT_EQ_INT(1, MissionScript_DebugTrigger(3, &x, &z, &x2, &z2, &r));
    ASSERT_EQ_INT(10, x);
    ASSERT_EQ_INT(20, z2);
    ASSERT_EQ_INT(0, r);

    /* Outside the box nothing happens, inside it a zombie comes for
     * the second seat with orders, once. */
    ticks(30);
    ASSERT_EQ_INT(2, g_unit_count);
    g_units[mine].world_x = 15 * 16;
    g_units[mine].world_y = 12 * 16;
    ticks(2);
    ASSERT_EQ_INT(3, g_unit_count);
    ASSERT_EQ_INT(zombie, (int)g_units[2].def_idx);
    ASSERT_EQ_INT(2, (int)g_units[2].player_id);
    ASSERT_EQ_INT(1, MissionOrders_Running(2));
    ticks(120);
    ASSERT_EQ_INT(3, g_unit_count);
    ASSERT_EQ_INT(1, g_attack_calls);
    ASSERT_EQ_INT(2, g_last_attack_handle);
    ASSERT_EQ_INT(1, g_last_attack_target);

    /* A save taken here puts the same mission back. */
    uint32_t before = TAK_SimHash_Mission(TAK_SIM_HASH_SEED);
    unsigned size = MissionScript_SaveSize();
    ASSERT(size > 0);
    unsigned char *blob = (unsigned char *)malloc(size);
    ASSERT_NOT_NULL(blob);
    MissionScript_SaveState(blob);
    ASSERT_EQ_INT(0, MissionScript_BeginWith(&s, 1, 0));
    ASSERT(TAK_SimHash_Mission(TAK_SIM_HASH_SEED) != before);
    ASSERT_EQ_INT(0, MissionScript_LoadState(blob, size));
    ASSERT_EQ_INT((int)before, (int)TAK_SimHash_Mission(TAK_SIM_HASH_SEED));
    ASSERT_EQ_INT(-1, MissionScript_LoadState(blob, size - 5));
    ASSERT_EQ_INT(0, MissionScript_LoadState(blob, size));
    free(blob);
    /* Start does not run a second time over the restored state. */
    ticks(1);
    ASSERT_EQ_INT(3, g_unit_count);

    /* The hero dies and the script calls it lost. */
    ASSERT_EQ_INT(0, MissionScript_Verdict());
    g_units[1].alive = UNIT_ALIVE_DEAD;
    ticks(2);
    ASSERT_EQ_INT(-1, MissionScript_Verdict());
    MissionScript_End();
    ASSERT_EQ_INT(0, MissionScript_Active());
}

/* A hero aboard a transport has not died, and rides into a trigger like
 * anyone else: the events read only the live flag (legacy:177932,
 * legacy:178218-178250). */
TEST(a_unit_aboard_a_transport_is_still_in_the_mission) {
    mock_reset();
    mock_def("NPCEMEN", 1.0f);
    int zombie = mock_def("TARZOM", 1.0f);
    int boat = mock_def("VERTRANS", 1.0f);
    CobScript s;
    fabricate(&s);
    ASSERT_EQ_INT(0, MissionScript_BeginWith(&s, 1, 0));
    ticks(1);
    ASSERT_EQ_INT(1, g_unit_count);
    int ship = Units_Spawn(boat, 1, 0, 800, 800);
    int hero = 0;
    g_units[hero].alive = UNIT_ALIVE_TRANSPORTED;
    g_units[hero].carried_by = (int16_t)ship;
    g_units[hero].world_x = 800;
    g_units[hero].world_y = 800;
    ticks(2);
    ASSERT_EQ_INT(0, MissionScript_Verdict());

    int before = g_unit_count;
    g_units[hero].world_x = 15 * 16;
    g_units[hero].world_y = 12 * 16;
    ticks(2);
    ASSERT_EQ_INT(before + 1, g_unit_count);
    ASSERT_EQ_INT(zombie, (int)g_units[before].def_idx);

    g_units[hero].alive = UNIT_ALIVE_DEAD;
    ticks(2);
    ASSERT_EQ_INT(-1, MissionScript_Verdict());
    MissionScript_End();
}

/* `i` puts the unit aboard as the list is read, before any tick, and the
 * first unit of a name answers to it (legacy:228197-228238,
 * legacy:228557-228561). A wait runs out aboard and the rest of the list
 * holds until it is set down. */
TEST(a_board_order_is_at_once_and_the_list_waits_to_be_set_down) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    int boat = mock_def("ARAWAR", 1.0f);
    int tower = mock_def("ARAAT", 0.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin(NULL, 1, 0));
    int ship = Units_Spawn(boat, 1, 0, 800, 800);
    int rival = Units_Spawn(tower, 2, 1, 1600, 1600);
    int rider = Units_Spawn(sword, 1, 0, 820, 800);
    MissionOrders_NameUnit("han", ship);
    MissionOrders_NameUnit("HAN", rival);
    int steps = MissionOrders_Give(rider, "i han, w 1, m 10 20,");
    ASSERT_EQ_INT(UNIT_ALIVE_TRANSPORTED, (int)g_units[rider].alive);
    ASSERT_EQ_INT(ship, (int)g_units[rider].carried_by);
    ASSERT_EQ_INT(2, steps);

    ticks(200);
    ASSERT_EQ_INT(0, g_move_calls);
    ASSERT_EQ_INT(1, MissionOrders_Running(rider));

    /* The list, paused, goes through a save. */
    unsigned size = MissionScript_SaveSize();
    unsigned char *blob = (unsigned char *)malloc(size);
    ASSERT_NOT_NULL(blob);
    MissionScript_SaveState(blob);
    ASSERT_EQ_INT(0, MissionScript_LoadState(blob, size));
    free(blob);
    ticks(1);
    ASSERT_EQ_INT(0, g_move_calls);

    g_units[rider].alive = UNIT_ALIVE_ACTIVE;
    g_units[rider].carried_by = -1;
    ticks(2);
    ASSERT_EQ_INT(1, g_move_calls);
    ASSERT_EQ_INT(160, g_last_move_x);
    MissionScript_End();
}

/* UnitDestroyed(unit): won when the first seat's count reads 2 and the
 * unit's type number is 2, lost otherwise. */
static uint32_t g_code_going[] = {
    /*  0 */ OP_RET,
    /*  1 */ OP_ALLOC,
    /*  2 */ OP_PUSHC, 5, OP_PUSHC, 0, OP_PUSHC, 0, OP_PUSHC, 0, OP_PUSHC, 0,
    /* 12 */ OP_GETARGS, OP_PUSHC, 2, OP_EQ, OP_JF, 40,
    /* 18 */ OP_PUSHC, 30, OP_PUSHL, 0, OP_PUSHC, 0, OP_PUSHC, 0, OP_PUSHC, 0,
    /* 28 */ OP_GETARGS, OP_PUSHC, 2, OP_EQ, OP_JF, 40,
    /* 34 */ OP_PUSHC, 2, OP_PUSHC, 1, OP_SET,
    /* 39 */ OP_RET,
    /* 40 */ OP_PUSHC, 2, OP_PUSHC, 0, OP_SET,
    /* 45 */ OP_RET,
};

/* The seat's count falls only when a record is freed, so it still holds
 * the unit the event speaks of, and that unit's type outlives a save,
 * which wipes a dead slot's record (legacy:227287, legacy:227378,
 * legacy:178769-178775). */
TEST(unit_destroyed_reads_the_unit_it_speaks_of_through_a_save) {
    static char *names[] = { "Start", "UnitDestroyed" };
    static uint32_t offsets[] = { 0, 1 };
    mock_reset();
    mock_def("ARASWORD", 1.0f);
    int flag = mock_def("VERFLAG", 1.0f);
    CobScript s;
    memset(&s, 0, sizeof(s));
    s.version = 6;
    s.code = g_code_going;
    s.num_code_words = (uint32_t)(sizeof(g_code_going) / sizeof(g_code_going[0]));
    s.script_names = names;
    s.script_offsets = offsets;
    s.num_scripts = 2;
    ASSERT_EQ_INT(0, MissionScript_BeginWith(&s, 1, 0));
    int ship = Units_Spawn(flag, 1, 0, 100, 100);
    int other = Units_Spawn(flag, 1, 0, 200, 200);
    ASSERT(ship >= 0 && other >= 0);
    /* A finished wall is out of the count, as it leaves the original's at
     * its first update (legacy:236325-236326). */
    int wall = mock_def("VERWALL", 0.0f);
    g_defs[wall].is_feature = 1;
    ASSERT(Units_Spawn(wall, 1, 0, 300, 300) >= 0);
    ticks(2);
    g_units[ship].alive = UNIT_ALIVE_DEAD;

    unsigned size = MissionScript_SaveSize();
    unsigned char *blob = (unsigned char *)malloc(size);
    ASSERT_NOT_NULL(blob);
    MissionScript_SaveState(blob);
    g_units[ship].def_idx = 0;
    g_units[ship].player_id = 0;
    ASSERT_EQ_INT(0, MissionScript_LoadState(blob, size));
    free(blob);
    ticks(1);
    ASSERT_EQ_INT(1, MissionScript_Verdict());
    MissionScript_End();
}

/* Twenty of the player's units step into the box on one tick, and each
 * brings its zombie: the original runs every event call to its end as
 * it is made (legacy:178247, legacy:306094-306122), so sixteen thread
 * slots are never a limit on how many units a tick can hear. */
TEST(every_unit_that_steps_into_a_trigger_on_one_tick_is_heard) {
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    (void)mock_def("NPCEMEN", 1.0f);
    int zombie = mock_def("TARZOM", 1.0f);
    CobScript s;
    fabricate(&s);
    ASSERT_EQ_INT(0, MissionScript_BeginWith(&s, 1, 0));
    ticks(1);
    ASSERT_EQ_INT(1, g_unit_count);
    for (int i = 0; i < 20; i++) Units_Spawn(sword, 1, 0, 15 * 16, 12 * 16);
    /* A wall is never heard (legacy:226964-226966, legacy:178227-178228). */
    int wall = mock_def("TARWALL", 0.0f);
    g_defs[wall].is_feature = 1;
    Units_Spawn(wall, 1, 0, 15 * 16, 12 * 16);
    ticks(1);
    int zombies = 0;
    for (int i = 0; i < g_unit_count; i++) {
        if ((int)g_units[i].def_idx == zombie) zombies++;
    }
    printf("(%d zombies) ", zombies);
    ASSERT_EQ_INT(20, zombies);
    MissionScript_End();
}

/* ── the first mission's own script ───────────────────────────────── */

TEST(the_first_mission_makes_emen_and_loses_with_him) {
    tak_mem_init();
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, TAK_DATA_DIR));
    mock_reset();
    int sword = mock_def("ARASWORD", 1.0f);
    int emen = mock_def("NPCEMEN", 1.0f);
    mock_def("ARABROAD", 1.0f);
    mock_def("ARAARCH", 1.0f);
    mock_def("TARZOM", 1.0f);
    mock_def("NPCPEAS", 1.0f);
    mock_def("NPCBEG", 1.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin("takmission01_mt", 1, 0));
    ASSERT_EQ_INT(1, MissionScript_HasScript());
    int mine = Units_Spawn(sword, 1, 0, 69 * 16, 175 * 16);
    ticks(2);
    /* Nothing in the .ota places Emen. The script does, at 72,172. */
    ASSERT_EQ_INT(2, g_unit_count);
    ASSERT_EQ_INT(emen, (int)g_units[1].def_idx);
    ASSERT_EQ_INT(72 * 16 + 16, g_units[1].world_x);
    int x, z, x2, z2, r;
    ASSERT_EQ_INT(1, MissionScript_DebugTrigger(0, &x, &z, &x2, &z2, &r));
    ASSERT_EQ_INT(130, x);
    ASSERT_EQ_INT(76, z);
    ASSERT_EQ_INT(25, r);
    ASSERT_EQ_INT(1, MissionScript_DebugTrigger(1, &x, &z, &x2, &z2, &r));
    ASSERT_EQ_INT(112, x2);

    /* Reaching Abiad brings its five defenders and spends the trigger. */
    g_units[mine].world_x = 125 * 16;
    g_units[mine].world_y = 76 * 16;
    ticks(2);
    printf("(%d units after the town trigger) ", g_unit_count);
    ASSERT_EQ_INT(7, g_unit_count);
    ASSERT_EQ_INT(0, MissionScript_DebugTrigger(0, &x, &z, &x2, &z2, &r));

    g_units[1].alive = UNIT_ALIVE_DEAD;
    ticks(2);
    ASSERT_EQ_INT(-1, MissionScript_Verdict());
    MissionScript_End();
    VFS_Shutdown();
}

/* The third mission: Joreth reaches the spit, the ship comes in, he goes
 * aboard and is sailed to the northeast box, and that is the win. */
TEST(the_third_mission_is_won_with_joreth_aboard) {
    tak_mem_init();
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, TAK_DATA_DIR));
    mock_reset();
    int joreth = mock_def("NPCJOR2", 1.0f);
    int boat = mock_def("VERTRANS", 1.0f);
    mock_def("VERSCOUT", 1.0f);
    mock_def("ARAAT", 0.0f);
    mock_def("TARSPOUT", 1.0f);
    mock_def("ARANULL", 0.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin("takmission03_mt", 1, 0));
    ticks(2);
    int hero = -1, ship = -1;
    for (int i = 0; i < g_unit_count; i++) {
        if ((int)g_units[i].def_idx == joreth) hero = i;
        if ((int)g_units[i].def_idx == boat) ship = i;
    }
    ASSERT(hero >= 0 && ship >= 0);
    g_units[hero].world_x = 113 * 16;
    g_units[hero].world_y = 81 * 16;
    ticks(2);
    ASSERT_EQ_INT(122 * 16, g_last_move_x);
    ASSERT_EQ_INT(ship, g_last_move_handle);

    g_units[hero].alive = UNIT_ALIVE_TRANSPORTED;
    g_units[hero].carried_by = (int16_t)ship;
    ticks(2);
    printf("(aboard: verdict %d) ", MissionScript_Verdict());
    ASSERT_EQ_INT(0, MissionScript_Verdict());

    g_units[hero].world_x = 150 * 16;
    g_units[hero].world_y = 45 * 16;
    ticks(2);
    printf("(in the box: verdict %d) ", MissionScript_Verdict());
    ASSERT_EQ_INT(1, MissionScript_Verdict());
    MissionScript_End();
    VFS_Shutdown();
}

/* The sixth mission's script has an order list longer than a short name
 * and types it asks about by name. Whoever else falls, it is lost only
 * with its flagship and priestesses, whose type the event still reads
 * (legacy:227287, legacy:178769-178775). */
TEST(the_sixth_mission_is_lost_with_its_flagship_alone) {
    tak_mem_init();
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, TAK_DATA_DIR));
    mock_reset();
    int flag = mock_def("VERFLAG", 1.0f);
    mock_def("VERLIEGE", 1.0f);
    mock_def("VERAT", 0.0f);
    mock_def("VERKEEP", 0.0f);
    int sword = mock_def("VERSWORD", 1.0f);
    ASSERT_EQ_INT(0, MissionScript_Begin("takmission06_ph", 1, 0));
    int ship = Units_Spawn(flag, 1, 0, 100, 100);
    int bystander = Units_Spawn(sword, 10, 9, 200, 200);
    ticks(3);
    int x, z, x2, z2, r;
    ASSERT_EQ_INT(1, MissionScript_DebugTrigger(0, &x, &z, &x2, &z2, &r));
    g_units[bystander].alive = UNIT_ALIVE_DEAD;
    ticks(2);
    ASSERT_EQ_INT(0, MissionScript_Verdict());
    g_units[ship].alive = UNIT_ALIVE_DEAD;
    ticks(2);
    ASSERT_EQ_INT(-1, MissionScript_Verdict());
    MissionScript_End();
    VFS_Shutdown();
}

/* Every mission script the install has, Iron Plague's with the rest
 * when it is there, says nothing the host does not know. A name in a
 * script's table is a command or a sound file. */
static int known_command(const char *text) {
    static const char *const verbs[] = {
        "create", "setmission", "settrigger", "removetrigger", "getutype",
        "capture", "screenshake", "setattribute", "kill", "attack",
    };
    size_t len = strlen(text);
    if (len > 4 && tak_stricmp(text + len - 4, ".wav") == 0) return 1;
    for (size_t i = 0; i < sizeof(verbs) / sizeof(verbs[0]); i++) {
        size_t n = strlen(verbs[i]);
        if (tak_strnicmp(text, verbs[i], n) == 0 &&
            (text[n] == 0 || text[n] == ' ')) return 1;
    }
    return 0;
}

TEST(every_shipped_mission_script_speaks_the_hosts_language) {
    tak_mem_init();
    ASSERT_EQ_INT(0, VFS_Init(TAK_GAME_DIR, NULL));
    char **paths = NULL;
    int n = 0, scripts = 0, commands = 0, unknown = 0, expansion = 0;
    int ports = 0, strange = 0, blind = 0;
    ASSERT_EQ_INT(0, VFS_ListFiles("missions/missions/*.cob", &paths, &n));
    for (int i = 0; i < n; i++) {
        CobScript *script = NULL;
        if (Cob_Load(&script, paths[i]) == 0 && script) {
            scripts++;
            if (strstr(paths[i], "takx") || strstr(paths[i], "TAKX")) expansion++;
            /* A script whose name table failed to read runs blind. */
            for (uint32_t w = 0; w < script->num_code_words; w++) {
                if (script->code[w] == OP_CMD && script->num_sound_names == 0) {
                    if (blind < 8) printf("[%s runs blind] ", paths[i]);
                    blind++;
                    break;
                }
            }
            for (int k = 0; k < script->num_sound_names; k++) {
                commands++;
                if (!known_command(script->sound_names[k])) {
                    if (unknown < 8) printf("[%s: %s] ", paths[i], script->sound_names[k]);
                    unknown++;
                }
            }
            /* And asks for no value the host does not answer. A port is
             * a constant pushed ahead of the query: first of five for a
             * query with arguments, and two pushes back for a SET. */
            const uint32_t *c = script->code;
            for (uint32_t w = 10; w < script->num_code_words; w++) {
                int port = -1, set = 0;
                if (c[w] == 0x10043000u && c[w - 10] == OP_PUSHC) port = (int)c[w - 9];
                else if (c[w] == 0x10042000u && c[w - 2] == OP_PUSHC) port = (int)c[w - 1];
                else if (c[w] == OP_SET && c[w - 4] == OP_PUSHC) { port = (int)c[w - 3]; set = 1; }
                if (port < 0) continue;
                ports++;
                int known = set ? port == 2
                                : (port == 1 || port == 5 || port == 7 || port == 30 ||
                                   port == 31 || port == 35 || port == 36 ||
                                   port == 40);
                if (!known) {
                    if (strange < 8) printf("[%s: %s %d] ", paths[i], set ? "set" : "get", port);
                    strange++;
                }
            }
            Cob_Free(script);
        }
        tak_free(paths[i]);
    }
    tak_free(paths);
    printf("(%d scripts, %d of them Iron Plague, %d names, %d unknown) ",
           scripts, expansion, commands, unknown);
    printf("(%d port reads, %d strange) ", ports, strange);
    ASSERT(scripts >= 39);
    ASSERT_EQ_INT(0, blind);
    ASSERT_EQ_INT(0, unknown);
    ASSERT(ports > 0);
    ASSERT_EQ_INT(0, strange);
    VFS_Shutdown();
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--data") == 0) {
        TEST_SUITE("Mission script, the shipped first mission");
        RUN(the_first_mission_makes_emen_and_loses_with_him);
        RUN(the_third_mission_is_won_with_joreth_aboard);
        RUN(the_sixth_mission_is_lost_with_its_flagship_alone);
        RUN(every_shipped_mission_script_speaks_the_hosts_language);
        TEST_REPORT();
    }
    TEST_SUITE("Mission order lists and map script");
    RUN(a_list_is_worked_through_one_order_at_a_time);
    RUN(a_wait_ends_early_when_an_enemy_comes_near);
    RUN(an_attack_on_a_type_hunts_every_one_of_it);
    RUN(a_wait_for_attack_ends_when_the_named_unit_is_hurt);
    RUN(a_patrol_of_several_points_is_queued_on_the_unit_at_once);
    RUN(a_map_script_creates_triggers_orders_and_calls_the_mission);
    RUN(every_unit_that_steps_into_a_trigger_on_one_tick_is_heard);
    RUN(a_unit_aboard_a_transport_is_still_in_the_mission);
    RUN(a_board_order_is_at_once_and_the_list_waits_to_be_set_down);
    RUN(unit_destroyed_reads_the_unit_it_speaks_of_through_a_save);
    RUN(an_ma_order_is_an_attack_move_to_its_point);
    TEST_REPORT();
}
