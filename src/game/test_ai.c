#include "tak_ai.h"
#include "tak_ai_influence.h"
#include "tak_ai_htn.h"
#include "tak_ai_plan.h"
#include "tak_economy.h"
#include "tak_unit.h"
#include "tak_world.h"
#include "tak_features.h"
#include "tak_hpi.h"
#include "tak_pathing.h"
#include "tak_sim_hash.h"

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#define MOCK_DEFS  12
#define MOCK_UNITS 64

static UnitDef g_defs[MOCK_DEFS];
static Unit g_units[MOCK_UNITS];
static int g_unit_count;
static int g_buildable_counts[MOCK_DEFS];
static int g_buildables[MOCK_DEFS][4];
static int g_begin_calls;
static int g_begun_of[MOCK_DEFS];
static int g_last_builder;
static int g_last_build_def;
static int g_site_clear = 1;
static int g_site_blocked_def = -1;
static int32_t g_last_build_x;
static int32_t g_last_build_y;
static int g_attack_calls;
static int g_move_calls;
static int g_stop_calls;
static int g_last_attack_handle;
static int g_last_attack_target;
static int g_last_move_handle;
static int32_t g_last_move_x;
static int32_t g_last_move_y;
/* Team stubs read the fixture world; fog stub answers g_visible. */
static const GameWorld *g_world;
static int g_visible = 1;
/* What Units_CanAnswer says: would the victim turn on the shooter. */
static int g_can_answer = 1;
static int32_t g_mock_mana;
static float   g_mock_share = 1.0f;
static int32_t g_mock_max_mana;
static int32_t g_mock_income;
static int32_t g_mock_spend;
/* The path stub: every goal west of g_path_wall_x has no route when
 * the wall is set, and every query is counted. */
static int32_t g_path_wall_x;
static int g_path_walled;
static int g_path_calls;
/* With g_path_short set, a route ends that far short of its goal. */
static int32_t g_path_short;

int TAK_PathPlanQuery(const struct GameWorld *world,
                      int32_t start_x, int32_t start_y,
                      int32_t goal_x, int32_t goal_y,
                      const TAK_PathQuery *query, TAK_Path *out_path) {
    (void)world; (void)query;
    g_path_calls++;
    if (!out_path) return 0;
    memset(out_path, 0, sizeof(*out_path));
    if (g_path_walled && goal_x < g_path_wall_x) return 0;
    out_path->count = 1;
    out_path->x[0] = goal_x;
    out_path->y[0] = goal_y;
    int64_t dx = (int64_t)start_x - goal_x, dy = (int64_t)start_y - goal_y;
    if (g_path_short > 0 && dx * dx + dy * dy > (int64_t)g_path_short * g_path_short) {
        double len = sqrt((double)(dx * dx + dy * dy));
        out_path->x[0] = goal_x + (int32_t)(dx * g_path_short / len);
        out_path->y[0] = goal_y + (int32_t)(dy * g_path_short / len);
    }
    return 1;
}

/* The connected-ground stub: with the split on, ground each side of
 * g_conn_x is a landmass of its own, and so is ground each side of
 * g_conn_y, which is how a test puts a seat on an island.
 * g_conn_y at 0 leaves the split to x alone. */
static int32_t g_conn_x, g_conn_y;
static int g_conn_split;
static int g_conn_calls;
/* A class whose max slope reaches this crosses the split, which
 * is how a test gives a seat two kinds of walker. 0 turns it off. */
static int g_conn_climbs;

int TAK_PathGroundConnected(const struct GameWorld *world,
                            const struct MoveClassDef *move_class,
                            int fallback_max_slope,
                            int32_t ax, int32_t ay,
                            int32_t bx, int32_t by) {
    (void)world; (void)move_class;
    g_conn_calls++;
    if (!g_conn_split) return 1;
    if (g_conn_climbs > 0 && fallback_max_slope >= g_conn_climbs)
        return 1;
    return (ax >= g_conn_x) == (bx >= g_conn_x) &&
           (ay >= g_conn_y) == (by >= g_conn_y);
}

/* Only the classes a test names are found: BOAT needs water, WADER walks
 * deep water and CLIMBER only shallows. */
static MoveClassDef g_boat_class, g_wader_class, g_climber_class;
const MoveClassDef *TAK_MoveInfo_Find(const MoveInfoTable *table,
                                      const char *name) {
    (void)table;
    if (name && strcmp(name, "WADER") == 0) {
        g_wader_class.max_water_depth = 10000;
        return &g_wader_class;
    }
    if (name && strcmp(name, "CLIMBER") == 0) {
        g_climber_class.max_water_depth = 20;
        return &g_climber_class;
    }
    if (!name || strcmp(name, "BOAT") != 0) return NULL;
    g_boat_class.min_water_depth = 10;
    return &g_boat_class;
}

float Economy_GetShare(const EconomyState *eco, int player_id) {
    (void)eco; (void)player_id; return g_mock_share;
}

int32_t Economy_GetMana(const EconomyState *eco, int player_id) {
    (void)eco; (void)player_id; return g_mock_mana;
}
int32_t Economy_GetMaxMana(const EconomyState *eco, int player_id) {
    (void)eco; (void)player_id; return g_mock_max_mana;
}
int32_t Economy_GetIncome(const EconomyState *eco, int player_id) {
    (void)eco; (void)player_id; return g_mock_income;
}
int32_t Economy_GetSpend(const EconomyState *eco, int player_id) {
    (void)eco; (void)player_id; return g_mock_spend;
}

static int ai_test_stricmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = (*a >= 'a' && *a <= 'z') ? *a - 32 : *a;
        int cb = (*b >= 'a' && *b <= 'z') ? *b - 32 : *b;
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

/* One mock sacred site, wired up by the expansion test. */
static FeatureDef g_sacred_def;
static int g_sacred_registered;

/* Stubs for profile/expansion deps — no data dir in the mock harness.
 * A test that cares about the profile's per-type limits sets
 * g_mock_profile and calls TAK_AI_ResetProfile. */
static const char *g_mock_profile;

int VFS_ReadFile(const char *path, void **out_data, uint32_t *out_size) {
    (void)path;
    if (!g_mock_profile || !out_data || !out_size) return -1;
    uint32_t n = (uint32_t)strlen(g_mock_profile);
    void *buf = malloc(n ? n : 1);
    if (!buf) return -1;
    memcpy(buf, g_mock_profile, n);
    *out_data = buf;
    *out_size = n;
    return 0;
}
const FeatureDef *Features_GetByIndex(int idx) {
    if (g_sacred_registered && idx == 0) return &g_sacred_def;
    return NULL;
}
int Units_FindDefByName(const char *unitname) {
    if (!unitname) return -1;
    for (int i = 0; i < MOCK_DEFS; i++) {
        if (g_defs[i].unitname[0] &&
            ai_test_stricmp(g_defs[i].unitname, unitname) == 0) return i;
    }
    return -1;
}
void *tak_malloc(size_t n) { return malloc(n); }
void tak_free(void *p) { free(p); }

const UnitDef *Units_GetDef(int idx) {
    if (idx < 0 || idx >= MOCK_DEFS) return NULL;
    return &g_defs[idx];
}
int Units_GetDefCount(void) { return MOCK_DEFS; }

/* As units.c counts it: the seat's live units of the type, frames too. */
int Units_TypeCapReached(int player_id, int def_idx) {
    if (def_idx < 0 || def_idx >= MOCK_DEFS || g_defs[def_idx].total_allowed == 0)
        return 0;
    if (g_defs[def_idx].total_allowed < 0) return 1;
    int n = 0;
    for (int i = 0; i < g_unit_count; i++)
        n += g_units[i].player_id == player_id && g_units[i].def_idx == def_idx &&
             (g_units[i].alive == UNIT_ALIVE_ACTIVE ||
              g_units[i].alive == UNIT_ALIVE_TRANSPORTED);
    return n >= g_defs[def_idx].total_allowed;
}

GameWorld *World_Get(void) { return (GameWorld *)g_world; }

const Unit *Units_GetActive(int *out_count) {
    if (out_count) *out_count = g_unit_count;
    return g_units;
}

/* The grid's answer, worked out exactly: every active unit whose
 * centre is in the box, so the AI's grid path runs here too. */
int Units_Candidates(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int *out, int cap) {
    int n = 0;
    for (int i = 0; i < g_unit_count; i++) {
        const Unit *u = &g_units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE) continue;
        if (u->world_x < x0 || u->world_x > x1 || u->world_y < y0 || u->world_y > y1) continue;
        if (n >= cap) return -1;
        out[n++] = i;
    }
    return n;
}
int Units_DebugGridQueries(void) { return 1; }

/* Same resolution as units.c: a slot's team, else the player number,
 * 0 for a closed slot; enemies when the teams differ. */
int Units_PlayerTeamId(int player_id) {
    if (!g_world || player_id < 1 || player_id > TAK_MAX_PLAYERS) return player_id;
    const PlayerSlot *slot = &g_world->cfg.players[player_id - 1];
    if (slot->kind == TAK_SLOT_CLOSED) return 0;
    return slot->team > 0 ? slot->team : TAK_MAX_PLAYERS + player_id;
}

int Units_PlayersAreEnemies(int a, int b) {
    int ta = Units_PlayerTeamId(a);
    int tb = Units_PlayerTeamId(b);
    if (ta <= 0 || tb <= 0) return a != b;
    return ta != tb;
}

/* No neutral seat and no order list here: they are a campaign's. */
int Units_HoldsFireOn(int attacker, int target) { (void)attacker; (void)target; return 0; }
int MissionOrders_Holds(int handle) { (void)handle; return 0; }

int Units_CanAttackTarget(int handle, int target_handle) {
    return handle >= 0 && target_handle >= 0 && handle != target_handle;
}

void Units_CommandMoveUnit(int handle, int32_t world_x, int32_t world_y) {
    if (handle < 0 || handle >= g_unit_count) return;
    g_units[handle].cmd_kind = UNIT_CMD_MOVE;
    g_units[handle].cmd_x = world_x;
    g_units[handle].cmd_y = world_y;
    g_units[handle].target = -1;
    g_move_calls++;
    g_last_move_handle = handle;
    g_last_move_x = world_x;
    g_last_move_y = world_y;
}

int Units_OrderStop(int handle) {
    if (handle < 0 || handle >= g_unit_count) return 0;
    g_units[handle].cmd_kind = UNIT_CMD_NONE;
    g_units[handle].target = -1;
    return 1;
}

void Units_CommandAttackUnit(int handle, int target_handle) {
    if (handle < 0 || handle >= g_unit_count) return;
    if (target_handle < 0 || target_handle >= g_unit_count) return;
    /* units.c refuses an attack on a friend; the mock must too. */
    if (!Units_PlayersAreEnemies(g_units[handle].player_id,
                                 g_units[target_handle].player_id)) return;
    g_units[handle].cmd_kind = UNIT_CMD_ATTACK;
    g_units[handle].target = (int16_t)target_handle;
    g_attack_calls++;
    g_last_attack_handle = handle;
    g_last_attack_target = target_handle;
}

int Units_FightMayTake(int handle, int target_handle) {
    (void)handle; (void)target_handle; return 1;
}

int Units_CommandFightUnit(int handle, int target_handle) {
    if (handle < 0 || handle >= g_unit_count) return 0;
    if (target_handle < 0 || target_handle >= g_unit_count) return 0;
    Units_CommandAttackUnit(handle, target_handle);
    if (g_units[handle].target != target_handle) return 0;
    g_units[handle].attack_explicit = UNIT_ATTACK_FIGHT;
    return 1;
}

/* The weapon buttons' order and the damage table, as units.c gives them
 * for a weapon with no table: its default damage. */
static int g_weapon_slot_calls;
/* The engine's tick, which a hit is stamped with. */
static uint32_t g_mock_sim_tick;
uint32_t Units_SimTick(void) { return g_mock_sim_tick; }
/* The stable id index, as a scan. */
int Units_FindByStableId(uint32_t stable_id) {
    for (int i = 0; stable_id && i < g_unit_count; i++)
        if (g_units[i].stable_id == stable_id && g_units[i].alive >= 1) return i;
    return -1;
}
int Units_OrderSwitchWeapon(int handle, int slot) {
    if (handle < 0 || handle >= g_unit_count || slot < 0 || slot > 2) return 0;
    const UnitDef *d = Units_GetDef(g_units[handle].def_idx);
    if (!d || slot >= d->num_weapons) return 0;
    g_units[handle].weapon_slot = (uint8_t)slot;
    g_weapon_slot_calls++;
    return 1;
}
int Units_ComputeWeaponDamageForCategory(const UnitWeapon *wp, const char *category) {
    (void)category;
    return wp ? wp->damage : 0;
}

int Units_OrderSetAggro(int handle, int aggro_mode) {
    if (handle < 0 || handle >= g_unit_count) return 0;
    g_units[handle].aggro_mode = (uint8_t)aggro_mode;
    return 1;
}

int Units_CanAnswer(int victim, int shooter) {
    (void)victim; (void)shooter;
    return g_can_answer;
}

void Units_StopUnit(int handle) {
    if (handle < 0 || handle >= g_unit_count) return;
    g_units[handle].cmd_kind = UNIT_CMD_NONE;
    g_units[handle].target = -1;
    g_units[handle].build_target = -1;
    g_stop_calls++;
}

/* The sweep order and a feature's centre, as units.c and features.c
 * give them for a one-cell feature. */
static int g_sweep_calls;
static int g_last_sweep_handle = -1;
static int32_t g_last_sweep_x, g_last_sweep_y;
int Units_OrderReclaimFeature(int handle, int32_t world_x, int32_t world_y,
                              int target_handle) {
    (void)target_handle;
    if (handle < 0 || handle >= g_unit_count) return 0;
    g_units[handle].cmd_kind = UNIT_CMD_RECLAIM;
    g_units[handle].target = -1;
    g_units[handle].reclaim_tile_x = (int16_t)(world_x / 16);
    g_units[handle].reclaim_tile_y = (int16_t)(world_y / 16);
    g_sweep_calls++;
    g_last_sweep_handle = handle;
    g_last_sweep_x = world_x;
    g_last_sweep_y = world_y;
    return 1;
}
int Features_InstanceCentre(const struct GameWorld *world, int idx,
                            int32_t *out_x, int32_t *out_y) {
    if (!world || !world->features || idx < 0 || idx >= world->feature_count) return -1;
    if (out_x) *out_x = (int32_t)world->features[idx].tile_x * 16 + 8;
    if (out_y) *out_y = (int32_t)world->features[idx].tile_z * 16 + 8;
    return 0;
}

int Units_GetBuildables(int builder_def_idx, int *out_def_idxs, int max_out) {
    if (builder_def_idx < 0 || builder_def_idx >= MOCK_DEFS || !out_def_idxs || max_out <= 0)
        return 0;
    int n = g_buildable_counts[builder_def_idx];
    if (n > max_out) n = max_out;
    for (int i = 0; i < n; i++) out_def_idxs[i] = g_buildables[builder_def_idx][i];
    return n;
}

int Units_GetBuildMenu(int builder_def_idx, int *out_def_idxs, int max_out) {
    return Units_GetBuildables(builder_def_idx, out_def_idxs, max_out);
}

/* The site search's feature stamp. The stubbed site test above never
 * asks the terrain, so there is nothing to stamp. */
void Terrain_BlockingBegin(const struct GameWorld *world,
                           int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    (void)world; (void)x0; (void)y0; (void)x1; (void)y1;
}
void Terrain_BlockingEnd(void) {}

/* With g_site_island_r set, ground only that near (g_site_island_x, y). */
static int32_t g_site_island_x, g_site_island_y, g_site_island_r;
int Units_IsBuildSiteClear(int def_idx, int32_t world_x, int32_t world_y) {
    if (g_site_island_r > 0) {
        int64_t dx = (int64_t)world_x - g_site_island_x, dy = (int64_t)world_y - g_site_island_y;
        if (dx * dx + dy * dy > (int64_t)g_site_island_r * g_site_island_r) return 0;
    }
    return g_site_clear && def_idx != g_site_blocked_def;
}

/* The site search's test that counts every unit. The stub above has no
 * units to count. */
int Units_IsBuildSiteFree(int def_idx, int32_t world_x, int32_t world_y) {
    return Units_IsBuildSiteClear(def_idx, world_x, world_y);
}

/* The transport orders a ferry gives (A-013). No mock seat ferries. */
int Units_CanSetDownAt(int def_idx, int32_t world_x, int32_t world_y) {
    (void)def_idx; (void)world_x; (void)world_y;
    return 1;
}
/* Where a site is clear, a ship floats too, in narrow water west of
 * g_open_water_x when that is set. */
static int32_t g_open_water_x;
/* And with g_walkers_fit set, a walker's class fits anywhere. */
static int g_walkers_fit;
int TAK_PathClearanceAt(const struct GameWorld *world,
                        const struct MoveClassDef *move_class,
                        int fallback_max_slope, int tile_x, int tile_y) {
    (void)world; (void)fallback_max_slope; (void)tile_y;
    if (g_walkers_fit && move_class != &g_boat_class) return 64;
    if (move_class != &g_boat_class || !g_site_clear) return 0;
    return tile_x * 16 < g_open_water_x ? 8 : 64;
}
static int g_can_carry;
int Units_CanCarry(int carrier, int rider) { (void)carrier; (void)rider; return g_can_carry; }
int Units_OrderLoadList(int carrier, const int *riders, int count, int queued) {
    (void)riders; (void)queued;
    if (g_can_carry && carrier >= 0 && carrier < g_unit_count) g_units[carrier].cmd_kind = UNIT_CMD_LOAD;
    return g_can_carry ? count : 0;
}
static int g_unload_calls, g_last_unload_handle = -1;
int Units_OrderUnload(int handle, int32_t world_x, int32_t world_y) {
    (void)world_x; (void)world_y;
    g_unload_calls++;
    g_last_unload_handle = handle;
    return 0;
}

static int g_melee_def = -1;
int Units_WeaponIsMelee(int def_idx, int slot) { (void)slot; return def_idx == g_melee_def; }
static int g_stand_nowhere;
int Units_CanStandAt(int handle, int32_t world_x, int32_t world_y) {
    (void)handle; (void)world_x; (void)world_y;
    return !g_stand_nowhere;
}

/* The self destructs the AI asked for, by handle, and the repairs. */
static int g_selfd[MOCK_UNITS];
static int g_selfd_calls;
static int g_repair_calls;
int Units_ToggleSelfDestruct(const int *handles, int n) {
    for (int k = 0; k < n; k++) {
        if (handles[k] < 0 || handles[k] >= MOCK_UNITS) continue;
        g_selfd[handles[k]] = !g_selfd[handles[k]];
        g_selfd_calls++;
    }
    return n;
}
int Units_SelfDestructing(int handle) {
    return handle >= 0 && handle < MOCK_UNITS && g_selfd[handle];
}
int Units_OrderRepair(int handle, int target_handle) {
    (void)handle; (void)target_handle;
    g_repair_calls++;
    return 1;
}
int Units_NearestFreeSpot(int def_idx, int32_t x, int32_t y, int max_r,
                          int32_t *out_x, int32_t *out_y) {
    (void)def_idx; (void)max_r;
    *out_x = x;
    *out_y = y;
    return 1;
}
int Occ_QueryTileStatic(const struct GameWorld *w, int tx, int ty, int player_id) {
    (void)w; (void)tx; (void)ty; (void)player_id;
    return 0;
}
int Terrain_IsWalkable(const struct GameWorld *world, int32_t world_x, int32_t world_y,
                       int max_slope) {
    (void)world; (void)world_x; (void)world_y; (void)max_slope;
    return 1;
}

int Units_BeginBuildingForUnit(int builder_handle,
                               int building_def_idx,
                               int32_t world_x,
                               int32_t world_y) {
    g_last_build_x = world_x;
    g_last_build_y = world_y;
    g_begin_calls++;
    if (building_def_idx >= 0 && building_def_idx < MOCK_DEFS) g_begun_of[building_def_idx]++;
    g_last_builder = builder_handle;
    g_last_build_def = building_def_idx;
    if (builder_handle >= 0 && builder_handle < g_unit_count) {
        g_units[builder_handle].cmd_kind = UNIT_CMD_BUILD;
        g_units[builder_handle].build_target = (int16_t)g_unit_count;
        g_units[builder_handle].cmd_x = world_x;
        g_units[builder_handle].cmd_y = world_y;
    }
    return g_unit_count;
}

int Units_OrderBuild(int builder_handle, int def_idx, int32_t world_x,
                     int32_t world_y, int facing, int endless) {
    (void)facing; (void)endless;
    return Units_BeginBuildingForUnit(builder_handle, def_idx, world_x,
                                      world_y) >= 0;
}

int Fog_IsVisibleForPlayer(const struct GameWorld *world, int player_id,
                           int32_t world_x, int32_t world_y) {
    (void)world;
    (void)player_id;
    (void)world_x;
    (void)world_y;
    return g_visible;
}

#define ASSERT_EQ_INT(exp, got) do { \
    int _e = (exp); \
    int _g = (got); \
    if (_e != _g) { \
        fprintf(stderr, "ASSERT_EQ_INT failed at %s:%d: expected %d got %d\n", \
                __FILE__, __LINE__, _e, _g); \
        return 1; \
    } \
} while (0)

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "ASSERT_TRUE failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static void reset_mock(GameWorld *w) {
    memset(w, 0, sizeof(*w));
    memset(g_defs, 0, sizeof(g_defs));
    memset(g_units, 0, sizeof(g_units));
    /* Born offensive, as a unit whose file gives no stance. */
    for (int k = 0; k < MOCK_UNITS; k++) g_units[k].aggro_mode = UNIT_AGGRO_OFFENSIVE;
    memset(g_buildable_counts, 0, sizeof(g_buildable_counts));
    memset(g_buildables, 0, sizeof(g_buildables));
    g_unit_count = 0;
    memset(g_selfd, 0, sizeof(g_selfd));
    g_selfd_calls = 0;
    g_repair_calls = 0;
    g_begin_calls = 0;
    memset(g_begun_of, 0, sizeof(g_begun_of));
    g_last_builder = -1;
    g_last_build_def = -1;
    g_site_clear = 1;
    g_site_blocked_def = -1;
    g_last_build_x = 0;
    g_last_build_y = 0;
    g_attack_calls = 0;
    g_move_calls = 0;
    g_stop_calls = 0;
    g_last_attack_handle = -1;
    g_last_attack_target = -1;
    g_last_move_handle = -1;
    g_last_move_x = 0;
    g_last_move_y = 0;
    g_visible = 1;
    g_can_answer = 1;
    g_mock_mana = 0;
    g_mock_share = 1.0f;
    g_mock_max_mana = 0;
    g_mock_income = 0;
    g_mock_spend = 0;
    g_path_wall_x = 0;
    g_path_walled = 0;
    g_path_calls = 0;
    g_path_short = 0;
    g_conn_x = 0;
    g_conn_y = 0;
    g_conn_split = 0;
    g_conn_calls = 0;
    g_conn_climbs = 0;
    g_weapon_slot_calls = 0;
    g_mock_sim_tick = 0;
    g_sacred_registered = 0;
    g_mock_profile = NULL;
    memset(&g_sacred_def, 0, sizeof(g_sacred_def));
    g_world = w;
    w->loaded = 1;
    w->skirmish_elapsed_ticks = 60;
    w->cfg.line_of_sight = 1;
    w->map_pixels_w = 4096;
    w->map_pixels_h = 4096;
    TAK_AI_ResetProfile();
    TAK_AI_BeginMatch(0);
}

static void setup_ai_progression_fixture(GameWorld *w) {
    reset_mock(w);
    g_unit_count = 1;
    w->cfg.players[1].kind = TAK_SLOT_AI;
    w->cfg.players[1].team = 2;

    strcpy(g_defs[0].unitname, "TARNECRO");
    strcpy(g_defs[0].category, "TAR Monarch");
    g_defs[0].cap_flags = UNIT_CAP_BUILDER;
    g_defs[0].max_velocity = 1.5f;
    g_defs[0].worker_time = 10.0f;
    g_defs[0].commander = 1;

    strcpy(g_defs[1].unitname, "TARLODE");
    strcpy(g_defs[1].category, "TAR");
    g_defs[1].mogrium_storage = 1000;
    g_defs[1].mogrium_income_per_sec = 10.0f;

    strcpy(g_defs[2].unitname, "TARCASTL");
    strcpy(g_defs[2].category, "TAR FACTORY");
    g_defs[2].cap_flags = UNIT_CAP_BUILDER;
    g_defs[2].worker_time = 10.0f;

    strcpy(g_defs[3].unitname, "TARTROOP");
    strcpy(g_defs[3].category, "TAR MELEE ATTACK");
    g_defs[3].max_velocity = 1.0f;
    g_defs[3].num_weapons = 1;
    g_defs[3].sight_distance = 140;
    g_defs[3].weapons[0].range = 40;

    g_buildable_counts[0] = 2;
    g_buildables[0][0] = 1;
    g_buildables[0][1] = 2;
    g_buildable_counts[2] = 1;
    g_buildables[2][0] = 3;

    g_units[0].alive = UNIT_ALIVE_ACTIVE;
    g_units[0].player_id = 2;
    g_units[0].def_idx = 0;
    g_units[0].build_target = -1;
    g_units[0].target = -1;
}

/* Zhon's army comes from walking producers: the monarch summons a
 * beast handler and the handler summons the troops. Without the
 * handler counted as a producer the AI never trains and never
 * attacks. */
static int test_ai_mobile_producer_trains_the_army(void) {
    GameWorld w;
    reset_mock(&w);
    w.cfg.players[1].kind = TAK_SLOT_AI;
    w.cfg.players[1].team = 2;
    g_mock_mana = 500;
    g_mock_max_mana = 1000;
    g_mock_income = 10;

    strcpy(g_defs[0].unitname, "ZONHUNT");
    strcpy(g_defs[0].category, "ZON Monarch");
    g_defs[0].cap_flags = UNIT_CAP_BUILDER;
    g_defs[0].max_velocity = 1.5f;
    g_defs[0].worker_time = 10.0f;
    g_defs[0].num_weapons = 1;
    g_defs[0].commander = 1;

    strcpy(g_defs[1].unitname, "ZONLODE");
    strcpy(g_defs[1].category, "ZON");
    g_defs[1].mogrium_storage = 1000;
    g_defs[1].mogrium_income_per_sec = 10.0f;

    strcpy(g_defs[2].unitname, "ZONHAND");
    strcpy(g_defs[2].category, "ZON BUILDER");
    g_defs[2].cap_flags = UNIT_CAP_BUILDER;
    g_defs[2].max_velocity = 1.2f;
    g_defs[2].worker_time = 10.0f;
    g_defs[2].num_weapons = 1;

    strcpy(g_defs[3].unitname, "ZONGOB");
    strcpy(g_defs[3].category, "ZON MELEE ATTACK");
    g_defs[3].max_velocity = 1.0f;
    g_defs[3].num_weapons = 1;
    g_defs[3].sight_distance = 140;
    g_defs[3].weapons[0].range = 40;

    g_buildable_counts[0] = 2;
    g_buildables[0][0] = 1;
    g_buildables[0][1] = 2;
    g_buildable_counts[2] = 1;
    g_buildables[2][0] = 3;

    /* The monarch with its lodestone standing summons a handler. */
    g_units[0].alive = UNIT_ALIVE_ACTIVE;
    g_units[0].player_id = 2;
    g_units[0].def_idx = 0;
    g_units[0].build_target = -1;
    g_units[0].target = -1;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 1;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_unit_count = 2;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(0, g_last_builder);
    ASSERT_EQ_INT(2, g_last_build_def);

    /* With the handler standing it trains the army. The shipped
     * profile allows ten handlers, so cap it at one here to leave the
     * training as the only thing the tick can do. */
    g_mock_profile = "limit ZONHAND 1\n";
    TAK_AI_ResetProfile();
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    g_units[2].alive = UNIT_ALIVE_ACTIVE;
    g_units[2].player_id = 2;
    g_units[2].def_idx = 2;
    g_units[2].build_target = -1;
    g_units[2].target = -1;
    g_unit_count = 3;
    g_begin_calls = 0;
    g_last_builder = -1;
    g_last_build_def = -1;
    w.skirmish_elapsed_ticks = 120;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(2, g_last_builder);
    ASSERT_EQ_INT(3, g_last_build_def);

    /* That handler aboard a ferry is still the one the limit allows, as
     * the original tallies the instances that exist. */
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    g_units[2].cmd_kind = UNIT_CMD_NONE;
    g_units[2].alive = UNIT_ALIVE_TRANSPORTED;
    g_units[2].carried_by = 1;
    g_last_build_def = -1;
    w.skirmish_elapsed_ticks = 240;
    TAK_AI_TickSkirmish(&w);
    if (g_last_build_def == 2) {
        fprintf(stderr, "a handler aboard does not count toward its limit\n");
        return 1;
    }
    return 0;
}

/* A walking producer is paced as a castle is (A-018): another producer
 * goes up only at a share of 0.7 and while none is under way. Zhon's
 * producers earn, so the orders' gates never held them. */
static int test_ai_a_walking_producer_is_paced_as_a_castle(void) {
    GameWorld w;
    int started[2] = { 0, 0 };
    for (int phase = 0; phase < 2; phase++) {
        reset_mock(&w);
        w.cfg.players[1].kind = TAK_SLOT_AI;
        w.cfg.players[1].team = 2;
        strcpy(g_defs[0].unitname, "ZONHUNT");
        strcpy(g_defs[0].category, "ZON Monarch");
        g_defs[0].cap_flags = UNIT_CAP_BUILDER;
        g_defs[0].max_velocity = 1.5f;
        g_defs[0].commander = 1;
        strcpy(g_defs[1].unitname, "ZONLODE");
        g_defs[1].mogrium_income_per_sec = 10.0f;
        strcpy(g_defs[2].unitname, "ZONHAND");
        strcpy(g_defs[2].category, "ZON BUILDER");
        g_defs[2].cap_flags = UNIT_CAP_BUILDER;
        g_defs[2].max_velocity = 1.2f;
        g_defs[2].worker_time = 10.0f;
        g_defs[2].mogrium_income_per_sec = 1.0f;
        strcpy(g_defs[3].unitname, "ZONGOB");
        strcpy(g_defs[3].category, "ZON MELEE ATTACK");
        g_defs[3].max_velocity = 1.0f;
        g_defs[3].num_weapons = 1;
        g_buildable_counts[2] = 2;
        g_buildables[2][0] = 2;
        g_buildables[2][1] = 3;
        for (int k = 0; k < 3; k++) {
            g_units[k].alive = UNIT_ALIVE_ACTIVE;
            g_units[k].player_id = 2;
            g_units[k].def_idx = (uint16_t)k;
            g_units[k].build_target = -1;
            g_units[k].target = -1;
        }
        g_unit_count = 3;
        /* Starved, then fed with a handler frame already up. */
        g_mock_share = phase ? 1.0f : 0.5f;
        if (phase) {
            g_units[3] = g_units[2];
            g_units[3].under_construction = 1;
            g_unit_count = 4;
        }
        for (int k = 0; k < 20; k++) {
            g_units[0].cmd_kind = UNIT_CMD_BUILD;
            g_units[0].build_target = 1;
            g_units[2].cmd_kind = UNIT_CMD_NONE;
            g_units[2].build_target = -1;
            g_last_build_def = -1;
            w.skirmish_elapsed_ticks = 60 * (k + 1);
            TAK_AI_TickSkirmish(&w);
            started[phase] += g_last_build_def == 2;
        }
    }
    printf("[handlers started %d starved, %d with one under way] ", started[0], started[1]);
    ASSERT_EQ_INT(0, started[0]);
    ASSERT_EQ_INT(0, started[1]);
    return 0;
}

/* A seat whose treasury cannot cover what it asks for holds back: a
 * builder picks no castle below a share of 0.7 but still a lodestone
 * (legacy:17201), and a castle trains down to 0.2333 (legacy:9392,
 * legacy:17991), with its pool spent on a frame. */
static int test_ai_a_starved_seat_holds_back_what_earns_nothing(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);

    /* A lodestone earns, so it goes up however starved. */
    g_mock_share = 0.1f;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_build_def);

    /* The castle earns nothing: not below 0.7, then yes. */
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 1;
    g_units[1].under_construction = 0;
    g_unit_count = 2;
    g_begin_calls = 0;
    g_mock_share = 0.6f;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, g_begin_calls);
    g_mock_share = 0.75f;
    w.skirmish_elapsed_ticks = 180;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(2, g_last_build_def);

    /* The castle trains nothing below 0.2333, then a troop, while the
     * monarch feeds a lodestone frame and the pool stands empty. */
    g_defs[1].build_cost = 300;
    g_defs[1].buildtime = 100.0f;
    g_units[1].under_construction = 1;
    g_units[0].cmd_kind = UNIT_CMD_BUILD;
    g_units[0].build_target = 1;
    g_units[2].alive = UNIT_ALIVE_ACTIVE;
    g_units[2].player_id = 2;
    g_units[2].def_idx = 2;
    g_units[2].under_construction = 0;
    g_units[2].build_target = -1;
    g_unit_count = 3;
    g_begin_calls = 0;
    g_mock_mana = 0;
    g_mock_share = 0.2f;
    w.skirmish_elapsed_ticks = 240;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, g_begin_calls);
    g_mock_share = 0.3f;
    w.skirmish_elapsed_ticks = 300;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(3, g_last_build_def);
    return 0;
}

/* Below a share of 0.7 a castle with few units about passes over a
 * troop dearer than 500 all but one time in 2 + (cost - 500) / 300, and
 * at 0.7 trains it every time (legacy:18001-18010). */
static int test_ai_a_starved_castle_passes_over_a_dear_troop(void) {
    GameWorld w;
    int trained[2] = { 0, 0 };
    for (int fed = 0; fed < 2; fed++) {
        setup_ai_progression_fixture(&w);
        g_defs[3].build_cost = 2000;
        g_units[1].alive = UNIT_ALIVE_ACTIVE;
        g_units[1].player_id = 2;
        g_units[1].def_idx = 1;
        g_units[2].alive = UNIT_ALIVE_ACTIVE;
        g_units[2].player_id = 2;
        g_units[2].def_idx = 2;
        g_units[2].build_target = -1;
        g_unit_count = 3;
        g_mock_share = fed ? 0.7f : 0.5f;
        for (int k = 0; k < 40; k++) {
            g_units[0].cmd_kind = UNIT_CMD_BUILD;
            g_units[0].build_target = 1;
            g_units[2].cmd_kind = UNIT_CMD_NONE;
            g_units[2].build_target = -1;
            g_begin_calls = 0;
            w.skirmish_elapsed_ticks = 60 * (k + 1);
            TAK_AI_TickSkirmish(&w);
            trained[fed] += g_begin_calls;
        }
    }
    printf("[dear troop trained %d of 40 starved, %d fed] ", trained[0], trained[1]);
    ASSERT_TRUE(trained[0] > 0 && trained[0] < 20);
    ASSERT_EQ_INT(40, trained[1]);

    /* With a cheap troop beside it, a think the dear one is drawn and
     * passed over trains nothing (legacy:18004-18008). */
    setup_ai_progression_fixture(&w);
    g_defs[3].build_cost = 2000;
    g_defs[6] = g_defs[3];
    strcpy(g_defs[6].unitname, "TARCHEAP");
    g_defs[6].build_cost = 100;
    g_buildable_counts[2] = 2;
    g_buildables[2][1] = 6;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 1;
    g_units[2].alive = UNIT_ALIVE_ACTIVE;
    g_units[2].player_id = 2;
    g_units[2].def_idx = 2;
    g_units[2].build_target = -1;
    g_unit_count = 3;
    g_mock_share = 0.5f;
    int idle = 0, cheap = 0;
    for (int k = 0; k < 40; k++) {
        g_units[0].cmd_kind = UNIT_CMD_BUILD;
        g_units[0].build_target = 1;
        g_units[2].cmd_kind = UNIT_CMD_NONE;
        g_units[2].build_target = -1;
        g_begin_calls = 0;
        g_last_build_def = -1;
        w.skirmish_elapsed_ticks = 60 * (k + 1);
        TAK_AI_TickSkirmish(&w);
        idle += g_begin_calls == 0;
        cheap += g_last_build_def == 6;
    }
    printf("[with a cheap one: %d thinks idle, %d cheap] ", idle, cheap);
    ASSERT_TRUE(idle > 0);
    ASSERT_TRUE(cheap > 0);
    return 0;
}

static int test_ai_builds_economy_then_production_then_combat(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(0, g_last_builder);
    ASSERT_EQ_INT(1, g_last_build_def);

    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 1;
    g_units[1].under_construction = 0;
    g_unit_count = 2;
    g_begin_calls = 0;
    g_last_build_def = -1;
    w.skirmish_elapsed_ticks = 120;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(0, g_last_builder);
    ASSERT_EQ_INT(2, g_last_build_def);

    /* The monarch stays at work, so this step is about the castle:
     * a free monarch would start a second castle beside it, which is
     * test_ai_every_idle_producer_starts_a_unit's subject. */
    g_units[0].cmd_kind = UNIT_CMD_BUILD;
    g_units[0].build_target = 1;
    g_units[2].alive = UNIT_ALIVE_ACTIVE;
    g_units[2].player_id = 2;
    g_units[2].def_idx = 2;
    g_units[2].under_construction = 0;
    g_units[2].build_target = -1;
    g_unit_count = 3;
    g_begin_calls = 0;
    g_last_build_def = -1;
    w.skirmish_elapsed_ticks = 180;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(2, g_last_builder);
    ASSERT_EQ_INT(3, g_last_build_def);
    return 0;
}

/* Taros has three factories in its profile at equal weight, each
 * limited to two. A seat at its castle limit has to start a dungeon
 * or a hell next, because that is where eleven of its unit types come
 * from. It stopped instead, having only ever considered the first
 * factory in the builder's list. */
static int test_ai_moves_to_the_next_factory_at_the_limit(int by_total_allowed) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    g_mock_mana = 5000;
    g_mock_max_mana = 5000;
    g_mock_income = 50;

    /* A second factory kind after the castle in the builder's list. */
    strcpy(g_defs[4].unitname, "TARDUNG");
    strcpy(g_defs[4].category, "TAR FACTORY");
    g_defs[4].cap_flags = UNIT_CAP_BUILDER;
    g_defs[4].worker_time = 10.0f;
    strcpy(g_defs[5].unitname, "TARFIRE");
    strcpy(g_defs[5].category, "TAR ATTACK BALLISTIC");
    g_defs[5].max_velocity = 1.0f;
    g_defs[5].num_weapons = 1;
    g_defs[5].sight_distance = 156;
    g_defs[5].weapons[0].range = 900;
    g_buildable_counts[0] = 3;
    g_buildables[0][0] = 1;
    g_buildables[0][1] = 2;
    g_buildables[0][2] = 4;
    g_buildable_counts[4] = 1;
    g_buildables[4][0] = 5;
    /* The castle's own totalallowed holds it as the profile's limit does. */
    TAK_AI_DebugSetLimit(2, by_total_allowed ? -1 : 2);
    TAK_AI_DebugSetLimit(4, 2);
    g_defs[2].total_allowed = by_total_allowed ? 2 : 0;
    TAK_AI_DebugSetWeight(2, 10.0f);
    TAK_AI_DebugSetWeight(4, 10.0f);

    /* Two castles owned and complete, a lodestone, and the monarch
     * free. The castle is at its limit. */
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 1;
    g_units[2].alive = UNIT_ALIVE_ACTIVE;
    g_units[2].player_id = 2;
    g_units[2].def_idx = 2;
    g_units[2].build_target = -1;
    g_units[2].cmd_kind = UNIT_CMD_BUILD;   /* busy, so it is not the picker */
    g_units[3].alive = UNIT_ALIVE_ACTIVE;
    g_units[3].player_id = 2;
    g_units[3].def_idx = 2;
    g_units[3].build_target = -1;
    g_units[3].cmd_kind = UNIT_CMD_BUILD;
    g_unit_count = 4;
    g_begin_calls = 0;
    g_last_build_def = -1;
    w.skirmish_elapsed_ticks = 600;

    /* Only a start inside this loop counts. */
    g_begin_calls = 0;
    g_last_build_def = -1;
    int started = -1;
    for (int k = 0; k < 20 && started < 0; k++) {
        w.skirmish_elapsed_ticks += 60;
        TAK_AI_TickSkirmish(&w);
        if (g_begin_calls > 0) started = g_last_build_def;
    }
    printf("[started def %d] ", started);
    ASSERT_EQ_INT(4, started);
    return 0;
}

/* The AI aims a yardmap-'S' building at the pad itself, never beside
 * it (legacy:21427 dispatch, :20483 nearest passing pad). */
static int test_ai_builds_lodestone_on_sacred_pad(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    /* The monarch walks far from home here, as it may when expendable (A-017). */
    w.cfg.monarch_expendable = 1;

    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    /* Only the lodestone is buildable, so the expansion pass is the
     * one under test. */
    g_buildable_counts[0] = 1;

    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = 2;
    g_sacred_def.footprint_z = 2;
    strcpy(g_sacred_def.category, "mana");

    static struct MapFeature pad;
    pad.feat_id = 0;
    pad.tile_x = 40;
    pad.tile_z = 24;
    pad.global_idx = 0;
    w.features = &pad;
    w.feature_count = 1;

    /* Builder parked far from the pad; the economy pass must leave the
     * sacred building alone and the expansion pass must take it. */
    g_units[0].world_x = 4000;
    g_units[0].world_y = 4000;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_build_def);
    /* Centre chosen so the footprint's top-left cell is the pad's own
     * cell, which is how legacy reads a build cell back (legacy:21442):
     * the 2x2 lodestone covers the 2x2 pad exactly. */
    ASSERT_EQ_INT(40 * 16, g_last_build_x - 2 * 8);
    ASSERT_EQ_INT(24 * 16, g_last_build_y - 2 * 8);

    /* A pad that fails placement is skipped, not built beside. */
    setup_ai_progression_fixture(&w);
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_buildable_counts[0] = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = 2;
    g_sacred_def.footprint_z = 2;
    w.features = &pad;
    w.feature_count = 1;
    g_site_clear = 0;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, g_begin_calls);

    /* A captured builder beside a free pad takes it while the monarch
     * far off leaves it, and a caster the monarch can raise is no
     * lodestone (legacy:163237). */
    setup_ai_progression_fixture(&w);
    w.cfg.monarch_expendable = 1;
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_buildables[0][1] = 5;
    strcpy(g_defs[4].unitname, "TARTB");
    strcpy(g_defs[4].category, "TAR BUILDER");
    g_defs[4].cap_flags = UNIT_CAP_BUILDER;
    g_defs[4].max_velocity = 1.4f;
    g_defs[4].worker_time = 10.0f;
    g_buildable_counts[4] = 1;
    g_buildables[4][0] = 1;
    strcpy(g_defs[5].unitname, "ZONHARP");
    strcpy(g_defs[5].category, "ZON ATTACK");
    g_defs[5].max_velocity = 3.5f;
    g_defs[5].num_weapons = 1;
    g_defs[5].max_mana = 1000;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = 2;
    g_sacred_def.footprint_z = 2;
    w.features = &pad;
    w.feature_count = 1;
    g_unit_count = 3;
    g_units[0].world_x = 4000;
    g_units[0].world_y = 4000;
    g_units[1] = g_units[0];
    g_units[1].def_idx = 4;
    g_units[1].world_x = 40 * 16 + 16;
    g_units[1].world_y = 24 * 16 + 64;
    g_units[2] = g_units[0];
    g_units[2].def_idx = 5;
    g_units[2].world_x = 3000;
    g_units[2].world_y = 3000;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_builder);
    ASSERT_EQ_INT(1, g_last_build_def);
    return 0;
}

/* No frame stands while a builder walks, so the seat counts the order:
 * a pad one builder is on its way to is not free for the next, and a
 * lodestone on the way holds back another. */
static int test_ai_a_build_on_its_way_counts_as_a_frame(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    /* The builders are monarchs by their category and walk far from home,
     * as they may when expendable (A-017). */
    w.cfg.monarch_expendable = 1;
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_buildable_counts[0] = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = 2;
    g_sacred_def.footprint_z = 2;
    static struct MapFeature pad;
    pad.feat_id = 0;
    pad.tile_x = 40;
    pad.tile_z = 24;
    pad.global_idx = 0;
    w.features = &pad;
    w.feature_count = 1;
    int32_t wx = 40 * 16 + 16, wy = 24 * 16 + 16;

    /* One builder on its way to the pad, another free beside it. */
    g_units[0].world_x = 4000;
    g_units[0].world_y = 4000;
    g_units[0].cmd_kind = UNIT_CMD_BUILD;
    g_units[0].build_held = 1;
    g_units[0].build_def = 1;
    g_units[0].cmd_x = wx;
    g_units[0].cmd_y = wy;
    g_units[1] = g_units[0];
    g_units[1].world_x = wx + 300;
    g_units[1].world_y = wy;
    g_units[1].cmd_kind = UNIT_CMD_NONE;
    g_units[1].build_held = 0;
    g_unit_count = 2;
    g_defs[0].commander = 0;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, g_begin_calls);

    /* The same free builder takes the pad once the other order is gone. */
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_held = 0;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_build_def);
    return 0;
}

/* ── Hostility fixture ─────────────────────────────────────────────────
 *
 * Four corners, one player each. Player 1 holds a monarch, every AI a
 * troop and a lodestone at its start. Nothing is buildable, so only
 * the target, march and defence passes act. */

#define HF_MONARCH 0
#define HF_LODE    1
#define HF_TROOP   3

static const int hf_start_x[5] = { 0, 10, 200, 10, 200 };
static const int hf_start_z[5] = { 0, 10, 10, 200, 200 };

static int hf_add_unit(int player, int def, int32_t x, int32_t y) {
    if (g_unit_count >= MOCK_UNITS) { fputs("mock unit store is full", stderr); exit(1); }
    int h = g_unit_count++;
    g_units[h].alive = UNIT_ALIVE_ACTIVE;
    g_units[h].player_id = (uint8_t)player;
    g_units[h].def_idx = (uint16_t)def;
    g_units[h].world_x = x;
    g_units[h].world_y = y;
    g_units[h].target = -1;
    g_units[h].build_target = -1;
    g_units[h].stable_id = 100u + (uint32_t)h;
    g_units[h].health = 100;
    g_units[h].max_health = 100;
    return h;
}

/* Handles: 0 p1 monarch, then per AI p: troop 2p-3, lodestone 2p-2. */
static void setup_hostility_fixture(GameWorld *w, const int *teams) {
    reset_mock(w);
    for (int p = 1; p <= 4; p++) {
        w->cfg.players[p - 1].kind = p == 1 ? TAK_SLOT_HUMAN : TAK_SLOT_AI;
        w->cfg.players[p - 1].team = teams[p];
        w->start_positions[p - 1].player = p;
        w->start_positions[p - 1].x = hf_start_x[p];
        w->start_positions[p - 1].z = hf_start_z[p];
    }
    w->num_start_positions = 4;

    strcpy(g_defs[HF_MONARCH].unitname, "ARAKING");
    strcpy(g_defs[HF_MONARCH].category, "ARA Monarch");
    g_defs[HF_MONARCH].cap_flags = UNIT_CAP_BUILDER;
    g_defs[HF_MONARCH].max_velocity = 1.5f;
    g_defs[HF_MONARCH].num_weapons = 1;
    g_defs[HF_MONARCH].sight_distance = 200;
    g_defs[HF_MONARCH].weapons[0].range = 250;

    strcpy(g_defs[HF_LODE].unitname, "TARLODE");
    strcpy(g_defs[HF_LODE].category, "TAR");
    g_defs[HF_LODE].mogrium_storage = 1000;
    g_defs[HF_LODE].build_cost = 500;

    strcpy(g_defs[HF_TROOP].unitname, "TARTROOP");
    strcpy(g_defs[HF_TROOP].category, "TAR MELEE ATTACK");
    g_defs[HF_TROOP].max_velocity = 1.0f;
    g_defs[HF_TROOP].num_weapons = 1;
    g_defs[HF_TROOP].sight_distance = 140;
    g_defs[HF_TROOP].weapons[0].range = 40;
    g_defs[HF_TROOP].weapons[0].damage = 40;

    hf_add_unit(1, HF_MONARCH, hf_start_x[1] * 16, hf_start_z[1] * 16);
    for (int p = 2; p <= 4; p++) {
        int32_t bx = hf_start_x[p] * 16, by = hf_start_z[p] * 16;
        hf_add_unit(p, HF_TROOP, bx + 40, by);
        hf_add_unit(p, HF_LODE, bx, by + 60);
    }
}

static int hf_troop(int p) { return 2 * p - 3; }
static int hf_lode(int p)  { return 2 * p - 2; }

static int hf_run_ticks(GameWorld *w, int first_tick, int n) {
    for (int k = 0; k < n; k++) {
        w->skirmish_elapsed_ticks = first_tick + 60 * k;
        TAK_AI_TickSkirmish(w);
    }
    return w->skirmish_elapsed_ticks;
}

/* Every unit of every other team is a target and no ally ever is
 * (legacy:15365 walks all non-allied players). Teams come from the
 * battle config; a player with no team is everyone's enemy. */
static int test_ai_wave_targets_follow_the_teams(void) {
    GameWorld w;
    /* Team 2: AIs 2 and 3. Team 3: the human and AI 4. */
    static const int teamed[5] = { 0, 3, 2, 2, 3 };
    setup_hostility_fixture(&w, teamed);
    g_visible = 0;   /* fogged: waves march, nothing is attacked yet */

    for (int k = 0; k < 12; k++) {
        w.skirmish_elapsed_ticks = 60 * (k + 1);
        TAK_AI_TickSkirmish(&w);
        int t2 = TAK_AI_DebugAttackPlayer(2);
        int t3 = TAK_AI_DebugAttackPlayer(3);
        int t4 = TAK_AI_DebugAttackPlayer(4);
        ASSERT_TRUE(t2 == 1 || t2 == 4);
        ASSERT_TRUE(t3 == 1 || t3 == 4);
        ASSERT_TRUE(t4 == 2 || t4 == 3);
        /* Idle again so the next tick re-issues against the live pick. */
        for (int p = 2; p <= 4; p++) {
            const Unit *u = &g_units[hf_troop(p)];
            ASSERT_EQ_INT(UNIT_CMD_MOVE, u->cmd_kind);
            int at_enemy = 0;
            for (int h = 0; h < g_unit_count; h++) {
                if (g_units[h].world_x != u->cmd_x ||
                    g_units[h].world_y != u->cmd_y) continue;
                if (Units_PlayersAreEnemies(p, g_units[h].player_id)) at_enemy = 1;
            }
            ASSERT_TRUE(at_enemy);
            g_units[hf_troop(p)].cmd_kind = UNIT_CMD_NONE;
        }
    }
    ASSERT_EQ_INT(0, TAK_AI_DebugHostileOrders(2, 3, 0));
    ASSERT_EQ_INT(0, TAK_AI_DebugHostileOrders(3, 2, 0));
    ASSERT_EQ_INT(0, TAK_AI_DebugHostileOrders(4, 1, 0));
    ASSERT_TRUE(TAK_AI_DebugHostileOrders(2, 1, 0) +
                TAK_AI_DebugHostileOrders(2, 4, 0) == 12);
    ASSERT_TRUE(TAK_AI_DebugHostileOrders(3, 1, 0) +
                TAK_AI_DebugHostileOrders(3, 4, 0) == 12);
    ASSERT_TRUE(TAK_AI_DebugHostileOrders(4, 2, 0) +
                TAK_AI_DebugHostileOrders(4, 3, 0) == 12);

    /* No team: AI 2 fights everyone, and AI 3 (team 2 with 1 and 4)
     * has only AI 2 left to fight. */
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    int seen[5] = { 0 };
    for (int k = 0; k < 240; k++) {
        w.skirmish_elapsed_ticks = 60 * (k + 1);
        TAK_AI_TickSkirmish(&w);
        int t2 = TAK_AI_DebugAttackPlayer(2);
        ASSERT_TRUE(t2 == 1 || t2 == 3 || t2 == 4);
        seen[t2] = 1;
        ASSERT_EQ_INT(2, TAK_AI_DebugAttackPlayer(3));
        ASSERT_EQ_INT(2, TAK_AI_DebugAttackPlayer(4));
        for (int p = 2; p <= 4; p++) g_units[hf_troop(p)].cmd_kind = UNIT_CMD_NONE;
    }
    /* The pick is an evaluation, not a fixed nearest: over four
     * minutes of re-picks AI 2 spreads its waves over more than one
     * enemy. */
    ASSERT_TRUE(seen[1] + seen[3] + seen[4] >= 2);
    return 0;
}

/* Issue #107. A wall scores nothing in the wave pick (legacy:20042),
 * however close it stands. */
#define HF_WALL 4
static int test_ai_waves_never_pick_a_wall(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 1;
    strcpy(g_defs[HF_WALL].unitname, "ARAWALL");
    strcpy(g_defs[HF_WALL].category, "ARA");
    g_defs[HF_WALL].is_feature = 1;
    /* The human's wall stands beside AI 2's troop, nearer than anything
     * of the human's. */
    int troop = hf_troop(2);
    int wall = hf_add_unit(1, HF_WALL, g_units[troop].world_x + 24,
                           g_units[troop].world_y);
    int picks = 0;
    for (int k = 0; k < 60; k++) {
        w.skirmish_elapsed_ticks = 60 * (k + 1);
        TAK_AI_TickSkirmish(&w);
        int target = TAK_AI_DebugWaveTarget(2);
        if (target >= 0) picks++;
        ASSERT_TRUE(target != wall);
        g_units[troop].cmd_kind = UNIT_CMD_NONE;
    }
    ASSERT_TRUE(picks > 0);
    return 0;
}

/* Issue #232. An island seat holds the walkers that cannot cross and
 * sends the flyers and the walkers that can, as the original only
 * takes and marches on a target the pathfinder answers for
 * (legacy:15473, legacy:18385). */
#define HF_FLYER 5
#define HF_CLIMBER 6
static int test_ai_waves_need_a_land_route_to_the_target(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    int troop = hf_troop(2);

    /* Seat 2 is alone on its own ground: east of the wall and north
     * of the shore, where nobody else's units stand. */
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    g_conn_calls = 0;
    hf_run_ticks(&w, 60, 1);
    printf("[island seat: %d ground asks for three seats] ", g_conn_calls);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[troop].cmd_kind);
    ASSERT_EQ_INT(0, TAK_AI_DebugHostileOrders(2, 1, 0));
    ASSERT_EQ_INT(0, TAK_AI_DebugHostileOrders(2, 3, 0));
    ASSERT_EQ_INT(0, TAK_AI_DebugHostileOrders(2, 4, 0));
    ASSERT_EQ_INT(0, TAK_AI_DebugWaveTargetReachable(2));
    ASSERT_TRUE(g_conn_calls > 0);

    /* The seat still has a target for what flies. */
    ASSERT_TRUE(TAK_AI_DebugWaveTarget(2) >= 0);
    strcpy(g_defs[HF_FLYER].unitname, "TARDRAGON");
    strcpy(g_defs[HF_FLYER].category, "TAR AIR ATTACK");
    g_defs[HF_FLYER].max_velocity = 3.0f;
    g_defs[HF_FLYER].can_fly = 1;
    g_defs[HF_FLYER].num_weapons = 1;
    g_defs[HF_FLYER].sight_distance = 300;
    g_defs[HF_FLYER].weapons[0].range = 100;
    int flyer = hf_add_unit(2, HF_FLYER, g_units[troop].world_x,
                            g_units[troop].world_y);
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(0, TAK_AI_DebugWaveTargetReachable(2));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[flyer].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[troop].cmd_kind);

    /* Issue #232 again, found on Lake Lokken: a seat's classes do
     * not share ground. One walker that climbs reaches the mainland
     * and one that does not stays. The pick follows the one that
     * can, and only that one marches. */
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    g_conn_climbs = 40;
    troop = hf_troop(2);
    strcpy(g_defs[HF_CLIMBER].unitname, "TARCLIMB");
    strcpy(g_defs[HF_CLIMBER].category, "TAR MELEE ATTACK");
    strcpy(g_defs[HF_CLIMBER].movement_class, "CLIMBER");
    g_defs[HF_CLIMBER].max_velocity = 1.0f;
    g_defs[HF_CLIMBER].max_slope = 40;
    g_defs[HF_CLIMBER].num_weapons = 1;
    g_defs[HF_CLIMBER].sight_distance = 140;
    g_defs[HF_CLIMBER].weapons[0].range = 40;
    int climber = hf_add_unit(2, HF_CLIMBER, g_units[troop].world_x,
                              g_units[troop].world_y + 32);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(1, TAK_AI_DebugWaveTargetReachable(2));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, (int)g_units[climber].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_NONE, (int)g_units[troop].cmd_kind);

    /* Share the ground with one enemy and the walkers march again.
     * Only player 4 stands east of the wall. */
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    troop = hf_troop(2);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(1, TAK_AI_DebugWaveTargetReachable(2));
    ASSERT_EQ_INT(4, TAK_AI_DebugAttackPlayer(2));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[hf_troop(2)].cmd_kind);
    return 0;
}

/* A dead target is replaced by another enemy's unit. */
static int test_ai_wave_target_moves_on_when_it_dies(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    hf_run_ticks(&w, 60, 1);
    int first = TAK_AI_DebugAttackPlayer(2);
    ASSERT_TRUE(first == 1 || first == 3 || first == 4);
    for (int h = 0; h < g_unit_count; h++) {
        if (g_units[h].player_id == first) g_units[h].alive = 0;
    }
    g_units[hf_troop(2)].cmd_kind = UNIT_CMD_NONE;
    hf_run_ticks(&w, 120, 1);
    int second = TAK_AI_DebugAttackPlayer(2);
    ASSERT_TRUE(second != first);
    ASSERT_TRUE(second == 1 || second == 3 || second == 4);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[hf_troop(2)].cmd_kind);
    return 0;
}

/* A hit on the base pulls the units at home onto the attacker: a
 * march to where the shots came from while it is unseen, an attack
 * order once it is seen, and the threat lapses ten seconds after the
 * last hit. */
static int test_ai_defends_its_base_when_hit(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    int raider = hf_add_unit(1, HF_TROOP, hf_start_x[2] * 16 + 300,
                             hf_start_z[2] * 16 + 100);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(0, TAK_AI_DebugDefenceOrders(2));

    /* The troop stands idle at home when the lodestone takes a hit. */
    g_units[hf_troop(2)].cmd_kind = UNIT_CMD_NONE;
    TAK_AI_NotifyDamage(hf_lode(2), raider);
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(1, TAK_AI_DebugDefenceOrders(2));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[hf_troop(2)].cmd_kind);
    ASSERT_EQ_INT(g_units[raider].world_x, g_units[hf_troop(2)].cmd_x);
    ASSERT_EQ_INT(g_units[raider].world_y, g_units[hf_troop(2)].cmd_y);

    g_visible = 1;
    hf_run_ticks(&w, 180, 1);
    ASSERT_EQ_INT(2, TAK_AI_DebugDefenceOrders(2));
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[hf_troop(2)].cmd_kind);
    ASSERT_EQ_INT(raider, g_units[hf_troop(2)].target);

    /* Ten seconds after the hit the threat lapses: an idle unit goes
     * back to its wave instead of the raider. */
    g_visible = 0;
    g_units[hf_troop(2)].cmd_kind = UNIT_CMD_NONE;
    g_units[hf_troop(2)].target = -1;
    hf_run_ticks(&w, 780, 1);
    ASSERT_EQ_INT(2, TAK_AI_DebugDefenceOrders(2));

    /* A hit far from the base is not a base attack: the unit hit
     * goes on with its wave and no defence order is issued. */
    int far = hf_add_unit(2, HF_TROOP, hf_start_x[2] * 16 - 3000, 0);
    TAK_AI_NotifyDamage(far, raider);
    hf_run_ticks(&w, 840, 1);
    ASSERT_EQ_INT(2, TAK_AI_DebugDefenceOrders(2));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[far].cmd_kind);
    return 0;
}

/* An allied base under attack draws an idle AI's home units; a unit
 * already on the move is left to its errand. */
static int test_ai_helps_an_allied_base(void) {
    GameWorld w;
    static const int teamed[5] = { 0, 1, 2, 2, 3 };
    setup_hostility_fixture(&w, teamed);
    g_visible = 0;
    hf_run_ticks(&w, 60, 1);
    int before = TAK_AI_DebugDefenceOrders(3);

    /* AI 3's troop is idle at home when AI 4 hits AI 2's lodestone. */
    g_units[hf_troop(3)].cmd_kind = UNIT_CMD_NONE;
    TAK_AI_NotifyDamage(hf_lode(2), hf_troop(4));
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(before + 1, TAK_AI_DebugDefenceOrders(3));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[hf_troop(3)].cmd_kind);
    ASSERT_EQ_INT(g_units[hf_troop(4)].world_x, g_units[hf_troop(3)].cmd_x);
    ASSERT_EQ_INT(g_units[hf_troop(4)].world_y, g_units[hf_troop(3)].cmd_y);

    /* Busy allies stay busy: a marching troop is not turned around. */
    setup_hostility_fixture(&w, teamed);
    g_visible = 0;
    hf_run_ticks(&w, 60, 1);
    before = TAK_AI_DebugDefenceOrders(3);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[hf_troop(3)].cmd_kind);
    int32_t errand_x = g_units[hf_troop(3)].cmd_x;
    TAK_AI_NotifyDamage(hf_lode(2), hf_troop(4));
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(before, TAK_AI_DebugDefenceOrders(3));
    ASSERT_EQ_INT(errand_x, g_units[hf_troop(3)].cmd_x);
    return 0;
}

/* A raid on a human teammate's base draws the AI ally's idle home
 * units, as a raid on an AI teammate does, and lapses the same way. */
static int test_ai_helps_a_human_ally(void) {
    GameWorld w;
    static const int teamed[5] = { 0, 1, 1, 2, 3 };
    setup_hostility_fixture(&w, teamed);
    g_visible = 0;
    hf_run_ticks(&w, 60, 1);
    int before = TAK_AI_DebugDefenceOrders(2);

    /* AI 2's troop is idle at home when AI 3 hits the human's monarch
     * at its start. */
    g_units[hf_troop(2)].cmd_kind = UNIT_CMD_NONE;
    TAK_AI_NotifyDamage(0, hf_troop(3));
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(before + 1, TAK_AI_DebugDefenceOrders(2));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[hf_troop(2)].cmd_kind);
    ASSERT_EQ_INT(g_units[hf_troop(3)].world_x, g_units[hf_troop(2)].cmd_x);
    ASSERT_EQ_INT(g_units[hf_troop(3)].world_y, g_units[hf_troop(2)].cmd_y);

    /* Ten seconds on the threat has lapsed: the idle troop goes back
     * to its wave. */
    g_units[hf_troop(2)].cmd_kind = UNIT_CMD_NONE;
    hf_run_ticks(&w, 780, 1);
    ASSERT_EQ_INT(before + 1, TAK_AI_DebugDefenceOrders(2));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[hf_troop(2)].cmd_kind);
    return 0;
}

/* A hit on the monarch holds its construction for 1 to 31 seconds
 * (legacy:15092). */
static int test_ai_builder_freeze_after_a_hit(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 1;
    g_units[1].def_idx = 3;
    g_units[1].world_x = 5000;
    g_units[1].world_y = 5000;
    g_units[1].target = -1;
    g_unit_count = 2;
    g_visible = 0;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);

    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    TAK_AI_NotifyDamage(0, 1);
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);

    w.skirmish_elapsed_ticks = 1980;   /* past the longest freeze */
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    return 0;
}

/* The freeze holds the monarch's build think and nothing else. The
 * original arms it for a hit on the monarch (legacy:15087-15096) and
 * reads it only in the monarch's branch (legacy:17257). A hit on
 * another builder freezes nobody, and while the monarch waits the
 * builder still builds and the castle still trains. */
static int test_ai_freeze_holds_only_the_monarch(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_mock_mana = 900;
    g_mock_max_mana = 1000;
    g_visible = 0;
    strcpy(g_defs[4].unitname, "TARTB");
    strcpy(g_defs[4].category, "TAR BUILDER");
    g_defs[4].cap_flags = UNIT_CAP_BUILDER;
    g_defs[4].max_velocity = 1.45f;
    g_defs[4].worker_time = 10.0f;
    g_buildable_counts[4] = 1;
    g_buildables[4][0] = 1;
    /* 1: an unseen raider far off, 2: the builder, 3: the castle. */
    static const int defs[3] = { 3, 4, 2 };
    static const int owners[3] = { 1, 2, 2 };
    for (int k = 0; k < 3; k++) {
        Unit *u = &g_units[1 + k];
        u->alive = UNIT_ALIVE_ACTIVE;
        u->player_id = (uint8_t)owners[k];
        u->def_idx = (uint16_t)defs[k];
        u->build_target = -1;
        u->target = -1;
        u->stable_id = 300u + (uint32_t)k;
    }
    g_units[1].world_x = 5000;
    g_units[1].world_y = 5000;
    g_unit_count = 4;

    /* The monarch takes a lodestone, the castle trains. */
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);

    /* A hit on the builder: both go on. */
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    g_units[3].cmd_kind = UNIT_CMD_NONE;
    g_units[3].build_target = -1;
    TAK_AI_NotifyDamage(2, 1);
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(4, g_begin_calls);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[3].cmd_kind);

    /* A hit on the monarch: it waits, the builder takes the lodestone
     * and the castle trains. */
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    g_units[3].cmd_kind = UNIT_CMD_NONE;
    g_units[3].build_target = -1;
    TAK_AI_NotifyDamage(0, 1);
    w.skirmish_elapsed_ticks = 180;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(6, g_begin_calls);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[0].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[2].cmd_kind);
    ASSERT_EQ_INT(3, g_last_builder);
    ASSERT_EQ_INT(3, g_last_build_def);

    /* 30 s at most: past it the monarch builds again. */
    g_units[2].cmd_kind = UNIT_CMD_NONE;
    g_units[2].build_target = -1;
    g_units[3].cmd_kind = UNIT_CMD_NONE;
    g_units[3].build_target = -1;
    w.skirmish_elapsed_ticks = 180 + 1860;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);
    return 0;
}

/* A hit on the monarch drops the build the AI gave it, so the return
 * fire that follows answers the shooter (legacy:15097-15100, :15113).
 * Another builder that is hit keeps building and freezes nobody. */
static int test_ai_hit_monarch_drops_its_build(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_visible = 0;
    strcpy(g_defs[4].unitname, "TARTB");
    strcpy(g_defs[4].category, "TAR BUILDER");
    g_defs[4].cap_flags = UNIT_CAP_BUILDER;
    g_defs[4].max_velocity = 1.45f;
    g_defs[4].worker_time = 10.0f;
    /* 1: an unseen raider far off, 2: a builder at work on a frame. */
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 1;
    g_units[1].def_idx = 3;
    g_units[1].world_x = 5000;
    g_units[1].world_y = 5000;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_units[2].alive = UNIT_ALIVE_ACTIVE;
    g_units[2].player_id = 2;
    g_units[2].def_idx = 4;
    g_units[2].cmd_kind = UNIT_CMD_BUILD;
    g_units[2].build_target = 9;
    g_units[2].target = -1;
    g_unit_count = 3;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);

    /* The builder is hit: it builds on, and the monarch is not held. */
    TAK_AI_NotifyDamage(2, 1);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[2].cmd_kind);
    ASSERT_EQ_INT(9, g_units[2].build_target);
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);

    /* The monarch is hit at its frame: the build is dropped at once
     * and no new one starts while it is held. */
    TAK_AI_NotifyDamage(0, 1);
    ASSERT_EQ_INT(1, g_stop_calls);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[0].cmd_kind);
    ASSERT_EQ_INT(-1, g_units[0].build_target);
    w.skirmish_elapsed_ticks = 180;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    return 0;
}

/* A monarch that would not turn on the shooter, out of its reach or
 * one it has passed over, keeps its build rather than stand idle. */
static int test_ai_hit_monarch_that_cannot_answer_builds_on(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_visible = 0;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 1;
    g_units[1].def_idx = 3;
    g_units[1].world_x = 5000;
    g_units[1].world_y = 5000;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_unit_count = 2;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);
    int site = g_units[0].build_target;

    g_can_answer = 0;
    TAK_AI_NotifyDamage(0, 1);
    ASSERT_EQ_INT(0, g_stop_calls);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);
    ASSERT_EQ_INT(site, g_units[0].build_target);

    g_can_answer = 1;
    TAK_AI_NotifyDamage(0, 1);
    ASSERT_EQ_INT(1, g_stop_calls);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[0].cmd_kind);
    return 0;
}

/* The original gates a build pick on build efficiency, the pool over
 * what the frames being fed ask for, which the economy keeps as the
 * share, not on how full the pool is (legacy:17201, :235975-235983).
 * Starved with nothing building and no pad to take a lodestone, the
 * monarch still raises its castle. Once a frame it cannot pay for
 * stands, it starts nothing more, while the castle keeps training on
 * the lower 7/30 gate (legacy:17991). */
static int test_ai_build_picks_follow_build_efficiency(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_mock_mana = 300;
    g_mock_max_mana = 2000;
    g_mock_income = 30;
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_defs[1].build_cost = 18000;
    g_defs[1].buildtime = 1.0f;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    static struct MapFeature pad;
    pad.feat_id = 0;
    pad.tile_x = 20;
    pad.tile_z = 20;
    pad.global_idx = 0;
    w.features = &pad;
    w.feature_count = 1;
    g_site_blocked_def = 1;   /* something stands on the pad */

    /* Nothing building, so the pool covers every frame there is. */
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(0, g_last_builder);
    ASSERT_EQ_INT(2, g_last_build_def);

    /* A builder feeding a frame that asks 3000 a tick, against a pool
     * of 1800: 60 percent, under the pick gate and over the training
     * one. The monarch starts nothing. */
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    strcpy(g_defs[4].unitname, "TARTB");
    strcpy(g_defs[4].category, "TAR BUILDER");
    g_defs[4].cap_flags = UNIT_CAP_BUILDER;
    g_defs[4].max_velocity = 1.45f;
    g_defs[4].worker_time = 10.0f;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 4;
    g_units[1].cmd_kind = UNIT_CMD_BUILD;
    g_units[1].build_target = 2;
    g_units[1].target = -1;
    g_units[2].alive = UNIT_ALIVE_ACTIVE;
    g_units[2].player_id = 2;
    g_units[2].def_idx = 1;
    g_units[2].under_construction = 1;
    g_units[2].build_target = -1;
    g_units[2].target = -1;
    g_unit_count = 3;
    g_mock_mana = 1800;
    g_mock_share = 0.6f;
    g_begin_calls = 0;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, g_begin_calls);

    /* The same tick with a castle standing: training runs on. */
    g_units[3].alive = UNIT_ALIVE_ACTIVE;
    g_units[3].player_id = 2;
    g_units[3].def_idx = 2;
    g_units[3].build_target = -1;
    g_units[3].target = -1;
    g_unit_count = 4;
    w.skirmish_elapsed_ticks = 180;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(3, g_last_builder);
    ASSERT_EQ_INT(3, g_last_build_def);
    return 0;
}

/* A hit on a mission map moves nothing. The seat is read from the
 * world, not from a record an earlier skirmish left behind. */
static int test_ai_mission_map_hit_leaves_the_build(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 1;
    g_units[1].def_idx = 3;
    g_units[1].world_x = 5000;
    g_units[1].world_y = 5000;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_unit_count = 2;
    /* One skirmish tick marks the seat as an AI. */
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);

    /* The next battle is a mission, where the AI tick returns at once. */
    w.mission.objective_count = 1;
    g_units[0].cmd_kind = UNIT_CMD_BUILD;
    g_units[0].build_target = 7;
    g_stop_calls = 0;
    TAK_AI_NotifyDamage(0, 1);
    ASSERT_EQ_INT(0, g_stop_calls);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);
    ASSERT_EQ_INT(7, g_units[0].build_target);
    return 0;
}

/* The pad test uses the lodestone the builder there would place: a
 * priest whose mana building needs a bigger pad must not hide a pad
 * the monarch's own lodestone fits. */
static int test_ai_pad_is_free_for_the_lodestone_it_would_place(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_buildable_counts[0] = 1;
    g_buildables[0][0] = 1;
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    strcpy(g_defs[4].unitname, "ARAPRIES");
    strcpy(g_defs[4].category, "ARA BUILDER");
    g_defs[4].cap_flags = UNIT_CAP_BUILDER;
    g_defs[4].max_velocity = 1.2f;
    g_defs[4].worker_time = 10.0f;
    g_buildable_counts[4] = 1;
    g_buildables[4][0] = 5;
    strcpy(g_defs[5].unitname, "ARAMANA");
    strcpy(g_defs[5].category, "ARA");
    g_defs[5].mogrium_storage = 2000;
    g_defs[5].mogrium_income_per_sec = 20.0f;
    g_defs[5].yardmap_sacred = 1;
    g_defs[5].footprint_x = 3;
    g_defs[5].footprint_z = 3;
    g_defs[5].build_cost = 8564;
    g_site_blocked_def = 5;   /* the big one does not fit this pad */
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    static struct MapFeature pad;
    pad.feat_id = 0;
    pad.tile_x = 20;
    pad.tile_z = 20;
    pad.global_idx = 0;
    w.features = &pad;
    w.feature_count = 1;

    /* The priest is scanned first, the monarch second. */
    g_units[0].def_idx = 4;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 0;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_unit_count = 2;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_builder);
    ASSERT_EQ_INT(1, g_last_build_def);
    return 0;
}

/* A monarch that took on a raider by itself is still the builder: the
 * next tick replaces the chase with the lodestone its base lacks
 * (legacy:17163). With nothing to build it keeps fighting. */
static int test_ai_fighting_builder_is_retasked(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_defs[0].num_weapons = 1;
    g_defs[0].sight_distance = 232;
    g_defs[0].weapons[0].range = 250;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 1;
    g_units[1].def_idx = 3;
    g_units[1].world_x = 240;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_units[1].stable_id = 301;
    g_unit_count = 2;
    g_units[0].cmd_kind = UNIT_CMD_ATTACK;
    g_units[0].target = 1;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(0, g_last_builder);
    ASSERT_EQ_INT(1, g_last_build_def);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);

    /* Lodestone and castle standing, and the profile allows one castle
     * (the shipped one allows two): the monarch has nothing left to
     * build and stays on the raider while the castle trains. */
    g_mock_profile = "limit TARCASTL 1\n";
    TAK_AI_ResetProfile();
    for (int k = 2; k <= 3; k++) {
        g_units[k].alive = UNIT_ALIVE_ACTIVE;
        g_units[k].player_id = 2;
        g_units[k].def_idx = (uint16_t)(k - 1);
        g_units[k].build_target = -1;
        g_units[k].target = -1;
    }
    g_unit_count = 4;
    g_units[0].cmd_kind = UNIT_CMD_ATTACK;
    g_units[0].target = 1;
    g_units[0].build_target = -1;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    ASSERT_EQ_INT(3, g_last_builder);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[0].cmd_kind);
    ASSERT_EQ_INT(1, g_units[0].target);

    /* An attack the AI ordered is a mission of its own: the monarch
     * keeps it and starts nothing (legacy:17229-17238). */
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_defs[0].num_weapons = 1;
    g_defs[0].sight_distance = 232;
    g_defs[0].weapons[0].range = 250;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 1;
    g_units[1].def_idx = 3;
    g_units[1].world_x = 240;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_units[1].stable_id = 301;
    g_unit_count = 2;
    g_units[0].cmd_kind = UNIT_CMD_ATTACK;
    g_units[0].target = 1;
    g_units[0].attack_explicit = 1;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, g_begin_calls);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[0].cmd_kind);
    return 0;
}


/* ── Influence maps ────────────────────────────────────────────────── */

/* Presence, value and wealth follow the units; threat and enemy value
 * follow them only where the fog allows. */
static int test_influence_maps_follow_units_and_fog(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    static struct MapFeature pad;
    pad.feat_id = 0;
    pad.tile_x = 100;
    pad.tile_z = 100;
    pad.global_idx = 0;
    w.features = &pad;
    w.feature_count = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_visible = 0;
    hf_run_ticks(&w, 60, 1);

    int gw = 0, gh = 0;
    AI_Influence_Size(&gw, &gh);
    ASSERT_EQ_INT(16, gw);
    ASSERT_EQ_INT(16, gh);
    const Unit *troop = &g_units[hf_troop(2)];
    const Unit *lode = &g_units[hf_lode(2)];
    const Unit *king = &g_units[0];
    ASSERT_TRUE(AI_Influence_At(2, AI_INF_PRESENCE, troop->world_x, troop->world_y) > 0);
    ASSERT_TRUE(AI_Influence_At(2, AI_INF_OWN_VALUE, lode->world_x, lode->world_y) > 0);
    ASSERT_TRUE(AI_Influence_At(2, AI_INF_WEALTH, lode->world_x, lode->world_y) > 0);
    ASSERT_TRUE(AI_Influence_At(2, AI_INF_WEALTH, 1600, 1600) > 0);
    ASSERT_EQ_INT(0, AI_Influence_At(2, AI_INF_PRESENCE, 1600, 1600));
    ASSERT_EQ_INT(0, AI_Influence_At(2, AI_INF_THREAT, king->world_x, king->world_y));
    ASSERT_EQ_INT(0, AI_Influence_At(2, AI_INF_ENEMY_VALUE, king->world_x, king->world_y));
    /* No map for a human seat. */
    ASSERT_EQ_INT(0, AI_Influence_At(1, AI_INF_PRESENCE, king->world_x, king->world_y));

    g_visible = 1;
    hf_run_ticks(&w, 120, 1);
    ASSERT_TRUE(AI_Influence_At(2, AI_INF_THREAT, king->world_x, king->world_y) > 0);
    ASSERT_TRUE(AI_Influence_At(2, AI_INF_ENEMY_VALUE, king->world_x, king->world_y) > 0);
    /* A lone monarch is valuable and weak. */
    ASSERT_TRUE(AI_Influence_Weakness(2, king->world_x, king->world_y) > 0);
    /* Presence falls off over two cells and stops. */
    int cx = 0, cy = 0;
    ASSERT_TRUE(AI_Influence_CellOf(troop->world_x, troop->world_y, &cx, &cy));
    int32_t centre = AI_Influence_Cell(2, AI_INF_PRESENCE, cx, cy);
    ASSERT_TRUE(AI_Influence_Cell(2, AI_INF_PRESENCE, cx - 1, cy) < centre);
    ASSERT_TRUE(AI_Influence_Cell(2, AI_INF_PRESENCE, cx - 1, cy) > 0);
    ASSERT_EQ_INT(0, AI_Influence_Cell(2, AI_INF_PRESENCE, cx - 3, cy));
    return 0;
}

/* A map twice the largest shipped one keeps a cell of its own for each
 * 256 px: the far side no longer folds into the edge column. */
static int test_influence_covers_a_map_twice_the_largest(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    w.map_pixels_w = 20480;
    w.map_pixels_h = 20480;
    AI_Influence_Refresh(&w);
    int gw = 0, gh = 0;
    AI_Influence_Size(&gw, &gh);
    ASSERT_EQ_INT(80, gw);
    ASSERT_EQ_INT(80, gh);
    int cx = 0, cy = 0;
    ASSERT_TRUE(AI_Influence_CellOf(20000, 17000, &cx, &cy));
    ASSERT_EQ_INT(78, cx);
    ASSERT_EQ_INT(66, cy);
    return 0;
}

/* Two candidates at equal distance: the one in the weaker cell wins
 * once an army stands beside the other (A-002 over legacy:15365). */
static int test_influence_tilts_the_wave_target(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    Unit *troop = &g_units[hf_troop(2)];
    troop->world_x = 10 * AI_INF_CELL_PX;   /* on a cell edge */
    troop->world_y = 1000;
    /* Within 8 px the distance terms are 1, so only the tilt and the
     * tie-break (lowest handle) decide. */
    int east = hf_add_unit(1, HF_TROOP, troop->world_x + 3, 1000);
    int west = hf_add_unit(1, HF_TROOP, troop->world_x - 4, 1000);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(east, TAK_AI_DebugWaveTarget(2));

    for (int i = 0; i < 6; i++) {
        hf_add_unit(1, HF_TROOP, troop->world_x + 120 + 8 * i, 1000);
    }
    /* A fresh match picks again. The AI holds its plans until one is
     * declared, so the test declares one. */
    TAK_AI_BeginMatch(0);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(west, TAK_AI_DebugWaveTarget(2));
    return 0;
}

/* Seen enemies massing on a lodestone call the home units before a
 * shot lands. */
static int test_influence_exposure_calls_the_defence(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    const Unit *lode = &g_units[hf_lode(2)];
    int first = -1;
    for (int i = 0; i < 4; i++) {
        int h = hf_add_unit(1, HF_TROOP, lode->world_x + 10 + 16 * i,
                            lode->world_y - 20);
        if (first < 0) first = h;
    }
    hf_run_ticks(&w, 60, 1);
    ASSERT_TRUE(AI_Influence_Exposure(2, lode->world_x, lode->world_y) > 0);
    ASSERT_EQ_INT(1, TAK_AI_DebugDefenceOrders(2));
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[hf_troop(2)].cmd_kind);
    ASSERT_EQ_INT(first, g_units[hf_troop(2)].target);
    return 0;
}

/* Enemies over the water call no walker that cannot get at them, and a
 * bird of the seat flying over enemies is no stake to answer for. */
static int test_influence_calls_no_walker_over_the_water(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    g_defs[HF_LODE].max_velocity = 0.0f;
    int troop = hf_troop(2);
    const Unit *lode = &g_units[hf_lode(2)];
    int first = -1;
    for (int i = 0; i < 4; i++) {
        int h = hf_add_unit(1, HF_TROOP, lode->world_x + 10 + 16 * i, lode->world_y - 20);
        if (first < 0) first = h;
    }
    g_units[troop].world_x = lode->world_x - 400;
    g_conn_split = 1;
    g_conn_x = lode->world_x - 100;
    g_conn_y = 0;
    hf_run_ticks(&w, 60, 1);
    ASSERT_TRUE(AI_Influence_Exposure(2, lode->world_x, lode->world_y) > 0);
    ASSERT_EQ_INT(0, TAK_AI_DebugDefenceOrders(2));
    ASSERT_TRUE(g_units[troop].cmd_kind != UNIT_CMD_ATTACK || g_units[troop].target != first);
    g_conn_split = 0;

    enum { HF_BIRD = 8 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    strcpy(g_defs[HF_BIRD].unitname, "VERPAR");
    strcpy(g_defs[HF_BIRD].category, "VER SCOUT");
    g_defs[HF_BIRD].max_velocity = 5.0f;
    g_defs[HF_BIRD].can_fly = 1;
    g_defs[HF_BIRD].build_cost = 100;
    int32_t x = 100 * 16, y = 100 * 16;
    int bird = hf_add_unit(2, HF_BIRD, x, y);
    for (int i = 0; i < 4; i++) hf_add_unit(1, HF_TROOP, x + 10 + 16 * i, y - 20);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(0, AI_Influence_Exposure(2, x, y));
    ASSERT_EQ_INT(0, TAK_AI_DebugDefenceOrders(2));
    /* A builder there is one. */
    g_defs[HF_BIRD].cap_flags = UNIT_CAP_BUILDER;
    g_units[bird].cmd_kind = UNIT_CMD_NONE;
    hf_run_ticks(&w, 120, 1);
    ASSERT_TRUE(AI_Influence_Exposure(2, x, y) > 0);
    g_defs[HF_BIRD].cap_flags = 0;
    return 0;
}


/* ── Planner ───────────────────────────────────────────────────────── */

static void plan_state_basic(AiPlanState *s, AiPlanCosts *c) {
    memset(s, 0, sizeof(*s));
    memset(c, 0, sizeof(*c));
    s->mana_pct = 100;
    s->build_eff = 100;
    s->lode_target = 1;
    for (int a = 0; a < AI_ACT_COUNT; a++) {
        c->allowed[a] = 1;
        c->cost[a] = 100;
    }
    c->cost[AI_ACT_HOLD] = 0;
    c->cost[AI_ACT_WAVE] = 0;
    c->unit_value = 6;
    c->tower_value = 20;
}

/* Starved with nothing building: the builder goes for the lodestone
 * and the factory still trains. The original's only training gate is
 * build efficiency (legacy:17991) and no rule makes a troop wait for a
 * lodestone (legacy:19859). A frame the pool cannot cover is what
 * stops it. */
static int test_plan_starved_builds_its_lodestone_and_trains(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.mana_pct = 10;
    s.stalling = 1;
    s.builders_idle = 1;
    s.factories = 1;
    s.factories_idle = 1;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_EQ_INT(AI_ACT_BUILD_LODESTONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    ASSERT_EQ_INT(AI_GOAL_ECONOMY, goal);
    ASSERT_EQ_INT(AI_ACT_TRAIN, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    /* The lodestone on its way eats the pool: the factory waits until
     * the frames are covered again. */
    s.lodestones_pending = 1;
    s.build_eff = 20;
    ASSERT_EQ_INT(AI_ACT_NONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    s.build_eff = 60;
    ASSERT_EQ_INT(AI_ACT_TRAIN, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    ASSERT_EQ_INT(AI_GOAL_ARMY, goal);
    /* No factory at all: the army plan is build one, then train. */
    plan_state_basic(&s, &c);
    s.builders_idle = 1;
    AiPlan plan;
    ASSERT_EQ_INT(1, AI_Plan_Solve(&s, &c, AI_GOAL_ARMY, &plan));
    ASSERT_EQ_INT(2, plan.step_count);
    ASSERT_EQ_INT(AI_ACT_BUILD_FACTORY, plan.steps[0]);
    ASSERT_EQ_INT(AI_ACT_TRAIN, plan.steps[1]);
    ASSERT_EQ_INT(200, plan.cost);
    return 0;
}

/* A threatened home is answered before a free site is taken. */
static int test_plan_threatened_defends_before_expanding(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.lodestones = 1;
    s.site_near = 1;
    s.free_sites = 1;
    s.lode_target = 1;
    s.builders_idle = 1;
    s.exposure = 30;
    s.threat_home = 40;
    s.army = 40;
    s.army_home = 10;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_EQ_INT(AI_ACT_BUILD_TOWER, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    ASSERT_EQ_INT(AI_GOAL_DEFEND, goal);
    ASSERT_EQ_INT(AI_ACT_HOLD, AI_Plan_NextAction(&s, &c, AI_ACTOR_ARMY, &goal));
    ASSERT_EQ_INT(AI_GOAL_DEFEND, goal);
    /* No tower to build: the defence plans a factory to train from,
     * still ahead of the expansion. */
    c.allowed[AI_ACT_BUILD_TOWER] = 0;
    ASSERT_EQ_INT(AI_ACT_BUILD_FACTORY, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    ASSERT_EQ_INT(AI_GOAL_DEFEND, goal);
    /* Threat gone, home held: the free site is the builder's job. */
    s.exposure = 0;
    s.threat_home = 0;
    s.army_home = 40;
    s.lode_target = 2;
    ASSERT_EQ_INT(AI_ACT_BUILD_LODESTONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    ASSERT_EQ_INT(AI_GOAL_EXPAND, goal);
    return 0;
}

/* Profile weight 0 forbids an action, a limit caps the lodestones. */
static int test_plan_profile_forbids_and_caps(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.builders_idle = 1;
    c.allowed[AI_ACT_BUILD_LODESTONE] = 0;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_EQ_INT(AI_ACT_BUILD_FACTORY, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    ASSERT_EQ_INT(AI_GOAL_ARMY, goal);
    plan_state_basic(&s, &c);
    s.lodestones = 2;
    s.lode_target = 2;   /* capped by the limit */
    s.free_sites = 4;
    s.site_near = 4;
    s.army = 100;
    s.builders_idle = 1;
    /* The same profile caps the producers, so nothing else is left
     * for this builder to want. */
    c.allowed[AI_ACT_BUILD_FACTORY] = 0;
    ASSERT_EQ_INT(0, AI_Plan_GoalPriority(&s, AI_GOAL_ECONOMY));
    /* Free sites do not get past the cap: no expansion plan, and the
     * builder has nothing to do. */
    AiPlan plan;
    ASSERT_EQ_INT(0, AI_Plan_Solve(&s, &c, AI_GOAL_EXPAND, &plan));
    ASSERT_EQ_INT(AI_ACT_NONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    return 0;
}

/* The gates read build efficiency, not the pool: a structure pick at
 * 70 percent (legacy:17201) and training at 7/30 (legacy:17991). An
 * empty pool with nothing building gates neither. */
static int test_plan_build_efficiency_gates(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.lodestones = 1;
    s.builders_idle = 1;
    s.build_eff = 69;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_EQ_INT(AI_ACT_NONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    s.build_eff = 70;
    ASSERT_EQ_INT(AI_ACT_BUILD_FACTORY, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    /* A pool at 4 percent with nothing building still builds. */
    s.mana_pct = 4;
    s.build_eff = 100;
    ASSERT_EQ_INT(AI_ACT_BUILD_FACTORY, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    s.factories = 1;
    s.factories_idle = 1;
    s.build_eff = 22;
    ASSERT_EQ_INT(AI_ACT_NONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    s.build_eff = 23;
    ASSERT_EQ_INT(AI_ACT_TRAIN, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    return 0;
}

/* An army is never finished. The original draws from a weighted build
 * list every pass and stops only where a per-type limit bites
 * (legacy:21281-21294, :21339-21343). */
static int test_plan_army_is_never_finished(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.threat_total = 0;      /* fog: nothing seen, the floor rules */
    s.army = 32;             /* already past that floor */
    s.lodestones = 1;        /* economy met, so it masks nothing */
    s.factories = 1;
    s.factories_idle = 1;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_TRUE(AI_Plan_GoalPriority(&s, AI_GOAL_ARMY) > 0);
    ASSERT_EQ_INT(AI_ACT_TRAIN, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    ASSERT_EQ_INT(AI_GOAL_ARMY, goal);
    /* An army that size ranks behind the economy, and still behind a
     * free site, so it takes nothing away from either. */
    s.lodestones = 0;
    ASSERT_TRUE(AI_Plan_GoalPriority(&s, AI_GOAL_ECONOMY) >
                AI_Plan_GoalPriority(&s, AI_GOAL_ARMY));
    s.lodestones = 1;
    s.site_near = 1;
    s.free_sites = 1;
    ASSERT_TRUE(AI_Plan_GoalPriority(&s, AI_GOAL_EXPAND) >
                AI_Plan_GoalPriority(&s, AI_GOAL_ARMY));
    /* The profile's limit is what ends it: nothing left to train. */
    c.allowed[AI_ACT_TRAIN] = 0;
    ASSERT_EQ_INT(AI_ACT_NONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    return 0;
}

/* A producer already standing is no reason to plan no more of them.
 * The original grows its count as the match runs (legacy:16254-16266)
 * up to the profile's limit, and only a frame in flight waits. */
static int test_plan_a_standing_producer_does_not_stop_the_next(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.lodestones = 1;        /* economy met, so it masks nothing */
    s.builders_idle = 1;
    s.factories = 1;         /* one already standing */
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_EQ_INT(AI_ACT_BUILD_FACTORY,
                  AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    /* One frame at a time: while that one builds, the builder waits. */
    s.factories_pending = 1;
    ASSERT_EQ_INT(AI_ACT_NONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    /* The profile's limit is what finally stops it. */
    s.factories_pending = 0;
    c.allowed[AI_ACT_BUILD_FACTORY] = 0;
    ASSERT_EQ_INT(AI_ACT_NONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    return 0;
}

/* Two producers standing idle start two units in the one tick. The
 * original asks each producer whether it already has a build mission
 * and never asks the player (legacy:17992-17997), so its output is
 * the number of producers it owns. */
static int test_ai_every_idle_producer_starts_a_unit(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_mock_mana = 6000;
    g_mock_max_mana = 6000;
    /* Two castles standing, the lodestone the economy wanted, and a
     * troop already on the way from an earlier tick. The only thing
     * left to want is more army. */
    static const int defs[4] = { 1, 2, 2, 3 };
    for (int k = 0; k < 4; k++) {
        Unit *u = &g_units[1 + k];
        u->alive = UNIT_ALIVE_ACTIVE;
        u->player_id = 2;
        u->def_idx = (uint16_t)defs[k];
        u->build_target = -1;
        u->target = -1;
        u->stable_id = 400u + (uint32_t)k;
    }
    g_units[4].under_construction = 1;
    g_unit_count = 5;
    /* The monarch is busy, so every call counted here is a producer. */
    g_units[0].cmd_kind = UNIT_CMD_BUILD;
    g_units[0].build_target = 1;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    ASSERT_EQ_INT(3, g_last_build_def);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[2].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[3].cmd_kind);

    /* One already working takes no second order, and the other still
     * does: one order per producer, not one per player. */
    g_units[3].cmd_kind = UNIT_CMD_NONE;
    g_units[3].build_target = -1;
    g_begin_calls = 0;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(3, g_last_builder);
    return 0;
}

/* Through the tick: seen enemies at the monarch's feet and a tower on
 * the build list, the monarch raises the tower, not the castle and not
 * a lodestone on the free pad. */
static int test_ai_threatened_builds_a_tower_before_expanding(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_mock_mana = 6000;
    g_mock_max_mana = 6000;
    strcpy(g_defs[4].unitname, "TARTOWER");
    strcpy(g_defs[4].category, "TAR TOWER");
    g_defs[4].num_weapons = 1;
    g_defs[4].weapons[0].range = 300;
    g_defs[4].weapons[0].damage = 40;
    g_buildable_counts[0] = 3;
    g_buildables[0][2] = 4;
    g_defs[1].yardmap_sacred = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    static struct MapFeature pad;
    pad.feat_id = 0;
    pad.tile_x = 30;
    pad.tile_z = 30;
    pad.global_idx = 0;
    w.features = &pad;
    w.feature_count = 1;
    for (int i = 0; i < 4; i++) {
        int h = g_unit_count++;
        g_units[h].alive = UNIT_ALIVE_ACTIVE;
        g_units[h].player_id = 1;
        g_units[h].def_idx = 3;
        g_units[h].world_x = 100 + 16 * i;
        g_units[h].world_y = 50;
        g_units[h].target = -1;
        g_units[h].stable_id = 500u + (uint32_t)h;
    }
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(4, g_last_build_def);

    /* The same seat unthreatened and short of mana takes the pad. */
    setup_ai_progression_fixture(&w);
    g_mock_mana = 100;
    g_mock_max_mana = 1000;
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    w.features = &pad;
    w.feature_count = 1;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_build_def);
    return 0;
}

/* Through the tick: starved with a castle standing idle, the monarch
 * builds the lodestone and the castle trains beside it, since no frame
 * is eating the pool yet (legacy:17991). */
static int test_ai_starved_builds_and_trains(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 2;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_unit_count = 2;
    g_mock_mana = 100;
    g_mock_max_mana = 1000;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_builder);
    ASSERT_EQ_INT(3, g_last_build_def);

    /* The castle idle again and the pool back: it trains once more,
     * while the monarch is still on its lodestone. */
    g_units[1].cmd_kind = UNIT_CMD_NONE;
    g_units[1].build_target = -1;
    g_mock_mana = 900;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(3, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_builder);
    ASSERT_EQ_INT(3, g_last_build_def);
    return 0;
}

/* The AI's share of the simulation hash covers the state a save has to
 * carry and a lockstep peer has to agree on: the generator, the tick
 * the AI last ran, the per player records and the order matrices. */
static int test_ai_state_reaches_the_sim_hash(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    hf_run_ticks(&w, 60, 1);

    uint32_t a = TAK_SimHash_AI(TAK_SIM_HASH_SEED);
    ASSERT_TRUE(a == TAK_SimHash_AI(TAK_SIM_HASH_SEED));
    ASSERT_TRUE(a != TAK_SIM_HASH_SEED);

    /* The running value is carried through rather than discarded, so
     * the AI cannot mask a difference the caller already found. */
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED + 1u) != a);

    /* Another round of waves moves orders, targets and the tick. */
    hf_run_ticks(&w, 180, 1);
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) != a);
    return 0;
}

/* The AI draws from the session seed. Two matches with different seeds
 * hold different AI state after their first tick, and the same seed
 * twice holds the same. Before, the first tick of a match reset the
 * stream to a fixed constant, so the seed could never reach it. */
static int test_ai_stream_follows_the_session_seed(void) {
    GameWorld w;
    reset_mock(&w);
    TAK_AI_BeginMatch(0);
    TAK_AI_TickSkirmish(&w);
    unsigned int h0 = TAK_SimHash_AI(TAK_SIM_HASH_SEED);

    reset_mock(&w);
    TAK_AI_BeginMatch(5);
    TAK_AI_TickSkirmish(&w);
    unsigned int h5 = TAK_SimHash_AI(TAK_SIM_HASH_SEED);
    ASSERT_TRUE(h0 != h5);

    reset_mock(&w);
    TAK_AI_BeginMatch(5);
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT((int)h5, (int)TAK_SimHash_AI(TAK_SIM_HASH_SEED));
    return 0;
}

/* Issue #191. The ring search asks the pathfinder before it takes a
 * clear spot, on the builder's own class, as the original does with
 * the site it chose (legacy:17327). A wall west of the monarch makes
 * every site on that side no route, so the pick lands east, and a
 * builder walled in on every side starts nothing after a bounded
 * number of route checks rather than searching the whole ring. */
static int test_ai_sites_only_where_the_builder_can_walk(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    /* One search's checks are counted. A kept monarch plans on past a
     * search that fails and runs more than one (A-017). */
    w.cfg.monarch_expendable = 1;
    g_units[0].world_x = 2000;
    g_units[0].world_y = 2000;
    g_path_walled = 1;
    g_path_wall_x = 2000;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_build_def);
    printf("[sited at %d,%d after %d route checks] ",
           g_last_build_x, g_last_build_y, g_path_calls);
    ASSERT_TRUE(g_path_calls > 0);
    ASSERT_TRUE(g_last_build_x >= 2000);

    /* Walled in: nothing reachable, so nothing is started, and the
     * search stops after a handful of checks. */
    setup_ai_progression_fixture(&w);
    /* One search's checks are counted. A kept monarch plans on past a
     * search that fails and runs more than one (A-017). */
    w.cfg.monarch_expendable = 1;
    g_units[0].world_x = 2000;
    g_units[0].world_y = 2000;
    g_path_walled = 1;
    g_path_wall_x = 100000;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, g_begin_calls);
    ASSERT_TRUE(g_path_calls > 0 && g_path_calls <= 12);
    return 0;
}

/* Issue #191. A builder's give up reaches the seat that ordered the
 * build, and for a minute its site search passes that spot by. */
/* The tick in a second each of `seats` computer seats, players 2 on,
 * thinks on, or -1 for a seat that thought other than once. */
static void think_ticks(int seats, int stagger, int *out) {
    GameWorld w;
    reset_mock(&w);
    for (int p = 2; p < 2 + seats; p++) w.cfg.players[p - 1].kind = TAK_SLOT_AI;
    g_units[0].alive = UNIT_ALIVE_ACTIVE;
    g_units[0].player_id = 1;
    g_unit_count = 1;
    TAK_AI_DebugSetStagger(stagger);
    uint32_t before[TAK_MAX_PLAYERS + 1];
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        before[p] = TAK_AI_DebugThinks(p);
        out[p] = -1;
    }
    for (int now = 60; now < 120; now++) {
        w.skirmish_elapsed_ticks = now;
        TAK_AI_TickSkirmish(&w);
        for (int p = 2; p < 2 + seats; p++) {
            uint32_t n = TAK_AI_DebugThinks(p);
            if (n != before[p]) {
                out[p] = (n == before[p] + 1 && out[p] < 0) ? now - 60 : -2;
                before[p] = n;
            }
        }
    }
    TAK_AI_DebugSetStagger(0);
}

/* Seven computer seats used to think on one tick a second, so their
 * work landed in one frame and the browser's sound starved. Each now
 * thinks once a second on a tick of its own, the first on tick 0 as
 * before, which leaves a game with one computer seat as it was. */
static int test_ai_seats_think_on_ticks_of_their_own(void) {
    int at[TAK_MAX_PLAYERS + 1];
    think_ticks(7, 1, at);
    printf("[seven seats think at");
    for (int p = 2; p <= 8; p++) printf(" %d", at[p]);
    printf("] ");
    ASSERT_EQ_INT(0, at[2]);
    for (int p = 2; p <= 8; p++) {
        ASSERT_TRUE(at[p] >= 0);
        for (int q = 2; q < p; q++) ASSERT_TRUE(at[p] != at[q]);
    }
    think_ticks(1, 1, at);
    ASSERT_EQ_INT(0, at[2]);
    think_ticks(7, 0, at);
    for (int p = 2; p <= 8; p++) ASSERT_EQ_INT(0, at[p]);

    /* And each seat's wave deadlines fall on ticks it thinks on. They
     * ran on the whole minute, which a seat off tick 0 never sees, so
     * six of seven seats never ran out of patience. */
    GameWorld w;
    reset_mock(&w);
    for (int p = 2; p <= 8; p++) w.cfg.players[p - 1].kind = TAK_SLOT_AI;
    TAK_AI_DebugSetStagger(1);
    for (int p = 2; p <= 8; p++) {
        int due = 0;
        for (int now = 60; now < 60 + 1800; now++) {
            w.skirmish_elapsed_ticks = now;
            int thinks_now = 0;
            uint32_t before = TAK_AI_DebugThinks(p);
            g_units[0].alive = UNIT_ALIVE_ACTIVE;
            g_units[0].player_id = 1;
            g_unit_count = 1;
            TAK_AI_TickSkirmish(&w);
            thinks_now = TAK_AI_DebugThinks(p) != before;
            if (thinks_now && TAK_AI_DebugPatienceDue(&w, p, now)) due++;
        }
        if (due != 1) printf("[seat %d ran out of patience %d times] ", p, due);
        ASSERT_EQ_INT(1, due);
    }
    TAK_AI_DebugSetStagger(0);
    return 0;
}

static int test_ai_remembers_a_site_its_builder_gave_up_on(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    g_units[0].world_x = 2000;
    g_units[0].world_y = 2000;
    /* The ring, whose first pick is the same one every time. */
    TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_SPACING);
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    int32_t sx = g_last_build_x, sy = g_last_build_y;
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);
    ASSERT_EQ_INT(0, TAK_AI_DebugFailedSites(2));

    /* units.c reports the give up, then ends the order. */
    TAK_AI_NotifyGiveUp(0);
    ASSERT_EQ_INT(1, TAK_AI_DebugFailedSites(2));
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    int64_t dx = (int64_t)g_last_build_x - sx, dy = (int64_t)g_last_build_y - sy;
    printf("[gave up at %d,%d, next site %d,%d] ", sx, sy,
           g_last_build_x, g_last_build_y);
    ASSERT_TRUE(dx * dx + dy * dy > 128 * 128);

    /* The same report twice is one site, not two. */
    g_units[0].cmd_x = sx;
    g_units[0].cmd_y = sy;
    TAK_AI_NotifyGiveUp(0);
    ASSERT_EQ_INT(1, TAK_AI_DebugFailedSites(2));

    /* A minute on it is forgotten and the spot is the first pick again. */
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    w.skirmish_elapsed_ticks = 120 + 3600;
    ASSERT_EQ_INT(0, TAK_AI_DebugFailedSites(2));
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(3, g_begin_calls);
    ASSERT_EQ_INT(sx, g_last_build_x);
    ASSERT_EQ_INT(sy, g_last_build_y);

    /* A human's builder is nobody's to remember, and neither is a
     * unit that gave up anything but a build. */
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 1;
    g_units[1].def_idx = 0;
    g_units[1].cmd_kind = UNIT_CMD_BUILD;
    g_units[1].cmd_x = 500;
    g_units[1].cmd_y = 500;
    g_unit_count = 2;
    TAK_AI_NotifyGiveUp(1);
    ASSERT_EQ_INT(0, TAK_AI_DebugFailedSites(1));
    g_units[0].cmd_kind = UNIT_CMD_MOVE;
    TAK_AI_NotifyGiveUp(0);
    ASSERT_EQ_INT(0, TAK_AI_DebugFailedSites(2));
    return 0;
}

/* Issue #191. The failed sites are simulation state: they reach the
 * hash and they come back from a save, and a save from before them
 * loads with none. */
static int test_ai_failed_sites_are_hashed_and_saved(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    /* A seat without the upgrades keeps no readings (A-020). */
    TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_UPGRADE);
    TAK_AI_TickSkirmish(&w);
    uint32_t before = TAK_SimHash_AI(TAK_SIM_HASH_SEED);
    TAK_AI_NotifyGiveUp(0);
    uint32_t after = TAK_SimHash_AI(TAK_SIM_HASH_SEED);
    ASSERT_TRUE(before != after);

    unsigned int n = TAK_AI_StateBytes();
    unsigned char *buf = (unsigned char *)malloc(n);
    ASSERT_TRUE(buf != NULL);
    TAK_AI_SaveState(buf);
    TAK_AI_BeginMatch(0);
    ASSERT_EQ_INT(0, TAK_AI_DebugFailedSites(2));
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, n));
    ASSERT_EQ_INT(1, TAK_AI_DebugFailedSites(2));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) == after);

    /* What a build before this one wrote is this payload's prefix: the
     * groups and who is in them first, then the strength seen at the
     * target, then the wave reachability tail, then the failed sites. */
    /* A build before the upgrades wrote none of theirs. */
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, TAK_AI_DebugStateBytesBeforeUpgrade()));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) == after);
    /* A build with one ferry a seat wrote none of the rest. */
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, TAK_AI_DebugStateBytesBeforeSea()));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) == after);
    /* A build before the ferries wrote no ferry tail (A-013). */
    unsigned int ferry_n = TAK_AI_DebugStateBytesBeforeSea() -
                           (unsigned int)(TAK_MAX_PLAYERS + 1) * 19u * 4u;
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, ferry_n));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) == after);
    /* A build before the 8192 unit pool wrote 2048 members. */
    unsigned int members_n = ferry_n - (8192u - 2048u);
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, members_n));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) == after);
    unsigned int groups_n = ferry_n - ((unsigned int)(TAK_MAX_PLAYERS + 1) * 4u * 36u + 8192u);
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, groups_n));
    ASSERT_EQ_INT(1, TAK_AI_DebugFailedSites(2));
    unsigned int strength_n = groups_n - (unsigned int)(TAK_MAX_PLAYERS + 1) * 12u;
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, strength_n));
    ASSERT_EQ_INT(1, TAK_AI_DebugFailedSites(2));
    unsigned int reach_n = strength_n - (unsigned int)(TAK_MAX_PLAYERS + 1) * 4u;
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, reach_n));
    ASSERT_EQ_INT(1, TAK_AI_DebugFailedSites(2));
    ASSERT_EQ_INT(1, TAK_AI_DebugWaveTargetReachable(2));
    unsigned int old_n = reach_n -
        (unsigned int)(TAK_MAX_PLAYERS + 1) * (16u * 3u + 1u) * 4u;
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, old_n));
    ASSERT_EQ_INT(0, TAK_AI_DebugFailedSites(2));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) == before);
    ASSERT_EQ_INT(-1, TAK_AI_LoadState(buf, old_n - 1u));
    free(buf);
    return 0;
}

/* A-020. A seat at peace and growing takes down its basic lodestone
 * nearest home, and only that, and its tier II builder raises the better
 * one on the same pad. What is under way is in the hash and the save. */
static int test_ai_upgrades_a_home_lodestone(int on) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    if (!on) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_UPGRADE);
    w.num_start_positions = 1;
    w.start_positions[0].player = 2;
    w.start_positions[0].x = 64;
    w.start_positions[0].z = 64;
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    strcpy(g_defs[6].unitname, "TARPRIES");
    strcpy(g_defs[6].category, "TAR BUILDER");
    g_defs[6].cap_flags = UNIT_CAP_BUILDER;
    g_defs[6].max_velocity = 1.0f;
    g_defs[6].worker_time = 10.0f;
    g_buildable_counts[6] = 1;
    g_buildables[6][0] = 7;
    strcpy(g_defs[7].unitname, "TARMANA");
    strcpy(g_defs[7].category, "TAR");
    g_defs[7].yardmap_sacred = 1;
    g_defs[7].footprint_x = 3;
    g_defs[7].footprint_z = 3;
    g_defs[7].mogrium_storage = 1000;
    g_defs[7].mogrium_income_per_sec = 20.0f;
    g_buildable_counts[0] = 0;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 1.0f;
    g_sacred_def.footprint_x = 2;
    g_sacred_def.footprint_z = 2;
    static struct MapFeature pads[2];
    memset(pads, 0, sizeof(pads));
    pads[0].tile_x = 100;   /* the far one */
    pads[0].tile_z = 64;
    pads[1].tile_x = 70;    /* the one nearest home */
    pads[1].tile_z = 64;
    w.features = pads;
    w.feature_count = 2;
    g_unit_count = 5;
    g_units[0].world_x = 1024;
    g_units[0].world_y = 900;
    for (int k = 1; k < 5; k++) g_units[k] = g_units[0];
    g_units[1].def_idx = 1;
    g_units[1].world_x = 100 * 16 + 16;
    g_units[1].world_y = 64 * 16 + 16;
    g_units[2].def_idx = 1;
    g_units[2].world_x = 70 * 16 + 16;
    g_units[2].world_y = 64 * 16 + 16;
    g_units[3].def_idx = 6;
    g_units[3].world_x = 1300;
    g_units[3].world_y = 1300;
    g_units[4].def_idx = 2;    /* a castle, never to be taken down */
    g_units[4].world_x = 900;
    g_units[4].world_y = 1100;

    /* Two minutes with nothing grown: nothing is taken down. */
    int t = hf_run_ticks(&w, 120, 130);
    ASSERT_EQ_INT(0, TAK_AI_DebugUpgradeStage(2));
    g_units[5] = g_units[0];
    g_units[5].def_idx = 3;
    g_unit_count = 6;
    t = hf_run_ticks(&w, t + 60, 4);
    if (!on) {
        ASSERT_EQ_INT(0, TAK_AI_DebugUpgradeStage(2));
        ASSERT_EQ_INT(0, g_selfd_calls);
        return 0;
    }
    /* Grown and at peace: the priest walks to the pad nearest home. */
    ASSERT_EQ_INT(1, TAK_AI_DebugUpgradeStage(2));
    ASSERT_EQ_INT(3, g_last_move_handle);
    ASSERT_EQ_INT(0, g_selfd_calls);

    /* Beside it, the lodestone counts down, and nothing else. */
    g_units[3].world_x = 70 * 16 + 16;
    g_units[3].world_y = 64 * 16 + 88;
    g_units[3].cmd_kind = UNIT_CMD_NONE;
    t = hf_run_ticks(&w, t + 60, 1);
    ASSERT_EQ_INT(2, TAK_AI_DebugUpgradeStage(2));
    ASSERT_EQ_INT(1, g_selfd_calls);
    ASSERT_EQ_INT(1, g_selfd[2]);

    /* It is in the hash and comes back from a save. */
    uint32_t h = TAK_SimHash_AI(TAK_SIM_HASH_SEED);
    unsigned int n = TAK_AI_StateBytes();
    unsigned char *buf = (unsigned char *)malloc(n);
    ASSERT_TRUE(buf != NULL);
    TAK_AI_SaveState(buf);
    TAK_AI_BeginMatch(0);
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) != h);
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, n));
    free(buf);
    ASSERT_EQ_INT(2, TAK_AI_DebugUpgradeStage(2));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) == h);

    /* Gone: the priest raises the divine one, the pad's top left cell its own. */
    g_units[2].alive = 0;
    int begun = g_begin_calls;
    t = hf_run_ticks(&w, t + 60, 1);
    ASSERT_EQ_INT(3, TAK_AI_DebugUpgradeStage(2));
    ASSERT_EQ_INT(begun + 1, g_begin_calls);
    ASSERT_EQ_INT(3, g_last_builder);
    ASSERT_EQ_INT(7, g_last_build_def);
    ASSERT_EQ_INT(70 * 16 + 24, g_last_build_x);
    ASSERT_EQ_INT(64 * 16 + 24, g_last_build_y);

    /* Up and finished: done, one upgrade. */
    g_units[6] = g_units[0];
    g_units[6].def_idx = 7;
    g_units[6].world_x = 70 * 16 + 24;
    g_units[6].world_y = 64 * 16 + 24;
    g_unit_count = 7;
    g_units[3].cmd_kind = UNIT_CMD_NONE;
    g_units[3].build_target = -1;
    hf_run_ticks(&w, t + 60, 1);
    ASSERT_EQ_INT(0, TAK_AI_DebugUpgradeStage(2));
    ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_UPGRADES));
    ASSERT_EQ_INT(1, g_selfd_calls);
    ASSERT_EQ_INT(0, g_selfd[4] + g_selfd[1] + g_selfd[0]);
    return 0;
}

/* Issue #191. A pad the builder has no way to is passed by for the
 * nearest one it can walk to, and is remembered, which takes it off
 * the plan's count of free sites too. */
static int test_ai_expands_to_a_pad_it_can_walk_to(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_buildable_counts[0] = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = 2;
    g_sacred_def.footprint_z = 2;
    static struct MapFeature pads[2];
    memset(pads, 0, sizeof(pads));
    pads[0].tile_x = 100;   /* the near one, west of the wall */
    pads[0].tile_z = 125;
    pads[1].tile_x = 200;   /* the far one, east of it */
    pads[1].tile_z = 125;
    w.features = pads;
    w.feature_count = 2;
    g_units[0].world_x = 2000;
    g_units[0].world_y = 2000;
    g_path_walled = 1;
    g_path_wall_x = 1900;

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_build_def);
    ASSERT_EQ_INT(200 * 16 + 16, g_last_build_x);
    ASSERT_EQ_INT(1, TAK_AI_DebugFailedSites(2));
    return 0;
}

/* Issue #192. A factory's draw covers every unit it can make, with the
 * original's build score behind the profile weight (legacy:19859,
 * legacy:21300): a builder type with none owned scores 1 plus the
 * limit band of 30, four times over for the first of its kind and
 * capped at 100, against 21 four times over for an armed troop. So a
 * Taros castle with a monarch at work and a builder in its list starts
 * the builder within a few draws. */
static int test_ai_factory_trains_a_builder_by_the_originals_weight(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    g_mock_mana = 5000;
    g_mock_max_mana = 5000;
    g_mock_income = 50;
    strcpy(g_defs[3].movement_class, "GROUND2");
    strcpy(g_defs[4].unitname, "TARTB");
    strcpy(g_defs[4].category, "TAR BUILDER");
    strcpy(g_defs[4].movement_class, "GROUND2");
    g_defs[4].cap_flags = UNIT_CAP_BUILDER;
    g_defs[4].max_velocity = 1.45f;
    g_defs[4].worker_time = 10.0f;
    g_buildable_counts[2] = 2;
    g_buildables[2][0] = 3;
    g_buildables[2][1] = 4;
    g_mock_profile = "weight TARTROOP 8\nweight TARTB 10\nlimit TARTB 10\n";
    TAK_AI_ResetProfile();

    /* The monarch is at work on a frame, the castle stands idle. */
    g_units[0].cmd_kind = UNIT_CMD_BUILD;
    g_units[0].build_target = 1;
    g_units[1].alive = UNIT_ALIVE_ACTIVE;
    g_units[1].player_id = 2;
    g_units[1].def_idx = 1;
    g_units[1].build_target = -1;
    g_units[1].target = -1;
    g_units[2].alive = UNIT_ALIVE_ACTIVE;
    g_units[2].player_id = 2;
    g_units[2].def_idx = 2;
    g_units[2].build_target = -1;
    g_units[2].target = -1;
    g_unit_count = 3;

    int draws = 0, builder_at = -1;
    for (int k = 0; k < 12 && builder_at < 0; k++) {
        w.skirmish_elapsed_ticks = 60 * (k + 1);
        g_begin_calls = 0;
        TAK_AI_TickSkirmish(&w);
        ASSERT_EQ_INT(1, g_begin_calls);
        ASSERT_EQ_INT(2, g_last_builder);
        draws++;
        if (g_last_build_def == 4) builder_at = k;
        g_units[2].cmd_kind = UNIT_CMD_NONE;
        g_units[2].build_target = -1;
    }
    printf("[builder on draw %d of %d] ", builder_at + 1, draws);
    ASSERT_TRUE(builder_at >= 0);

    /* One at a time: while a builder is in the yard the band is off
     * (legacy:19951) and the castle trains troops. */
    g_units[3].alive = UNIT_ALIVE_ACTIVE;
    g_units[3].player_id = 2;
    g_units[3].def_idx = 4;
    g_units[3].under_construction = 1;
    g_units[3].build_target = -1;
    g_units[3].target = -1;
    g_unit_count = 4;
    for (int k = 0; k < 20; k++) {
        w.skirmish_elapsed_ticks = 60 * (k + 20);
        g_begin_calls = 0;
        TAK_AI_TickSkirmish(&w);
        ASSERT_EQ_INT(1, g_begin_calls);
        ASSERT_EQ_INT(3, g_last_build_def);
        g_units[2].cmd_kind = UNIT_CMD_NONE;
        g_units[2].build_target = -1;
    }
    return 0;
}


/* ── The tactical layer ────────────────────────────────────────────── */

/* The decomposition table on its own. A guard on the pure module, not
 * evidence: it passes without any of the wiring below it. */
static int test_htn_decomposes_the_attack(void) {
    AiWaveState s;
    memset(&s, 0, sizeof(s));
    ASSERT_EQ_INT(AI_TASK_HOLD, AI_Htn_WaveTask(&s));
    ASSERT_EQ_INT(1, AI_Htn_LaunchCount(0));
    ASSERT_EQ_INT(1, AI_Htn_LaunchCount(1));
    ASSERT_EQ_INT(AI_HTN_MAX_LAUNCH, AI_Htn_LaunchCount(999));

    s.target_known = 1;
    s.members = 9;
    s.launch = AI_Htn_LaunchCount(s.members);
    ASSERT_EQ_INT(4, s.launch);
    /* Short of strength with the target unseen: one member looks. */
    s.massed = 2;
    ASSERT_EQ_INT(AI_TASK_SCOUT, AI_Htn_WaveTask(&s));
    s.marching = 1;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.marching = 0;
    s.target_seen = 1;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    /* At strength, or out of patience, it goes. */
    s.massed = 4;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_WaveTask(&s));
    s.massed = 1;
    s.patience_due = 1;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_WaveTask(&s));
    s.patience_due = 0;
    /* A member away from the staging point is never held back. */
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_MemberTask(&s, 0, 0));
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_MemberTask(&s, 0, 1));
    return 0;
}

/* Issue #60. A wave gathers before it goes: a member that stands up
 * while the rest are away waits at home until the gathering is at
 * strength, and then the whole of it marches on one tick. */
static int test_ai_waves_gather_before_they_strike(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;                     /* fogged, so a wave marches */
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int mob[3];
    for (int k = 0; k < 3; k++)
        mob[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);

    /* Four members want two massed and have four, so all four go. */
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[hf_troop(2)].cmd_kind);
    for (int k = 0; k < 3; k++)
        ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[mob[k]].cmd_kind);

    /* One stands up at home behind them. Five members still want two
     * massed and only it is, so it waits instead of marching alone. */
    int late[3];
    late[0] = hf_add_unit(2, HF_TROOP, bx + 24, by + 24);
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[late[0]].cmd_kind);

    /* Two more join it. Seven members want three massed and three are,
     * so the gathering marches together, to one place. */
    late[1] = hf_add_unit(2, HF_TROOP, bx + 24, by + 40);
    late[2] = hf_add_unit(2, HF_TROOP, bx + 24, by + 56);
    hf_run_ticks(&w, 180, 1);
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[late[k]].cmd_kind);
        ASSERT_EQ_INT(g_units[late[0]].cmd_x, g_units[late[k]].cmd_x);
        ASSERT_EQ_INT(g_units[late[0]].cmd_y, g_units[late[k]].cmd_y);
    }
    return 0;
}

/* Issue #60. With the target unseen and nobody on the way to it, one
 * member of a gathering that is short of strength goes to look and the
 * rest keep waiting. */
static int test_ai_one_member_scouts_an_unseen_target(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    /* Five members away and fighting, two idle at home: seven want
     * three massed and have two. */
    g_units[hf_troop(2)].cmd_kind = UNIT_CMD_ATTACK;
    for (int k = 0; k < 4; k++) {
        int h = hf_add_unit(2, HF_TROOP, bx - 2000, by + 800 + 100 * k);
        g_units[h].cmd_kind = UNIT_CMD_ATTACK;
    }
    int home[2];
    for (int k = 0; k < 2; k++)
        home[k] = hf_add_unit(2, HF_TROOP, bx + 24 + 32 * k, by + 24);

    hf_run_ticks(&w, 60, 1);
    int sent = 0;
    for (int k = 0; k < 2; k++)
        if (g_units[home[k]].cmd_kind == UNIT_CMD_MOVE) sent++;
    ASSERT_EQ_INT(1, sent);
    return 0;
}

/* Issue #60. One builder, two lodestones short and starved: the whole
 * economy goal is out of reach this plan, and the seat still takes the
 * step towards it rather than finding no plan and building something
 * else with the mana it does not have. */
static int test_plan_short_by_two_with_one_builder_still_builds_one(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.mana_pct = 10;
    s.stalling = 1;
    s.lode_target = 3;
    s.lodestones = 1;
    s.builders_idle = 1;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_EQ_INT(AI_ACT_BUILD_LODESTONE,
                  AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    ASSERT_EQ_INT(AI_GOAL_ECONOMY, goal);
    return 0;
}

/* A plan may now run past three steps: two builders two lodestones
 * short reach the whole goal, and the plan says so. */
static int test_plan_reaches_a_goal_more_than_one_step_away(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.lode_target = 3;
    s.lodestones = 1;
    s.builders_idle = 2;
    AiPlan plan;
    ASSERT_EQ_INT(1, AI_Plan_Solve(&s, &c, AI_GOAL_ECONOMY, &plan));
    ASSERT_EQ_INT(1, plan.complete);
    ASSERT_EQ_INT(2, plan.step_count);
    ASSERT_EQ_INT(AI_ACT_BUILD_LODESTONE, plan.steps[0]);
    ASSERT_EQ_INT(AI_ACT_BUILD_LODESTONE, plan.steps[1]);
    s.builders_idle = 1;
    ASSERT_EQ_INT(1, AI_Plan_Solve(&s, &c, AI_GOAL_ECONOMY, &plan));
    ASSERT_EQ_INT(0, plan.complete);
    ASSERT_EQ_INT(1, plan.step_count);
    return 0;
}

/* The army's domain: what it does about strength it can see. */
static int test_htn_weighs_strength_before_it_strikes(void) {
    AiWaveState s;
    memset(&s, 0, sizeof(s));
    s.target_known = 1;
    s.target_seen = 1;
    s.members = 9;
    s.launch = AI_Htn_LaunchCount(s.members);
    s.massed = 4;
    s.wave_value = 28;
    /* At strength in numbers and a fifth stronger than what waits. */
    s.enemy_at_target = 23;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_WaveTask(&s));
    /* Not a fifth stronger: it gathers. */
    s.enemy_at_target = 24;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    /* Out of patience it goes on less, short of two to one against. */
    s.patience_due = 1;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_WaveTask(&s));
    s.enemy_at_target = 57;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    /* When the long wait is up it goes whatever waits. */
    s.siege_due = 1;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_WaveTask(&s));
    return 0;
}

static int test_htn_breaks_off_and_raids(void) {
    AiWaveState s;
    AiWavePlan plan;
    memset(&s, 0, sizeof(s));
    s.target_known = 1;
    s.target_seen = 1;
    s.members = 9;
    s.launch = AI_Htn_LaunchCount(s.members);
    s.massed = 4;
    s.wave_value = 28;
    s.enemy_at_target = 60;
    /* Members in the field facing more than twice their strength come
     * home, and the ones at home wait for them. */
    s.field = 3;
    s.field_value = 21;
    s.field_threat = 43;
    AI_Htn_Plan(&s, &plan);
    ASSERT_EQ_INT(2, plan.step_count);
    ASSERT_EQ_INT(AI_TASK_FALL_BACK, plan.steps[0]);
    ASSERT_EQ_INT(AI_TASK_MASS, plan.steps[1]);
    ASSERT_EQ_INT(AI_TASK_FALL_BACK, AI_Htn_MemberTaskIn(&plan, AI_ROLE_MEMBER, 0));
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_MemberTaskIn(&plan, AI_ROLE_MEMBER, 1));
    /* A fight they are not losing is left alone. */
    s.field_threat = 42;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.field = 0;
    s.field_value = 0;
    s.field_threat = 0;

    /* Held back by strength with a soft corner known: a raid goes
     * while the wave gathers, and only the raiders go. */
    s.raid_known = 1;
    AI_Htn_Plan(&s, &plan);
    ASSERT_EQ_INT(AI_TASK_RAID, plan.steps[0]);
    ASSERT_EQ_INT(AI_TASK_MASS, plan.steps[1]);
    ASSERT_EQ_INT(AI_TASK_RAID, AI_Htn_MemberTaskIn(&plan, AI_ROLE_RAIDER, 1));
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_MemberTaskIn(&plan, AI_ROLE_MEMBER, 1));
    /* The raid cannot be placed with a member already out, or from a
     * gathering it would take the better part of, so the planner goes
     * back and the wave gathers. */
    s.marching = 1;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.marching = 0;
    s.massed = 3;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    return 0;
}

/* A-013. A wave whose target lies over water its walkers cannot cross
 * waits while a transport is on its way, goes aboard a free one at
 * strength, and with no transport to come fights as it always has. */
static int test_htn_ferries_a_wave_over_water(void) {
    AiWaveState s;
    AiWavePlan plan;
    memset(&s, 0, sizeof(s));
    s.target_known = 1;
    s.target_seen = 1;
    s.members = 9;
    s.launch = AI_Htn_LaunchCount(s.members);
    s.hold = 6;
    s.massed = 6;
    s.wave_value = 40;
    s.cut_off = 1;
    s.ferry_coming = 1;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.patience_due = 1;
    s.siege_due = 1;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.patience_due = 0;
    s.siege_due = 0;
    s.ferry_ready = 1;
    AI_Htn_Plan(&s, &plan);
    ASSERT_EQ_INT(AI_TASK_FERRY, plan.steps[0]);
    /* Short of strength or of a full hold it waits, until the long wait
     * is up and a launch's worth is there. */
    s.enemy_at_target = 60;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.enemy_at_target = 0;
    s.massed = s.launch;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.siege_due = 1;
    ASSERT_EQ_INT(AI_TASK_FERRY, AI_Htn_WaveTask(&s));
    /* Even then not at under half the guard where it lands. */
    s.enemy_at_target = 81;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.enemy_at_target = 80;
    ASSERT_EQ_INT(AI_TASK_FERRY, AI_Htn_WaveTask(&s));
    s.enemy_at_target = 0;
    s.massed = s.launch - 1;
    ASSERT_EQ_INT(AI_TASK_MASS, AI_Htn_WaveTask(&s));
    s.siege_due = 0;
    s.massed = 6;
    s.ferry_ready = 0;
    s.ferry_coming = 0;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_WaveTask(&s));
    /* On ground it can walk, a free transport changes nothing. */
    s.cut_off = 0;
    s.ferry_ready = 1;
    s.ferry_coming = 1;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_WaveTask(&s));
    return 0;
}

/* A-013. A transport too hurt to sail is no boat coming: with nothing
 * that could make another, the seat's flyers still strike rather than
 * the whole army waiting on the water for good. */
#define HF_FERRY 7
static int test_ai_a_hurt_transport_holds_nobody_back(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    int troop = hf_troop(2);
    strcpy(g_defs[HF_FLYER].unitname, "TARDRAGON");
    strcpy(g_defs[HF_FLYER].category, "TAR AIR ATTACK");
    g_defs[HF_FLYER].max_velocity = 3.0f;
    g_defs[HF_FLYER].can_fly = 1;
    g_defs[HF_FLYER].num_weapons = 1;
    g_defs[HF_FLYER].sight_distance = 300;
    g_defs[HF_FLYER].weapons[0].range = 100;
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    int flyer = hf_add_unit(2, HF_FLYER, g_units[troop].world_x, g_units[troop].world_y);
    int ferry = hf_add_unit(2, HF_FERRY, g_units[troop].world_x + 64, g_units[troop].world_y);
    g_units[ferry].health = 20;
    g_units[ferry].carried_by = -1;
    TAK_AI_DebugSetWaveTarget(2, 0);
    for (int k = 0; k < 4; k++) hf_run_ticks(&w, 60 + 60 * k, 1);
    printf("[%s] ", TAK_AI_DebugWaveReason(2));
    ASSERT_TRUE(strcmp("wait for a boat", TAK_AI_DebugWaveReason(2)) != 0);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[flyer].cmd_kind);
    /* A sound one is a boat the walkers wait for, and the flyers go on
     * without them. */
    g_units[ferry].health = 100;
    int late = hf_add_unit(2, HF_FLYER, g_units[troop].world_x + 16, g_units[troop].world_y);
    for (int k = 0; k < 4; k++) hf_run_ticks(&w, 300 + 60 * k, 1);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[late].cmd_kind);
    hf_run_ticks(&w, 1800, 1);
    printf("[%s] ", TAK_AI_DebugWaveReason(2));
    ASSERT_TRUE(strcmp("wait for a boat", TAK_AI_DebugWaveReason(2)) == 0);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[troop].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[late].cmd_kind);
    return 0;
}

/* A-013. A transport left idle with riders still aboard, its ferry over,
 * sets them down by home rather than keep them in the hold for good. */
static int test_ai_a_transport_left_loaded_sets_its_riders_down(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    int troop = hf_troop(2);
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    int ferry = hf_add_unit(2, HF_FERRY, 3600, 400);
    g_units[ferry].carried_by = -1;
    g_units[ferry].cargo_count = 1;
    int rider = hf_add_unit(2, HF_TROOP, 3600, 400);
    g_units[rider].alive = UNIT_ALIVE_TRANSPORTED;
    g_units[rider].carried_by = (int16_t)ferry;
    (void)troop;
    g_unload_calls = 0;
    g_last_unload_handle = -1;
    hf_run_ticks(&w, 1800, 1);
    ASSERT_EQ_INT(1, g_unload_calls);
    ASSERT_EQ_INT(ferry, g_last_unload_handle);
    return 0;
}

/* A-013. Cut off with no boat coming, a wave that strikes is not broken up
 * and sent again every think: its walkers stay out on their march. */
static int test_ai_no_boat_coming_strikes_once(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    int troop = hf_troop(2);
    for (int k = 1; k < 4; k++)
        hf_add_unit(2, HF_TROOP, g_units[troop].world_x + 16 * k, g_units[troop].world_y);
    TAK_AI_DebugSetWaveTarget(2, 0);
    for (int k = 0; k < 12; k++) hf_run_ticks(&w, 60 + 60 * k, 1);
    int strikes = TAK_AI_DebugCount(2, TAK_AI_COUNT_STRIKES);
    printf("[%d strikes in 12 thinks] ", strikes);
    ASSERT_EQ_INT(1, strikes);
    return 0;
}

/* A-013. The hold a crossing waits for is what the walkers at home can
 * fill, so two at home with two more out on a march go aboard. */
static int test_ai_the_hold_waits_for_walkers_at_home_only(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 2400;
    int troop = hf_troop(2);
    hf_add_unit(2, HF_TROOP, g_units[troop].world_x + 16, g_units[troop].world_y);
    for (int k = 0; k < 2; k++) {
        int away = hf_add_unit(2, HF_TROOP, 3900, 2300 - 40 * k);
        g_units[away].cmd_kind = UNIT_CMD_MOVE;
        g_units[away].cmd_x = 3900;
        g_units[away].cmd_y = 2360;
    }
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    int ferry = hf_add_unit(2, HF_FERRY, g_units[troop].world_x + 64, g_units[troop].world_y);
    g_units[ferry].carried_by = -1;
    TAK_AI_DebugSetWaveTarget(2, 0);
    int ferried = 0;
    for (int k = 0; k < 4 && !ferried; k++) {
        hf_run_ticks(&w, 60 + 60 * k, 1);
        ferried = strcmp("ferry a full hold", TAK_AI_DebugWaveReason(2)) == 0;
    }
    printf("[%s] ", TAK_AI_DebugWaveReason(2));
    ASSERT_TRUE(ferried);
    return 0;
}

/* A-013. Walkers on their way home from a crossing called off count for
 * the hold, so two at home do not sail without the two coming back. */
static int test_ai_the_hold_counts_walkers_coming_home(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 2400;
    int troop = hf_troop(2);
    hf_add_unit(2, HF_TROOP, g_units[troop].world_x + 16, g_units[troop].world_y);
    for (int k = 0; k < 2; k++) {
        int back = hf_add_unit(2, HF_TROOP, 3900, 2300 - 40 * k);
        g_units[back].cmd_kind = UNIT_CMD_MOVE;
        g_units[back].cmd_x = g_units[troop].world_x;
        g_units[back].cmd_y = g_units[troop].world_y;
    }
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    int ferry = hf_add_unit(2, HF_FERRY, g_units[troop].world_x + 64, g_units[troop].world_y);
    g_units[ferry].carried_by = -1;
    TAK_AI_DebugSetWaveTarget(2, 0);
    int ferried = 0;
    for (int k = 0; k < 4 && !ferried; k++) {
        hf_run_ticks(&w, 60 + 60 * k, 1);
        ferried = strcmp("ferry a full hold", TAK_AI_DebugWaveReason(2)) == 0;
    }
    printf("[%s] ", TAK_AI_DebugWaveReason(2));
    ASSERT_TRUE(!ferried);
    return 0;
}

/* A-013. A cut off seat's transport waits for the next crossing. It goes
 * in with no group, and one left at the far shore or in a fight there
 * heads home rather than stay out for good. */
static int test_ai_a_transport_stands_by_for_the_next_crossing(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    int troop = hf_troop(2);
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    g_defs[HF_FERRY].num_weapons = 1;
    g_defs[HF_FERRY].weapons[0].range = 100;
    g_defs[HF_FERRY].sight_distance = 300;
    int32_t bx = g_units[troop].world_x, by = g_units[troop].world_y;
    int ferry = hf_add_unit(2, HF_FERRY, bx + 64, by);
    g_units[ferry].carried_by = -1;
    TAK_AI_DebugSetWaveTarget(2, 0);
    for (int k = 0; k < 4; k++) hf_run_ticks(&w, 60 + 60 * k, 1);
    ASSERT_EQ_INT(0, TAK_AI_DebugGroupOf(ferry));
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[ferry].cmd_kind);
    g_units[ferry].world_x = 400;
    g_units[ferry].world_y = 2000;
    g_units[ferry].cmd_kind = UNIT_CMD_ATTACK;
    g_units[ferry].attack_explicit = 1;
    hf_run_ticks(&w, 300, 1);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[ferry].cmd_kind);
    ASSERT_TRUE(g_units[ferry].cmd_x > 3100);
    /* A ship goes to open water near home rather than at the land, and
     * stays there. */
    strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
    g_defs[HF_FERRY].can_fly = 0;
    g_defs[HF_FERRY].max_slope = 40;
    g_conn_climbs = 40;
    g_units[ferry].cmd_kind = UNIT_CMD_NONE;
    hf_run_ticks(&w, 360, 1);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[ferry].cmd_kind);
    int64_t dx = (int64_t)g_units[ferry].cmd_x - bx, dy = (int64_t)g_units[ferry].cmd_y - by;
    ASSERT_TRUE(dx * dx + dy * dy <= 2048 * 2048);
    g_units[ferry].world_x = g_units[ferry].cmd_x;
    g_units[ferry].world_y = g_units[ferry].cmd_y;
    g_units[ferry].cmd_kind = UNIT_CMD_NONE;
    hf_run_ticks(&w, 420, 1);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[ferry].cmd_kind);
    return 0;
}

/* A-013. The pause after a crossing fails is a wait for a boat, not a march
 * at the sea: the mock's transport carries nobody, so every launch fails and
 * sets that pause. */
static int test_ai_the_pause_between_crossings_is_no_march(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    int troop = hf_troop(2);
    for (int k = 1; k < 4; k++)
        hf_add_unit(2, HF_TROOP, g_units[troop].world_x + 16 * k, g_units[troop].world_y);
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    int ferry = hf_add_unit(2, HF_FERRY, g_units[troop].world_x + 64, g_units[troop].world_y);
    g_units[ferry].carried_by = -1;
    TAK_AI_DebugSetWaveTarget(2, 0);
    for (int k = 0; k < 20; k++) hf_run_ticks(&w, 60 + 60 * k, 1);
    printf("[%s, %d strikes] ", TAK_AI_DebugWaveReason(2), TAK_AI_DebugCount(2, TAK_AI_COUNT_STRIKES));
    ASSERT_EQ_INT(0, TAK_AI_DebugCount(2, TAK_AI_COUNT_STRIKES));
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[troop].cmd_kind);
    return 0;
}

/* A-016. A builder bound for a pad it cannot walk to rides a free transport,
 * is set down by the pad and builds there. Near one it walks, a monarch
 * never rides, and without a transport the pad is passed by as before. */
/* What the AI holds comes back whole from a save. */
static int ai_state_round_trips(void) {
    static unsigned char buf[1 << 20];
    uint32_t hash = TAK_SimHash_AI(TAK_SIM_HASH_SEED);
    TAK_AI_SaveState(buf);
    TAK_AI_BeginMatch(0);
    if (TAK_AI_LoadState(buf, TAK_AI_StateBytes()) != 0) return 0;
    return TAK_SimHash_AI(TAK_SIM_HASH_SEED) == hash;
}

static void ride_fixture(GameWorld *w, int monarch, int transport, int *t_out) {
    static struct MapFeature pad;
    setup_ai_progression_fixture(w);
    /* The monarch's case walks to a pad far from home, as it may when
     * expendable (A-017). */
    w->cfg.monarch_expendable = monarch;
    g_defs[0].commander = monarch;
    if (!monarch) {
        strcpy(g_defs[0].unitname, "TARTB");
        strcpy(g_defs[0].category, "TAR BUILDER");
    }
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_buildable_counts[0] = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = 2;
    g_sacred_def.footprint_z = 2;
    strcpy(g_sacred_def.category, "mana");
    pad.feat_id = 0;
    pad.tile_x = 40;
    pad.tile_z = 24;
    pad.global_idx = 0;
    w->features = &pad;
    w->feature_count = 1;
    g_units[0].world_x = 3000;
    g_units[0].world_y = 2400;
    g_units[0].stable_id = 701u;
    g_units[0].carried_by = -1;
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 2.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    *t_out = -1;
    if (transport) {
        int t = g_unit_count++;
        memset(&g_units[t], 0, sizeof(g_units[t]));
        g_units[t].alive = UNIT_ALIVE_ACTIVE;
        g_units[t].player_id = 2;
        g_units[t].def_idx = HF_FERRY;
        g_units[t].world_x = 3000;
        g_units[t].world_y = 2500;
        g_units[t].target = -1;
        g_units[t].build_target = -1;
        g_units[t].carried_by = -1;
        g_units[t].stable_id = 700u;
        g_units[t].health = 100;
        g_units[t].max_health = 100;
        *t_out = t;
    }
    g_can_carry = 1;
}

static int test_ai_a_builder_rides_to_a_pad_it_cannot_walk_to(void) {
    GameWorld w;
    int t;
    ride_fixture(&w, 0, 1, &t);
    g_path_walled = 1;
    g_path_wall_x = 100000;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, g_begin_calls);
    ASSERT_EQ_INT(1, TAK_AI_DebugFerries(2));
    ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_RIDES));
    ASSERT_EQ_INT(UNIT_CMD_LOAD, g_units[t].cmd_kind);
    ASSERT_TRUE(ai_state_round_trips());
    ASSERT_EQ_INT(1, TAK_AI_DebugFerries(2));
    /* Aboard, it goes down by the pad. */
    g_units[0].alive = UNIT_ALIVE_TRANSPORTED;
    g_units[0].carried_by = (int16_t)t;
    g_units[t].cargo_count = 1;
    g_units[t].cmd_kind = UNIT_CMD_NONE;
    g_unload_calls = 0;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_unload_calls);
    ASSERT_EQ_INT(t, g_last_unload_handle);
    /* Ashore where it can walk, it builds on the pad. */
    g_units[0].alive = UNIT_ALIVE_ACTIVE;
    g_units[0].carried_by = -1;
    g_units[0].world_x = 40 * 16 + 300;
    g_units[0].world_y = 24 * 16;
    g_units[t].cargo_count = 0;
    g_units[t].cmd_kind = UNIT_CMD_UNLOAD;
    g_path_walled = 0;
    g_can_carry = 0;
    w.skirmish_elapsed_ticks = 180;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, TAK_AI_DebugFerries(2));
    w.skirmish_elapsed_ticks = 240;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_build_def);

    /* A ship meets it at a shore, sails, and only then sets it down. */
    ride_fixture(&w, 0, 1, &t);
    g_defs[HF_FERRY].can_fly = 0;
    strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
    g_site_clear = 1;
    g_path_walled = 1;
    g_path_wall_x = 100000;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, TAK_AI_DebugFerries(2));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[t].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[0].cmd_kind);
    g_units[t].cmd_kind = UNIT_CMD_NONE;
    g_units[0].world_x = g_units[0].cmd_x;
    g_units[0].world_y = g_units[0].cmd_y;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(UNIT_CMD_LOAD, g_units[t].cmd_kind);
    g_units[0].alive = UNIT_ALIVE_TRANSPORTED;
    g_units[0].carried_by = (int16_t)t;
    g_units[t].cargo_count = 1;
    g_units[t].cmd_kind = UNIT_CMD_NONE;
    g_unload_calls = 0;
    w.skirmish_elapsed_ticks = 180;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[t].cmd_kind);
    ASSERT_EQ_INT(0, g_unload_calls);
    g_units[t].world_x = g_units[t].cmd_x;
    g_units[t].world_y = g_units[t].cmd_y;
    w.skirmish_elapsed_ticks = 240;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_unload_calls);
    g_path_walled = 0;

    /* It rides a long way it could walk too, and walks a short one. */
    ride_fixture(&w, 0, 1, &t);
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, TAK_AI_DebugFerries(2));
    ride_fixture(&w, 0, 1, &t);
    g_units[0].world_x = 40 * 16 + 700;
    g_units[0].world_y = 24 * 16;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, TAK_AI_DebugFerries(2));
    ASSERT_EQ_INT(1, g_begin_calls);

    /* A monarch never rides, and with no transport or the tactic off the
     * builder walks. */
    ride_fixture(&w, 1, 1, &t);
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, TAK_AI_DebugFerries(2));
    ASSERT_EQ_INT(1, g_begin_calls);
    ride_fixture(&w, 0, 0, &t);
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, TAK_AI_DebugFerries(2));
    ASSERT_EQ_INT(1, g_begin_calls);
    ride_fixture(&w, 0, 1, &t);
    TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_RIDE);
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, TAK_AI_DebugFerries(2));
    ASSERT_EQ_INT(1, g_begin_calls);

    /* A rider or a transport lost ends the ride. */
    ride_fixture(&w, 0, 1, &t);
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, TAK_AI_DebugFerries(2));
    g_units[0].alive = UNIT_ALIVE_DEAD;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, TAK_AI_DebugFerries(2));
    ride_fixture(&w, 0, 1, &t);
    TAK_AI_TickSkirmish(&w);
    g_units[t].alive = UNIT_ALIVE_DEAD;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(0, TAK_AI_DebugFerries(2));
    g_can_carry = 0;
    return 0;
}

/* A-015. A cut off seat with its boat trains warships up to what it wants,
 * and stops once it has lost the sea or got a wave ashore. */
static int test_plan_a_cut_off_seat_trains_the_warships_it_needs(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.lodestones = 1;
    s.factories = 1;
    s.factories_idle = 0;
    s.army = 100;
    s.target_known = 1;
    s.cut_off = 1;
    s.transports = 1;
    s.fleet_makers_idle = 1;
    s.fleet = 0;
    s.fleet_want = 2;
    c.allowed[AI_ACT_TRAIN_WARSHIP] = 1;
    c.cost[AI_ACT_TRAIN_WARSHIP] = 100;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_EQ_INT(AI_ACT_TRAIN_WARSHIP, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    ASSERT_EQ_INT(AI_GOAL_FLEET, goal);
    s.fleet = 2;
    ASSERT_TRUE(AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal) != AI_ACT_TRAIN_WARSHIP);
    s.fleet = 0;
    s.sea_lost = 1;
    ASSERT_TRUE(AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal) != AI_ACT_TRAIN_WARSHIP);
    s.sea_lost = 0;
    s.foothold = 1;
    ASSERT_TRUE(AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal) != AI_ACT_TRAIN_WARSHIP);
    s.foothold = 0;
    s.cut_off = 0;
    ASSERT_TRUE(AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal) != AI_ACT_TRAIN_WARSHIP);
    return 0;
}

/* A-015. A fleet answers ships off home whatever they weigh, hunts only
 * when a fifth stronger, shells a shore with no ships about, else waits. */
static int test_htn_the_fleet_table(void) {
    AiFleetState f;
    memset(&f, 0, sizeof(f));
    ASSERT_EQ_INT(AI_TASK_STAND, AI_Htn_FleetTask(&f, NULL));
    f.ships = 1;
    f.value = 10;
    f.enemy_ships = 1;
    f.enemy_value = 100;
    f.near_home = 1;
    ASSERT_EQ_INT(AI_TASK_HUNT, AI_Htn_FleetTask(&f, NULL));
    f.near_home = 0;
    ASSERT_EQ_INT(AI_TASK_STAND, AI_Htn_FleetTask(&f, NULL));
    f.ships = AI_FLEET_SORTIE;
    f.value = 120;
    ASSERT_EQ_INT(AI_TASK_HUNT, AI_Htn_FleetTask(&f, NULL));
    f.value = 119;
    ASSERT_EQ_INT(AI_TASK_STAND, AI_Htn_FleetTask(&f, NULL));
    f.enemy_ships = 0;
    f.enemy_value = 0;
    ASSERT_EQ_INT(AI_TASK_STAND, AI_Htn_FleetTask(&f, NULL));
    f.mark_known = 1;
    ASSERT_EQ_INT(AI_TASK_SHELL, AI_Htn_FleetTask(&f, NULL));
    /* A-019. A wave at sea in a ship is sailed with by whatever ships there
     * are, after enemy ships off home. */
    f.crossing = 1;
    f.ships = 1;
    ASSERT_EQ_INT(AI_TASK_ESCORT, AI_Htn_FleetTask(&f, NULL));
    f.enemy_ships = 1;
    f.near_home = 1;
    ASSERT_EQ_INT(AI_TASK_HUNT, AI_Htn_FleetTask(&f, NULL));
    f.ships = 0;
    ASSERT_EQ_INT(AI_TASK_STAND, AI_Htn_FleetTask(&f, NULL));
    return 0;
}

/* A-015. Past the holds kept for crossings, a cut off seat's warships go at
 * the enemy's ship off its home, while a ship kept for a crossing stays. */
static int test_ai_warships_past_the_kept_holds_fight_at_sea(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 1;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    g_conn_climbs = 40;
    int troop = hf_troop(2);
    int32_t bx = g_units[troop].world_x, by = g_units[troop].world_y;
    strcpy(g_defs[HF_FERRY].unitname, "VERMAN");
    strcpy(g_defs[HF_FERRY].category, "VER SHIP ATTACK");
    strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
    g_defs[HF_FERRY].max_velocity = 2.0f;
    g_defs[HF_FERRY].max_slope = 40;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    g_defs[HF_FERRY].num_weapons = 1;
    g_defs[HF_FERRY].weapons[0].range = 200;
    g_defs[HF_FERRY].sight_distance = 300;
    int ships[5];
    for (int k = 0; k < 5; k++) {
        ships[k] = hf_add_unit(2, HF_FERRY, bx + 400 + 128 * k, by + 700);
        g_units[ships[k]].carried_by = -1;
    }
    int raider = hf_add_unit(1, HF_FERRY, bx + 300, by + 400);
    g_units[raider].carried_by = -1;
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    int kept = 0, hunting = 0;
    for (int k = 0; k < 5; k++) {
        if (g_units[ships[k]].cmd_kind == UNIT_CMD_ATTACK && g_units[ships[k]].target == raider)
            hunting++;
        else kept++;
    }
    printf("[%d ships hunt, %d kept] ", hunting, kept);
    ASSERT_EQ_INT(4, hunting);
    ASSERT_EQ_INT(1, kept);
    ASSERT_TRUE(ai_state_round_trips());
    /* A hold still carrying riders is the set down's, not the fight's. */
    int laden = -1;
    for (int k = 0; k < 5 && laden < 0; k++)
        if (g_units[ships[k]].cmd_kind == UNIT_CMD_ATTACK) laden = ships[k];
    g_units[laden].cargo_count = 1;
    g_units[laden].cmd_kind = UNIT_CMD_NONE;
    g_units[laden].target = -1;
    hf_run_ticks(&w, 120, 1);
    ASSERT_TRUE(g_units[laden].cmd_kind != UNIT_CMD_ATTACK);
    return 0;
}

/* A-013. An army waiting at home on more than a hold fills a second
 * transport while the first is still loading, and with few waiting a seat
 * runs one. */
static int ferries_for_walkers(int walkers, int convoy) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    g_can_carry = 1;
    if (!convoy) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_CONVOY);
    int troop = hf_troop(2);
    int32_t bx = g_units[troop].world_x, by = g_units[troop].world_y;
    for (int k = 1; k < walkers; k++)
        hf_add_unit(2, HF_TROOP, bx + 16 * (k % 16), by + 200 + 16 * (k / 16));
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 10;
    for (int k = 0; k < 3; k++) {
        int ferry = hf_add_unit(2, HF_FERRY, bx + 64 + 64 * k, by + 64);
        g_units[ferry].carried_by = -1;
    }
    TAK_AI_DebugSetWaveTarget(2, 0);
    for (int k = 0; k < 12; k++) hf_run_ticks(&w, 60 + 60 * k, 1);
    g_can_carry = 0;
    /* What is under way comes back whole from a save. */
    static unsigned char buf[1 << 20];
    int n = TAK_AI_DebugFerries(2);
    uint32_t hash = TAK_SimHash_AI(TAK_SIM_HASH_SEED);
    TAK_AI_SaveState(buf);
    TAK_AI_BeginMatch(0);
    if (TAK_AI_LoadState(buf, TAK_AI_StateBytes()) != 0) return -1;
    if (TAK_AI_DebugFerries(2) != n || TAK_SimHash_AI(TAK_SIM_HASH_SEED) != hash) return -2;
    return n;
}

/* A-019. A cut off seat's warship sails with a wave crossing in a ship and
 * goes at an enemy ship near it, out of the reach of home, and the armed
 * transport crosses with its fire on. With A-019 off none of it. */
static int crossing_covered(int landing) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 1;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    g_conn_climbs = 40;
    g_can_carry = 1;
    if (!landing) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_LANDING);
    enum { GUN = 10 };
    int troop = hf_troop(2);
    int32_t bx = g_units[troop].world_x, by = g_units[troop].world_y;
    /* One more than the hold, so one stays home and the seat is still cut off. */
    for (int k = 1; k < 5; k++) hf_add_unit(2, HF_TROOP, bx + 16 * k, by);
    strcpy(g_defs[HF_FERRY].unitname, "VERTRANS");
    strcpy(g_defs[HF_FERRY].category, "VER SHIP TRANSPORT");
    strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
    g_defs[HF_FERRY].max_velocity = 2.0f;
    g_defs[HF_FERRY].max_slope = 40;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    g_defs[HF_FERRY].num_weapons = 1;
    g_defs[HF_FERRY].weapons[0].range = 200;
    strcpy(g_defs[GUN].unitname, "VERFLAG");
    strcpy(g_defs[GUN].category, "VER SHIP ATTACK");
    strcpy(g_defs[GUN].movement_class, "BOAT");
    g_defs[GUN].max_velocity = 3.0f;
    g_defs[GUN].max_slope = 40;
    g_defs[GUN].num_weapons = 1;
    g_defs[GUN].weapons[0].range = 200;
    g_defs[GUN].weapons[0].damage = 40;
    g_defs[GUN].sight_distance = 300;
    int ship = hf_add_unit(2, HF_FERRY, bx + 64, by + 300);
    g_units[ship].carried_by = -1;
    int gun = hf_add_unit(2, GUN, bx - 900, by + 900);
    g_units[gun].carried_by = -1;
    TAK_AI_DebugSetWaveTarget(2, 0);
    int tick = 60;
    for (int k = 0; k < 6 && TAK_AI_DebugFerryStage(2) == 0; k++, tick += 60)
        hf_run_ticks(&w, tick, 1);
    if (TAK_AI_DebugFerryStage(2) != 1) return -1;
    int aggro = g_units[ship].aggro_mode;
    /* The wave and its ship reach the shore, and the wave goes aboard. */
    int riders[8], n = 0;
    for (int i = 0; i < g_unit_count; i++) {
        if (g_units[i].player_id != 2 || g_units[i].cmd_kind != UNIT_CMD_MOVE) continue;
        if (i != ship && g_units[i].def_idx != HF_TROOP) continue;
        if (i != ship && n < 8) riders[n++] = i;
        g_units[i].world_x = g_units[i].cmd_x;
        g_units[i].world_y = g_units[i].cmd_y;
        g_units[i].cmd_kind = UNIT_CMD_NONE;
    }
    hf_run_ticks(&w, tick, 1);
    tick += 60;
    if (TAK_AI_DebugFerryStage(2) != 2) return -2;
    for (int k = 0; k < n; k++) {
        g_units[riders[k]].alive = UNIT_ALIVE_TRANSPORTED;
        g_units[riders[k]].carried_by = (int16_t)ship;
        g_units[ship].cargo_count++;
    }
    g_units[ship].cmd_kind = UNIT_CMD_NONE;
    hf_run_ticks(&w, tick, 1);
    tick += 60;
    if (TAK_AI_DebugFerryStage(2) != 3) return -3;
    /* Out at sea, past the reach of home. */
    g_units[ship].world_x = bx - 1900;
    g_units[ship].world_y = by + 600;
    g_units[gun].cmd_kind = UNIT_CMD_NONE;
    hf_run_ticks(&w, tick, 1);
    tick += 60;
    int64_t dx = (int64_t)g_units[gun].cmd_x - g_units[ship].world_x;
    int64_t dy = (int64_t)g_units[gun].cmd_y - g_units[ship].world_y;
    int covered = g_units[gun].cmd_kind == UNIT_CMD_MOVE && dx * dx + dy * dy <= 576 * 576;
    /* An enemy ship off the crossing is gone at. */
    int raider = hf_add_unit(1, GUN, g_units[ship].world_x - 500, g_units[ship].world_y);
    g_units[raider].carried_by = -1;
    hf_run_ticks(&w, tick, 1);
    int fought = g_units[gun].cmd_kind == UNIT_CMD_ATTACK && g_units[gun].target == raider;
    g_can_carry = 0;
    g_conn_climbs = 0;
    printf("[%s: %d covered, %d fought, transport stance %d] ", landing ? "on" : "off",
           covered, fought, aggro);
    return covered * 100 + fought * 10 + aggro;
}

static int test_ai_a_crossing_at_sea_is_covered(void) {
    ASSERT_EQ_INT(110 + UNIT_AGGRO_DEFENSIVE, crossing_covered(1));
    ASSERT_EQ_INT(UNIT_AGGRO_PASSIVE, crossing_covered(0));
    return 0;
}

/* A-019. A flying transport lands its wave where it flies over the fewest
 * enemy arms on the way, not by the shortest walk past a fortress. */
static int flight_landing(int landing, int32_t *x, int32_t *y) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 2400;
    g_can_carry = 1;
    if (!landing) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_LANDING);
    int troop = hf_troop(2);
    int32_t bx = g_units[troop].world_x, by = g_units[troop].world_y;
    for (int k = 1; k < 4; k++) hf_add_unit(2, HF_TROOP, bx + 16 * k, by);
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    int ferry = hf_add_unit(2, HF_FERRY, bx + 64, by);
    g_units[ferry].carried_by = -1;
    /* A fort on the straight line in from home to the monarch it aims at. */
    for (int k = 0; k < 30; k++) hf_add_unit(1, HF_TROOP, 1600 + 16 * (k % 6), 128 + 16 * (k / 6));
    TAK_AI_DebugSetWaveTarget(2, 0);
    for (int k = 0; k < 6 && TAK_AI_DebugFerryStage(2) == 0; k++)
        hf_run_ticks(&w, 60 + 60 * k, 1);
    g_can_carry = 0;
    if (TAK_AI_DebugFerryAim(2) != 0) return -1;
    return TAK_AI_DebugFerryLanding(2, x, y);
}

/* How near the flight from (ax, ay) to (bx, by) passes the fort at (fx, fy),
 * squared. */
static double flight_pass(double ax, double ay, double bx, double by, double fx, double fy) {
    double dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
    double t = len2 > 0 ? ((fx - ax) * dx + (fy - ay) * dy) / len2 : 0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    double px = ax + t * dx - fx, py = ay + t * dy - fy;
    return px * px + py * py;
}

static int test_ai_a_flyer_lands_clear_of_the_arms_on_its_way(void) {
    int32_t ox = 0, oy = 0, fx = 0, fy = 0;
    ASSERT_EQ_INT(1, flight_landing(0, &fx, &fy));
    ASSERT_EQ_INT(1, flight_landing(1, &ox, &oy));
    double home_x = 200 * 16 + 40 + 64, home_y = 10 * 16;
    double off = flight_pass(home_x, home_y, fx, fy, 1640, 160);
    double on = flight_pass(home_x, home_y, ox, oy, 1640, 160);
    printf("[landing without the way (%d,%d) passes the fort at %.0f px squared, with it "
           "(%d,%d) at %.0f] ", fx, fy, off, ox, oy, on);
    ASSERT_TRUE(off < 256.0 * 256.0);
    ASSERT_TRUE(on > 384.0 * 384.0);
    return 0;
}

static int test_ai_a_large_army_runs_more_than_one_ferry(void) {
    int many = ferries_for_walkers(48, 1);
    int few = ferries_for_walkers(20, 1);
    int off = ferries_for_walkers(48, 0);
    printf("[48 walkers %d ferries, 20 walkers %d, 48 with one at a time %d] ", many, few, off);
    ASSERT_TRUE(many >= 2);
    ASSERT_EQ_INT(1, few);
    ASSERT_EQ_INT(1, off);
    return 0;
}

/* The original takes no target it has no route to in reach of
 * (legacy:15461-15473), so a walker leaves alone a boat off a shore it
 * cannot stand on, and takes one it can. */
static int test_ai_a_walker_leaves_a_boat_it_cannot_reach(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    int troop = hf_troop(2);
    strcpy(g_defs[HF_FERRY].unitname, "VERMAN");
    strcpy(g_defs[HF_FERRY].category, "VER SHIP TRANSPORT");
    strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
    g_defs[HF_FERRY].max_velocity = 2.0f;
    int boat = hf_add_unit(1, HF_FERRY, g_units[troop].world_x + 100, g_units[troop].world_y);
    g_units[boat].carried_by = -1;
    hf_run_ticks(&w, 60, 1);
    ASSERT_TRUE(g_units[troop].cmd_kind != UNIT_CMD_ATTACK || g_units[troop].target != boat);
    g_units[troop].cmd_kind = UNIT_CMD_NONE;
    g_units[troop].target = -1;
    g_walkers_fit = 1;
    hf_run_ticks(&w, 120, 1);
    g_walkers_fit = 0;
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[troop].cmd_kind);
    ASSERT_EQ_INT(boat, g_units[troop].target);
    /* One that reaches it from where it stands has its fight, whatever the
     * ground round the boat. */
    g_units[troop].cmd_kind = UNIT_CMD_NONE;
    g_units[troop].target = -1;
    g_defs[g_units[troop].def_idx].weapons[0].range = 150;
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[troop].cmd_kind);
    ASSERT_EQ_INT(boat, g_units[troop].target);

    /* A target on the water, say a mage, is no ground to walk to, and a
     * walker that was sent at one gives it up. */
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    troop = hf_troop(2);
    int mage = hf_add_unit(1, HF_TROOP, g_units[troop].world_x + 100, g_units[troop].world_y);
    g_stand_nowhere = 1;
    hf_run_ticks(&w, 60, 1);
    ASSERT_TRUE(g_units[troop].cmd_kind != UNIT_CMD_ATTACK || g_units[troop].target != mage);
    g_units[troop].cmd_kind = UNIT_CMD_ATTACK;
    g_units[troop].target = mage;
    hf_run_ticks(&w, 120, 1);
    ASSERT_TRUE(g_units[troop].cmd_kind != UNIT_CMD_ATTACK || g_units[troop].target != mage);
    g_stand_nowhere = 0;

    /* A melee blow lands at 40 px whatever its file says, so no sword
     * takes an enemy over narrow water. */
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    troop = hf_troop(2);
    g_defs[HF_TROOP].weapons[0].range = 300;
    g_melee_def = HF_TROOP;
    int over = hf_add_unit(1, HF_TROOP, g_units[troop].world_x + 250, g_units[troop].world_y);
    g_conn_split = 1;
    g_conn_x = g_units[troop].world_x + 125;
    g_conn_y = 0;
    hf_run_ticks(&w, 60, 1);
    ASSERT_TRUE(g_units[troop].cmd_kind != UNIT_CMD_ATTACK || g_units[troop].target != over);
    g_conn_split = 0;
    g_melee_def = -1;
    g_defs[HF_TROOP].weapons[0].range = 40;
    return 0;
}

/* A group marching at a target that has gone where no member can get at it
 * moves on rather than stand with it for as long as it lives. */
static int test_ai_a_group_drops_a_target_it_cannot_reach(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int first[4];
    first[0] = hf_troop(2);
    for (int k = 1; k < 4; k++)
        first[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(first[0]));
    ASSERT_EQ_INT(2, TAK_AI_DebugGroupMode(2, 21));
    /* Out in the field, and its target has gone on the water. */
    for (int k = 0; k < 4; k++) {
        g_units[first[k]].world_x = 1600 + 16 * k;
        g_units[first[k]].world_y = 1600;
        g_units[first[k]].cmd_kind = UNIT_CMD_NONE;
    }
    g_stand_nowhere = 1;
    hf_run_ticks(&w, 120, 1);
    g_stand_nowhere = 0;
    ASSERT_TRUE(TAK_AI_DebugGroupMode(2, 21) != 2);
    return 0;
}

/* A-013. A transport too hurt to sail holds no place under the profile's
 * limit, so a seat allowed one (Veruna's, and Zhon's Roc) trains another
 * rather than wait on it for good. */
static int test_ai_a_hulk_holds_no_place_under_the_limit(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    int troop = hf_troop(2);
    enum { YARD = 8 };
    strcpy(g_defs[HF_FERRY].unitname, "TARSHIP");
    strcpy(g_defs[HF_FERRY].category, "TAR AIR TRANSPORT");
    g_defs[HF_FERRY].max_velocity = 3.0f;
    g_defs[HF_FERRY].can_fly = 1;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    strcpy(g_defs[YARD].unitname, "TARCASTL");
    strcpy(g_defs[YARD].category, "TAR FACTORY");
    g_defs[YARD].cap_flags = UNIT_CAP_BUILDER;
    g_defs[YARD].worker_time = 10.0f;
    g_buildable_counts[YARD] = 1;
    g_buildables[YARD][0] = HF_FERRY;
    hf_add_unit(2, YARD, g_units[troop].world_x, g_units[troop].world_y + 128);
    TAK_AI_DebugSetLimit(HF_FERRY, 1);
    int hulk = hf_add_unit(2, HF_FERRY, 400, 2000);
    g_units[hulk].carried_by = -1;
    g_units[hulk].health = 20;
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 2);
    printf("[%d builds, last def %d] ", g_begin_calls, g_last_build_def);
    ASSERT_TRUE(g_begin_calls >= 1);
    ASSERT_EQ_INT(HF_FERRY, g_last_build_def);
    /* A sound one holds its place: the seat has its boat. */
    g_begin_calls = 0;
    g_units[hulk].health = 100;
    g_last_build_def = -1;
    hf_run_ticks(&w, 180, 1);
    ASSERT_TRUE(g_last_build_def != HF_FERRY);
    return 0;
}

/* A-013. A sound ship on water that does not lead to the target's holds no
 * place under the limit either, and one on the right water does. */
static int test_ai_a_ship_on_other_water_holds_no_place_under_the_limit(void) {
    for (int variant = 0; variant < 2; variant++) {
        GameWorld w;
        static const int loner[5] = { 0, 2, 0, 2, 2 };
        setup_hostility_fixture(&w, loner);
        g_visible = 0;
        g_conn_split = 1;
        g_conn_x = 3100;
        g_conn_y = 1000;
        enum { YARD = 8 };
        strcpy(g_defs[HF_FERRY].unitname, "VERTRANS");
        strcpy(g_defs[HF_FERRY].category, "VER SHIP TRANSPORT");
        strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
        g_defs[HF_FERRY].max_velocity = 2.0f;
        g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
        g_defs[HF_FERRY].transport_capacity = 4;
        strcpy(g_defs[YARD].unitname, "VERASY");
        strcpy(g_defs[YARD].category, "VER FACTORY");
        g_defs[YARD].cap_flags = UNIT_CAP_BUILDER;
        g_defs[YARD].worker_time = 10.0f;
        g_buildable_counts[YARD] = 1;
        g_buildables[YARD][0] = HF_FERRY;
        /* The yard stands on the target's water, the ship off it or on it. */
        hf_add_unit(2, YARD, 2000, 500);
        TAK_AI_DebugSetLimit(HF_FERRY, 1);
        int ship = hf_add_unit(2, HF_FERRY, variant == 0 ? 400 : 1000, variant == 0 ? 2000 : 500);
        g_units[ship].carried_by = -1;
        TAK_AI_DebugSetWaveTarget(2, 0);
        hf_run_ticks(&w, 60, 2);
        printf("[ship %s: last def %d] ", variant == 0 ? "off the water" : "on it", g_last_build_def);
        if (variant == 0) ASSERT_EQ_INT(HF_FERRY, g_last_build_def);
        else ASSERT_TRUE(g_last_build_def != HF_FERRY);
    }
    return 0;
}

/* A-013. Home can lie far inland of any bank a walker gets within reach of,
 * so a builder that finds no shore near home looks round itself. */
static int test_ai_a_builder_finds_a_shore_near_itself(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    g_conn_climbs = 40;
    enum { MASON = 9 };
    strcpy(g_defs[HF_FERRY].unitname, "ARAWAR");
    strcpy(g_defs[HF_FERRY].category, "ARA SHIP ATTACK");
    strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
    g_defs[HF_FERRY].max_velocity = 2.0f;
    g_defs[HF_FERRY].max_slope = 40;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    g_defs[HF_FERRY].num_weapons = 1;
    g_defs[HF_FERRY].weapons[0].range = 200;
    strcpy(g_defs[MASON].unitname, "ARABUILD");
    strcpy(g_defs[MASON].category, "ARA BUILDER");
    g_defs[MASON].cap_flags = UNIT_CAP_BUILDER;
    g_defs[MASON].worker_time = 10.0f;
    g_defs[MASON].max_velocity = 1.0f;
    g_buildable_counts[MASON] = 1;
    g_buildables[MASON][0] = HF_FERRY;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    /* Nothing round home has a route, the water by the builder does. */
    g_path_walled = 1;
    g_path_wall_x = bx + 400;
    int mason = hf_add_unit(2, MASON, bx + 800, by + 80);
    TAK_AI_DebugSetWaveTarget(2, 0);
    g_begin_calls = 0;
    g_last_build_def = -1;
    hf_run_ticks(&w, 60, 1);
    g_path_walled = 0;
    ASSERT_EQ_INT(HF_FERRY, g_last_build_def);
    ASSERT_EQ_INT(mason, g_last_builder);
    ASSERT_TRUE(g_last_build_x >= bx + 400);
    /* A-019. Enemy arms on that shore would kill the frame, so it goes up
     * clear of them. Without A-019 it goes up beside them. */
    int32_t ex = g_last_build_x, ey = g_last_build_y;
    for (int k = 0; k < 4; k++) hf_add_unit(1, HF_TROOP, ex + 16 * k, ey);
    w.map_pixels_w = w.map_pixels_h = 8192;
    for (int landing = 1; landing >= 0; landing--) {
        g_units[mason].cmd_kind = UNIT_CMD_NONE;
        g_units[mason].build_target = -1;
        memset(g_begun_of, 0, sizeof(g_begun_of));
        if (!landing) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_LANDING);
        g_path_walled = 1;
        hf_run_ticks(&w, landing ? 120 : 2400, 1);
        g_path_walled = 0;
        int64_t dx = g_last_build_x - ex, dy = g_last_build_y - ey;
        printf("[shore under arms, A-019 %s: ship %d px from them] ", landing ? "on" : "off",
               (int)sqrt((double)(dx * dx + dy * dy)));
        ASSERT_EQ_INT(1, g_begun_of[HF_FERRY]);
        ASSERT_TRUE(landing ? dx * dx + dy * dy > 512 * 512 : dx * dx + dy * dy < 256 * 256);
    }
    return 0;
}

/* A-013. A yard goes up where open water lies past its pad, not in the
 * narrows nearest home, unless the shore has nowhere else. */
static int test_ai_a_yard_goes_up_on_open_water(void) {
    for (int variant = 0; variant < 2; variant++) {
        GameWorld w;
        static const int loner[5] = { 0, 2, 0, 2, 2 };
        setup_hostility_fixture(&w, loner);
        g_visible = 0;
        g_conn_split = 1;
        g_conn_x = 3100;
        g_conn_y = 1000;
        int troop = hf_troop(2);
        enum { YARD = 8, MASON = 9 };
        strcpy(g_defs[HF_FERRY].unitname, "VERTRANS");
        strcpy(g_defs[HF_FERRY].category, "VER SHIP TRANSPORT");
        strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
        g_defs[HF_FERRY].max_velocity = 2.0f;
        g_defs[HF_FERRY].max_slope = 40;
        g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
        g_defs[HF_FERRY].transport_capacity = 4;
        g_conn_climbs = 40;
        strcpy(g_defs[YARD].unitname, "VERASY");
        strcpy(g_defs[YARD].category, "VER FACTORY");
        g_defs[YARD].cap_flags = UNIT_CAP_BUILDER;
        g_defs[YARD].footprint_x = 6;
        g_defs[YARD].footprint_z = 18;
        g_buildable_counts[YARD] = 1;
        g_buildables[YARD][0] = HF_FERRY;
        strcpy(g_defs[MASON].unitname, "VERMAGE");
        strcpy(g_defs[MASON].category, "VER BUILDER");
        g_defs[MASON].cap_flags = UNIT_CAP_BUILDER;
        g_defs[MASON].max_velocity = 1.0f;
        g_buildable_counts[MASON] = 1;
        g_buildables[MASON][0] = YARD;
        int32_t bx = g_units[troop].world_x, by = g_units[troop].world_y;
        hf_add_unit(2, MASON, bx - 64, by);
        g_open_water_x = variant == 0 ? bx + 320 : 100000;
        TAK_AI_DebugSetWaveTarget(2, 0);
        hf_run_ticks(&w, 60, 2);
        printf("[yard at %d,%d] ", g_last_build_x, g_last_build_y);
        ASSERT_EQ_INT(YARD, g_last_build_def);
        if (variant == 0) ASSERT_TRUE(g_last_build_x - 160 >= g_open_water_x - 16);
        g_open_water_x = 0;
    }
    /* A-019. A builder works a yard from where its walk really ends, as the
     * engine has it. Walks ending 220 px short, the yards near home are out
     * of its reach and it builds by itself. Without A-019 it takes home's. */
    for (int landing = 1; landing >= 0; landing--) {
        GameWorld w;
        static const int loner[5] = { 0, 2, 0, 2, 2 };
        setup_hostility_fixture(&w, loner);
        g_visible = 0;
        g_conn_split = 1;
        g_conn_x = 3100;
        g_conn_y = 1000;
        g_conn_climbs = 40;
        int troop = hf_troop(2);
        enum { YARD = 8, MASON = 9 };
        strcpy(g_defs[HF_FERRY].unitname, "VERTRANS");
        strcpy(g_defs[HF_FERRY].category, "VER SHIP TRANSPORT");
        strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
        g_defs[HF_FERRY].max_velocity = 2.0f;
        g_defs[HF_FERRY].max_slope = 40;
        g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
        g_defs[HF_FERRY].transport_capacity = 4;
        strcpy(g_defs[YARD].unitname, "VERASY");
        strcpy(g_defs[YARD].category, "VER FACTORY");
        g_defs[YARD].cap_flags = UNIT_CAP_BUILDER;
        g_defs[YARD].footprint_x = 6;
        g_defs[YARD].footprint_z = 18;
        g_buildable_counts[YARD] = 1;
        g_buildables[YARD][0] = HF_FERRY;
        strcpy(g_defs[MASON].unitname, "VERLIEGE");
        strcpy(g_defs[MASON].category, "VER BUILDER");
        g_defs[MASON].cap_flags = UNIT_CAP_BUILDER;
        g_defs[MASON].max_velocity = 1.0f;
        g_defs[MASON].build_distance = 200;
        g_buildable_counts[MASON] = 1;
        g_buildables[MASON][0] = YARD;
        int32_t bx = g_units[troop].world_x, by = g_units[troop].world_y;
        hf_add_unit(2, MASON, bx + 600, by);
        g_path_short = 220;
        if (!landing) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_LANDING);
        TAK_AI_DebugSetWaveTarget(2, 0);
        hf_run_ticks(&w, 60, 2);
        int64_t dx = g_last_build_x - (bx + 600), dy = g_last_build_y - by;
        printf("[walk 220 px short, A-019 %s: yard %d px from the builder] ", landing ? "on" : "off",
               (int)sqrt((double)(dx * dx + dy * dy)));
        ASSERT_EQ_INT(1, g_begun_of[YARD]);
        ASSERT_TRUE(landing ? dx * dx + dy * dy < 300 * 300 : dx * dx + dy * dy > 300 * 300);
    }
    /* A-019. Zhon's Beast Lord is a yard to the Tamer that summons it, and the
     * Tamer's summoner is a step before. While neither is up the camp trains
     * nothing for the walkers waiting at home. Without A-019, or on a
     * mission, it trains on. */
    for (int variant = 0; variant < 5; variant++) {
        GameWorld w;
        static const int loner[5] = { 0, 2, 0, 2, 2 };
        setup_hostility_fixture(&w, loner);
        g_visible = 0;
        g_conn_split = 1;
        g_conn_x = 3100;
        g_conn_y = 1000;
        int landing = variant < 2 || variant == 4, tamer_up = variant % 2 == 0;
        if (variant == 4) {
            w.mission.objective_count = 1;
            w.mission.seats[2].present = w.mission.seats[2].strategic = 1;
        }
        enum { LORD = 8, TAMER = 9, HAND = 10, CAMP = 11 };
        strcpy(g_defs[HF_FERRY].unitname, "ZONROC");
        strcpy(g_defs[HF_FERRY].category, "ZON FLYER TRANSPORT");
        g_defs[HF_FERRY].can_fly = 1;
        g_defs[HF_FERRY].max_velocity = 3.0f;
        g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
        g_defs[HF_FERRY].transport_capacity = 4;
        static const char *names[4] = { "ZONLORD", "ZONTRAIN", "ZONHAND", "ZONCAMP" };
        for (int k = 0; k < 4; k++) {
            strcpy(g_defs[LORD + k].unitname, names[k]);
            strcpy(g_defs[LORD + k].category, "ZON BUILDER");
            g_defs[LORD + k].cap_flags = UNIT_CAP_BUILDER;
            g_defs[LORD + k].max_velocity = k < 3 ? 1.0f : 0.0f;
            g_buildable_counts[LORD + k] = 2;
            g_buildables[LORD + k][1] = HF_TROOP;
        }
        g_buildables[LORD][0] = HF_FERRY;
        g_buildables[TAMER][0] = LORD;
        g_buildables[HAND][0] = TAMER;
        g_buildable_counts[CAMP] = 1;
        g_buildables[CAMP][0] = HF_TROOP;
        int troop = hf_troop(2);
        int32_t bx = g_units[troop].world_x, by = g_units[troop].world_y;
        for (int k = 1; k < 4; k++) hf_add_unit(2, HF_TROOP, bx + 24 * k, by + 24);
        int walker = hf_add_unit(2, tamer_up ? TAMER : HAND, bx - 64, by);
        hf_add_unit(2, CAMP, bx + 96, by + 96);
        if (!landing) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_LANDING);
        TAK_AI_DebugSetWaveTarget(2, 0);
        hf_run_ticks(&w, 60, 2);
        int step = tamer_up ? LORD : TAMER;
        printf("[%s, A-019 %s: %d %s begun by %d, %d troops] ", tamer_up ? "tamer" : "handler",
               landing ? "on" : "off", g_begun_of[step], names[step - LORD], g_last_builder,
               g_begun_of[HF_TROOP]);
        if (landing && variant < 4) {
            ASSERT_EQ_INT(1, g_begun_of[step]);
            ASSERT_EQ_INT(walker, g_units[walker].cmd_kind == UNIT_CMD_BUILD ? walker : -1);
            ASSERT_EQ_INT(0, g_begun_of[HF_TROOP]);
        } else {
            ASSERT_TRUE(g_begun_of[HF_TROOP] > 0);
        }
    }
    return 0;
}

/* The original's build spot (legacy:20311): one type after another round
 * home, none closes on another past the lane, where the ring it replaced
 * set them wall to wall. All stand within the class's radius of home and
 * a square's width. */
static int test_ai_buildings_keep_apart_by_the_grid(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    g_units[0].world_x = 2000;
    g_units[0].world_y = 2000;
    w.cfg.seed = 7919;
    TAK_AI_BeginMatch(7919);
    g_defs[2].footprint_x = 8;
    g_defs[2].footprint_z = 8;
    g_defs[2].min_water_depth = -10000;
    hf_run_ticks(&w, 60, 1);
    g_begin_calls = 0;
    int32_t x[10], y[10];
    int placed = 0;
    int spread = 0;
    for (int k = 0; k < 10; k++) {
        int32_t sx = 0, sy = 0;
        if (!TAK_AI_DebugFindSite(0, 2, &sx, &sy)) break;
        for (int j = 0; j < placed; j++) {
            int32_t gx = abs(sx - x[j]) - 128, gy = abs(sy - y[j]) - 128;
            int32_t gap = gx > gy ? gx : gy;
            if (gap < 48) printf("[sites %d,%d and %d,%d leave %d px] ", sx, sy, x[j], y[j], gap);
            ASSERT_TRUE(gap >= 48);
        }
        int64_t dx = (int64_t)sx - 2000, dy = (int64_t)sy - 2000;
        if (dx * dx + dy * dy > 200 * 200) spread++;
        x[placed] = sx;
        y[placed] = sy;
        placed++;
        int h = g_unit_count++;
        memset(&g_units[h], 0, sizeof(g_units[h]));
        g_units[h].alive = UNIT_ALIVE_ACTIVE;
        g_units[h].player_id = 2;
        g_units[h].def_idx = 2;
        g_units[h].world_x = sx;
        g_units[h].world_y = sy;
        g_units[h].target = -1;
        g_units[h].build_target = -1;
        g_units[h].health = 100;
        g_units[h].max_health = 100;
    }
    printf("[%d placed, %d past 200 px] ", placed, spread);
    ASSERT_EQ_INT(10, placed);
    ASSERT_TRUE(spread >= 5);
    /* The grid is the original's, the first sites each inside a square with
     * the margin left over, and it is the match's: another seed draws another. */
    int px, py, sx, sy, margin;
    TAK_AI_DebugBuildGrid(2, 0, &px, &py, &sx, &sy, &margin);
    ASSERT_EQ_INT(6, margin);
    ASSERT_TRUE(px >= 14 && px <= 23 && py >= 14 && py <= 16);
    ASSERT_TRUE(sx >= -px / 2 && sx < px - px / 2 && sy >= -py / 2 && sy < py - py / 2);
    for (int k = 0; k < 3; k++) {
        int cx = (x[k] - 64) / 16, cy = (y[k] - 64) / 16;
        int ox = ((cx - sx) % px + px) % px, oy = ((cy - sy) % py + py) % py;
        ASSERT_TRUE(ox + 8 + margin <= px || px - 8 - margin < 2);
        ASSERT_TRUE(oy + 8 + margin <= py || py - 8 - margin < 2);
    }
    int wx, wy, wsx, wsy, wm;
    TAK_AI_DebugBuildGrid(2, 1, &wx, &wy, &wsx, &wsy, &wm);
    ASSERT_EQ_INT(9, wm);
    ASSERT_TRUE(wx >= 17 && wx <= 36 && wy >= 17 && wy <= 19);
    int same = 0, again[4];
    for (uint32_t seed = 1; seed <= 8; seed++) {
        w.cfg.seed = seed;
        TAK_AI_DebugBuildGrid(2, 0, &again[0], &again[1], &again[2], &again[3], &margin);
        same += again[0] == px && again[1] == py && again[2] == sx && again[3] == sy;
    }
    ASSERT_TRUE(same < 8);
    return 0;
}

/* The original's idle units roam round home (legacy:17687-17710). Ours walk
 * only out of a crowd, and a fighter sent home goes to a spot round it, so
 * neither packs on one point (A-014). */
static int test_ai_units_at_home_do_not_pack_on_one_point(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    g_walkers_fit = 1;
    enum { MASON = 9 };
    strcpy(g_defs[MASON].unitname, "VERMAGE");
    strcpy(g_defs[MASON].category, "VER BUILDER");
    g_defs[MASON].cap_flags = UNIT_CAP_BUILDER;
    g_defs[MASON].max_velocity = 1.0f;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int a = hf_add_unit(2, MASON, bx + 200, by + 200);
    int b = hf_add_unit(2, MASON, bx + 216, by + 200);
    int alone = hf_add_unit(2, MASON, bx - 300, by + 300);
    int far1 = hf_add_unit(2, HF_TROOP, bx + 2400, by + 2400);
    int far2 = hf_add_unit(2, HF_TROOP, bx + 2500, by + 2400);
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    g_walkers_fit = 0;
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[a].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[b].cmd_kind);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[alone].cmd_kind);
    ASSERT_TRUE(g_units[a].cmd_x != g_units[b].cmd_x || g_units[a].cmd_y != g_units[b].cmd_y);
    int64_t dx = (int64_t)g_units[a].cmd_x - bx, dy = (int64_t)g_units[a].cmd_y - by;
    ASSERT_TRUE(dx * dx + dy * dy <= 576 * 576);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[far1].cmd_kind);
    ASSERT_TRUE(g_units[far1].cmd_x != g_units[far2].cmd_x ||
                g_units[far1].cmd_y != g_units[far2].cmd_y);
    return 0;
}

/* Where the grid finds no ground, a small island, the ring still builds,
 * and where no site leaves the lane it takes one that does not, so a seat
 * never stops for want of room (A-014). */
static int test_ai_a_small_island_still_builds(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    g_units[0].world_x = 2000;
    g_units[0].world_y = 2000;
    g_defs[2].footprint_x = 8;
    g_defs[2].footprint_z = 8;
    hf_run_ticks(&w, 60, 1);
    g_site_island_x = 2200;
    g_site_island_y = 2000;
    g_site_island_r = 40;
    int32_t sx = 0, sy = 0;
    ASSERT_EQ_INT(1, TAK_AI_DebugFindSite(0, 2, &sx, &sy));
    ASSERT_TRUE(abs(sx - 2200) <= 40 && abs(sy - 2000) <= 40);
    int h = g_unit_count++;
    memset(&g_units[h], 0, sizeof(g_units[h]));
    g_units[h].alive = UNIT_ALIVE_ACTIVE;
    g_units[h].player_id = 2;
    g_units[h].def_idx = 2;
    g_units[h].world_x = 2200 + 88;
    g_units[h].world_y = 2000;
    g_units[h].target = -1;
    g_units[h].build_target = -1;
    int found = TAK_AI_DebugFindSite(0, 2, &sx, &sy);
    printf("[cramped site %d at %d,%d] ", found, sx, sy);
    g_site_island_r = 0;
    ASSERT_EQ_INT(1, found);
    return 0;
}

/* A-013. A ship on water that does not lead to the target's is no boat
 * coming, so the seat strikes as it would without one. */
static int test_ai_a_ship_on_other_water_is_no_boat(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    strcpy(g_defs[HF_FERRY].unitname, "VERMAN");
    strcpy(g_defs[HF_FERRY].category, "VER SHIP TRANSPORT");
    strcpy(g_defs[HF_FERRY].movement_class, "BOAT");
    g_defs[HF_FERRY].max_velocity = 2.0f;
    g_defs[HF_FERRY].cap_flags = UNIT_CAP_TRANSPORT;
    g_defs[HF_FERRY].transport_capacity = 4;
    int ferry = hf_add_unit(2, HF_FERRY, 3600, 400);
    g_units[ferry].carried_by = -1;
    TAK_AI_DebugSetWaveTarget(2, 0);
    for (int k = 0; k < 4; k++) hf_run_ticks(&w, 60 + 60 * k, 1);
    printf("[%s] ", TAK_AI_DebugWaveReason(2));
    ASSERT_TRUE(strcmp("wait for a boat", TAK_AI_DebugWaveReason(2)) != 0);
    return 0;
}

/* A-013. One walker class that walks to the target leaves a seat not cut
 * off (#232's Lake Lokken). A-019: one that only wades there, a Swamp Beast,
 * does not while under half the walkers, and the rest are ferried. */
static int test_ai_a_seat_one_walker_class_walks_from_is_not_cut_off(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    ASSERT_TRUE(TAK_AI_DebugFerryAim(2) >= 0);
    g_conn_climbs = 40;
    strcpy(g_defs[HF_CLIMBER].unitname, "TARCLIMB");
    strcpy(g_defs[HF_CLIMBER].category, "TAR MELEE ATTACK");
    strcpy(g_defs[HF_CLIMBER].movement_class, "CLIMBER");
    g_defs[HF_CLIMBER].max_velocity = 1.0f;
    g_defs[HF_CLIMBER].max_slope = 40;
    g_defs[HF_CLIMBER].num_weapons = 1;
    g_defs[HF_CLIMBER].sight_distance = 140;
    g_defs[HF_CLIMBER].weapons[0].range = 40;
    g_defs[HF_CLIMBER].weapons[0].damage = 40;
    hf_add_unit(2, HF_CLIMBER, g_units[hf_troop(2)].world_x, g_units[hf_troop(2)].world_y + 32);
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(-1, TAK_AI_DebugFerryAim(2));
    /* Three troops the water stops and one wader that crosses it. */
    for (int k = 0; k < 2; k++)
        hf_add_unit(2, HF_TROOP, g_units[hf_troop(2)].world_x + 32 * (k + 1),
                    g_units[hf_troop(2)].world_y);
    hf_run_ticks(&w, 180, 1);
    ASSERT_EQ_INT(-1, TAK_AI_DebugFerryAim(2));
    strcpy(g_defs[HF_CLIMBER].movement_class, "WADER");
    w.water_height = 0;
    hf_run_ticks(&w, 240, 1);
    ASSERT_EQ_INT(-1, TAK_AI_DebugFerryAim(2));
    w.water_height = 40;
    TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_LANDING);
    hf_run_ticks(&w, 300, 1);
    int before = TAK_AI_DebugFerryAim(2);
    TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL);
    hf_run_ticks(&w, 360, 1);
    printf("[wader with three troops: aim %d, %d without A-019] ", TAK_AI_DebugFerryAim(2),
           before);
    ASSERT_EQ_INT(-1, before);
    ASSERT_TRUE(TAK_AI_DebugFerryAim(2) >= 0);
    /* Half the strength and more wading over walks, as before. */
    for (int i = 0; i < g_unit_count; i++)
        if (g_units[i].player_id == 2 && g_units[i].def_idx == HF_TROOP &&
            i != hf_troop(2)) g_units[i].alive = 0;
    hf_run_ticks(&w, 420, 1);
    ASSERT_EQ_INT(-1, TAK_AI_DebugFerryAim(2));
    return 0;
}

/* A-019. A seat ferried over for its waders judges the target's ground by a
 * walker the water stops, so a rich enemy building on the seat's own ground
 * that a wader could walk to is no aim. */
static int test_ai_a_ferry_aims_by_a_walker_the_water_stops(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    g_conn_climbs = 40;
    w.water_height = 40;
    enum { KEEP = 8 };
    strcpy(g_defs[HF_CLIMBER].unitname, "ZONSWAMP");
    strcpy(g_defs[HF_CLIMBER].category, "ZON MELEE ATTACK");
    strcpy(g_defs[HF_CLIMBER].movement_class, "WADER");
    g_defs[HF_CLIMBER].max_velocity = 1.0f;
    g_defs[HF_CLIMBER].max_slope = 40;
    g_defs[HF_CLIMBER].num_weapons = 1;
    g_defs[HF_CLIMBER].weapons[0].range = 40;
    strcpy(g_defs[KEEP].unitname, "ARAKEEP");
    strcpy(g_defs[KEEP].category, "ARA");
    g_defs[KEEP].build_cost = 5000;
    /* The seat's first walker wades, the three after it do not. */
    int troop = hf_troop(2);
    g_units[troop].def_idx = HF_CLIMBER;
    for (int k = 1; k < 4; k++)
        hf_add_unit(2, HF_TROOP, g_units[troop].world_x + 32 * k, g_units[troop].world_y);
    int keep = hf_add_unit(1, KEEP, 3600, 400);
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    printf("[aim %d, the keep on the seat's own ground %d] ", TAK_AI_DebugFerryAim(2), keep);
    ASSERT_TRUE(TAK_AI_DebugFerryAim(2) >= 0);
    ASSERT_TRUE(TAK_AI_DebugFerryAim(2) != keep);
    g_conn_climbs = 0;
    return 0;
}

/* A-013. A seat cut off by water ferries its wave to the asset on the
 * target's ground with the least guard for its worth, here a lodestone
 * well away from the guarded monarch, never one on other ground. */
static int test_ai_ferry_aims_where_the_guard_is_thin(void) {
    GameWorld w;
    static const int loner[5] = { 0, 2, 0, 2, 2 };
    setup_hostility_fixture(&w, loner);
    g_visible = 0;
    g_conn_split = 1;
    g_conn_x = 3100;
    g_conn_y = 1000;
    for (int k = 0; k < 10; k++)
        hf_add_unit(1, HF_TROOP, 200 + 16 * (k % 5), 200 + 16 * (k / 5));
    int outlying = hf_add_unit(1, HF_LODE, 2400, 800);
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(outlying, TAK_AI_DebugFerryAim(2));
    /* Guarded as well as the monarch, it is not worth more. */
    for (int k = 0; k < 10; k++)
        hf_add_unit(1, HF_TROOP, 2400 + 16 * (k % 5), 760 + 16 * (k / 5));
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(0, TAK_AI_DebugFerryAim(2));
    /* On ground it can walk there is no ferry to aim. */
    g_conn_split = 0;
    hf_run_ticks(&w, 180, 1);
    ASSERT_EQ_INT(-1, TAK_AI_DebugFerryAim(2));
    return 0;
}

/* A-013. Cut off by water, a seat with nothing that makes a transport
 * has a builder put a yard up, and then the yard trains a transport
 * before more army. On ground it can walk neither is wanted. */
static int test_plan_cut_off_builds_a_yard_then_a_transport(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.lodestones = 1;
    s.builders_idle = 1;
    s.factories_idle = 1;
    s.factories = 1;
    s.army = 100;
    s.target_known = 1;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_TRUE(AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal) != AI_ACT_BUILD_YARD);
    ASSERT_TRUE(AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal) != AI_ACT_TRAIN_TRANSPORT);
    s.cut_off = 1;
    ASSERT_EQ_INT(AI_ACT_BUILD_YARD, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    ASSERT_EQ_INT(AI_GOAL_FERRY, goal);
    s.ferry_makers = 1;
    s.ferry_makers_idle = 1;
    ASSERT_EQ_INT(AI_ACT_TRAIN_TRANSPORT, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    ASSERT_EQ_INT(AI_GOAL_FERRY, goal);
    /* With one in hand the seat builds its army again. */
    s.transports = 1;
    ASSERT_EQ_INT(AI_ACT_TRAIN, AI_Plan_NextAction(&s, &c, AI_ACTOR_FACTORY, &goal));
    return 0;
}

/* Every enemy base garrisoned, so it does not matter which one the
 * seat's draw settles on. Returns how many were added. */
static void hf_garrison_everyone_but(int p, int each) {
    for (int q = 1; q <= 4; q++) {
        if (q == p) continue;
        int32_t bx = hf_start_x[q] * 16, by = hf_start_z[q] * 16;
        for (int k = 0; k < each; k++)
            hf_add_unit(q, HF_TROOP, bx + 8 * k, by + 8);
    }
}

/* Issue #60. A gathering at strength in numbers does not walk into a
 * garrison twice its size, does not forget the garrison when the fog
 * closes over it, and goes anyway when the long wait is up. */
static int test_ai_wave_waits_out_a_garrison_it_can_see(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int home[4];
    home[0] = hf_troop(2);
    for (int k = 1; k < 4; k++)
        home[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    hf_garrison_everyone_but(2, 8);

    hf_run_ticks(&w, 60, 3);
    for (int k = 0; k < 4; k++)
        ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[home[k]].cmd_kind);
    ASSERT_TRUE(strcmp("gather", TAK_AI_DebugWaveReason(2)) == 0);

    /* The fog closes. What was seen there is still believed, so the
     * most that happens is one member going to look again. */
    g_visible = 0;
    hf_run_ticks(&w, 240, 2);
    int out = 0;
    for (int k = 0; k < 4; k++)
        if (g_units[home[k]].cmd_kind != UNIT_CMD_NONE) out++;
    ASSERT_TRUE(out <= 1);

    /* The long wait is up, with the garrison in plain sight: everyone
     * still at home goes. */
    g_visible = 1;
    hf_run_ticks(&w, 5400, 1);
    ASSERT_TRUE(strcmp("the long wait is up", TAK_AI_DebugWaveReason(2)) == 0);
    for (int k = 0; k < 4; k++)
        ASSERT_TRUE(g_units[home[k]].cmd_kind != UNIT_CMD_NONE);
    return 0;
}

/* Issue #60. Members caught in the field by more than twice their own
 * strength are ordered home, fighting or not. */
static int test_ai_outmatched_members_come_home(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int out[3];
    for (int k = 0; k < 3; k++) {
        out[k] = hf_add_unit(2, HF_TROOP, 1664 + 16 * k, 1664);
        g_units[out[k]].cmd_kind = UNIT_CMD_ATTACK;
    }
    for (int k = 0; k < 7; k++)
        hf_add_unit(1, HF_TROOP, 1700 + 8 * k, 1700);

    hf_run_ticks(&w, 60, 1);
    ASSERT_TRUE(strcmp("break off", TAK_AI_DebugWaveReason(2)) == 0);
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[out[k]].cmd_kind);
        int32_t dx = g_units[out[k]].cmd_x - bx, dy = g_units[out[k]].cmd_y - by;
        ASSERT_TRUE(dx > -400 && dx < 400 && dy > -400 && dy < 400);
    }
    /* Evenly matched they are left to it. */
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    for (int k = 0; k < 3; k++) {
        out[k] = hf_add_unit(2, HF_TROOP, 1664 + 16 * k, 1664);
        g_units[out[k]].cmd_kind = UNIT_CMD_ATTACK;
    }
    for (int k = 0; k < 3; k++)
        hf_add_unit(1, HF_TROOP, 1700 + 8 * k, 1700);
    hf_run_ticks(&w, 60, 1);
    for (int k = 0; k < 3; k++)
        ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[out[k]].cmd_kind);
    return 0;
}

/* Issue #60. Held back by a garrison, with an undefended lodestone
 * known somewhere else, two members go for the lodestone and the rest
 * keep gathering. */
static int test_ai_raids_a_soft_corner_while_it_gathers(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int home[5];
    home[0] = hf_troop(2);
    for (int k = 1; k < 5; k++)
        home[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    hf_garrison_everyone_but(2, 8);
    int soft = hf_add_unit(3, HF_LODE, 1664, 2944);
    (void)soft;
    TAK_AI_DebugSetWaveTarget(2, 0);        /* player 1's monarch */

    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(0, TAK_AI_DebugWaveTarget(2));
    ASSERT_TRUE(strcmp("raid while gathering", TAK_AI_DebugWaveReason(2)) == 0);
    int raiding = 0;
    for (int k = 0; k < 5; k++) {
        if (g_units[home[k]].cmd_kind != UNIT_CMD_MOVE) continue;
        raiding++;
        int32_t dx = g_units[home[k]].cmd_x - 1664;
        int32_t dy = g_units[home[k]].cmd_y - 2944;
        ASSERT_TRUE(dx > -256 && dx < 256 && dy > -256 && dy < 256);
    }
    ASSERT_EQ_INT(2, raiding);
    return 0;
}

/* The seat sets the units it commits to a fight offensive, as the
 * original does (legacy:18889, legacy:18905), so an archer born holding
 * position still goes out with its wave, its raid or its defence. One
 * left at home keeps its stance. */
static void hf_hold_all(int p) {
    for (int i = 0; i < g_unit_count; i++)
        if (g_units[i].player_id == p)
            g_units[i].aggro_mode = UNIT_AGGRO_DEFENSIVE;
}

static int test_ai_sends_its_fighters_out_offensive(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    /* A wave. */
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int mob[3];
    for (int k = 0; k < 3; k++)
        mob[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    hf_hold_all(2);
    hf_run_ticks(&w, 60, 1);
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[mob[k]].cmd_kind);
        ASSERT_EQ_INT(UNIT_AGGRO_OFFENSIVE, g_units[mob[k]].aggro_mode);
    }
    int late = hf_add_unit(2, HF_TROOP, bx + 24, by + 24);
    g_units[late].aggro_mode = UNIT_AGGRO_DEFENSIVE;
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[late].cmd_kind);
    ASSERT_EQ_INT(UNIT_AGGRO_DEFENSIVE, g_units[late].aggro_mode);

    /* A raid: the raiders go offensive and those gathering do not. */
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    int home[5];
    home[0] = hf_troop(2);
    for (int k = 1; k < 5; k++)
        home[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    hf_garrison_everyone_but(2, 8);
    (void)hf_add_unit(3, HF_LODE, 1664, 2944);
    TAK_AI_DebugSetWaveTarget(2, 0);
    for (int k = 0; k < 5; k++) g_units[home[k]].aggro_mode = UNIT_AGGRO_DEFENSIVE;
    hf_run_ticks(&w, 60, 1);
    int raiders = 0, held = 0;
    for (int k = 0; k < 5; k++) {
        int raids = g_units[home[k]].cmd_kind == UNIT_CMD_MOVE;
        if (raids) {
            raiders++;
            ASSERT_EQ_INT(UNIT_AGGRO_OFFENSIVE, g_units[home[k]].aggro_mode);
        } else if (g_units[home[k]].aggro_mode == UNIT_AGGRO_DEFENSIVE) {
            held++;
        }
    }
    ASSERT_EQ_INT(2, raiders);
    ASSERT_EQ_INT(3, held);

    /* A defence. */
    setup_hostility_fixture(&w, ffa);
    g_visible = 1;
    int raider = hf_add_unit(1, HF_TROOP, hf_start_x[2] * 16 + 300,
                             hf_start_z[2] * 16 + 100);
    hf_run_ticks(&w, 60, 1);
    g_units[hf_troop(2)].cmd_kind = UNIT_CMD_NONE;
    g_units[hf_troop(2)].target = -1;
    g_units[hf_troop(2)].aggro_mode = UNIT_AGGRO_DEFENSIVE;
    TAK_AI_NotifyDamage(hf_lode(2), raider);
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[hf_troop(2)].cmd_kind);
    ASSERT_EQ_INT(UNIT_AGGRO_OFFENSIVE, g_units[hf_troop(2)].aggro_mode);
    return 0;
}

/* Issue #60. A pad the enemy is standing on is passed by for the next
 * one, and is not counted as a free site while he is there. The
 * original weighs the enemies near a site against what it allows
 * before it sends the builder (legacy:16680-16686). */
static int test_ai_does_not_expand_under_the_enemys_feet(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    /* Outmatched at home by the troops on the near pad, a kept monarch
     * would keep to the heart of home and leave the far pad (A-017). */
    w.cfg.monarch_expendable = 1;
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_buildable_counts[0] = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = 2;
    g_sacred_def.footprint_z = 2;
    static struct MapFeature pads[2];
    memset(pads, 0, sizeof(pads));
    pads[0].tile_x = 110;   /* the near one */
    pads[0].tile_z = 125;
    pads[1].tile_x = 200;   /* the far one */
    pads[1].tile_z = 125;
    w.features = pads;
    w.feature_count = 2;
    g_units[0].world_x = 2000;
    g_units[0].world_y = 2000;
    g_visible = 1;
    /* Three of the enemy's troops on the near pad. */
    g_defs[3].weapons[0].damage = 40;
    for (int k = 0; k < 3; k++) {
        int h = g_unit_count++;
        memset(&g_units[h], 0, sizeof(g_units[h]));
        g_units[h].alive = UNIT_ALIVE_ACTIVE;
        g_units[h].player_id = 1;
        g_units[h].def_idx = 3;
        g_units[h].world_x = 110 * 16 + 16 + 8 * k;
        g_units[h].world_y = 125 * 16 + 16;
        g_units[h].target = -1;
        g_units[h].build_target = -1;
        g_units[h].stable_id = 500u + (uint32_t)h;
        g_units[h].health = 100;
        g_units[h].max_health = 100;
    }

    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(1, g_last_build_def);
    ASSERT_EQ_INT(200 * 16 + 16, g_last_build_x);
    return 0;
}

/* Issue #60. A member that is badly hurt is dropped from its group and
 * comes home rather than going on with it, as the original ejects one
 * below a third to a fifth of its hit points (legacy:18364). */
static int test_ai_a_badly_hurt_member_leaves_the_march(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int mob[3];
    for (int k = 0; k < 3; k++)
        mob[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    hf_run_ticks(&w, 60, 1);
    for (int k = 0; k < 3; k++)
        ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[mob[k]].cmd_kind);
    /* One of them is out in the field at a fifth of its hit points
     * less one, under every mark the draw can come up with. */
    g_units[mob[0]].world_x = 1600;
    g_units[mob[0]].world_y = 1600;
    g_units[mob[0]].health = 19;
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[mob[0]].cmd_kind);
    int32_t dx = g_units[mob[0]].cmd_x - bx, dy = g_units[mob[0]].cmd_y - by;
    ASSERT_TRUE(dx > -400 && dx < 400 && dy > -400 && dy < 400);
    return 0;
}

/* Issue #60. A walking builder that is badly hurt with the enemy about
 * drops its build and makes for home (legacy:17205-17231). One that is
 * hurt with nobody near, or fit with the enemy near, carries on. */
static int test_ai_a_hurt_builder_makes_for_home(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    for (int variant = 0; variant < 3; variant++) {
        setup_hostility_fixture(&w, ffa);
        g_visible = 1;
        int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
        g_defs[7].cap_flags = UNIT_CAP_BUILDER;
        g_defs[7].max_velocity = 1.0f;
        g_defs[7].worker_time = 10.0f;
        strcpy(g_defs[7].unitname, "TARBUILD");
        strcpy(g_defs[7].category, "TAR BUILDER");
        int b = hf_add_unit(2, 7, 1600, 1600);
        g_units[b].cmd_kind = UNIT_CMD_BUILD;
        g_units[b].build_target = hf_lode(2);
        g_units[b].cmd_x = 1632;
        g_units[b].cmd_y = 1600;
        g_units[b].health = variant == 2 ? 100 : 20;
        if (variant != 1) {
            for (int k = 0; k < 3; k++)
                hf_add_unit(1, HF_TROOP, 1650 + 8 * k, 1650);
        }
        hf_run_ticks(&w, 60, 1);
        if (variant == 0) {
            ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[b].cmd_kind);
            int32_t dx = g_units[b].cmd_x - bx, dy = g_units[b].cmd_y - by;
            ASSERT_TRUE(dx >= -320 && dx <= 320 && dy >= -320 && dy <= 320);
        } else {
            ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[b].cmd_kind);
        }
    }
    return 0;
}

/* Issue #60. A tower goes up between home and what threatens it, and
 * clear of a tower the seat already has, rather than in the first ring
 * round the builder. */
static int test_ai_a_tower_goes_up_towards_the_threat(void) {
    GameWorld w;
    for (int variant = 0; variant < 2; variant++) {
        setup_ai_progression_fixture(&w);
        w.cfg.players[0].kind = TAK_SLOT_HUMAN;
        w.cfg.players[0].team = 1;
        g_visible = 1;
        g_mock_mana = 6000;
        g_mock_max_mana = 6000;
        strcpy(g_defs[4].unitname, "TARTOWER");
        strcpy(g_defs[4].category, "TAR TOWER");
        g_defs[4].num_weapons = 1;
        g_defs[4].weapons[0].range = 300;
        g_defs[4].weapons[0].damage = 40;
        g_buildable_counts[0] = 3;
        g_buildables[0][2] = 4;
        g_units[0].world_x = 2000;
        g_units[0].world_y = 2000;
        g_defs[3].weapons[0].damage = 40;
        for (int i = 0; i < 4; i++) {
            int h = g_unit_count++;
            memset(&g_units[h], 0, sizeof(g_units[h]));
            g_units[h].alive = UNIT_ALIVE_ACTIVE;
            g_units[h].player_id = 1;
            g_units[h].def_idx = 3;
            g_units[h].world_x = 2300 + 16 * i;
            g_units[h].world_y = 2000;
            g_units[h].target = -1;
            g_units[h].build_target = -1;
            g_units[h].stable_id = 500u + (uint32_t)h;
            g_units[h].health = 100;
            g_units[h].max_health = 100;
        }
        if (variant == 1) {
            /* A tower of its own already stands where the first went. */
            int h = g_unit_count++;
            memset(&g_units[h], 0, sizeof(g_units[h]));
            g_units[h].alive = UNIT_ALIVE_ACTIVE;
            g_units[h].player_id = 2;
            g_units[h].def_idx = 4;
            g_units[h].world_x = 2288;
            g_units[h].world_y = 2000;
            g_units[h].target = -1;
            g_units[h].build_target = -1;
            g_units[h].stable_id = 600u;
            g_units[h].health = 100;
            g_units[h].max_health = 100;
        }
        TAK_AI_TickSkirmish(&w);
        ASSERT_EQ_INT(1, g_begin_calls);
        ASSERT_EQ_INT(4, g_last_build_def);
        printf("[tower %d at %d,%d] ", variant, g_last_build_x, g_last_build_y);
        /* East of home, towards the enemy, and not past him. */
        ASSERT_TRUE(g_last_build_x >= 2000 + 200 && g_last_build_x <= 2560);
        ASSERT_TRUE(g_last_build_y > 2000 - 200 && g_last_build_y < 2000 + 200);
        if (variant == 1) {
            int32_t dx = g_last_build_x - 2288, dy = g_last_build_y - 2000;
            ASSERT_TRUE(dx * dx + dy * dy >= 150 * 150);
        }
    }
    return 0;
}

/* Issue #60. Spare fighters gather into a numbered group, the group
 * goes out under the target the seat held when it went, and the next
 * spare fighters form the next group while the first is still out. A
 * group down to a third of what it went out with is spent, and what is
 * left of it comes home. The numbers are the original's: odd from 21
 * (legacy:16187). */
static int test_ai_fighters_gather_into_numbered_groups(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int first[4];
    first[0] = hf_troop(2);
    for (int k = 1; k < 4; k++)
        first[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    for (int k = 0; k < 4; k++) {
        ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(first[k]));
        ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[first[k]].cmd_kind);
    }
    ASSERT_EQ_INT(2, TAK_AI_DebugGroupMode(2, 21));
    int32_t first_x = g_units[first[0]].cmd_x;

    /* The first group is out in the field. Three more stand up at
     * home, and the seat's target has moved on: they are the next
     * group, and they go where the seat points now. */
    for (int k = 0; k < 4; k++) {
        g_units[first[k]].world_x = 1600 + 16 * k;
        g_units[first[k]].world_y = 1600;
    }
    int second[3];
    for (int k = 0; k < 3; k++)
        second[k] = hf_add_unit(2, HF_TROOP, bx + 24, by + 24 + 16 * k);
    TAK_AI_DebugSetWaveTarget(2, hf_troop(4));
    hf_run_ticks(&w, 120, 1);
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(23, TAK_AI_DebugGroupOf(second[k]));
        ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[second[k]].cmd_kind);
    }
    ASSERT_TRUE(g_units[second[0]].cmd_x != first_x);
    ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(first[0]));

    /* What the groups are is in the hash and survives a save. */
    uint32_t before = TAK_SimHash_AI(TAK_SIM_HASH_SEED);
    unsigned int n = TAK_AI_StateBytes();
    unsigned char *buf = (unsigned char *)malloc(n);
    ASSERT_TRUE(buf != NULL);
    TAK_AI_SaveState(buf);
    TAK_AI_BeginMatch(0);
    ASSERT_EQ_INT(0, TAK_AI_DebugGroupOf(first[0]));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) != before);
    ASSERT_EQ_INT(0, TAK_AI_LoadState(buf, n));
    free(buf);
    ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(first[0]));
    ASSERT_EQ_INT(23, TAK_AI_DebugGroupOf(second[0]));
    ASSERT_TRUE(TAK_SimHash_AI(TAK_SIM_HASH_SEED) == before);

    /* Three of the first four fall. One of four is a third or less of
     * what went out, so group 21 is spent. On quiet ground away from
     * home what is left of it holds there (A-012). */
    for (int k = 1; k < 4; k++) {
        g_units[first[k]].alive = 0;
        TAK_AI_ForgetUnit(first[k]);
    }
    g_units[first[0]].cmd_kind = UNIT_CMD_NONE;
    hf_run_ticks(&w, 180, 1);
    ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(first[0]));
    ASSERT_EQ_INT(3, TAK_AI_DebugGroupMode(2, 21));
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[first[0]].cmd_kind);

    /* Without it the last member is nobody's, idle in the field, and
     * comes home. */
    TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_HOLD);
    hf_run_ticks(&w, 240, 1);
    ASSERT_EQ_INT(0, TAK_AI_DebugGroupOf(first[0]));
    ASSERT_EQ_INT(0, TAK_AI_DebugGroupMode(2, 21));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[first[0]].cmd_kind);
    int32_t dx = g_units[first[0]].cmd_x - bx, dy = g_units[first[0]].cmd_y - by;
    ASSERT_TRUE(dx > -400 && dx < 400 && dy > -400 && dy < 400);
    return 0;
}

/* Issue #60. A member far from the rest of its group leaves it and
 * comes home, while its distance squared from the group's mean is at
 * least the member count times 200000 (legacy:15845-15927). */
static int test_ai_a_straggler_leaves_its_group(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int first[4];
    first[0] = hf_troop(2);
    for (int k = 1; k < 4; k++)
        first[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    for (int k = 0; k < 4; k++) ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(first[k]));

    /* Three together in the field, one 1500 px behind. */
    for (int k = 0; k < 3; k++) {
        g_units[first[k]].world_x = 1600 + 16 * k;
        g_units[first[k]].world_y = 1600;
    }
    g_units[first[3]].world_x = 3600;
    g_units[first[3]].world_y = 1600;
    hf_run_ticks(&w, 120, 1);
    for (int k = 0; k < 3; k++) ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(first[k]));
    ASSERT_EQ_INT(0, TAK_AI_DebugGroupOf(first[3]));
    ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_STRAGGLERS));
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[first[3]].cmd_kind);
    int32_t dx = g_units[first[3]].cmd_x - bx, dy = g_units[first[3]].cmd_y - by;
    ASSERT_TRUE(dx > -400 && dx < 400 && dy > -400 && dy < 400);
    return 0;
}

/* Issue #60. One pass in ten the spare fighters at home go to the
 * nearest group out in the field that has lost members, rather than
 * forming the next group (legacy:16335-16340). Run over forty matches,
 * since the draw is the seat's. */
static int test_ai_spares_reinforce_a_group_one_pass_in_ten(void) {
    int reinforced = 0, formed = 0;
    for (uint32_t seed = 0; seed < 40; seed++) {
        GameWorld w;
        static const int ffa[5] = { 0, 0, 0, 0, 0 };
        setup_hostility_fixture(&w, ffa);
        TAK_AI_BeginMatch(seed);
        g_visible = 0;
        int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
        int first[4];
        first[0] = hf_troop(2);
        for (int k = 1; k < 4; k++)
            first[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
        TAK_AI_DebugSetWaveTarget(2, 0);
        hf_run_ticks(&w, 60, 1);
        if (TAK_AI_DebugGroupOf(first[0]) != 21 || TAK_AI_DebugGroupMode(2, 21) != 2)
            continue;
        for (int k = 0; k < 4; k++) {
            g_units[first[k]].world_x = 1600 + 16 * k;
            g_units[first[k]].world_y = 1600;
        }
        g_units[first[3]].alive = 0;
        TAK_AI_ForgetUnit(first[3]);
        int spare[2];
        for (int k = 0; k < 2; k++)
            spare[k] = hf_add_unit(2, HF_TROOP, bx + 24, by + 24 + 16 * k);
        hf_run_ticks(&w, 120, 1);
        int g0 = TAK_AI_DebugGroupOf(spare[0]);
        ASSERT_EQ_INT(g0, TAK_AI_DebugGroupOf(spare[1]));
        if (g0 == 21) {
            reinforced++;
            ASSERT_EQ_INT(2, TAK_AI_DebugCount(2, TAK_AI_COUNT_REINFORCED));
            ASSERT_TRUE(g_units[spare[0]].cmd_kind != UNIT_CMD_NONE);
        } else if (g0 == 23) {
            formed++;
        }
    }
    printf("[reinforced %d, formed %d of 40] ", reinforced, formed);
    ASSERT_TRUE(reinforced >= 1 && reinforced <= 12);
    ASSERT_TRUE(formed >= 25);
    return 0;
}

/* Issue #60, A-010. A member of a group out in the field that has run
 * well ahead of the rest stands until they close, then goes on. With
 * the squad tactic off it runs on alone. */
static int test_ai_a_member_ahead_of_its_group_waits(void) {
    for (int variant = 0; variant < 2; variant++) {
        GameWorld w;
        static const int ffa[5] = { 0, 0, 0, 0, 0 };
        setup_hostility_fixture(&w, ffa);
        if (variant == 1) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_SQUAD);
        g_visible = 0;
        int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
        int m[4];
        m[0] = hf_troop(2);
        for (int k = 1; k < 4; k++)
            m[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
        TAK_AI_DebugSetWaveTarget(2, 0);
        hf_run_ticks(&w, 60, 1);
        ASSERT_EQ_INT(2, TAK_AI_DebugGroupMode(2, 21));
        int32_t tx = g_units[m[0]].cmd_x, ty = g_units[m[0]].cmd_y;
        /* Three together 1200 px short of the target, one 700 px short. */
        for (int k = 0; k < 3; k++) {
            g_units[m[k]].world_x = tx + 1200 + 16 * k;
            g_units[m[k]].world_y = ty;
        }
        g_units[m[3]].world_x = tx + 700;
        g_units[m[3]].world_y = ty;
        hf_run_ticks(&w, 120, 1);
        int waited = g_units[m[3]].cmd_kind == UNIT_CMD_NONE;
        printf("[squad %s: leader %s] ", variant ? "off" : "on",
               waited ? "waits" : "runs on");
        ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(m[3]));
        if (variant == 1) {
            ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[m[3]].cmd_kind);
            continue;
        }
        ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[m[3]].cmd_kind);
        ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_SQUAD_WAITS));
        for (int k = 0; k < 3; k++)
            ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[m[k]].cmd_kind);
        /* The rest close to within half the lead, and it goes on. */
        for (int k = 0; k < 3; k++) g_units[m[k]].world_x = tx + 760 + 16 * k;
        hf_run_ticks(&w, 180, 1);
        ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[m[3]].cmd_kind);
        ASSERT_EQ_INT(tx, g_units[m[3]].cmd_x);
    }
    return 0;
}

/* A-010. Ranged members closing on a target whose guards stand on their
 * side of it go straight on at it, as the original's do: nothing sends
 * them round to a firing position on the far side. */
static int test_ai_ranged_members_go_straight_at_the_target(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_defs[HF_TROOP].weapons[0].range = 250;
    g_visible = 0;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int m[4];
    m[0] = hf_troop(2);
    for (int k = 1; k < 4; k++)
        m[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    TAK_AI_DebugSetWaveTarget(2, 0);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(2, TAK_AI_DebugGroupMode(2, 21));
    int32_t tx = g_units[0].world_x, ty = g_units[0].world_y;
    /* The group 400 px south of the target, two guards 100 px south. */
    for (int k = 0; k < 4; k++) {
        g_units[m[k]].world_x = tx - 24 + 16 * k;
        g_units[m[k]].world_y = ty + 400;
    }
    hf_add_unit(1, HF_TROOP, tx - 30, ty + 100);
    hf_add_unit(1, HF_TROOP, tx + 30, ty + 100);
    g_visible = 1;
    hf_run_ticks(&w, 120, 1);
    int flanked = 0, straight = 0;
    for (int k = 0; k < 4; k++) {
        const Unit *u = &g_units[m[k]];
        if (u->cmd_kind == UNIT_CMD_ATTACK) straight++;
        if (u->cmd_kind != UNIT_CMD_MOVE) continue;
        int32_t dx = u->cmd_x - tx;
        if (dx < -100 || dx > 100) flanked++;
        else straight++;
    }
    printf("[%d members round the side, %d straight on] ", flanked, straight);
    g_defs[HF_TROOP].weapons[0].range = 40;
    ASSERT_EQ_INT(0, flanked);
    ASSERT_EQ_INT(4, straight);
    return 0;
}

/* ── Rubble and fire under the remastered rules (A-011) ────────────── */

/* Rubble a unit is stuck at comes ahead of everything but a threat at
 * home and a stalled economy, and only a builder allowed to sweep does. */
static int test_plan_sweeps_the_rubble_it_is_stuck_at(void) {
    AiPlanState s;
    AiPlanCosts c;
    plan_state_basic(&s, &c);
    s.builders_idle = 1;
    AiGoal goal = AI_GOAL_NONE;
    ASSERT_EQ_INT(AI_ACT_BUILD_FACTORY, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    s.rubble = 1;
    ASSERT_EQ_INT(AI_ACT_SWEEP, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    ASSERT_EQ_INT(AI_GOAL_CLEAR, goal);
    c.allowed[AI_ACT_SWEEP] = 0;
    ASSERT_EQ_INT(AI_ACT_BUILD_FACTORY, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    c.allowed[AI_ACT_SWEEP] = 1;
    s.mana_pct = 10;
    s.stalling = 1;
    ASSERT_EQ_INT(AI_ACT_BUILD_LODESTONE, AI_Plan_NextAction(&s, &c, AI_ACTOR_BUILDER, &goal));
    return 0;
}

/* A unit in a fire that hurts steps out first, if it can walk. */
static int test_htn_footing_steps_out_of_a_fire(void) {
    AiFootingState f;
    f.in_fire = 1;
    f.can_move = 1;
    ASSERT_EQ_INT(AI_TASK_EVADE, AI_Htn_FootingTask(&f));
    f.can_move = 0;
    ASSERT_EQ_INT(AI_TASK_NONE, AI_Htn_FootingTask(&f));
    f.in_fire = 0;
    f.can_move = 1;
    ASSERT_EQ_INT(AI_TASK_NONE, AI_Htn_FootingTask(&f));
    return 0;
}

/* A-012. A group in the field answers a threat first, covers its
 * builder until the work ends, and then presses on only at a target it
 * sees and outweighs by a fifth, or after the long wait. Else it holds. */
static int test_htn_group_holds_or_presses_on(void) {
    AiGroupState g;
    memset(&g, 0, sizeof(g));
    g.errand_done = 1;
    g.next_known = 1;
    g.value = 60;
    g.enemy_at_next = 50;
    ASSERT_EQ_INT(AI_TASK_HOLD_GROUND, AI_Htn_GroupTask(&g, NULL));
    g.next_seen = 1;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_GroupTask(&g, NULL));
    g.enemy_at_next = 51;
    ASSERT_EQ_INT(AI_TASK_HOLD_GROUND, AI_Htn_GroupTask(&g, NULL));
    g.siege_due = 1;
    ASSERT_EQ_INT(AI_TASK_STRIKE, AI_Htn_GroupTask(&g, NULL));
    g.escorting = 1;
    g.errand_done = 0;
    ASSERT_EQ_INT(AI_TASK_ESCORT, AI_Htn_GroupTask(&g, NULL));
    g.threat = 1;
    const char *why = NULL;
    ASSERT_EQ_INT(AI_TASK_DEFEND, AI_Htn_GroupTask(&g, &why));
    ASSERT_TRUE(strcmp("answer the threat", why) == 0);
    return 0;
}

static struct MapFeature g_mock_feats[2];

/* A builder of seat 2 that can sweep, idle beside its troop. */
static int hf_add_sweeper(void) {
    g_defs[7].cap_flags = UNIT_CAP_BUILDER | UNIT_CAP_RECLAIM;
    g_defs[7].max_velocity = 1.0f;
    g_defs[7].worker_time = 10.0f;
    strcpy(g_defs[7].unitname, "TARBUILD");
    strcpy(g_defs[7].category, "TAR BUILDER");
    return hf_add_unit(2, 7, hf_start_x[2] * 16, hf_start_z[2] * 16 + 120);
}

/* Under the remastered rules an idle builder sweeps the rubble a unit
 * of its seat is stuck at. With the rules off, or with nobody stuck,
 * the rubble is left (A-011). */
static int test_ai_sweeps_the_rubble_a_unit_is_stuck_at(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    for (int variant = 0; variant < 3; variant++) {
        setup_hostility_fixture(&w, ffa);
        w.cfg.remastered = variant != 1;
        int t = hf_troop(2);
        memset(g_mock_feats, 0, sizeof(g_mock_feats));
        g_mock_feats[0].tile_x = (int16_t)(g_units[t].world_x / 16 + 4);
        g_mock_feats[0].tile_z = (int16_t)(g_units[t].world_y / 16);
        g_mock_feats[0].rubble = 1;
        w.features = g_mock_feats;
        w.feature_count = 1;
        g_units[t].cmd_kind = UNIT_CMD_MOVE;
        g_units[t].cmd_x = g_units[t].world_x + 400;
        g_units[t].cmd_y = g_units[t].world_y;
        g_units[t].path_failed = (uint8_t)(variant != 2);
        int b = hf_add_sweeper();
        g_sweep_calls = 0;
        hf_run_ticks(&w, 60, 1);
        if (variant == 0) {
            ASSERT_EQ_INT(1, g_sweep_calls);
            ASSERT_EQ_INT(b, g_last_sweep_handle);
            ASSERT_EQ_INT(UNIT_CMD_RECLAIM, g_units[b].cmd_kind);
            ASSERT_EQ_INT(g_mock_feats[0].tile_x * 16 + 8, g_last_sweep_x);
            ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_SWEEPS));
        } else {
            ASSERT_EQ_INT(0, g_sweep_calls);
        }
        w.features = NULL;
        w.feature_count = 0;
    }
    return 0;
}

/* Under the remastered rules a unit of the seat within a burning
 * feature's reach walks out of it, away from the fire. With the rules
 * off it does nothing of the kind (A-011). */
static int test_ai_steps_out_of_a_fire_that_hurts(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    for (int variant = 0; variant < 2; variant++) {
        setup_hostility_fixture(&w, ffa);
        w.cfg.remastered = variant == 0;
        int t = hf_troop(2);
        int32_t x = g_units[t].world_x, y = g_units[t].world_y;
        memset(g_mock_feats, 0, sizeof(g_mock_feats));
        g_mock_feats[0].tile_x = (int16_t)(x / 16 + 1);
        g_mock_feats[0].tile_z = (int16_t)(y / 16);
        g_mock_feats[0].fx = FEATURE_FX_BURNING;
        w.features = g_mock_feats;
        w.feature_count = 1;
        hf_run_ticks(&w, 60, 1);
        if (variant == 0) {
            ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[t].cmd_kind);
            ASSERT_TRUE(g_units[t].cmd_x <= x - 48);
            ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_FIRE_STEPS));
        } else {
            ASSERT_EQ_INT(0, TAK_AI_DebugCount(2, TAK_AI_COUNT_FIRE_STEPS));
        }
        w.features = NULL;
        w.feature_count = 0;
    }
    return 0;
}

/* A unit attacking out of a fire steps out toward the unit it attacks,
 * not toward the point its last order named (A-011). */
static int test_ai_steps_out_toward_the_unit_it_attacks(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    w.cfg.remastered = 1;
    int t = hf_troop(2);
    g_units[t].world_x = 202 * 16 + 8;
    g_units[t].world_y = 10 * 16 + 8;
    int32_t x = g_units[t].world_x;
    memset(g_mock_feats, 0, sizeof(g_mock_feats));
    g_mock_feats[0].tile_x = 202;
    g_mock_feats[0].tile_z = 10;
    g_mock_feats[0].fx = FEATURE_FX_BURNING;
    w.features = g_mock_feats;
    w.feature_count = 1;
    /* The seat 1 monarch to the west, the old order's point to the east. */
    g_units[t].cmd_kind = UNIT_CMD_ATTACK;
    g_units[t].target = 0;
    g_units[t].cmd_x = x + 2000;
    g_units[t].cmd_y = g_units[t].world_y;
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[t].cmd_kind);
    ASSERT_TRUE(g_units[t].cmd_x < x);
    ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_FIRE_STEPS));
    w.features = NULL;
    w.feature_count = 0;
    return 0;
}

/* A-012. A fighter the profile does not name weighs what the named
 * fighters in its build list weigh on average, so a castle's unnamed
 * Centaur is not most of what it trains. The original gives such a
 * type 100 (legacy:19792), and with the bit off it keeps our old 50. */
static int test_ai_an_unnamed_fighter_weighs_as_its_peers(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    for (int d = 4; d <= 5; d++) {
        g_defs[d] = g_defs[3];
        g_buildables[2][d - 3] = d;
    }
    strcpy(g_defs[4].unitname, "VERCEN");
    strcpy(g_defs[5].unitname, "VERKNIGH");
    g_buildable_counts[2] = 3;
    g_mock_profile = "weight TARTROOP 8\nweight VERKNIGH 4\n";
    TAK_AI_ResetProfile();
    ASSERT_EQ_INT(6, (int)TAK_AI_DebugWeightOf(2, 4));
    ASSERT_EQ_INT(8, (int)TAK_AI_DebugWeightOf(2, 3));
    ASSERT_EQ_INT(4, (int)TAK_AI_DebugWeightOf(2, 5));
    /* A type that is no fighter keeps the default. */
    ASSERT_EQ_INT(50, (int)TAK_AI_DebugWeightOf(2, 2));
    TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_MIX);
    ASSERT_EQ_INT(50, (int)TAK_AI_DebugWeightOf(2, 4));
    return 0;
}

/* A-012. With the pads near home taken, the seat goes on to the far
 * ones up to the profile's limit, as the original sends a spare builder
 * to any safe unclaimed site (legacy:16503), and the fighters gathering
 * at home go with it (legacy:16320-16328). Without it the seat sits on
 * the two pads it has. */
static int test_ai_settles_the_far_pads_with_cover(void) {
    for (int variant = 0; variant < 2; variant++) {
        GameWorld w;
        setup_ai_progression_fixture(&w);
        /* The far pads are past a kept monarch's ground (A-017). */
        w.cfg.monarch_expendable = 1;
        if (variant) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_EXPAND);
        w.start_positions[0].player = 2;
        w.start_positions[0].x = 40;
        w.start_positions[0].z = 128;
        w.num_start_positions = 1;
        g_mock_max_mana = 1000;
        g_defs[1].yardmap_sacred = 1;
        g_defs[1].footprint_x = 2;
        g_defs[1].footprint_z = 2;
        g_buildable_counts[0] = 1;
        g_sacred_registered = 1;
        g_sacred_def.sacred_site = 2.0f;
        g_sacred_def.footprint_x = 2;
        g_sacred_def.footprint_z = 2;
        /* Two pads at home, two far out east. */
        static struct MapFeature pads[4];
        static const int pad_x[4] = { 44, 36, 200, 214 };
        memset(pads, 0, sizeof(pads));
        for (int k = 0; k < 4; k++) {
            pads[k].tile_x = (int16_t)pad_x[k];
            pads[k].tile_z = 128;
        }
        w.features = pads;
        w.feature_count = 4;
        int32_t bx = 40 * 16, by = 128 * 16;
        g_units[0].world_x = bx;
        g_units[0].world_y = by;
        for (int k = 0; k < 2; k++) {
            int l = hf_add_unit(2, 1, pad_x[k] * 16 + 16, 128 * 16 + 16);
            ASSERT_TRUE(l > 0);
        }
        int troop[2];
        for (int k = 0; k < 2; k++)
            troop[k] = hf_add_unit(2, 3, bx + 64 + 16 * k, by + 48);

        TAK_AI_TickSkirmish(&w);
        if (variant) {
            printf("[without: %d builds] ", g_begin_calls);
            ASSERT_EQ_INT(0, g_begin_calls);
            ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(troop[0]));
            ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[troop[0]].cmd_kind);
            continue;
        }
        ASSERT_EQ_INT(1, g_begin_calls);
        ASSERT_EQ_INT(0, g_last_builder);
        ASSERT_EQ_INT(1, g_last_build_def);
        ASSERT_EQ_INT(200 * 16 + 16, g_last_build_x);
        for (int k = 0; k < 2; k++) {
            ASSERT_EQ_INT(2, TAK_AI_DebugGroupOf(troop[k]));
            ASSERT_EQ_INT(UNIT_CMD_MOVE, g_units[troop[k]].cmd_kind);
            /* Past the pad from home, clear of the site. */
            ASSERT_TRUE(g_units[troop[k]].cmd_x > g_last_build_x + 96);
        }
        ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_ESCORTS));
    }
    return 0;
}

/* A-012. A group whose target falls in the field holds the ground it
 * won while it sees nothing to go on to, and presses on from where it
 * stands to a target it can see and take, as the original's group picks
 * its next from its own position (legacy:18343). */

/* ── A monarch the game rides on (A-017) and its attacks ─────────────── */

/* The progression fixture with two homes on one row: the computer's at
 * (320, 320), a human's at (3200, 320). Its monarch stands at home with
 * the weapons of a monarch and a staff of three attacks, and the enemy
 * has a troop type, def 3, and a monarch, def 5. */
#define MF_HOME_X 320
#define MF_HOME_Y 320
#define MF_ENEMY_MONARCH 5
static void setup_monarch_fixture(GameWorld *w) {
    setup_ai_progression_fixture(w);
    w->cfg.players[0].kind = TAK_SLOT_HUMAN;
    w->cfg.players[0].team = 1;
    w->start_positions[0].player = 2;
    w->start_positions[0].x = MF_HOME_X / 16;
    w->start_positions[0].z = MF_HOME_Y / 16;
    w->start_positions[1].player = 1;
    w->start_positions[1].x = 200;
    w->start_positions[1].z = MF_HOME_Y / 16;
    w->num_start_positions = 2;
    UnitDef *m = &g_defs[0];
    m->num_weapons = 3;
    m->cap_flags |= UNIT_CAP_W_SWITCH;
    m->max_mana = 1000;
    m->sight_distance = 232;
    strcpy(m->weapons[0].name, "Lightning");
    m->weapons[0].range = 250;
    m->weapons[0].damage = 950;
    strcpy(m->weapons[1].name, "Meteor");
    m->weapons[1].range = 400;
    m->weapons[1].damage = 2000;
    m->weapons[1].area_of_effect = 100;
    m->weapons[1].mana_per_shot = 200;
    strcpy(m->weapons[2].name, "Earthen Wave");
    m->weapons[2].range = 120;
    m->weapons[2].damage = 5000;
    m->weapons[2].area_of_effect = 500;
    m->weapons[2].mana_per_shot = 900;
    g_defs[MF_ENEMY_MONARCH] = *m;
    strcpy(g_defs[MF_ENEMY_MONARCH].unitname, "VERMAGE");
    strcpy(g_defs[MF_ENEMY_MONARCH].category, "VER Monarch");
    g_defs[3].weapons[0].damage = 40;
    g_units[0].world_x = MF_HOME_X;
    g_units[0].world_y = MF_HOME_Y;
    g_units[0].health = g_units[0].max_health = 16000;
    g_units[0].mana = g_units[0].mana_max = 1000.0f;
    g_units[0].stable_id = 1;
}

static int mf_add(int player, int def, int32_t x, int32_t y) {
    int h = hf_add_unit(player, def, x, y);
    if (def == MF_ENEMY_MONARCH || def == 0) g_units[h].health = g_units[h].max_health = 16000;
    return h;
}

/* Whether the monarch was sent to the heart of home. */
static int mf_sent_home(void) {
    const Unit *u = &g_units[0];
    int32_t dx = u->cmd_x - MF_HOME_X, dy = u->cmd_y - MF_HOME_Y;
    return u->cmd_kind == UNIT_CMD_MOVE && dx * dx + dy * dy <= 480 * 480;
}

/* With Monarch Expendable off the monarch builds on its own ground: a pad
 * out toward the enemy is left to other builders and it puts up what it
 * can at home, while a pad by home it takes. Expendable, it still walks
 * to the far one. */
static int test_ai_a_kept_monarch_builds_on_its_own_ground(void) {
    GameWorld w;
    static struct MapFeature pad;
    for (int variant = 0; variant < 4; variant++) {
        setup_monarch_fixture(&w);
        w.cfg.monarch_expendable = variant == 1;
        /* With the enemy out of the game its home shrinks nothing. */
        w.stats[1].eliminated = variant == 3;
        g_defs[1].yardmap_sacred = 1;
        g_defs[1].footprint_x = g_defs[1].footprint_z = 2;
        g_defs[2].footprint_x = g_defs[2].footprint_z = 2;
        g_sacred_registered = 1;
        g_sacred_def.sacred_site = 2.0f;
        g_sacred_def.footprint_x = g_sacred_def.footprint_z = 2;
        memset(&pad, 0, sizeof(pad));
        pad.tile_x = variant == 2 ? 40 : 120;
        pad.tile_z = MF_HOME_Y / 16;
        pad.global_idx = 0;
        w.features = &pad;
        w.feature_count = 1;
        TAK_AI_TickSkirmish(&w);
        ASSERT_EQ_INT(1, g_begin_calls);
        if (variant == 0) {
            ASSERT_EQ_INT(2, g_last_build_def);
            int32_t dx = g_last_build_x - MF_HOME_X, dy = g_last_build_y - MF_HOME_Y;
            ASSERT_TRUE(dx * dx + dy * dy <= 960 * 960);
        } else {
            ASSERT_EQ_INT(1, g_last_build_def);
            ASSERT_EQ_INT(pad.tile_x * 16 + 16, g_last_build_x);
        }
    }
    return 0;
}

/* A kept monarch past its ground, on a chase that leads off it, or
 * outmatched away from the heart of home turns for home. At the heart it
 * fights what comes, and under fire from what it cannot see it stays
 * there. An expendable one is left where it is. */
static int test_ai_a_kept_monarch_turns_for_home(void) {
    GameWorld w;
    for (int variant = 0; variant < 7; variant++) {
        setup_monarch_fixture(&w);
        g_buildable_counts[0] = 0;
        w.cfg.monarch_expendable = variant == 1;
        g_defs[3].weapons[0].damage = 4000;
        Unit *m = &g_units[0];
        if (variant <= 1) {
            /* Idle, 1900 px out toward the enemy. */
            m->world_x = 2220;
        } else if (variant == 2) {
            /* On its ground, after a troop that has run off it. */
            m->world_x = 900;
            int t = mf_add(1, 3, 2400, MF_HOME_Y);
            m->cmd_kind = UNIT_CMD_ATTACK;
            m->target = (int16_t)t;
        } else if (variant == 6) {
            /* At the heart of home, shot by an archer it cannot see. */
            g_visible = 0;
            g_defs[3].weapons[0].range = 300;
            int a = mf_add(1, 3, MF_HOME_X + 300, MF_HOME_Y);
            m->hit_by = g_units[a].stable_id;
            m->hit_tick = 50;
            g_mock_sim_tick = 100;
        } else {
            /* Six troops on it, out past the heart of home or at it, or
             * at the heart of home with the troops past its ground. */
            if (variant == 3) m->world_x = 1000;
            if (variant == 4) m->world_x = MF_HOME_X + 100;
            if (variant == 5) m->world_x = MF_HOME_X + 470;
            int32_t tx = variant == 5 ? 1300 : m->world_x + 40;
            for (int k = 0; k < 6; k++) mf_add(1, 3, tx + 8 * k, MF_HOME_Y + 8);
        }
        TAK_AI_TickSkirmish(&w);
        if (variant == 0 || variant == 2 || variant == 3) {
            ASSERT_TRUE(mf_sent_home());
            ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_MONARCH_HOME));
            /* On its way it is left to walk. */
            w.skirmish_elapsed_ticks += 60;
            TAK_AI_TickSkirmish(&w);
            ASSERT_TRUE(mf_sent_home());
            ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_MONARCH_HOME));
        } else if (variant == 4) {
            ASSERT_EQ_INT(UNIT_CMD_ATTACK, m->cmd_kind);
        } else if (variant == 6) {
            /* It stays at the heart of home and walks out at nothing. */
            ASSERT_EQ_INT(UNIT_CMD_NONE, m->cmd_kind);
            ASSERT_EQ_INT(0, g_move_calls);
            ASSERT_EQ_INT(0, TAK_AI_DebugCount(2, TAK_AI_COUNT_MONARCH_HOME));
        } else {
            ASSERT_TRUE(!mf_sent_home());
            ASSERT_EQ_INT(0, TAK_AI_DebugCount(2, TAK_AI_COUNT_MONARCH_HOME));
            if (variant == 5) ASSERT_EQ_INT(UNIT_CMD_NONE, m->cmd_kind);
        }
    }
    return 0;
}


/* Whether the monarch's walk or build, if it has one, stays within r of home. */
static int mf_order_within(int32_t r) {
    const Unit *u = &g_units[0];
    if (u->cmd_kind != UNIT_CMD_MOVE && u->cmd_kind != UNIT_CMD_BUILD) return 1;
    int64_t dx = u->cmd_x - MF_HOME_X, dy = u->cmd_y - MF_HOME_Y;
    return dx * dx + dy * dy <= (int64_t)r * r;
}

/* A catapult on its ground it cannot see shells a kept monarch. Walked by
 * hand between thinks, it is never sent out at the catapult and turns
 * home once, and its walk home goes on inside the heart of home. */
static int test_ai_a_kept_monarch_under_fire_does_not_bounce(void) {
    GameWorld w;
    setup_monarch_fixture(&w);
    g_buildable_counts[0] = 0;
    g_visible = 0;
    g_defs[3].weapons[0].range = 750;
    int a = mf_add(1, 3, MF_HOME_X + 900, MF_HOME_Y);
    Unit *m = &g_units[0];
    /* Idle at the heart, then out at 500 px, then on its way back at 300,
     * then home and idle, shot before every think. */
    static const int32_t at[4] = { 300, 500, 300, 100 };
    static const int idle[4] = { 1, 1, 0, 1 };
    uint32_t tick = 100;
    for (int k = 0; k < 4; k++) {
        m->world_x = MF_HOME_X + at[k];
        if (idle[k]) m->cmd_kind = UNIT_CMD_NONE;
        m->hit_by = g_units[a].stable_id;
        m->hit_tick = tick - 10;
        g_mock_sim_tick = tick;
        w.skirmish_elapsed_ticks += 60;
        TAK_AI_TickSkirmish(&w);
        ASSERT_TRUE(mf_order_within(480));
        if (k == 1) ASSERT_TRUE(mf_sent_home());
        if (k == 2) ASSERT_EQ_INT(UNIT_CMD_MOVE, m->cmd_kind);
        tick += 300;
    }
    ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_MONARCH_HOME));
    return 0;
}

/* A kept monarch under half its hit points with an enemy troop in sight
 * keeps to the heart of home: the free pad 900 px off is not its while
 * the hurt lasts, so it is not sent out and turned back by turns. */
static int test_ai_a_hurt_kept_monarch_is_not_sent_out_again(void) {
    GameWorld w;
    static struct MapFeature pad;
    setup_monarch_fixture(&w);
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = g_defs[1].footprint_z = 2;
    g_buildable_counts[0] = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = g_sacred_def.footprint_z = 2;
    memset(&pad, 0, sizeof(pad));
    pad.tile_x = MF_HOME_X / 16 - 1;
    pad.tile_z = (MF_HOME_Y + 900) / 16 - 1;
    w.features = &pad;
    w.feature_count = 1;
    Unit *m = &g_units[0];
    m->health = 7000;
    mf_add(1, 3, 900, MF_HOME_Y);
    m->world_y = MF_HOME_Y + 300;
    for (int k = 0; k < 6; k++) {
        w.skirmish_elapsed_ticks += 60;
        TAK_AI_TickSkirmish(&w);
        ASSERT_TRUE(mf_order_within(480));
        /* About 90 px a second toward where it was sent. */
        if (m->cmd_kind == UNIT_CMD_BUILD) m->world_y += 90;
        else if (m->cmd_kind == UNIT_CMD_MOVE) m->world_y -= 90;
    }
    ASSERT_EQ_INT(0, g_begin_calls);
    ASSERT_TRUE(TAK_AI_DebugCount(2, TAK_AI_COUNT_MONARCH_HOME) <= 1);
    return 0;
}

/* A kept monarch done at a pad past its ground but on the ground it builds
 * on goes on to the next pad there rather than home first, and home once
 * there is nothing left to build. */
static int test_ai_a_kept_monarch_builds_on_from_a_far_pad(void) {
    GameWorld w;
    static struct MapFeature pads[2];
    setup_monarch_fixture(&w);
    w.map_pixels_w = w.map_pixels_h = 8192;
    w.start_positions[1].x = 480;
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = g_defs[1].footprint_z = 2;
    g_buildable_counts[0] = 1;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    g_sacred_def.footprint_x = g_sacred_def.footprint_z = 2;
    memset(pads, 0, sizeof(pads));
    pads[0].tile_x = 110;
    pads[0].tile_z = MF_HOME_Y / 16;
    pads[1].tile_x = 120;
    pads[1].tile_z = MF_HOME_Y / 16 + 8;
    w.features = pads;
    w.feature_count = 2;
    Unit *m = &g_units[0];
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    int32_t first_x = g_last_build_x, first_y = g_last_build_y;
    /* The first stands, the monarch idle beside it, 1456 px from home. */
    hf_add_unit(2, 1, first_x, first_y);
    m->cmd_kind = UNIT_CMD_NONE;
    m->build_target = -1;
    m->world_x = first_x - 64;
    m->world_y = first_y;
    w.skirmish_elapsed_ticks += 60;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, m->cmd_kind);
    ASSERT_EQ_INT(0, TAK_AI_DebugCount(2, TAK_AI_COUNT_MONARCH_HOME));
    /* Both stand: nothing left out there, so it goes home. */
    hf_add_unit(2, 1, g_last_build_x, g_last_build_y);
    m->cmd_kind = UNIT_CMD_NONE;
    m->build_target = -1;
    m->world_x = g_last_build_x - 64;
    m->world_y = g_last_build_y;
    w.skirmish_elapsed_ticks += 60;
    TAK_AI_TickSkirmish(&w);
    ASSERT_TRUE(mf_sent_home());
    return 0;
}

/* The original's choice of attack (legacy:19008-19242): the secondary at a
 * lone monarch, the special at a crowd, the primary when the dearer is not
 * paid for or not needed, and a dear one put away with nothing in sight. */
static int test_ai_a_unit_takes_the_attack_that_serves(void) {
    GameWorld w;
    for (int variant = 0; variant < 10; variant++) {
        setup_monarch_fixture(&w);
        w.cfg.monarch_expendable = 1;
        g_buildable_counts[0] = 0;
        Unit *m = &g_units[0];
        int t = mf_add(1, MF_ENEMY_MONARCH, MF_HOME_X + 300, MF_HOME_Y);
        m->cmd_kind = UNIT_CMD_ATTACK;
        m->attack_explicit = UNIT_ATTACK_ORDER;
        m->target = (int16_t)t;
        int want = 1;
        if (variant == 1) m->mana = 150.0f;                   /* no Meteor */
        if (variant == 2) g_units[t].health = 1800;           /* two bolts kill it */
        if (variant == 3 || variant == 4) {
            /* Three troops by it, and with variant 4 two of the seat's in
             * the blast as well, which keeps both dear attacks back. */
            for (int k = 0; k < 3; k++) mf_add(1, 3, MF_HOME_X + 340 + 8 * k, MF_HOME_Y + 40);
            if (variant == 4) {
                mf_add(2, 3, MF_HOME_X + 320, MF_HOME_Y + 60);
                mf_add(2, 3, MF_HOME_X + 360, MF_HOME_Y + 60);
            }
            want = variant == 3 ? 2 : 0;
        }
        if (variant == 5) m->health = 5000;                   /* hurt, but alone */
        if (variant == 6) g_defs[0].cap_flags &= ~UNIT_CAP_W_SWITCH;
        if (variant == 7) TAK_AI_DebugSetTactics(2, TAK_AI_TACTIC_ALL & ~TAK_AI_TACTIC_WEAPONS);
        if (variant == 9) {
            /* Walking, with the monarch taken by its weapons on the way. */
            m->cmd_kind = UNIT_CMD_MOVE;
            m->target = -1;
            m->pass_id = g_units[t].stable_id;
        }
        if (variant == 1 || variant == 2 || variant == 6 || variant == 7) want = 0;
        if (variant == 8) {
            /* The wave in hand and nothing to shoot: put away within a
             * minute, one think in ten. */
            m->cmd_kind = UNIT_CMD_NONE;
            m->target = -1;
            m->weapon_slot = 2;
            g_units[t].alive = UNIT_ALIVE_DEAD;
            int put = 0;
            for (int k = 0; k < 60 && !put; k++) {
                w.skirmish_elapsed_ticks = 60 * (k + 1);
                TAK_AI_TickSkirmish(&w);
                put = m->weapon_slot == 0;
            }
            ASSERT_TRUE(put);
            continue;
        }
        TAK_AI_TickSkirmish(&w);
        ASSERT_EQ_INT(want, m->weapon_slot);
        ASSERT_EQ_INT(want != 0, g_weapon_slot_calls);
    }
    return 0;
}

static int test_ai_a_group_that_wins_holds_or_presses_on(void) {
    GameWorld w;
    static const int ffa[5] = { 0, 0, 0, 0, 0 };
    setup_hostility_fixture(&w, ffa);
    g_visible = 0;
    int32_t bx = hf_start_x[2] * 16, by = hf_start_z[2] * 16;
    int m[3];
    m[0] = hf_troop(2);
    for (int k = 1; k < 3; k++)
        m[k] = hf_add_unit(2, HF_TROOP, bx + 40 + 16 * k, by + 16);
    int foe = hf_add_unit(3, HF_TROOP, 1600, 1600);
    TAK_AI_DebugSetWaveTarget(2, foe);
    hf_run_ticks(&w, 60, 1);
    ASSERT_EQ_INT(2, TAK_AI_DebugGroupMode(2, 21));

    /* They reach it and it falls. */
    for (int k = 0; k < 3; k++) {
        g_units[m[k]].world_x = 1600 + 16 * k;
        g_units[m[k]].world_y = 1640;
        g_units[m[k]].cmd_kind = UNIT_CMD_NONE;
    }
    g_units[foe].alive = 0;
    TAK_AI_ForgetUnit(foe);
    hf_run_ticks(&w, 120, 1);
    ASSERT_EQ_INT(3, TAK_AI_DebugGroupMode(2, 21));
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(21, TAK_AI_DebugGroupOf(m[k]));
        ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[m[k]].cmd_kind);
    }

    /* Once it can see an enemy it is strong enough for, it goes. */
    g_visible = 1;
    hf_run_ticks(&w, 180, 1);
    ASSERT_EQ_INT(2, TAK_AI_DebugGroupMode(2, 21));
    ASSERT_EQ_INT(1, TAK_AI_DebugCount(2, TAK_AI_COUNT_PRESSED));
    for (int k = 0; k < 3; k++)
        ASSERT_TRUE(g_units[m[k]].cmd_kind != UNIT_CMD_NONE);
    return 0;
}

/* ── losing a base, from the screen suite (#545) ── */

/* Reported from play: with its base razed the AI stood idle and did not
 * fight back. It starts over, answers a raider and builds again after the
 * fight and after a frame dies, the mock doing units.c's share. */
static int test_ai_rebuilds_and_fights_back_after_losing_its_base(void) {
    GameWorld w;
    setup_ai_progression_fixture(&w);
    w.cfg.players[0].kind = TAK_SLOT_HUMAN;
    w.cfg.players[0].team = 1;
    g_mock_mana = 0;
    g_mock_max_mana = 1000;
    g_defs[0].num_weapons = 1;
    g_defs[0].sight_distance = 232;
    g_defs[0].weapons[0].range = 250;
    /* The lodestone takes a sacred pad, and the wreck left on it blocks it. */
    g_defs[1].yardmap_sacred = 1;
    g_defs[1].footprint_x = 2;
    g_defs[1].footprint_z = 2;
    g_sacred_registered = 1;
    g_sacred_def.sacred_site = 2.0f;
    static struct MapFeature pad;
    memset(&pad, 0, sizeof pad);
    pad.tile_x = 20;
    pad.tile_z = 20;
    w.features = &pad;
    w.feature_count = 1;
    g_site_blocked_def = 1;
    /* Its castle and its lodestone, both razed. */
    for (int k = 1; k <= 2; k++) {
        g_units[k].alive = UNIT_ALIVE_DEAD;
        g_units[k].player_id = 2;
        g_units[k].def_idx = (uint16_t)(k == 1 ? 2 : 1);
        g_units[k].build_target = -1;
        g_units[k].target = -1;
    }
    g_unit_count = 3;

    /* It starts over, starved, and what it starts is a production
     * building (legacy:17201, :235975-235983). */
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(0, g_last_builder);
    ASSERT_EQ_INT(2, g_last_build_def);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);

    /* A raider hits the monarch on its way to work: the build is dropped
     * so the return fire answers, and the freeze keeps the build think
     * off the fight (legacy:15087-15100, :17257). */
    int raider = 3;
    g_units[raider].alive = UNIT_ALIVE_ACTIVE;
    g_units[raider].player_id = 1;
    g_units[raider].def_idx = 3;
    g_units[raider].world_x = g_units[0].world_x + 64;
    g_units[raider].world_y = g_units[0].world_y;
    g_units[raider].build_target = -1;
    g_units[raider].target = -1;
    g_units[raider].stable_id = 301;
    g_unit_count = 4;
    TAK_AI_NotifyDamage(0, raider);
    ASSERT_EQ_INT(1, g_stop_calls);
    ASSERT_EQ_INT(UNIT_CMD_NONE, g_units[0].cmd_kind);
    ASSERT_EQ_INT(-1, g_units[0].build_target);
    g_units[0].cmd_kind = UNIT_CMD_ATTACK;
    g_units[0].target = (int16_t)raider;
    w.skirmish_elapsed_ticks = 120;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(1, g_begin_calls);
    ASSERT_EQ_INT(UNIT_CMD_ATTACK, g_units[0].cmd_kind);
    ASSERT_EQ_INT(raider, g_units[0].target);

    /* The raider is killed, and once the freeze is over it builds again. */
    g_units[raider].alive = UNIT_ALIVE_DEAD;
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].target = -1;
    w.skirmish_elapsed_ticks = 120 + 1860;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(2, g_begin_calls);
    ASSERT_EQ_INT(2, g_last_build_def);
    int frame = g_units[0].build_target;
    ASSERT_TRUE(frame >= 0 && frame < MOCK_UNITS);
    g_units[frame].alive = UNIT_ALIVE_ACTIVE;
    g_units[frame].player_id = 2;
    g_units[frame].def_idx = 2;
    g_units[frame].under_construction = 1;
    g_units[frame].build_target = -1;
    g_units[frame].target = -1;
    g_unit_count = frame + 1;

    /* The frame is destroyed under it, the order ends, and it builds
     * again where a standing frame would have held it. */
    g_units[frame].alive = UNIT_ALIVE_DEAD;
    g_units[0].cmd_kind = UNIT_CMD_NONE;
    g_units[0].build_target = -1;
    w.skirmish_elapsed_ticks = 120 + 1920;
    TAK_AI_TickSkirmish(&w);
    ASSERT_EQ_INT(3, g_begin_calls);
    ASSERT_EQ_INT(2, g_last_build_def);
    ASSERT_EQ_INT(UNIT_CMD_BUILD, g_units[0].cmd_kind);
    w.features = NULL;
    w.feature_count = 0;
    return 0;
}

int main(void) {
    /* These cases step the AI at whole seconds and expect every seat. */
    TAK_AI_DebugSetStagger(0);
    ASSERT_EQ_INT(0, TAK_AI_ClampDifficulty(-99));
    ASSERT_EQ_INT(0, TAK_AI_ClampDifficulty(0));
    ASSERT_EQ_INT(1, TAK_AI_ClampDifficulty(1));
    ASSERT_EQ_INT(2, TAK_AI_ClampDifficulty(2));
    ASSERT_EQ_INT(3, TAK_AI_ClampDifficulty(3));
    ASSERT_EQ_INT(3, TAK_AI_ClampDifficulty(99));

    ASSERT_EQ_INT(64, TAK_AI_PursuitRadius(128, 32, 0));
    ASSERT_EQ_INT(128, TAK_AI_PursuitRadius(128, 32, 1));
    ASSERT_EQ_INT(192, TAK_AI_PursuitRadius(128, 32, 2));
    ASSERT_EQ_INT(256, TAK_AI_PursuitRadius(128, 32, 3));
    ASSERT_EQ_INT(600, TAK_AI_PursuitRadius(100, 300, 3));
    ASSERT_EQ_INT(0, TAK_AI_PursuitRadius(0, 0, 3));
    if (test_ai_builds_economy_then_production_then_combat() != 0) return 1;
    if (test_ai_moves_to_the_next_factory_at_the_limit(1) != 0) return 1;
    if (test_ai_moves_to_the_next_factory_at_the_limit(0) != 0) return 1;
    if (test_ai_builds_lodestone_on_sacred_pad() != 0) return 1;
    if (test_ai_a_build_on_its_way_counts_as_a_frame() != 0) return 1;
    if (test_ai_wave_targets_follow_the_teams() != 0) return 1;
    if (test_ai_wave_target_moves_on_when_it_dies() != 0) return 1;
    if (test_ai_waves_never_pick_a_wall() != 0) return 1;
    if (test_ai_waves_need_a_land_route_to_the_target() != 0) return 1;
    if (test_ai_defends_its_base_when_hit() != 0) return 1;
    if (test_ai_helps_an_allied_base() != 0) return 1;
    if (test_ai_helps_a_human_ally() != 0) return 1;
    if (test_ai_builder_freeze_after_a_hit() != 0) return 1;
    if (test_ai_freeze_holds_only_the_monarch() != 0) return 1;
    if (test_ai_fighting_builder_is_retasked() != 0) return 1;
    if (test_ai_hit_monarch_drops_its_build() != 0) return 1;
    if (test_ai_hit_monarch_that_cannot_answer_builds_on() != 0) return 1;
    if (test_ai_mission_map_hit_leaves_the_build() != 0) return 1;
    if (test_ai_pad_is_free_for_the_lodestone_it_would_place() != 0) return 1;
    if (test_ai_build_picks_follow_build_efficiency() != 0) return 1;
    if (test_influence_maps_follow_units_and_fog() != 0) return 1;
    if (test_influence_covers_a_map_twice_the_largest() != 0) return 1;
    if (test_influence_tilts_the_wave_target() != 0) return 1;
    if (test_influence_exposure_calls_the_defence() != 0) return 1;
    if (test_plan_starved_builds_its_lodestone_and_trains() != 0) return 1;
    if (test_plan_threatened_defends_before_expanding() != 0) return 1;
    if (test_plan_profile_forbids_and_caps() != 0) return 1;
    if (test_plan_build_efficiency_gates() != 0) return 1;
    if (test_plan_army_is_never_finished() != 0) return 1;
    if (test_plan_a_standing_producer_does_not_stop_the_next() != 0) return 1;
    if (test_ai_every_idle_producer_starts_a_unit() != 0) return 1;
    if (test_ai_threatened_builds_a_tower_before_expanding() != 0) return 1;
    if (test_ai_starved_builds_and_trains() != 0) return 1;
    if (test_ai_mobile_producer_trains_the_army() != 0) return 1;
    if (test_ai_state_reaches_the_sim_hash() != 0) return 1;
    if (test_ai_stream_follows_the_session_seed() != 0) return 1;
    if (test_ai_sites_only_where_the_builder_can_walk() != 0) return 1;
    if (test_ai_remembers_a_site_its_builder_gave_up_on() != 0) return 1;
    if (test_ai_seats_think_on_ticks_of_their_own() != 0) return 1;
    if (test_ai_a_starved_seat_holds_back_what_earns_nothing() != 0) return 1;
    if (test_ai_a_starved_castle_passes_over_a_dear_troop() != 0) return 1;
    if (test_ai_a_walking_producer_is_paced_as_a_castle() != 0) return 1;
    if (test_ai_failed_sites_are_hashed_and_saved() != 0) return 1;
    if (test_ai_upgrades_a_home_lodestone(1) != 0) return 1;
    if (test_ai_upgrades_a_home_lodestone(0) != 0) return 1;
    if (test_ai_expands_to_a_pad_it_can_walk_to() != 0) return 1;
    if (test_ai_factory_trains_a_builder_by_the_originals_weight() != 0) return 1;
    if (test_htn_decomposes_the_attack() != 0) return 1;
    if (test_ai_waves_gather_before_they_strike() != 0) return 1;
    if (test_ai_one_member_scouts_an_unseen_target() != 0) return 1;
    if (test_plan_short_by_two_with_one_builder_still_builds_one() != 0) return 1;
    if (test_plan_reaches_a_goal_more_than_one_step_away() != 0) return 1;
    if (test_htn_weighs_strength_before_it_strikes() != 0) return 1;
    if (test_htn_breaks_off_and_raids() != 0) return 1;
    if (test_htn_ferries_a_wave_over_water() != 0) return 1;
    if (test_ai_ferry_aims_where_the_guard_is_thin() != 0) return 1;
    if (test_ai_a_hurt_transport_holds_nobody_back() != 0) return 1;
    if (test_ai_a_transport_left_loaded_sets_its_riders_down() != 0) return 1;
    if (test_ai_no_boat_coming_strikes_once() != 0) return 1;
    if (test_ai_the_hold_waits_for_walkers_at_home_only() != 0) return 1;
    if (test_ai_the_hold_counts_walkers_coming_home() != 0) return 1;
    if (test_ai_a_ship_on_other_water_is_no_boat() != 0) return 1;
    if (test_ai_a_transport_stands_by_for_the_next_crossing() != 0) return 1;
    if (test_ai_the_pause_between_crossings_is_no_march() != 0) return 1;
    if (test_ai_a_walker_leaves_a_boat_it_cannot_reach() != 0) return 1;
    if (test_influence_calls_no_walker_over_the_water() != 0) return 1;
    if (test_ai_a_group_drops_a_target_it_cannot_reach() != 0) return 1;
    if (test_ai_a_builder_finds_a_shore_near_itself() != 0) return 1;
    if (test_ai_a_large_army_runs_more_than_one_ferry() != 0) return 1;
    if (test_ai_a_crossing_at_sea_is_covered() != 0) return 1;
    if (test_ai_a_flyer_lands_clear_of_the_arms_on_its_way() != 0) return 1;
    if (test_ai_a_builder_rides_to_a_pad_it_cannot_walk_to() != 0) return 1;
    if (test_plan_a_cut_off_seat_trains_the_warships_it_needs() != 0) return 1;
    if (test_htn_the_fleet_table() != 0) return 1;
    if (test_ai_warships_past_the_kept_holds_fight_at_sea() != 0) return 1;
    if (test_ai_a_hulk_holds_no_place_under_the_limit() != 0) return 1;
    if (test_ai_a_ship_on_other_water_holds_no_place_under_the_limit() != 0) return 1;
    if (test_ai_a_yard_goes_up_on_open_water() != 0) return 1;
    if (test_ai_buildings_keep_apart_by_the_grid() != 0) return 1;
    if (test_ai_a_small_island_still_builds() != 0) return 1;
    if (test_ai_units_at_home_do_not_pack_on_one_point() != 0) return 1;
    if (test_ai_a_seat_one_walker_class_walks_from_is_not_cut_off() != 0) return 1;
    if (test_ai_a_ferry_aims_by_a_walker_the_water_stops() != 0) return 1;
    if (test_plan_cut_off_builds_a_yard_then_a_transport() != 0) return 1;
    if (test_ai_wave_waits_out_a_garrison_it_can_see() != 0) return 1;
    if (test_ai_outmatched_members_come_home() != 0) return 1;
    if (test_ai_raids_a_soft_corner_while_it_gathers() != 0) return 1;
    if (test_ai_sends_its_fighters_out_offensive() != 0) return 1;
    if (test_ai_a_badly_hurt_member_leaves_the_march() != 0) return 1;
    if (test_ai_a_hurt_builder_makes_for_home() != 0) return 1;
    if (test_ai_a_kept_monarch_builds_on_its_own_ground() != 0) return 1;
    if (test_ai_a_kept_monarch_turns_for_home() != 0) return 1;
    if (test_ai_a_kept_monarch_under_fire_does_not_bounce() != 0) return 1;
    if (test_ai_a_hurt_kept_monarch_is_not_sent_out_again() != 0) return 1;
    if (test_ai_a_kept_monarch_builds_on_from_a_far_pad() != 0) return 1;
    if (test_ai_a_unit_takes_the_attack_that_serves() != 0) return 1;
    if (test_ai_a_tower_goes_up_towards_the_threat() != 0) return 1;
    if (test_ai_fighters_gather_into_numbered_groups() != 0) return 1;
    if (test_ai_a_straggler_leaves_its_group() != 0) return 1;
    if (test_ai_spares_reinforce_a_group_one_pass_in_ten() != 0) return 1;
    if (test_ai_a_member_ahead_of_its_group_waits() != 0) return 1;
    if (test_ai_ranged_members_go_straight_at_the_target() != 0) return 1;
    if (test_ai_does_not_expand_under_the_enemys_feet() != 0) return 1;
    if (test_plan_sweeps_the_rubble_it_is_stuck_at() != 0) return 1;
    if (test_htn_footing_steps_out_of_a_fire() != 0) return 1;
    if (test_ai_sweeps_the_rubble_a_unit_is_stuck_at() != 0) return 1;
    if (test_ai_steps_out_of_a_fire_that_hurts() != 0) return 1;
    if (test_ai_steps_out_toward_the_unit_it_attacks() != 0) return 1;
    if (test_ai_an_unnamed_fighter_weighs_as_its_peers() != 0) return 1;
    if (test_htn_group_holds_or_presses_on() != 0) return 1;
    if (test_ai_settles_the_far_pads_with_cover() != 0) return 1;
    if (test_ai_a_group_that_wins_holds_or_presses_on() != 0) return 1;
    if (test_ai_rebuilds_and_fights_back_after_losing_its_base() != 0) return 1;

    puts("test_ai: ok");
    return 0;
}
