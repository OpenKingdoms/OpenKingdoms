/*
 * The game state inside the save container: the battle that was set
 * up, the map it was played on, the world scalars, the generator and
 * the camera.
 *
 * This is the headless entry point. It writes and reads a save with no
 * platform and no window. SDL headers arrive through tak_world.h, but
 * no window is opened and no SDL subsystem is ever started.
 *
 * The simulation is file scope statics inside units.c and features.c,
 * so this test stands
 * in for them the way test_sim_hash does: it owns the world, the unit
 * array and both registries, and savegame.c reads them through the
 * same public accessors the engine uses.
 */

#include "test_framework.h"

#include "tak_battle_record.h"
#include "tak_battle_config.h"
#include "tak_cob_vm.h"
#include "tak_command_queue.h"
#include "tak_bytes.h"
#include "tak_features.h"
#include "tak_hpi.h"
#include "tak_map_fingerprint.h"
#include "tak_memory.h"
#include "tak_paths.h"
#include "tak_savefile.h"
#include "tak_rules.h"
#include "tak_savegame.h"
#include "tak_savelist.h"
#include "tak_sha256.h"
#include "tak_sim_hash.h"
#include "tak_sim_rand.h"
#include "tak_unit.h"
#include "tak_util.h"
#include "tak_world.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#  include <direct.h>
#else
#  include <sys/types.h>
#endif

#ifndef TAK_GAME_DIR
#define TAK_GAME_DIR "C:/GOG Games/Total Annihilation Kingdoms"
#endif
#ifndef TAK_DATA_DIR
#define TAK_DATA_DIR "data/extracted"
#endif

#define SCRATCH "test_savegame_scratch.oksave"

#define FIX_UNITS    5
#define FIX_DEFS     4
#define FIX_FEATDEFS 3
#define FIX_FEAT     2
#define FIX_PROJ     3
#define FIX_PIECES   4
#define FIX_STATICS  3

/* ── the state savegame.c reads ───────────────────────────────────── */

static GameWorld  *g_world;
static Unit       *g_units;
static int         g_unit_count;
static uint32_t    g_next_stable = 1;
static Projectile *g_projectiles;
static int         g_projectile_count;
static UnitDef     g_defs[FIX_DEFS];
static int         g_def_count;
static FeatureDef  g_featdefs[FIX_FEATDEFS];
static int         g_featdef_count;
static CobScript   g_script;
static uint32_t    g_script_code[8];
static char       *g_script_piece_names[FIX_PIECES];
static char       *g_script_names[1];
static uint32_t    g_script_offsets[1];
static uint32_t    g_ai_rng;            /* stands in for src/game/ai.c */
static int32_t     g_ai_words[16];

GameWorld *World_Get(void) { return g_world; }

const Unit *Units_GetActive(int *out_count) {
    if (out_count) *out_count = g_unit_count;
    return g_units;
}

const Projectile *Units_GetProjectiles(int *out_count) {
    if (out_count) *out_count = g_projectile_count;
    return g_projectiles;
}

const UnitDef *Units_GetDef(int idx) {
    if (idx < 0 || idx >= g_def_count) return NULL;
    return &g_defs[idx];
}

int Units_GetDefCount(void) { return g_def_count; }

int Units_FindDefByName(const char *unitname) {
    if (!unitname) return -1;
    for (int i = 0; i < g_def_count; i++) {
        if (tak_stricmp(g_defs[i].unitname, unitname) == 0) return i;
    }
    return -1;
}

const FeatureDef *Features_GetByIndex(int idx) {
    if (idx < 0 || idx >= g_featdef_count) return NULL;
    return &g_featdefs[idx];
}

int Features_GetCount(void) { return g_featdef_count; }
void Features_NoteListReplaced(void) {}
void Features_MarkChanged(struct GameWorld *world) { (void)world; }

int Features_FindByName(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < g_featdef_count; i++) {
        if (tak_stricmp(g_featdefs[i].name, name) == 0) return i;
    }
    return -1;
}

/* ── the unit array, as the loader sees it ────────────────────────── */

/* The real ones live in src/render/units.c over its file statics. Here
 * the same contract is kept over the fixture's own array, so the
 * serialiser is exercised end to end with no window and no game data.
 * The engine test in src/game/test_savestate.c drives the real ones. */

static void free_engine(CobEngine *e) {
    if (!e) return;
    tak_free(e->pieces);
    tak_free(e->static_vars);
    tak_free(e);
}

static CobEngine *make_engine(int seed) {
    CobEngine *e = (CobEngine *)tak_calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->script = &g_script;
    e->piece_count = FIX_PIECES;
    e->pieces = (CobPiece *)tak_calloc(FIX_PIECES, sizeof(CobPiece));
    e->static_vars = (int32_t *)tak_calloc(FIX_STATICS, sizeof(int32_t));
    if (!e->pieces || !e->static_vars) { free_engine(e); return NULL; }
    if (seed < 0) return e;   /* a blank engine, the way a load binds one */
    for (int i = 0; i < FIX_PIECES; i++) {
        e->pieces[i].rot[1] = 1024 * (seed + i);
        e->pieces[i].pos[0] = 16 * (seed + i);
        e->pieces[i].rot_target[1] = COB_ROT_SPINNING;
        e->pieces[i].hidden = (uint8_t)((i + seed) & 1);
    }
    for (int i = 0; i < FIX_STATICS; i++) e->static_vars[i] = seed * 10 + i;
    /* One live thread mid execution and one that has already returned.
     * The dead one still answers a weapon's aim query. */
    e->threads[0].alive = 1;
    e->threads[0].pc = (uint32_t)(40 + seed);
    e->threads[0].sp = 3;
    e->threads[0].stack[0] = seed;
    e->threads[0].stack[1] = seed + 1;
    e->threads[0].stack[2] = seed + 2;
    e->threads[0].stack[7] = 0x5eed;     /* above sp, never written */
    e->threads[0].wait_kind = COB_WAIT_TURN;
    e->threads[0].wait_piece = 1;
    e->threads[0].wait_child = -1;
    e->threads[0].signal_mask = 0x30u;
    e->threads[3].alive = 0;
    e->threads[3].has_return_value = 1;
    e->threads[3].return_value = 1;
    e->active_thread_count = 1;
    return e;
}

static void drop_units(void) {
    for (int i = 0; i < g_unit_count; i++) free_engine(g_units[i].cob);
    tak_free(g_units);
    g_units = NULL;
    g_unit_count = 0;
}

/* The engine tick, kept so a save's round trip can be checked. */
static uint32_t g_stub_sim_tick;
uint32_t Units_SimTick(void) { return g_stub_sim_tick; }
void Units_SetSimTick(uint32_t tick) { g_stub_sim_tick = tick; }

uint32_t Units_NextStableId(void) { return g_next_stable; }

int Units_LoadBegin(int slot_count, uint32_t next_stable_id) {
    if (slot_count < 0) return -1;
    drop_units();
    if (slot_count > 0) {
        g_units = (Unit *)tak_calloc((size_t)slot_count, sizeof(Unit));
        if (!g_units) return -1;
    }
    g_unit_count = slot_count;
    g_next_stable = next_stable_id ? next_stable_id : 1;
    return 0;
}

Unit *Units_LoadSlot(int i) {
    if (i < 0 || i >= g_unit_count) return NULL;
    return &g_units[i];
}

int Units_LoadAttachScript(int i) {
    if (i < 0 || i >= g_unit_count) return -1;
    free_engine(g_units[i].cob);
    g_units[i].cob = make_engine(-1);
    return g_units[i].cob ? g_units[i].cob->piece_count : -1;
}

void Units_LoadSyncThreadCount(int i) {
    if (i < 0 || i >= g_unit_count || !g_units[i].cob) return;
    int live = 0;
    for (int t = 0; t < COB_THREADS_PER_UNIT; t++) {
        if (g_units[i].cob->threads[t].alive) live++;
    }
    g_units[i].cob->active_thread_count = (uint16_t)live;
}

Projectile *Units_LoadProjectiles(int count) {
    if (count < 0) return NULL;
    tak_free(g_projectiles);
    g_projectiles = NULL;
    g_projectile_count = count;
    if (count == 0) return NULL;
    g_projectiles = (Projectile *)tak_calloc((size_t)count, sizeof(Projectile));
    return g_projectiles;
}

void Units_LoadFinish(void) { /* no occupancy layer in this fixture */ }

/* The sprite art a wandering shot names, as slots in first ask order. */
static char g_stub_art[8][40];
static int g_stub_art_count;
const char *Units_SpriteArtFile(int idx) {
    return idx >= 0 && idx < g_stub_art_count ? g_stub_art[idx] : NULL;
}
int Units_SpriteArtSlot(const char *file) {
    if (!file || !*file) return -1;
    for (int i = 0; i < g_stub_art_count; i++)
        if (strcmp(g_stub_art[i], file) == 0) return i;
    if (g_stub_art_count >= 8) return -1;
    snprintf(g_stub_art[g_stub_art_count], sizeof(g_stub_art[0]), "%s", file);
    return g_stub_art_count++;
}

/* ── the orders in hand, as the loader sees them ──────────────────
 *
 * The real ones live in src/net/command_queue.c. Here the fixture owns
 * a small queue so the round trip covers the orders a save catches
 * waiting for their tick. */

#define FIX_CMDQ 3
static TAK_GameCommand g_cmdq[FIX_CMDQ];
static uint32_t        g_cmdq_arrivals[FIX_CMDQ];
static int             g_cmdq_used[FIX_CMDQ];
static uint32_t        g_cmdq_tick, g_cmdq_delay, g_cmdq_arrival;

uint32_t TAK_CmdQueue_Tick(void)    { return g_cmdq_tick; }
uint32_t TAK_CmdQueue_Delay(void)   { return g_cmdq_delay; }
uint32_t TAK_CmdQueue_Arrival(void) { return g_cmdq_arrival; }

int TAK_CmdQueue_At(int index, TAK_GameCommand *out, uint32_t *arrival) {
    if (index < 0 || index >= FIX_CMDQ || !g_cmdq_used[index]) return 0;
    if (out) *out = g_cmdq[index];
    if (arrival) *arrival = g_cmdq_arrivals[index];
    return 1;
}

void TAK_CmdQueue_Restore(uint32_t tick, uint32_t delay, uint32_t arrival) {
    memset(g_cmdq, 0, sizeof(g_cmdq));
    memset(g_cmdq_used, 0, sizeof(g_cmdq_used));
    memset(g_cmdq_arrivals, 0, sizeof(g_cmdq_arrivals));
    g_cmdq_tick = tick;
    g_cmdq_delay = delay;
    g_cmdq_arrival = arrival;
}

int TAK_CmdQueue_Put(const TAK_GameCommand *cmd, uint32_t arrival) {
    for (int i = 0; i < FIX_CMDQ; i++) {
        if (g_cmdq_used[i]) continue;
        g_cmdq[i] = *cmd;
        g_cmdq_arrivals[i] = arrival;
        g_cmdq_used[i] = 1;
        return 0;
    }
    return -1;
}

/* ── the AI, as the loader sees it ────────────────────────────────── */

#define FIX_AI_BYTES (4u + sizeof(g_ai_words))

unsigned int TAK_AI_StateBytes(void) { return (unsigned int)FIX_AI_BYTES; }

void TAK_AI_SaveState(unsigned char *out) {
    tak_put_u32(out, g_ai_rng);
    for (size_t i = 0; i < sizeof(g_ai_words) / sizeof(g_ai_words[0]); i++) {
        tak_put_i32(out + 4 + i * 4, g_ai_words[i]);
    }
}

int TAK_AI_LoadState(const unsigned char *in, unsigned int len) {
    if (!in || len < FIX_AI_BYTES) return -1;
    g_ai_rng = tak_get_u32(in);
    for (size_t i = 0; i < sizeof(g_ai_words) / sizeof(g_ai_words[0]); i++) {
        g_ai_words[i] = tak_get_i32(in + 4 + i * 4);
    }
    return 0;
}

/* The real one folds in the AI's own statics. The fixture's stand-in
 * covers the same bytes, so the header's state hash is still a real
 * number over a real world. */
/* No mission runs here, so its section is never written or read. */
uint32_t TAK_SimHash_Mission(uint32_t h) { return h; }
uint32_t TAK_SimHash_Scenario(uint32_t h) { return h; }
unsigned MapScenario_SaveSize(void) { return 0; }
void MapScenario_SaveState(unsigned char *out) { (void)out; }
int MapScenario_LoadState(const unsigned char *in, unsigned len) {
    (void)in; (void)len;
    return -1;
}
int MapScenario_Active(void) { return 0; }
void MapScenario_End(void) {}
unsigned MissionScript_SaveSize(void) { return 0; }
void MissionScript_SaveState(unsigned char *out) { (void)out; }
int MissionScript_LoadState(const unsigned char *in, unsigned len) {
    (void)in; (void)len;
    return 0;
}
int MissionScript_Active(void) { return 0; }
void MissionScript_End(void) {}

uint32_t TAK_SimHash_AI(uint32_t h) {
    h = TAK_HashU32(h, g_ai_rng);
    for (size_t i = 0; i < sizeof(g_ai_words) / sizeof(g_ai_words[0]); i++) {
        h = TAK_HashI32(h, g_ai_words[i]);
    }
    return h;
}

/* ── fixture ──────────────────────────────────────────────────────── */

static void teardown(void) {
    drop_units();
    tak_free(g_projectiles);
    g_projectiles = NULL;
    g_projectile_count = 0;
    if (g_world) {
        tak_free(g_world->features);
        tak_free(g_world->fog_layers[1]);
        tak_free(g_world->fog_layers[2]);
        free(g_world);
        g_world = NULL;
    }
    g_next_stable = 1;
}

static void fill_defs(void) {
    static const char *const names[FIX_DEFS] = {
        "ARAKING", "ARABOWMAN", "ARAGUARD", "TARNECRO"
    };
    static const char *const fnames[FIX_FEATDEFS] = {
        "AraHenge01", "AraLodestone", "AraKingCorpse"
    };
    /* A script the definition check can be shown to cover. */
    static char piece0[] = "base";
    static char piece1[] = "torso";
    static char piece2[] = "head";
    static char piece3[] = "arm";
    static char create[] = "Create";
    g_script_piece_names[0] = piece0;
    g_script_piece_names[1] = piece1;
    g_script_piece_names[2] = piece2;
    g_script_piece_names[3] = piece3;
    g_script_names[0] = create;
    g_script_offsets[0] = 0;
    for (int i = 0; i < 8; i++) g_script_code[i] = 0x10000000u + (uint32_t)i;
    memset(&g_script, 0, sizeof(g_script));
    g_script.version = 6;
    g_script.num_static_vars = FIX_STATICS;
    g_script.code = g_script_code;
    g_script.num_code_words = 8;
    g_script.script_names = g_script_names;
    g_script.script_offsets = g_script_offsets;
    g_script.num_scripts = 1;
    g_script.num_pieces = FIX_PIECES;
    g_script.piece_names = g_script_piece_names;

    memset(g_defs, 0, sizeof(g_defs));
    for (int i = 0; i < FIX_DEFS; i++) {
        snprintf(g_defs[i].unitname, sizeof(g_defs[i].unitname), "%s", names[i]);
        g_defs[i].max_health = 400 + i * 10;
        g_defs[i].sight_distance = 320 + i;
        g_defs[i].build_cost = 100 + i;
        /* TARNECRO stands for a building: it never moves. */
        g_defs[i].max_velocity = (i == 3) ? 0.0f : 1.5f + (float)i;
        g_defs[i].footprint_x = 2 + i;
        g_defs[i].footprint_z = 2;
        g_defs[i].cap_flags = UNIT_CAP_MOVE | UNIT_CAP_ATTACK;
        g_defs[i].cob_script = &g_script;
        g_defs[i].num_weapons = (i == 1) ? 2 : 1;
        for (int w = 0; w < g_defs[i].num_weapons; w++) {
            snprintf(g_defs[i].weapons[w].name,
                     sizeof(g_defs[i].weapons[w].name), "weapon%d_%d", i, w);
            g_defs[i].weapons[w].range = 200 + w * 10;
            g_defs[i].weapons[w].damage = 40 + w;
            g_defs[i].weapons[w].reload_ticks = 60 + w;
        }
    }
    g_def_count = FIX_DEFS;

    memset(g_featdefs, 0, sizeof(g_featdefs));
    for (int i = 0; i < FIX_FEATDEFS; i++) {
        snprintf(g_featdefs[i].name, sizeof(g_featdefs[i].name), "%s", fnames[i]);
        g_featdefs[i].footprint_x = 1 + i;
        g_featdefs[i].footprint_z = 1;
        g_featdefs[i].blocking = 1;
        g_featdefs[i].reclaimable = (i != 2);
        g_featdefs[i].decompose_time = (i == 2) ? 1800 : 0;
    }
    g_featdef_count = FIX_FEATDEFS;
}

/* A battle with every option off its default, so a field the writer
 * drops cannot pass by matching a zero. */
static void fill_cfg(BattleConfig *cfg) {
    BattleConfig_SetDefaults(cfg);
    snprintf(cfg->map_name, sizeof(cfg->map_name), "%s", "two castles");
    cfg->units_per_side = 700;
    cfg->line_of_sight = 0;
    cfg->map_revealed = 1;
    cfg->monarch_expendable = 1;
    cfg->random_start_locations = 1;
    cfg->power_codes = 1;
    cfg->slow_game = 1;
    cfg->crusades_balance = 1;
    cfg->seed = 0xC0FFEEu;
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        cfg->players[i].kind = (i < 3) ? TAK_SLOT_AI : TAK_SLOT_CLOSED;
        cfg->players[i].side = i % TAK_SIDE_COUNT;
        cfg->players[i].team = 1 + (i % 4);
        cfg->players[i].color = i;
        cfg->players[i].ai_difficulty = i % 4;
        cfg->players[i].start_pos = (i < 3) ? 3 - i : 0;
        snprintf(cfg->players[i].name, sizeof(cfg->players[i].name),
                 "seat %d", i);
    }
    cfg->players[0].kind = TAK_SLOT_HUMAN;
}

static int setup(const char *map_name) {
    teardown();
    fill_defs();

    g_world = (GameWorld *)calloc(1, sizeof(GameWorld));
    if (!g_world) return -1;
    fill_cfg(&g_world->cfg);
    if (map_name) {
        snprintf(g_world->cfg.map_name, sizeof(g_world->cfg.map_name), "%s",
                 map_name);
    }
    snprintf(g_world->map_name, sizeof(g_world->map_name), "%s",
             g_world->cfg.map_name);
    snprintf(g_world->map_kingdom, sizeof(g_world->map_kingdom), "%s", "aramon");
    g_world->loaded = 1;
    g_world->water_height = 64;
    g_world->skirmish_elapsed_ticks = 4321;
    g_world->skirmish_game_over = 1;
    g_world->skirmish_winner_team = 2;
    g_world->skirmish_local_result = -1;
    snprintf(g_world->skirmish_end_reason, sizeof(g_world->skirmish_end_reason),
             "%s", "the monarch fell");
    g_world->skirmish_end_tick = 4300;
    g_world->skirmish_stats_open = 1;
    g_world->mission_elapsed_ticks = 17;
    g_world->mission_elapsed_seconds = 0;
    g_world->mission_objectives_satisfied = 1;
    g_world->mission_victory = 1;
    g_world->cam_x = 1536;
    g_world->cam_y = 992;
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) {
        g_world->stats[p].units_built = p * 3 + 1;
        g_world->stats[p].kills = p * 2;
        g_world->stats[p].losses = p;
        g_world->stats[p].score = p * 100;
        g_world->stats[p].eliminated = (p == 3) ? 1 : 0;
        g_world->stats[p].last_alive_tick = 4000 + p;
    }

    g_world->feature_count = FIX_FEAT;
    g_world->feature_cap = FIX_FEAT;
    g_world->features = (struct MapFeature *)tak_calloc(
        FIX_FEAT, sizeof(*g_world->features));
    if (!g_world->features) return -1;
    for (int i = 0; i < FIX_FEAT; i++) {
        g_world->features[i].feat_id = (uint16_t)(10 + i);
        g_world->features[i].tile_x = (uint16_t)(4 + i);
        g_world->features[i].tile_z = (uint16_t)(5 + i);
        /* The first is authored scenery, the last a corpse. */
        g_world->features[i].global_idx = (i == 0) ? 0 : 2;
        g_world->features[i].decompose_ticks = (i == 0) ? -1 : 900;
        g_world->features[i].world_x = 640 + i * 32;
        g_world->features[i].world_y = 704 + i * 32;
        g_world->features[i].heading = (uint16_t)(i * 4096);
        g_world->features[i].pitch = (uint16_t)(i * 311);
        g_world->features[i].roll = (uint16_t)(65536 - i * 517);
        g_world->features[i].color_idx = (int16_t)(i == 0 ? -1 : 3);
        g_world->features[i].sink_ticks = (int16_t)(i * 7);
        g_world->features[i].facing = (uint8_t)(i & 3);  /* a turned wreck */
    }
    /* The last went down in the sea and is part way to the ground. */
    g_world->features[FIX_FEAT - 1].sea = 1;
    g_world->features[FIX_FEAT - 1].sea_lift = 123456;
    g_world->features[FIX_FEAT - 1].sea_fade = 234567;

    /* Fog is history: two seats, each with its own explored ground. */
    g_world->fog_cell_px = 32;
    g_world->fog_w = 12;
    g_world->fog_h = 9;
    size_t fog_cells = (size_t)g_world->fog_w * (size_t)g_world->fog_h;
    for (int p = 1; p <= 2; p++) {
        g_world->fog_layers[p] = (uint8_t *)tak_malloc(fog_cells);
        if (!g_world->fog_layers[p]) return -1;
        for (size_t c = 0; c < fog_cells; c++) {
            g_world->fog_layers[p][c] = (uint8_t)((c + (size_t)p) % 3u);
        }
    }
    g_world->fog_state = g_world->fog_layers[1];

    /* Every seat off its default, so a dropped field cannot pass by
     * matching a zero. */
    g_world->economy.active_count = 3;
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        PlayerEconomy *e = &g_world->economy.players[i];
        e->mana = 120.5f + (float)i;
        e->max_mana = 1000 + i;
        e->regen_per_sec = 3.25f + (float)i;
        e->spent_last_sec = i * 2;
        e->earned_last_sec = i * 3;
        e->earned_accum = 0.5f * (float)i;
        e->spent_accum = 0.25f * (float)i;
        e->ticks_since_window_reset = 17 + i;
    }

    /* A battle where two seats have made peace and a third gave up. */
    g_world->allied[1][2] = 1;
    g_world->allied[2][1] = 1;
    g_world->share_vision[1][2] = 1;
    g_world->share_units[2][1] = 1;
    g_world->share_mana[1][2] = 1;
    g_world->resigned[3] = 1;
    /* And some power codes and sharing settings typed at the console. */
    g_world->console.double_shot = 1;
    g_world->console.radar[2] = 1;
    g_world->console.view[1] = 3;
    g_world->console.share_limit[2] = 0.25f;
    g_world->console.share_pct[4] = 0.75f;
    g_world->console.called[3] = -1;

    /* Two orders still waiting for their tick, which is the state a
     * save is normally taken in: the queue runs at the top of a tick
     * and the next orders are submitted at the bottom. */
    TAK_CmdQueue_Restore(4321u, 0u, 77u);
    TAK_GameCommand cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.seat = 1;
    cmd.tick = 4322u;
    cmd.type = 3;
    cmd.target_x = 1536;
    cmd.target_y = 992;
    cmd.target_unit_id = 101;
    cmd.build_type_id = 7;
    cmd.arg = 2;
    cmd.unit_count = 2;
    cmd.unit_ids[0] = 100;
    cmd.unit_ids[1] = 103;
    TAK_CmdQueue_Put(&cmd, 75u);
    memset(&cmd, 0, sizeof(cmd));
    cmd.seat = 2;
    cmd.tick = 4322u;
    cmd.type = 5;
    cmd.unit_count = 0;
    TAK_CmdQueue_Put(&cmd, 76u);
    /* A formation, whose points ride with its ids. */
    memset(&cmd, 0, sizeof(cmd));
    cmd.seat = 3;
    cmd.tick = 4323u;
    cmd.type = TAK_CMD_MOVE_FORMATION;
    cmd.target_x = 1200;
    cmd.target_y = 1300;
    cmd.build_type_id = 49152;
    cmd.arg = TAK_FORMATION_FACE | TAK_FORMATION_QUEUE;
    cmd.unit_count = 2;
    cmd.unit_ids[0] = 101;
    cmd.unit_ids[1] = 104;
    cmd.unit_dx[1] = -48;
    cmd.unit_dy[1] = 32;
    TAK_CmdQueue_Put(&cmd, 77u);

    g_ai_rng = 0xfeedu;
    for (size_t i = 0; i < sizeof(g_ai_words) / sizeof(g_ai_words[0]); i++) {
        g_ai_words[i] = (int32_t)(100 + i * 7);
    }

    g_units = (Unit *)tak_calloc(FIX_UNITS, sizeof(Unit));
    if (!g_units) return -1;
    g_unit_count = FIX_UNITS;
    g_next_stable = 100 + FIX_UNITS;
    for (int i = 0; i < FIX_UNITS; i++) {
        Unit *u = &g_units[i];
        u->stable_id = (uint32_t)(100 + i);
        u->alive = UNIT_ALIVE_ACTIVE;
        /* As a spawn leaves them, and one pair off it for the record. */
        u->attack_pct = (uint16_t)(i == 3 ? 200 : 100);
        u->armor_pct = (uint16_t)(i == 3 ? 300 : 100);
        /* One unit passing a target over, from where both stood. */
        u->blocked_shots = (uint8_t)(i == 1 ? 2 : 0);
        u->blocked_id = (uint32_t)(i == 1 ? 103 : 0);
        u->skip_id = (uint32_t)(i == 1 ? 104 : 0);
        u->skip_until = (uint32_t)(i == 1 ? 4900 : 0);
        u->skip_x = i == 1 ? 1111 : 0;
        u->skip_y = i == 1 ? 2222 : 0;
        u->skip_tx = i == 1 ? 3333 : 0;
        u->skip_ty = i == 1 ? 4444 : 0;
        u->build_gx = i == 1 ? 5555 : 0;
        u->build_gy = i == 1 ? 6666 : 0;
        u->research_wait = (uint8_t)(i == 1 ? 17 : 0);
        /* One unit on a move order whose weapon took a target. */
        u->pass_id = (uint32_t)(i == 1 ? 102 : 0);
        /* Its third weapon took a target of its own. */
        u->slot_id[2] = (uint32_t)(i == 1 ? 103 : 0);
        /* One unit still owes its death blast. */
        u->death_blast = (uint8_t)(i == 4 ? 1 : 0);
        /* ARAGUARD appears on the dead slot only, so the definition
         * test can prove a tombstone's stale index is not followed. */
        /* The frame in slot 4 is a building, which can stand turned. */
        static const uint16_t slot_def[FIX_UNITS] = { 0, 1, 2, 0, 3 };
        u->def_idx = slot_def[i];
        u->player_id = (uint8_t)(1 + (i % 2));
        u->team_color_idx = (uint8_t)(i % 12);
        u->world_x = 1000 + i * 37;
        u->world_y = 2000 + i * 11;
        u->heading = 0.5f * (float)i;
        u->pitch = 0.01f * (float)i;
        u->roll = -0.02f * (float)i;
        u->velocity = 3 + i;
        u->health = 400 - i;
        u->max_health = 400;
        u->cmd_kind = 1;
        u->cmd_x = 1500 + i;
        u->cmd_y = 2500 + i;
        u->patrol_x = 900 + i;
        u->patrol_y = 950 + i;
        u->target = (int16_t)((i + 1) % FIX_UNITS);
        u->attack_cooldown = (int16_t)(10 + i);
        u->aggro_mode = UNIT_AGGRO_DEFENSIVE;
        u->weapon_slot = (uint8_t)(i % 3);
        u->experience_pts = 40 * i;
        u->kills = (uint16_t)i;
        u->build_target = -1;
        u->reclaim_tile_x = -1;
        u->reclaim_tile_y = -1;
        u->reclaim_accum = 0.125f * (float)i;
        u->carried_by = -1;
        u->xfer_cargo = -1;
        u->mana = 25.0f + (float)i;
        u->mana_max = 100.0f;
        u->subpixel_x = 0.25f;
        u->subpixel_y = 0.75f;
        u->cur_speed_ppt = 1.5f;
        u->flight_alt = 12.5f * (float)i;
        u->occ_on = 1;
        u->occ_tx = (int16_t)(60 + i);
        u->occ_ty = (int16_t)(70 + i);
        u->occ_fx = 2;
        u->occ_fz = 2;
        u->still_ticks = (uint16_t)(5 * i);
        u->path_len = 3;
        u->path_index = 1;
        u->path_goal_x = 1600 + i;
        u->path_goal_y = 2600 + i;
        for (int k = 0; k < UNIT_PATH_MAX_WAYPOINTS; k++) {
            /* The tail is deliberately non zero: no save writes it. */
            u->path_x[k] = 7000 + k + i;
            u->path_y[k] = 8000 + k + i;
        }
        /* The stall ladder mid climb, rungs already taken included. */
        u->route_serial = (uint16_t)(3 + i);
        u->stall_px = 640 + i;
        u->stall_py = 660 + i;
        u->stall_route_left = 900 - i;
        u->stall_route_best = 880 - i;
        u->stall_route_mark = 890 - i;
        u->stall_line_best = 700 - i;
        u->stall_line_mark = 710 - i;
        u->stall_tail = 512 + i;
        u->stall_tail_serial = (uint16_t)(3 + i);
        u->stall_tail_index = (uint8_t)(1 + i);
        u->stall_order_x = 1200 + i;
        u->stall_order_y = 1300 + i;
        u->stall_ticks = (int16_t)(180 + i);
        u->stall_esc = (uint8_t)(i % 4);
        u->hull_pin = (uint16_t)(i * 37);
        u->hull_pin_x = 100 + i;
        u->hull_pin_y = -7 - i;
        u->route_seg_x = 1100 + i;
        u->route_seg_y = 1150 + i;
        u->route_check_cd = (int16_t)(4 + i);
        u->route_flags = UNIT_ROUTE_BLOCKED;
        u->fog_x = 1000 + i * 37 - 9;
        u->fog_y = 2000 + i * 11 + 5;
        u->fog_sight = (int16_t)(320 + i);
        u->fog_lit = 1;
        u->anim_state = 2;
        u->walk_thread_slot = 0;
        u->killed_thread_slot = -1;
        u->build_thread_slot = -1;
        u->move_rate_tier = (int8_t)(i - 1);
        u->turn_dir_sign = -1;
        u->script_ev[UNIT_SCRIPT_EV_ACTIVATE] = (uint16_t)(1 + i);
        u->cob_activation = 1;
        u->cob_yard_open = (uint8_t)(i & 1);
        for (int wi = 0; wi < 3; wi++) {
            u->weapon_state[wi].cooldown_ticks = 12 + i + wi;
            u->weapon_state[wi].burst_ticks = 3 * wi;
            u->weapon_state[wi].burst_remaining = (int16_t)wi;
            u->weapon_state[wi].burst_target = -1;
            u->weapon_state[wi].aim_thread_slot = (int8_t)(wi == 0 ? 3 : -1);
            u->weapon_state[wi].aim_ticks = (int16_t)(wi * 5);
            u->weapon_state[wi].aim_target = (int16_t)(wi == 0 ? i : -1);
            u->weapon_state[wi].aim_ready = (uint8_t)(wi == 0);
            u->weapon_state[wi].draw = (int8_t)(wi == 1 ? UNIT_DRAW_RELEASE : UNIT_DRAW_NONE);
            u->weapon_state[wi].draw_target = (int16_t)(wi == 1 ? i : -1);
        }
        u->cob = make_engine(i + 1);
        if (!u->cob) return -1;
    }
    /* A factory with something queued, so a definition reached only
     * through a production queue is still named in the file. */
    g_units[0].prod_queue_len = 1;
    g_units[0].prod_queue[0] = 3;
    g_units[0].prod_more[0] = UNIT_PROD_ENDLESS;
    g_units[0].prod_wait = 9;
    g_units[0].rally_set = 1;
    g_units[0].rally_x = 1888;
    g_units[0].rally_y = 1999;
    /* A transport with a passenger aboard and one still queued. */
    g_units[1].cargo_count = 1;
    g_units[1].cargo_size_used = 2;
    g_units[1].carry_next = 4;
    g_units[1].load_queue_len = 2;
    g_units[1].load_queue[0] = 3;
    g_units[1].load_queue[1] = 0;
    g_units[1].load_queue[5] = 77;       /* past the live length */
    g_units[1].xfer_ticks = 6;
    g_units[1].xfer_cargo = 3;
    g_units[1].unload_stage = 2;
    g_units[1].unload_gx = 1440;
    g_units[1].unload_gy = 1470;
    g_units[3].alive = UNIT_ALIVE_TRANSPORTED;
    g_units[3].carried_by = 1;
    g_units[3].carry_seq = 1;
    /* A builder part way through a nanoframe, and the frame itself. */
    g_units[0].cmd_kind = UNIT_CMD_BUILD;
    g_units[0].build_target = 4;
    g_units[4].under_construction = 1;
    g_units[4].health = 120;
    g_units[4].build_hp_accum = 0.75f;
    g_units[4].nano_idle_ticks = 44;
    g_units[4].facing = 3;          /* the frame stands turned */
    g_units[4].build_roll = -3000;  /* and rolled on top */
    g_units[0].build_near_best = 176;
    /* It summons TARNECRO without end, part way through its looks. */
    g_units[0].build_endless = 1;
    g_units[0].build_def = 3;
    g_units[0].build_tries = 7;
    g_units[0].build_wait = 11;
    /* Unit 1 steps out of a crowd in the air, circling once already. */
    g_units[1].air_crowd = 6;
    g_units[1].air_mode = UNIT_AIR_STEP;
    g_units[1].air_reach = 96;
    g_units[1].air_circles = 2;
    g_units[1].air_bearing = 0x5432;
    g_units[1].air_x = 1777;
    g_units[1].air_y = 1888;
    g_units[1].air_ox = 1999;
    g_units[1].air_oy = 2111;
    g_units[1].air_band = 7;
    g_units[1].air_hold = 9;
    g_units[1].air_floor = 33;
    g_units[1].course = 0x4321;
    /* And wanders, its next call 45 ticks off. */
    g_units[1].wander.anchor_x = 2048;
    g_units[1].wander.anchor_y = 1600;
    g_units[1].wander.point_x = 1234;
    g_units[1].wander.point_y = -56;
    g_units[1].wander.next = 45;
    g_units[1].wander.phase = WANDER_WAKE;
    g_units[1].wander.out = 1;
    g_units[1].wander.wait = 17;
    g_units[1].wander.walking = 1;
    /* And holds a hover attack's point off its target. */
    g_units[1].hover_state = UNIT_HOVER_WAIT;
    g_units[1].hover_wait = 21;
    g_units[1].hover_steps = 2;
    g_units[1].hover_events = UNIT_HOVER_ARMED | UNIT_HOVER_GOING;
    g_units[1].hover_x = -141;
    g_units[1].hover_y = 2222;
    /* And walks back to the post of a fight it took on. */
    g_units[1].post_set = UNIT_POST_FIGHT;
    g_units[1].post_leash = 500;
    g_units[1].post_x = 1234;
    g_units[1].post_y = -77;
    /* And counts down to its self destruct. */
    g_units[1].selfd_ticks = 131;
    /* And remembers what hit it last. */
    g_units[1].hit_by = 4242;
    g_units[1].hit_tick = 9876;
    /* And hides under its cloak, with a wait still to run. */
    g_units[1].cloak_want = 1;
    g_units[1].cloaked = 1;
    g_units[1].cloak_wait = 77;
    /* And stands held by a paralyzer. */
    g_units[1].paralyzed_ticks = 345;
    /* The bowman holds a summons of TARNECRO for a unit on its spot. */
    g_units[1].build_held = 1;
    g_units[1].build_def = 3;
    g_units[1].build_tries = 5;
    g_units[1].build_wait = 13;
    /* A dead slot keeps a stale definition index nothing may follow. */
    g_units[2].alive = UNIT_ALIVE_DEAD;
    /* A caster part way through raising a corpse. */
    g_units[1].raise_mode = 1;
    g_units[1].raise_left = 32768;
    g_units[1].cmd_kind = UNIT_CMD_RESURRECT;
    /* The bowman holds a formation's heading and pace with two legs
     * queued behind its order. */
    g_units[1].move_group = (2u << 24) | 7u;
    g_units[1].move_paced = 1;
    g_units[1].face_heading = 49152;
    g_units[1].face_mode = UNIT_FACE_ARRIVE;
    g_units[1].leg_count = 3;
    g_units[1].legs[0] = (UnitMoveLeg){ 1200, 1300, (2u << 24) | 8u, 16384, 1, 1 };
    g_units[1].legs[1] = (UnitMoveLeg){ 1400, 1500, (2u << 24) | 9u, 0, 0, 0 };
    /* A building queued with Shift names its def like the queue does. */
    g_units[1].legs[2] = (UnitMoveLeg){ 1600, 1700, 0, 0, 0, 0,
                                        UNIT_LEG_BUILD, 1, 3, 0, 1 };
    g_units[1].legs[5].x = 77;          /* past the live count */
    /* The king's route runs past sixteen legs, a summons among them. */
    g_units[0].leg_count = 20;
    for (int i = 0; i < 20; i++)
        g_units[0].legs[i] = (UnitMoveLeg){ 3000 + i * 16, 3100 + i, 0, 0, 0, 0,
                                            UNIT_LEG_PATROL, 0, 0, 0, 0 };
    g_units[0].legs[18] = (UnitMoveLeg){ 3400, 3500, 0, 0, 0, 0,
                                         UNIT_LEG_BUILD, 2, 3, 0, 1 };

    g_projectiles = (Projectile *)tak_calloc(FIX_PROJ, sizeof(Projectile));
    if (!g_projectiles) return -1;
    g_projectile_count = FIX_PROJ;
    for (int i = 0; i < FIX_PROJ; i++) {
        Projectile *p = &g_projectiles[i];
        /* The middle slot is a dead one the pool will reuse. */
        if (i == 1) { p->alive = 0; continue; }
        p->alive = 1;
        p->world_x = 3000 + i * 13;
        p->world_y = 3100 + i * 17;
        p->sub_x = 0.5f;
        p->sub_y = 0.125f;
        p->dir_x = 0.6f;
        p->dir_y = -0.8f;
        p->speed_ppt = 4.5f;
        p->damage = 55 + i;
        p->area_of_effect = 32;
        p->edge_effectiveness = 0.4f;
        p->target = (int16_t)i;
        p->shooter = (int16_t)((i + 2) % FIX_UNITS);
        p->ttl_ticks = (int16_t)(120 - i);
        p->player_id = (uint8_t)(1 + (i % 2));
        p->visual_kind = UNIT_PROJECTILE_VIS_ARROW;
        p->friendly_fire = (uint8_t)(i & 1);
        p->mind_control = (uint8_t)((i + 1) & 1);
        p->death_cause = (uint8_t)(i == 0 ? UNIT_DEATH_CAUSE_EXPLOSION : UNIT_DEATH_CAUSE_FIRE);
        p->path_flags = (uint8_t)(UNIT_PROJ_PATH_TESTED | (i & 7));
        p->dest_x = 3400;
        p->dest_y = 3500;
        p->is_beam = 0;
        p->src_x = 2900;
        p->src_y = 3000;
        p->height = 40.0f;
        p->vel_up_ppt = 1.75f;
        p->gravity_ppt2 = -0.05f;
        p->heading = 1.1f;
        p->pitch = 0.2f;
        p->roll = -0.3f;
        p->spin_pitch = 0.01f;
        p->spin_heading = 0.02f;
        p->spin_roll = 0.03f;
        p->src_height = 64;
        p->age_ticks = (uint16_t)(9 + i);
        p->color_idx = (uint8_t)(2 + i);
        snprintf(p->hit_sound_class, sizeof(p->hit_sound_class), "ARROWHIT");
        snprintf(p->hit_sound, sizeof(p->hit_sound), "thwack");
        snprintf(p->water_sound, sizeof(p->water_sound), "splash");
        p->damage_scale_count = 2;
        snprintf(p->damage_scales[0].category,
                 sizeof(p->damage_scales[0].category), "ARMOURED");
        p->damage_scales[0].scale = 0.5f;
        snprintf(p->damage_scales[1].category,
                 sizeof(p->damage_scales[1].category), "FLESH");
        p->damage_scales[1].scale = 1.75f;
        if (i == 2) {
            /* A Tornado part way through its run. */
            p->wander = UNIT_WANDER_LOOP;
            p->wander_steps = 1;
            p->wander_hold = 1;
            p->wander_pic = 7;
            p->wander_x_fp = (3026 << 16) | 0x8123;
            p->wander_y_fp = (3134 << 16) | 0x0456;
            p->wander_vx_fp = 98304;
            p->wander_vy_fp = -201327;
            p->wander_base_vx = 98304;
            p->wander_base_vy = 0;
            p->wander_amp_x = 0.0f;
            p->wander_amp_y = 5.0f;
            p->wander_seed = 0x2a0b1c3du;
            p->wander_left = 211;
            p->wander_turn = 13;
            p->wander_every = 60;
            p->wander_art[0] = (int16_t)Units_SpriteArtSlot("tornadostart");
            p->wander_art[1] = (int16_t)Units_SpriteArtSlot("tornadoloop");
            p->wander_art[2] = (int16_t)Units_SpriteArtSlot("tornadoend");
        }
    }

    World_SeedRand(0x4d2);
    return 0;
}

/* The world the way a load meets it: the map is up, so the feature
 * array and the fog layers exist at their map sizes, and everything
 * the battle put in them is gone. */
static void empty_the_battle(void) {
    drop_units();
    tak_free(g_projectiles);
    g_projectiles = NULL;
    g_projectile_count = 0;
    struct MapFeature *keep_features = g_world->features;
    int keep_cap = g_world->feature_cap;
    uint8_t *fog1 = g_world->fog_layers[1];
    uint8_t *fog2 = g_world->fog_layers[2];
    int fw = g_world->fog_w, fh = g_world->fog_h, fc = g_world->fog_cell_px;
    memset(g_world, 0, sizeof(*g_world));
    g_world->loaded = 1;
    g_world->features = keep_features;
    g_world->feature_cap = keep_cap;
    g_world->fog_layers[1] = fog1;
    g_world->fog_layers[2] = fog2;
    g_world->fog_state = fog1;
    g_world->fog_w = fw;
    g_world->fog_h = fh;
    g_world->fog_cell_px = fc;
    if (keep_features && keep_cap > 0) {
        memset(keep_features, 0, (size_t)keep_cap * sizeof(*keep_features));
    }
    size_t cells = (size_t)(fw > 0 ? fw : 0) * (size_t)(fh > 0 ? fh : 0);
    if (fog1 && cells) memset(fog1, 0, cells);
    if (fog2 && cells) memset(fog2, 0, cells);
    g_ai_rng = 0;
    memset(g_ai_words, 0, sizeof(g_ai_words));
}

static int write_scratch(char *err, size_t cap) {
    remove(SCRATCH);
    return Save_Write(SCRATCH, err, cap);
}

/* ── the sections ─────────────────────────────────────────────────── */

TEST(a_battle_with_no_world_is_refused) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    teardown();
    ASSERT_EQ_INT(-1, Save_Write(SCRATCH, err, sizeof(err)));
    ASSERT(err[0] != 0);
}

/* A world part way through the loading screen carries a map name and
 * little else. A save taken there would be a file nothing could load,
 * so it is refused while the player can still be told why. */
TEST(a_battle_that_is_still_loading_is_refused) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    g_world->loaded = 0;
    ASSERT_EQ_INT(-1, Save_Write(SCRATCH, err, sizeof(err)));
    ASSERT_NOT_NULL(strstr(err, "still loading"));
    g_world->loaded = 1;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
}

TEST(every_battle_config_field_survives) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    BattleConfig want = g_world->cfg;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    const TAK_SaveInfo *info = Save_Info(sg);
    ASSERT_NOT_NULL(info);
    const BattleConfig *got = &info->cfg;

    ASSERT_EQ_STR(want.map_name, got->map_name);
    ASSERT_EQ_INT(want.units_per_side, got->units_per_side);
    ASSERT_EQ_INT(want.line_of_sight, got->line_of_sight);
    ASSERT_EQ_INT(want.map_revealed, got->map_revealed);
    ASSERT_EQ_INT(want.monarch_expendable, got->monarch_expendable);
    ASSERT_EQ_INT(want.random_start_locations, got->random_start_locations);
    ASSERT_EQ_INT(want.power_codes, got->power_codes);
    ASSERT_EQ_INT(want.slow_game, got->slow_game);
    ASSERT_EQ_INT(want.crusades_balance, got->crusades_balance);
    ASSERT_EQ_INT((int)want.seed, (int)got->seed);
    for (int i = 0; i < TAK_MAX_PLAYERS; i++) {
        ASSERT_EQ_INT((int)want.players[i].kind, (int)got->players[i].kind);
        ASSERT_EQ_INT(want.players[i].side, got->players[i].side);
        ASSERT_EQ_INT(want.players[i].team, got->players[i].team);
        ASSERT_EQ_INT(want.players[i].color, got->players[i].color);
        ASSERT_EQ_INT(want.players[i].ai_difficulty,
                      got->players[i].ai_difficulty);
        ASSERT_EQ_STR(want.players[i].name, got->players[i].name);
        ASSERT_EQ_INT(want.players[i].start_pos, got->players[i].start_pos);
    }
    ASSERT_EQ_INT(3, got->players[0].start_pos);
    ASSERT_EQ_INT(0, got->numbered_starts);
    Save_ReadClose(sg);
}

/* A battle saved before seats could claim starts carries no claims, and
 * loads with every seat on the start it was dealt then. A battle loaded
 * that way and saved again stays that way. */
TEST(a_save_from_before_claims_keeps_its_numbered_starts) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    TAK_SaveReader *r = Save_OpenFile(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(r);
    size_t len = 0;
    const void *cfgb = Save_Section(r, TAK_SECT_CFGB, NULL, &len);
    ASSERT_NOT_NULL(cfgb);
    BattleConfig now, before;
    memset(&now, 0, sizeof now);
    memset(&before, 0, sizeof before);
    Save_DebugReadConfig(cfgb, len, &now);
    Save_DebugReadConfig(cfgb, TAK_CFGB_BYTES, &before);
    Save_Close(r);
    ASSERT_EQ_INT(0, now.numbered_starts);
    ASSERT_EQ_INT(3, now.players[0].start_pos);
    ASSERT_EQ_INT(1, before.numbered_starts);
    ASSERT_EQ_INT(0, before.players[0].start_pos);

    g_world->cfg.numbered_starts = 1;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(1, Save_Info(sg)->cfg.numbered_starts);
    Save_ReadClose(sg);
    g_world->cfg.numbered_starts = 0;
}

/* A battle on enhancements loads on them, as CFGB 2 so an older build
 * refuses it. One on the original's rules stays CFGB 1, and a section
 * from before enhancements reads as the original's rules. */
TEST(a_save_keeps_its_enhancements_and_an_older_one_plays_classic) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    uint32_t all = TAK_Rules_KnownMask();
    g_world->cfg.enhancements = all;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    TAK_SaveReader *r = Save_OpenFile(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(r);
    size_t len = 0;
    uint16_t version = 0;
    const void *cfgb = Save_Section(r, TAK_SECT_CFGB, &version, &len);
    ASSERT_NOT_NULL(cfgb);
    BattleConfig whole, older;
    memset(&whole, 0, sizeof whole);
    memset(&older, 0, sizeof older);
    Save_DebugReadConfig(cfgb, len, &whole);
    Save_DebugReadConfig(cfgb, TAK_CFGB_WRITE_BYTES - 4, &older);
    Save_Close(r);
    ASSERT_EQ_INT(2, version);
    ASSERT_EQ_INT((int)all, (int)whole.enhancements);
    /* Before the mask, the remastered rules were a flag, and still are. */
    ASSERT_EQ_INT((int)(1u << TAK_ENH_REMASTERED), (int)older.enhancements);
    ASSERT_EQ_INT(0, older.numbered_starts);

    empty_the_battle();
    g_world->cfg.enhancements = 0;
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT((int)all, (int)Save_Info(sg)->cfg.enhancements);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);
    ASSERT_EQ_INT(1, TAK_Rules_On(&g_world->cfg, TAK_ENH_TRUE_3D_SIGHT));

    /* One this build does not have is refused, saying so. */
    g_world->cfg.enhancements = 1u << (TAK_ENH_ID_LIMIT - 1);
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    g_world->cfg.enhancements = 0;
    err[0] = 0;
    sg = Save_Read(SCRATCH, err, sizeof(err));
    if (sg) Save_ReadClose(sg);
    ASSERT_NULL(sg);
    ASSERT_EQ_STR("This save plays an enhancement this build does not have.", err);

    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    r = Save_OpenFile(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(r);
    ASSERT_NOT_NULL(Save_Section(r, TAK_SECT_CFGB, &version, &len));
    Save_Close(r);
    ASSERT_EQ_INT(1, version);

    /* The remastered rules alone are what an older build knows, so CFGB 1
     * with its flag, and they load as the enhancement. */
    TAK_Rules_Set(&g_world->cfg, TAK_ENH_REMASTERED, 1);
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    g_world->cfg.enhancements = 0;
    r = Save_OpenFile(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(r);
    cfgb = Save_Section(r, TAK_SECT_CFGB, &version, &len);
    ASSERT_NOT_NULL(cfgb);
    memset(&older, 0, sizeof older);
    Save_DebugReadConfig(cfgb, TAK_CFGB_WRITE_BYTES - 4, &older);
    Save_Close(r);
    ASSERT_EQ_INT(1, version);
    ASSERT_EQ_INT(1, TAK_Rules_On(&older, TAK_ENH_REMASTERED));
}

TEST(every_world_scalar_survives) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    GameWorld want = *g_world;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    empty_the_battle();

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));

    ASSERT_EQ_STR(want.map_name, g_world->map_name);
    ASSERT_EQ_STR(want.map_kingdom, g_world->map_kingdom);
    ASSERT_EQ_INT(want.water_height, g_world->water_height);
    ASSERT_EQ_INT(want.skirmish_elapsed_ticks, g_world->skirmish_elapsed_ticks);
    ASSERT_EQ_INT(want.skirmish_game_over, g_world->skirmish_game_over);
    ASSERT_EQ_INT(want.skirmish_winner_team, g_world->skirmish_winner_team);
    ASSERT_EQ_INT(want.skirmish_local_result, g_world->skirmish_local_result);
    ASSERT_EQ_STR(want.skirmish_end_reason, g_world->skirmish_end_reason);
    ASSERT_EQ_INT(want.skirmish_end_tick, g_world->skirmish_end_tick);
    ASSERT_EQ_INT(want.skirmish_stats_open, g_world->skirmish_stats_open);
    ASSERT_EQ_INT(want.mission_elapsed_ticks, g_world->mission_elapsed_ticks);
    ASSERT_EQ_INT(want.mission_elapsed_seconds,
                  g_world->mission_elapsed_seconds);
    ASSERT_EQ_INT(want.mission_objectives_satisfied,
                  g_world->mission_objectives_satisfied);
    ASSERT_EQ_INT(want.mission_victory, g_world->mission_victory);
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) {
        ASSERT_EQ_INT(want.stats[p].units_built, g_world->stats[p].units_built);
        ASSERT_EQ_INT(want.stats[p].kills, g_world->stats[p].kills);
        ASSERT_EQ_INT(want.stats[p].losses, g_world->stats[p].losses);
        ASSERT_EQ_INT(want.stats[p].score, g_world->stats[p].score);
        ASSERT_EQ_INT(want.stats[p].eliminated, g_world->stats[p].eliminated);
        ASSERT_EQ_INT(want.stats[p].last_alive_tick,
                      g_world->stats[p].last_alive_tick);
        ASSERT_EQ_INT(want.resigned[p], g_world->resigned[p]);
        for (int q = 0; q <= TAK_MAX_PLAYERS; q++) {
            ASSERT_EQ_INT(want.allied[p][q], g_world->allied[p][q]);
            ASSERT_EQ_INT(want.share_vision[p][q], g_world->share_vision[p][q]);
            ASSERT_EQ_INT(want.share_units[p][q], g_world->share_units[p][q]);
            ASSERT_EQ_INT(want.share_mana[p][q], g_world->share_mana[p][q]);
        }
        ASSERT_EQ_INT(want.console.radar[p], g_world->console.radar[p]);
        ASSERT_EQ_INT(want.console.view[p], g_world->console.view[p]);
        ASSERT(want.console.share_limit[p] == g_world->console.share_limit[p]);
        ASSERT(want.console.share_pct[p] == g_world->console.share_pct[p]);
    }
    ASSERT_EQ_INT(want.console.double_shot, g_world->console.double_shot);
    ASSERT_EQ_INT(want.console.half_shot, g_world->console.half_shot);
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++)
        ASSERT_EQ_INT(want.console.called[p], g_world->console.called[p]);
    ASSERT_EQ_INT(-1, g_world->console.called[3]);
    ASSERT_EQ_INT(3, g_world->console.view[1]);
    Save_ReadClose(sg);
}

/* What an end screen reads rides in a section of its own: the counts,
 * the kinds and the units in the key moments by name, the samples and
 * the mana totals. */
TEST(the_battle_record_comes_back) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    BattleRecord *r = &g_world->record;
    r->every = 600;
    r->samples = 3;
    r->standing = 0x2u;
    PlayerBattleRecord *p = &r->players[2];
    p->units_trained = 7;
    p->buildings_raised = 3;
    p->damage_dealt = 12345;
    p->damage_taken = 678;
    p->spells_cast = 9;
    p->fell_tick = 4100;
    p->best_id = 42;
    p->best_def = 2;
    p->best_kills = 5;
    p->best_xp = 3330;
    p->kind_count = 2;
    p->kinds[0].def = 3;
    p->kinds[0].count = 4;
    p->kinds[1].def = 1;
    p->kinds[1].count = 2;
    r->event_count = 2;
    r->events[0].tick = 900;
    r->events[0].kind = BATTLE_EVENT_FIRST_BLOOD;
    r->events[0].player = 2;
    r->events[0].other = 1;
    r->events[0].def = 1;
    r->events[0].other_def = 0;
    r->events[1].tick = 4100;
    r->events[1].kind = BATTLE_EVENT_FELL;
    r->events[1].player = 2;
    r->events[1].other = 0;
    r->events[1].def = -1;
    r->events[1].other_def = -1;
    for (int k = 0; k < 3; k++) {
        BattleRecord_SeriesRow(2, BATTLE_SERIES_KILLS)[k] = k * 2 + 1;
        BattleRecord_SeriesRow(1, BATTLE_SERIES_GATHERED)[k] = 1000 * k;
    }
    g_world->economy.players[1].earned_total = 2500.25;
    g_world->economy.players[1].spent_total = 1800.5;
    BattleRecord want = *r;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    empty_the_battle();
    for (int k = 0; k < 3; k++) {
        BattleRecord_SeriesRow(2, BATTLE_SERIES_KILLS)[k] = -1;
        BattleRecord_SeriesRow(1, BATTLE_SERIES_GATHERED)[k] = -1;
    }
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    r = &g_world->record;
    ASSERT_EQ_INT(600, r->every);
    ASSERT_EQ_INT(3, r->samples);
    ASSERT_EQ_INT(0x2, (int)r->standing);
    for (int q = 0; q <= TAK_MAX_PLAYERS; q++) {
        const PlayerBattleRecord *a = &want.players[q], *b = &r->players[q];
        ASSERT_EQ_INT(a->units_trained, b->units_trained);
        ASSERT_EQ_INT(a->buildings_raised, b->buildings_raised);
        ASSERT_EQ_INT(a->damage_dealt, b->damage_dealt);
        ASSERT_EQ_INT(a->damage_taken, b->damage_taken);
        ASSERT_EQ_INT(a->spells_cast, b->spells_cast);
        ASSERT_EQ_INT(a->fell_tick, b->fell_tick);
        ASSERT_EQ_INT((int)a->best_id, (int)b->best_id);
        ASSERT_EQ_INT(a->best_kills, b->best_kills);
        ASSERT_EQ_INT(a->best_xp, b->best_xp);
        ASSERT_EQ_INT(a->kind_count, b->kind_count);
        if (a->best_id) ASSERT_EQ_INT(a->best_def, b->best_def);
        for (int k = 0; k < a->kind_count; k++) {
            ASSERT_EQ_INT(a->kinds[k].def, b->kinds[k].def);
            ASSERT_EQ_INT(a->kinds[k].count, b->kinds[k].count);
        }
    }
    ASSERT_EQ_INT(2, r->event_count);
    for (int e = 0; e < 2; e++) {
        ASSERT_EQ_INT(want.events[e].tick, r->events[e].tick);
        ASSERT_EQ_INT(want.events[e].kind, r->events[e].kind);
        ASSERT_EQ_INT(want.events[e].player, r->events[e].player);
        ASSERT_EQ_INT(want.events[e].other, r->events[e].other);
        ASSERT_EQ_INT(want.events[e].def, r->events[e].def);
        ASSERT_EQ_INT(want.events[e].other_def, r->events[e].other_def);
    }
    for (int k = 0; k < 3; k++) {
        ASSERT_EQ_INT(k * 2 + 1, BattleRecord_SeriesRow(2, BATTLE_SERIES_KILLS)[k]);
        ASSERT_EQ_INT(1000 * k, BattleRecord_SeriesRow(1, BATTLE_SERIES_GATHERED)[k]);
    }
    ASSERT(g_world->economy.players[1].earned_total == 2500.25);
    ASSERT(g_world->economy.players[1].spent_total == 1800.5);
    Save_ReadClose(sg);
}

/* The camera is local view state, so it is its own optional section
 * rather than part of the world the simulation hash covers. */
TEST(the_camera_comes_back_where_it_was) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    int32_t want_x = g_world->cam_x, want_y = g_world->cam_y;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    g_world->cam_x = 0;
    g_world->cam_y = 0;
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    const TAK_SaveInfo *info = Save_Info(sg);
    ASSERT_EQ_INT(1, info->has_camera);
    ASSERT_EQ_INT((int)want_x, (int)info->cam_x);
    ASSERT_EQ_INT((int)want_y, (int)info->cam_y);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    ASSERT_EQ_INT((int)want_x, (int)g_world->cam_x);
    ASSERT_EQ_INT((int)want_y, (int)g_world->cam_y);
    Save_ReadClose(sg);
}

/* The picture is the one section allowed to fail quietly. A world with
 * no overview image to draw from has nothing to put in it, and a
 * battle the player cannot write because a panel could not be painted
 * would be a far worse answer than a save with no picture. */
TEST(a_battle_with_no_picture_still_saves) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    int w = -1, h = -1;
    ASSERT_NULL(Save_Thumbnail(sg, &w, &h));
    ASSERT_EQ_INT(0, w);
    ASSERT_EQ_INT(0, h);
    Save_ReadClose(sg);
}

/* World_SeedRand cannot restore a live state: it xors and forces the
 * value odd, and a running generator is as often even. */
TEST(the_generator_comes_back_on_an_even_state) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    World_SetRandState(0x2444fc86u);          /* even on purpose */
    uint32_t want = World_RandState();
    ASSERT_EQ_INT(0, (int)(want & 1u));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    World_SeedRand(99);
    ASSERT(World_RandState() != want);
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    ASSERT(World_RandState() == want);
    Save_ReadClose(sg);

    /* And the next draw is the one the saved battle would have made. */
    uint32_t next = World_Rand(1000);
    World_SetRandState(want);
    ASSERT(World_Rand(1000) == next);
}

/* The engine tick paces self healing and runs on after a battle ends,
 * so it is its own number. A load that started it again from zero
 * healed on other ticks than the battle it restored. */
TEST(the_engine_tick_comes_back) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    g_world->skirmish_elapsed_ticks = 100;
    Units_SetSimTick(1237);
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    Units_SetSimTick(0);
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    ASSERT_EQ_INT(1237, (int)Units_SimTick());
    Save_ReadClose(sg);
}

/* The state hash the container records is taken over the live world
 * before the write, which is what the unit sections compare against
 * once they land. */
TEST(the_header_records_the_state_hash_and_the_tick) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    uint32_t want_hash = TAK_SimHash();
    ASSERT(want_hash != 0);
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    const TAK_SaveInfo *info = Save_Info(sg);
    ASSERT(info->sim_state_hash == want_hash);
    ASSERT_EQ_INT(4321, (int)info->sim_tick);
    ASSERT_EQ_INT((int)TAK_SAVE_SCHEMA_VERSION, (int)info->schema_version);
    ASSERT(info->engine_build[0] != 0);
    Save_ReadClose(sg);
}

/* Every definition the battle reaches is written by name, including
 * one reached only through a production queue and one reached only
 * through a placed feature. A dead slot's stale definition is not. */
TEST(every_definition_the_battle_uses_is_named) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    TAK_SaveReader *r = Save_OpenFile(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(r);
    uint32_t count = 0;
    uint16_t stored = 0;
    const uint8_t *recs = (const uint8_t *)Save_Records(r, TAK_SECT_DEFS, NULL,
                                                        &count, &stored);
    ASSERT_NOT_NULL(recs);
    ASSERT_EQ_INT((int)TAK_DEFS_RECORD_BYTES, (int)stored);

    size_t strt_len = 0;
    const void *strt = Save_Section(r, TAK_SECT_STRT, NULL, &strt_len);
    ASSERT_NOT_NULL(strt);
    TAK_StringTable *t = StringTable_Parse(strt, strt_len);
    ASSERT_NOT_NULL(t);

    int saw_king = 0, saw_bowman = 0, saw_guard = 0, saw_necro = 0;
    int saw_henge = 0, saw_corpse = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *p = recs + (size_t)i * stored;
        const char *name = StringTable_Get(t, (int)tak_get_u16(p));
        ASSERT_NOT_NULL(name);
        if (strcmp(name, "ARAKING") == 0) saw_king = 1;
        if (strcmp(name, "ARABOWMAN") == 0) saw_bowman = 1;
        if (strcmp(name, "ARAGUARD") == 0) saw_guard = 1;
        if (strcmp(name, "TARNECRO") == 0) saw_necro = 1;
        if (strcmp(name, "AraHenge01") == 0) saw_henge = 1;
        if (strcmp(name, "AraKingCorpse") == 0) saw_corpse = 1;
    }
    StringTable_Free(t);
    Save_Close(r);

    ASSERT_EQ_INT(1, saw_king);      /* the unit in slot 0            */
    ASSERT_EQ_INT(1, saw_bowman);    /* the unit in slot 1            */
    ASSERT_EQ_INT(1, saw_necro);     /* only in a build queue         */
    ASSERT_EQ_INT(1, saw_henge);     /* a placed feature              */
    ASSERT_EQ_INT(1, saw_corpse);    /* a corpse on the ground        */
    ASSERT_EQ_INT(0, saw_guard);     /* only a dead slot's stale def  */
}

TEST(a_definition_that_changed_is_refused_by_name) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    /* The data set moved under the save. */
    g_defs[1].weapons[0].damage += 1;

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    err[0] = 0;
    ASSERT_EQ_INT(-1, Save_Apply(sg, err, sizeof(err)));
    ASSERT_NOT_NULL(strstr(err, "ARABOWMAN"));
    Save_ReadClose(sg);
}

TEST(a_definition_that_vanished_is_refused_by_name) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    snprintf(g_defs[0].unitname, sizeof(g_defs[0].unitname), "%s", "ARAOTHER");

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    err[0] = 0;
    ASSERT_EQ_INT(-1, Save_Apply(sg, err, sizeof(err)));
    ASSERT_NOT_NULL(strstr(err, "ARAKING"));
    Save_ReadClose(sg);
}

/* A feature definition is checked the same way a unit is, because a
 * corpse that rots on a different schedule changes the battle. */
TEST(a_feature_definition_that_changed_is_refused_by_name) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    g_featdefs[2].decompose_time += 60;

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    err[0] = 0;
    ASSERT_EQ_INT(-1, Save_Apply(sg, err, sizeof(err)));
    ASSERT_NOT_NULL(strstr(err, "AraKingCorpse"));
    Save_ReadClose(sg);
}

/* A save carries every script thread's program counter, which is a
 * word index into the definition's script. A changed script moves what
 * that index points at, so the definition check has to refuse it. */
TEST(a_definition_whose_script_changed_is_refused_by_name) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    /* One instruction moved under the save. */
    g_script_code[2] += 1;

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    err[0] = 0;
    ASSERT_EQ_INT(-1, Save_Apply(sg, err, sizeof(err)));
    ASSERT_NOT_NULL(strstr(err, "ARAKING"));
    Save_ReadClose(sg);
    g_script_code[2] -= 1;
}

/* Art is not simulation. Re-skinning a unit must not refuse a save. */
TEST(a_definition_whose_art_changed_still_loads) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    snprintf(g_defs[0].objectname, sizeof(g_defs[0].objectname), "%s", "OTHER");
    snprintf(g_defs[0].display_name, sizeof(g_defs[0].display_name), "%s",
             "A New Name");

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);
}

/* The proof that matters here: every field the simulation hash covers
 * goes into the file and comes back out of it. The engine level proof,
 * that a loaded battle then runs tick for tick with the one that was
 * saved, is src/game/test_savestate.c. */
TEST(the_whole_battle_survives_the_round_trip) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    uint32_t want = TAK_SimHash();
    ASSERT(want != 0);
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    /* The battle is torn down and the world comes back empty, the way
     * a load meets it: no units, no shots, no fog, no economy. */
    empty_the_battle();
    World_SeedRand(99);
    ASSERT(TAK_SimHash() != want);

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);

    ASSERT(TAK_SimHash() == want);
    /* And the ids stay unique after the load rather than restarting. */
    ASSERT_EQ_INT(100 + FIX_UNITS, (int)Units_NextStableId());
}

/* A unit part way through a magic death, its script having said so on
 * its ports, is still that far through it after a load. The hash reads
 * all three, so a snapshot that lost them would part at once. */
TEST(a_magic_death_survives_a_save) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    g_units[1].magic_death = 1;
    g_units[1].death_finished = 1;
    g_units[1].magic_death_fade = 9;
    uint32_t want = TAK_SimHash();
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    empty_the_battle();
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);
    ASSERT_EQ_INT(1, g_units[1].magic_death);
    ASSERT_EQ_INT(1, g_units[1].death_finished);
    ASSERT_EQ_INT(9, g_units[1].magic_death_fade);
    ASSERT(TAK_SimHash() == want);
}

/* A file can say anything: a walking unit that the file says stands
 * turned or rolled loads straight, and the building beside it keeps both. */
TEST(a_walking_unit_never_loads_turned) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    g_units[1].facing = 2;          /* the bowman walks */
    g_units[1].build_roll = 500;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    empty_the_battle();
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);
    ASSERT_EQ_INT(0, g_units[1].facing);
    ASSERT_EQ_INT(0, (int)g_units[1].build_roll);
    ASSERT_EQ_INT(3, g_units[4].facing);
    ASSERT_EQ_INT(-3000, (int)g_units[4].build_roll);
}

/* A save is normally taken with orders still waiting for their tick,
 * because the queue runs at the top of a tick and the next orders are
 * submitted at the bottom. Dropping them would quietly cancel every
 * order in flight. */
TEST(the_orders_still_waiting_come_back) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    empty_the_battle();
    TAK_CmdQueue_Restore(0u, 0u, 0u);

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);

    ASSERT_EQ_INT(4321, (int)TAK_CmdQueue_Tick());
    ASSERT_EQ_INT(77, (int)TAK_CmdQueue_Arrival());
    TAK_GameCommand got;
    uint32_t arrival = 0;
    int seen_move = 0, seen_bare = 0, seen_formation = 0;
    for (int i = 0; i < FIX_CMDQ; i++) {
        if (!TAK_CmdQueue_At(i, &got, &arrival)) continue;
        if (got.seat == 1) {
            seen_move = 1;
            ASSERT_EQ_INT(75, (int)arrival);
            ASSERT_EQ_INT(4322, (int)got.tick);
            ASSERT_EQ_INT(3, (int)got.type);
            ASSERT_EQ_INT(1536, got.target_x);
            ASSERT_EQ_INT(992, got.target_y);
            ASSERT_EQ_INT(101, (int)got.target_unit_id);
            ASSERT_EQ_INT(7, (int)got.build_type_id);
            ASSERT_EQ_INT(2, (int)got.arg);
            ASSERT_EQ_INT(2, (int)got.unit_count);
            ASSERT_EQ_INT(100, (int)got.unit_ids[0]);
            ASSERT_EQ_INT(103, (int)got.unit_ids[1]);
        } else if (got.seat == 2) {
            seen_bare = 1;
            ASSERT_EQ_INT(76, (int)arrival);
            ASSERT_EQ_INT(0, (int)got.unit_count);
        } else if (got.seat == 3) {
            seen_formation = 1;
            ASSERT_EQ_INT(TAK_CMD_MOVE_FORMATION, (int)got.type);
            ASSERT_EQ_INT(49152, (int)got.build_type_id);
            ASSERT_EQ_INT(2, (int)got.unit_count);
            ASSERT_EQ_INT(104, (int)got.unit_ids[1]);
            ASSERT_EQ_INT(0, got.unit_dx[0]);
            ASSERT_EQ_INT(-48, got.unit_dx[1]);
            ASSERT_EQ_INT(32, got.unit_dy[1]);
        }
    }
    ASSERT_EQ_INT(1, seen_move);
    ASSERT_EQ_INT(1, seen_bare);
    ASSERT_EQ_INT(1, seen_formation);
}

/* Handles are array indices. Slot i goes back in slot i, tombstones
 * included, which is what keeps every reference pointing at the same
 * thing it did before the write. */
TEST(handles_still_point_at_the_same_units) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    empty_the_battle();

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);

    ASSERT_EQ_INT(FIX_UNITS, g_unit_count);
    /* The dead slot is still a slot, still holds its identity, and
     * still says where it fell: that spot is where a shot still
     * chasing it is sent when the slot is reused. */
    ASSERT_EQ_INT(UNIT_ALIVE_DEAD, g_units[2].alive);
    ASSERT_EQ_INT(102, (int)g_units[2].stable_id);
    ASSERT_EQ_INT(1000 + 2 * 37, g_units[2].world_x);
    ASSERT_EQ_INT(2000 + 2 * 11, g_units[2].world_y);
    /* The builder still holds the frame it was feeding. */
    ASSERT_EQ_INT(4, g_units[0].build_target);
    ASSERT_EQ_INT(1, g_units[4].under_construction);
    ASSERT_EQ_INT(3, g_units[4].facing);
    ASSERT_EQ_INT(-3000, (int)g_units[4].build_roll);
    /* The transport and its passenger still agree about each other. */
    ASSERT_EQ_INT(1, g_units[3].carried_by);
    ASSERT_EQ_INT(UNIT_ALIVE_TRANSPORTED, g_units[3].alive);
    ASSERT_EQ_INT(1, g_units[1].cargo_count);
    ASSERT_EQ_INT(2, (int)g_units[1].load_queue_len);
    ASSERT_EQ_INT(3, g_units[1].load_queue[0]);
    ASSERT_EQ_INT(3, g_units[1].xfer_cargo);
    /* The raise is still part way through. */
    ASSERT_EQ_INT(1, (int)g_units[1].raise_mode);
    ASSERT_EQ_INT(32768, g_units[1].raise_left);
    /* The shot still credits the unit that fired it. */
    ASSERT_EQ_INT(3, g_projectile_count);
    ASSERT_EQ_INT(1, (int)g_projectiles[0].alive);
    ASSERT_EQ_INT(0, (int)g_projectiles[1].alive);
    ASSERT_EQ_INT(2, g_projectiles[0].shooter);
    ASSERT_EQ_STR("ARMOURED", g_projectiles[0].damage_scales[0].category);
    /* And whether a kill by it leaves a body. */
    ASSERT_EQ_INT(UNIT_DEATH_CAUSE_EXPLOSION, (int)g_projectiles[0].death_cause);
    ASSERT_EQ_INT(UNIT_DEATH_CAUSE_FIRE, (int)g_projectiles[2].death_cause);
}

/* A wandering shot comes back part way through its run, its art by
 * name, since the art slots are numbered in first use order. */
TEST(a_wandering_shot_survives_a_save) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    uint32_t before = TAK_SimHash();
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    empty_the_battle();
    g_stub_art_count = 0;
    ASSERT_EQ_INT(0, Units_SpriteArtSlot("somethingelse"));

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);

    const Projectile *p = &g_projectiles[2];
    ASSERT_EQ_INT(UNIT_WANDER_LOOP, (int)p->wander);
    ASSERT_EQ_INT(1, (int)p->wander_steps);
    ASSERT_EQ_INT(1, (int)p->wander_hold);
    ASSERT_EQ_INT(7, (int)p->wander_pic);
    ASSERT_EQ_INT((3026 << 16) | 0x8123, p->wander_x_fp);
    ASSERT_EQ_INT((3134 << 16) | 0x0456, p->wander_y_fp);
    ASSERT_EQ_INT(-201327, p->wander_vy_fp);
    ASSERT_EQ_INT(98304, p->wander_base_vx);
    ASSERT(p->wander_amp_y == 5.0f);
    ASSERT_EQ_INT((int)0x2a0b1c3du, (int)p->wander_seed);
    ASSERT_EQ_INT(211, p->wander_left);
    ASSERT_EQ_INT(13, p->wander_turn);
    ASSERT_EQ_INT(60, p->wander_every);
    ASSERT_EQ_STR("tornadostart", Units_SpriteArtFile(p->wander_art[0]));
    ASSERT_EQ_STR("tornadoloop", Units_SpriteArtFile(p->wander_art[1]));
    ASSERT_EQ_STR("tornadoend", Units_SpriteArtFile(p->wander_art[2]));
    /* It draws the loop art again. */
    ASSERT_EQ_INT(UNIT_WEAPON_ART_SPRITE, (int)p->art_kind);
    ASSERT_EQ_INT(p->wander_art[1], p->art_idx);
    /* The arrows carry none. */
    ASSERT_EQ_INT(0, (int)g_projectiles[0].wander);
    ASSERT_EQ_INT((int)before, (int)TAK_SimHash());
}

/* A production queue holds definition indices, and those do not
 * travel: a different installation orders its registry differently.
 * The file carries names, so the queue has to come back naming the
 * same unit rather than the same number. */
TEST(a_build_queue_survives_a_reordered_registry) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    empty_the_battle();

    /* The same data set, in a different order, the way a loose file
     * install or a mod presents it. */
    UnitDef moved = g_defs[3];
    g_defs[3] = g_defs[0];
    g_defs[0] = moved;

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(0, Save_Apply(sg, err, sizeof(err)));
    Save_ReadClose(sg);

    ASSERT_EQ_STR("ARAKING", Units_GetDef(g_units[0].def_idx)->unitname);
    ASSERT_EQ_INT(1, (int)g_units[0].prod_queue_len);
    ASSERT_EQ_STR("TARNECRO",
                  Units_GetDef(g_units[0].prod_queue[0])->unitname);
    ASSERT_EQ_INT((int)UNIT_PROD_ENDLESS, (int)g_units[0].prod_more[0]);
    ASSERT_EQ_INT(9, (int)g_units[0].prod_wait);
    ASSERT_EQ_STR("ARABOWMAN", Units_GetDef(g_units[1].def_idx)->unitname);
    ASSERT_EQ_INT(3, (int)g_units[1].leg_count);
    ASSERT_EQ_INT(UNIT_LEG_BUILD, (int)g_units[1].legs[2].kind);
    ASSERT_EQ_INT(1, (int)g_units[1].legs[2].facing);
    ASSERT_EQ_STR("TARNECRO", Units_GetDef(g_units[1].legs[2].def)->unitname);
    ASSERT_EQ_INT(1, (int)g_units[1].legs[2].endless);
    ASSERT_EQ_INT(0, (int)g_units[1].legs[0].endless);
    ASSERT_EQ_INT(20, (int)g_units[0].leg_count);
    ASSERT_EQ_INT(3000 + 19 * 16, g_units[0].legs[19].x);
    ASSERT_EQ_INT(3100 + 16, g_units[0].legs[16].y);
    ASSERT_EQ_INT(UNIT_LEG_PATROL, (int)g_units[0].legs[17].kind);
    ASSERT_EQ_INT(UNIT_LEG_BUILD, (int)g_units[0].legs[18].kind);
    ASSERT_EQ_INT(2, (int)g_units[0].legs[18].facing);
    ASSERT_EQ_STR("TARNECRO", Units_GetDef(g_units[0].legs[18].def)->unitname);
    ASSERT_EQ_INT(1, (int)g_units[0].legs[18].endless);
    /* The summons names its def the same way. */
    ASSERT_EQ_INT(1, (int)g_units[0].build_endless);
    ASSERT_EQ_STR("TARNECRO", Units_GetDef(g_units[0].build_def)->unitname);
    ASSERT_EQ_INT(7, (int)g_units[0].build_tries);
    ASSERT_EQ_INT(11, (int)g_units[0].build_wait);
    ASSERT_EQ_INT(0, (int)g_units[0].build_held);
    /* So does a summons held for units on its spot. */
    ASSERT_EQ_INT(1, (int)g_units[1].build_held);
    ASSERT_EQ_INT(0, (int)g_units[1].build_endless);
    ASSERT_EQ_STR("TARNECRO", Units_GetDef(g_units[1].build_def)->unitname);
    ASSERT_EQ_INT(5, (int)g_units[1].build_tries);
    ASSERT_EQ_INT(13, (int)g_units[1].build_wait);
}

/* A refusal before anything has been written leaves the world exactly
 * as the loading screen made it, so the caller can put the message up
 * and stay where it is. A refusal past that point leaves a world
 * holding part of a battle, and the loaded flag goes down so nothing
 * can tick it while the caller gets round to tearing it down. */
TEST(a_refusal_says_whether_the_world_is_still_usable) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    /* Refused at the definition check, before a single field is put
     * back: the world is untouched and still usable. */
    g_defs[1].weapons[0].damage += 1;
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_INT(-1, Save_Apply(sg, err, sizeof(err)));
    ASSERT_EQ_INT(1, g_world->loaded);
    Save_ReadClose(sg);
    g_defs[1].weapons[0].damage -= 1;

    /* Refused after the units are back, because the map this world
     * came up on is a different size. */
    empty_the_battle();
    g_world->fog_w += 1;
    sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    err[0] = 0;
    ASSERT_EQ_INT(-1, Save_Apply(sg, err, sizeof(err)));
    ASSERT(err[0] != 0);
    ASSERT_EQ_INT(0, g_world->loaded);
    Save_ReadClose(sg);
    g_world->fog_w -= 1;
}

/* The widths are the format, not an accident of the compiler. */
TEST(the_sections_are_the_width_the_format_says) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    TAK_SaveReader *r = Save_OpenFile(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(r);
    size_t len = 0;
    ASSERT_NOT_NULL(Save_Section(r, TAK_SECT_CFGB, NULL, &len));
    ASSERT_EQ_INT((int)TAK_CFGB_WRITE_BYTES, (int)len);
    ASSERT_NOT_NULL(Save_Section(r, TAK_SECT_WRLD, NULL, &len));
    ASSERT_EQ_INT((int)TAK_WRLD_WRITE_BYTES, (int)len);
    ASSERT_NOT_NULL(Save_Section(r, TAK_SECT_CAMR, NULL, &len));
    ASSERT_EQ_INT((int)TAK_CAMR_BYTES, (int)len);
    ASSERT_NOT_NULL(Save_Section(r, TAK_SECT_ECON, NULL, &len));
    ASSERT_EQ_INT((int)TAK_ECON_BYTES, (int)len);
    uint32_t n = 0; uint16_t stored = 0;
    ASSERT_NOT_NULL(Save_Records(r, TAK_SECT_UNIT, NULL, &n, &stored));
    ASSERT_EQ_INT((int)TAK_UNIT_RECORD_BYTES, (int)stored);
    ASSERT_EQ_INT(FIX_UNITS, (int)n);
    ASSERT_NOT_NULL(Save_Records(r, TAK_SECT_PROJ, NULL, &n, &stored));
    ASSERT_EQ_INT((int)TAK_PROJ_RECORD_BYTES, (int)stored);
    ASSERT_NOT_NULL(Save_Records(r, TAK_SECT_FEAT, NULL, &n, &stored));
    ASSERT_EQ_INT((int)TAK_FEAT_RECORD_BYTES, (int)stored);
    Save_Close(r);
}

static uint32_t rec_u32(const uint8_t *r, int at) {
    return (uint32_t)r[at] | (uint32_t)r[at + 1] << 8 |
           (uint32_t)r[at + 2] << 16 | (uint32_t)r[at + 3] << 24;
}

/* Version 3 ends the unit record at 624 with a formation move's 137
 * bytes, a 9 byte header and 8 legs of 16. Version 4 put the D-025
 * count and the skipped target after them. Version 5 holds sixteen legs
 * of 24, each any order Shift queues, so the legs stay where a version 3
 * record starts them, the D-025 fields follow the last leg at 880 and
 * the production runs' lengths come last. Version 6 adds each weapon's
 * drawn shot at 974, version 7 a builder's walk goal at 983,
 * version 8 the attack handler's wait at 991, version 9 the death blast
 * at 992, version 10 a summons without end at 993, version 11 a
 * flyer's air traffic at 1000, version 12 a hover attack at 1024,
 * version 13 a fight's post at 1036, version 14 a self destruct's
 * count at 1047, version 15 what hit it last at 1049, version 16 the
 * cloak at 1057, version 17 a paralyzer's hold at 1060, version 18
 * a magic death at 1062, version 19 a hover point on the map rather
 * than off its target, in the same bytes, version 20 what a moving
 * unit's weapon took at 1065, version 21 what each weapon of a unit
 * that fires them all took at 1069, version 22 the legs past sixteen
 * at 1081 with their bits without end at 1465, version 23 the heading
 * each weapon's aim was asked for at 1467, version 24 a flyer's course
 * and floor at 1473, version 25 a wanderer's 22 bytes at TS_WANDER_AT,
 * the record's end before them, version 26 a building's placement roll
 * after them, and version 27 a ship's hold on a hull after that. */
#define TS_WANDER_AT 1477
TEST(a_unit_record_puts_the_skip_after_the_formation_legs) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    TAK_SaveReader *r = Save_OpenFile(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(r);
    uint32_t n = 0;
    uint16_t stored = 0, version = 0;
    const uint8_t *recs = (const uint8_t *)Save_Records(r, TAK_SECT_UNIT,
                                                        &version, &n, &stored);
    ASSERT_NOT_NULL(recs);
    ASSERT_EQ_INT(27, (int)version);
    ASSERT_EQ_INT(496 + 24 * 16 + 29 + 65 + 9 + 8 + 1 + 1 + 7 + 24 + 12 + 11 + 2 + 8 + 3 + 2 + 3 + 4 + 12 +
                  24 * 16 + 2 + 6 + 4,
                  TS_WANDER_AT);
    ASSERT_EQ_INT(TS_WANDER_AT + 22 + 2 + 10, (int)stored);
    const uint8_t *r1 = recs + (size_t)1 * stored;
    /* The bowman's formation group at 487 and its second leg at 520. */
    ASSERT_EQ_INT((int)((2u << 24) | 7u), (int)rec_u32(r1, 487));
    ASSERT_EQ_INT(1400, (int)rec_u32(r1, 496 + 24));
    ASSERT_EQ_INT(1500, (int)rec_u32(r1, 496 + 28));
    ASSERT_EQ_INT(2, r1[880]);
    ASSERT_EQ_INT(103, (int)rec_u32(r1, 881));
    ASSERT_EQ_INT(104, (int)rec_u32(r1, 885));
    ASSERT_EQ_INT(4900, (int)rec_u32(r1, 889));
    ASSERT_EQ_INT(1111, (int)rec_u32(r1, 893));
    ASSERT_EQ_INT(2222, (int)rec_u32(r1, 897));
    ASSERT_EQ_INT(3333, (int)rec_u32(r1, 901));
    ASSERT_EQ_INT(4444, (int)rec_u32(r1, 905));
    /* The second weapon's shot, released at unit 1 and kept plus one. */
    ASSERT_EQ_INT(UNIT_DRAW_RELEASE, r1[974 + 3]);
    ASSERT_EQ_INT(2, r1[974 + 4] | r1[974 + 5] << 8);
    ASSERT_EQ_INT(UNIT_DRAW_NONE, r1[974]);
    /* The builder's walk goal at 983. */
    ASSERT_EQ_INT(5555, (int)rec_u32(r1, 983));
    ASSERT_EQ_INT(6666, (int)rec_u32(r1, 987));
    ASSERT_EQ_INT(17, r1[991]);
    /* The death blast unit 4 still owes, at 992. */
    ASSERT_EQ_INT(0, r1[992]);
    ASSERT_EQ_INT(1, recs[(size_t)4 * stored + 992]);
    /* The builder's summons at 993, its def ordinal the same as the
     * queued building's, and the bowman's endless leg bit at 998. */
    const uint8_t *r0 = recs;
    ASSERT_EQ_INT(1, r0[993]);
    ASSERT_EQ_INT(7, r0[994]);
    ASSERT_EQ_INT(11, r0[995]);
    ASSERT_EQ_INT(r1[496 + 2 * 24 + 18], r0[996]);
    ASSERT_EQ_INT(r1[496 + 2 * 24 + 19], r0[997]);
    ASSERT_EQ_INT(4, r1[998] | r1[999] << 8);
    /* The bowman's summons held for units on its spot is bit 2 there. */
    ASSERT_EQ_INT(2, r1[993]);
    ASSERT_EQ_INT(5, r1[994]);
    ASSERT_EQ_INT(13, r1[995]);
    ASSERT_EQ_INT(r0[996], r1[996]);
    ASSERT_EQ_INT(r0[997], r1[997]);
    /* The flyer's crowd score, leg, circles and bearing at 1000, the
     * leg's point and the circle's centre at 1006, its ring at 1022 and
     * the frames it holds at 1023. */
    ASSERT_EQ_INT(6, r1[1000]);
    ASSERT_EQ_INT(UNIT_AIR_STEP, r1[1001]);
    ASSERT_EQ_INT(96, r1[1002]);
    ASSERT_EQ_INT(2, r1[1003]);
    ASSERT_EQ_INT(0x5432, r1[1004] | r1[1005] << 8);
    ASSERT_EQ_INT(1777, (int)rec_u32(r1, 1006));
    ASSERT_EQ_INT(1888, (int)rec_u32(r1, 1010));
    ASSERT_EQ_INT(1999, (int)rec_u32(r1, 1014));
    ASSERT_EQ_INT(2111, (int)rec_u32(r1, 1018));
    ASSERT_EQ_INT(7, r1[1022]);
    ASSERT_EQ_INT(9, r1[1023]);
    ASSERT_EQ_INT(0, r0[1000]);
    /* The hover attack's stage, timer, step outs and events at 1024 and
     * its point at 1028. */
    ASSERT_EQ_INT(UNIT_HOVER_WAIT, r1[1024]);
    ASSERT_EQ_INT(21, r1[1025]);
    ASSERT_EQ_INT(2, r1[1026]);
    ASSERT_EQ_INT(UNIT_HOVER_ARMED | UNIT_HOVER_GOING, r1[1027]);
    ASSERT_EQ_INT(-141, (int)rec_u32(r1, 1028));
    ASSERT_EQ_INT(2222, (int)rec_u32(r1, 1032));
    ASSERT_EQ_INT(0, r0[1024]);
    /* The post, its leash and where it is at 1036. */
    ASSERT_EQ_INT(UNIT_POST_FIGHT, r1[1036]);
    ASSERT_EQ_INT(500, r1[1037] | (r1[1038] << 8));
    ASSERT_EQ_INT(1234, (int)rec_u32(r1, 1039));
    ASSERT_EQ_INT(-77, (int)rec_u32(r1, 1043));
    const uint8_t *wr = r1 + TS_WANDER_AT;
    ASSERT_EQ_INT(2048, (int)rec_u32(wr, 0));
    ASSERT_EQ_INT(1600, (int)rec_u32(wr, 4));
    ASSERT_EQ_INT(1234, (int)rec_u32(wr, 8));
    ASSERT_EQ_INT(-56, (int)rec_u32(wr, 12));
    ASSERT_EQ_INT(45, wr[16] | wr[17] << 8);
    ASSERT_EQ_INT(WANDER_WAKE, wr[18]);
    ASSERT_EQ_INT(1, wr[19]);
    ASSERT_EQ_INT(17, wr[20]);
    ASSERT_EQ_INT(1, wr[21]);
    /* The self destruct count at 1047. */
    ASSERT_EQ_INT(131, r1[1047] | r1[1048] << 8);
    /* What hit it last at 1049 and when at 1053. */
    ASSERT_EQ_INT(4242, (int)rec_u32(r1, 1049));
    ASSERT_EQ_INT(9876, (int)rec_u32(r1, 1053));
    /* The cloak at 1057, wanted and hidden, and its wait at 1058. */
    ASSERT_EQ_INT(3, r1[1057]);
    ASSERT_EQ_INT(77, r1[1058] | r1[1059] << 8);
    /* The paralyzer's hold at 1060. */
    ASSERT_EQ_INT(345, r1[1060] | r1[1061] << 8);
    /* What its weapon took on a move order at 1065. */
    ASSERT_EQ_INT(102, (int)rec_u32(r1, 1065));
    ASSERT_EQ_INT(0, (int)rec_u32(r0, 1065));
    /* What its third weapon took at 1077. */
    ASSERT_EQ_INT(103, (int)rec_u32(r1, 1077));
    ASSERT_EQ_INT(0, (int)rec_u32(r1, 1069));
    ASSERT_EQ_INT(0, r0[1036]);
    Save_Close(r);
}

TEST(a_file_that_is_not_there_is_refused) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    TAK_SaveGame *sg = Save_Read("no_such_save.oksave", err, sizeof(err));
    ASSERT_NULL(sg);
    ASSERT(err[0] != 0);
}

/* A game folder holding portable.ini keeps the save the dialog makes,
 * by the same slug to path to writer the save dialog uses (#590). */
TEST(a_save_made_beside_portable_ini_lands_in_its_folder) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    const char *env = getenv("TAK_CONFIG_DIR");
    char env_was[1024];
    snprintf(env_was, sizeof env_was, "%s", env ? env : "");
#ifdef _WIN32
    _mkdir("portable_game");
    _putenv_s("TAK_CONFIG_DIR", "");
#else
    mkdir("portable_game", 0755);
    unsetenv("TAK_CONFIG_DIR");
#endif
    FILE *ini = fopen("portable_game/portable.ini", "wb");
    ASSERT_NOT_NULL(ini);
    fputs("data=.\\Player Files\n", ini);
    fclose(ini);
    Paths_SetExeDir("portable_game/");

    char path[TAK_SAVE_PATH_MAX];
    ASSERT_EQ_INT(0, Paths_SaveFile("Carried Over", path, sizeof path));
    ASSERT_EQ_INT(0, setup(NULL));
    remove(path);
    ASSERT_EQ_INT(0, Save_Write(path, err, sizeof err));

#ifdef _WIN32
    const char *want = "portable_game\\Player Files\\saves\\Carried Over.oksave";
#else
    const char *want = "portable_game/Player Files/saves/Carried Over.oksave";
#endif
    ASSERT_EQ_STR(want, path);
    struct stat st;
    ASSERT_EQ_INT(0, stat(want, &st));
    TAK_SaveGame *sg = Save_Read(want, err, sizeof err);
    ASSERT_NOT_NULL(sg);
    ASSERT_EQ_STR(g_world->cfg.map_name, Save_Info(sg)->cfg.map_name);
    Save_ReadClose(sg);

    remove(want);
    remove("portable_game/portable.ini");
    Paths_SetExeDir(NULL);
#ifdef _WIN32
    _putenv_s("TAK_CONFIG_DIR", env_was);
#else
    if (env) setenv("TAK_CONFIG_DIR", env_was, 1);
#endif
}

/* ── the map fingerprint ──────────────────────────────────────────── */

#define FP_MAP "ground war"

/* The digest covers the whole file with its own 32 bytes read as zero,
 * so an edited header has to be resealed or the damage check answers
 * before the fingerprint ever gets a say. */
#define H_DIGEST      32
#define H_FINGERPRINT 164

static int open_game_vfs(void) {
    if (VFS_IsInitialized()) VFS_Shutdown();
    return VFS_Init(TAK_GAME_DIR, TAK_DATA_DIR);
}

static uint8_t *read_scratch(size_t *out_len) {
    FILE *fp = fopen(SCRATCH, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *bytes = NULL;
    if (n > 0) {
        bytes = (uint8_t *)malloc((size_t)n);
        if (bytes && fread(bytes, 1, (size_t)n, fp) != (size_t)n) {
            free(bytes);
            bytes = NULL;
        }
    }
    fclose(fp);
    if (out_len) *out_len = bytes ? (size_t)n : 0;
    return bytes;
}

static int overwrite_scratch(const uint8_t *bytes, size_t len) {
    FILE *fp = fopen(SCRATCH, "wb");
    if (!fp) return -1;
    size_t n = fwrite(bytes, 1, len, fp);
    fclose(fp);
    return n == len ? 0 : -1;
}

static void reseal(uint8_t *bytes, size_t len) {
    static const uint8_t zeros[TAK_SHA256_BYTES] = { 0 };
    TAK_Sha256 ctx;
    TAK_Sha256_Init(&ctx);
    TAK_Sha256_Update(&ctx, bytes, H_DIGEST);
    TAK_Sha256_Update(&ctx, zeros, TAK_SHA256_BYTES);
    TAK_Sha256_Update(&ctx, bytes + H_DIGEST + TAK_SHA256_BYTES,
                      len - H_DIGEST - TAK_SHA256_BYTES);
    TAK_Sha256_Final(&ctx, bytes + H_DIGEST);
}

TEST(a_save_records_the_fingerprint_of_the_map_it_was_played_on) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    if (open_game_vfs() != 0) { printf("SKIP (no game data) "); return; }
    uint8_t want[TAK_MAP_FINGERPRINT_BYTES];
    if (TAK_MapFingerprint_FromName(FP_MAP, want) != 0) {
        VFS_Shutdown();
        printf("SKIP (no game data) ");
        return;
    }

    ASSERT_EQ_INT(0, setup(FP_MAP));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    const TAK_SaveInfo *info = Save_Info(sg);
    ASSERT_EQ_STR(FP_MAP, info->map_name);
    ASSERT_EQ_INT(0, memcmp(info->map_fingerprint, want, sizeof(want)));
    Save_ReadClose(sg);
    VFS_Shutdown();
}

/* Two installs can serve different terrain under one name, and a save
 * restores exact positions, so loading onto the wrong ground puts units
 * inside hills. */
TEST(a_save_whose_map_has_changed_is_refused_by_name) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    if (open_game_vfs() != 0) { printf("SKIP (no game data) "); return; }
    ASSERT_EQ_INT(0, setup(FP_MAP));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    size_t len = 0;
    uint8_t *bytes = read_scratch(&len);
    ASSERT_NOT_NULL(bytes);
    /* The map on this system is no longer the one that was played. */
    bytes[H_FINGERPRINT + 5] ^= 0xffu;
    reseal(bytes, len);
    int wrote = overwrite_scratch(bytes, len);
    free(bytes);
    ASSERT_EQ_INT(0, wrote);

    err[0] = 0;
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    VFS_Shutdown();
    ASSERT_NULL(sg);
    ASSERT_NOT_NULL(strstr(err, FP_MAP));
}

TEST(a_save_whose_map_is_missing_is_refused_by_name) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    if (open_game_vfs() != 0) { printf("SKIP (no game data) "); return; }
    ASSERT_EQ_INT(0, setup(FP_MAP));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));
    /* The map this save names is not installed any more. */
    VFS_Shutdown();

    err[0] = 0;
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NULL(sg);
    ASSERT_NOT_NULL(strstr(err, FP_MAP));
}

/* A save from a build that could not resolve its map carries zeros,
 * which is unknown rather than a mismatch. */
TEST(a_save_that_carries_no_fingerprint_still_loads) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    if (VFS_IsInitialized()) VFS_Shutdown();
    ASSERT_EQ_INT(0, setup(FP_MAP));
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    const TAK_SaveInfo *info = Save_Info(sg);
    for (int i = 0; i < TAK_MAP_FINGERPRINT_BYTES; i++) {
        ASSERT_EQ_INT(0, info->map_fingerprint[i]);
    }
    Save_ReadClose(sg);
}

/* ── mission kill counts, from the screen suite (#545) ── */

/* takmission32_mt is won by KillUnitType=VERSWORD, 17, counted through a
 * save and a load (legacy:239432-239470, legacy:240604-240618). Each kill
 * key's count comes back onto the mission read afresh. */
TEST(the_mission_kill_counts_come_back) {
    char err[TAK_SAVE_ERR_MAX] = { 0 };
    ASSERT_EQ_INT(0, setup(NULL));
    static MissionObjective conds[3];
    static const int kinds[3] = { MISSION_OBJ_KILL_ENEMY_COMMANDER,
                                  MISSION_OBJ_KILL_UNIT_TYPE,
                                  MISSION_OBJ_UNIT_TYPE_KILLED };
    static const char *const names[3] = { "", "VERSWORD", "VERARCH" };
    static const int need[3] = { 0, 17, 3 }, counted[3] = { 0, 5, 2 };
    for (int i = 0; i < 3; i++) {
        memset(&conds[i], 0, sizeof conds[i]);
        conds[i].type = (MissionObjectiveType)kinds[i];
        conds[i].role = i == 2 ? MISSION_ROLE_DEFEAT : MISSION_ROLE_VICTORY;
        snprintf(conds[i].text, sizeof conds[i].text, "%s", names[i]);
        conds[i].a = need[i];
        conds[i].kills = counted[i];
    }
    g_world->mission.objectives = conds;
    g_world->mission.objective_count = 3;
    ASSERT_EQ_INT(0, write_scratch(err, sizeof(err)));

    empty_the_battle();
    for (int i = 0; i < 3; i++) conds[i].kills = 0;
    g_world->mission.objectives = conds;
    g_world->mission.objective_count = 3;
    TAK_SaveGame *sg = Save_Read(SCRATCH, err, sizeof(err));
    ASSERT_NOT_NULL(sg);
    int rc = Save_Apply(sg, err, sizeof(err));
    Save_ReadClose(sg);
    if (rc != 0) printf("(%s) ", err);
    ASSERT_EQ_INT(0, rc);
    g_world->mission.objectives = NULL;
    g_world->mission.objective_count = 0;
    for (int i = 0; i < 3; i++) ASSERT_EQ_INT(counted[i], conds[i].kills);
}

int main(int argc, char **argv) {
    /* --no-data runs only the cases that need no install, for CI. */
    int no_data = argc > 1 && strcmp(argv[1], "--no-data") == 0;
    tak_mem_init();

    TEST_SUITE("Save sections");
    RUN(a_battle_with_no_world_is_refused);
    RUN(a_battle_that_is_still_loading_is_refused);
    RUN(every_battle_config_field_survives);
    RUN(a_save_keeps_its_enhancements_and_an_older_one_plays_classic);
    RUN(a_save_from_before_claims_keeps_its_numbered_starts);
    RUN(every_world_scalar_survives);
    RUN(the_camera_comes_back_where_it_was);
    RUN(the_battle_record_comes_back);
    RUN(a_battle_with_no_picture_still_saves);
    RUN(the_generator_comes_back_on_an_even_state);
    RUN(the_engine_tick_comes_back);
    RUN(the_header_records_the_state_hash_and_the_tick);
    RUN(every_definition_the_battle_uses_is_named);
    RUN(a_definition_that_changed_is_refused_by_name);
    RUN(a_definition_that_vanished_is_refused_by_name);
    RUN(a_feature_definition_that_changed_is_refused_by_name);
    RUN(a_definition_whose_script_changed_is_refused_by_name);
    RUN(a_definition_whose_art_changed_still_loads);
    RUN(the_whole_battle_survives_the_round_trip);
    RUN(a_magic_death_survives_a_save);
    RUN(a_walking_unit_never_loads_turned);
    RUN(the_orders_still_waiting_come_back);
    RUN(handles_still_point_at_the_same_units);
    RUN(a_build_queue_survives_a_reordered_registry);
    RUN(a_wandering_shot_survives_a_save);
    RUN(a_refusal_says_whether_the_world_is_still_usable);
    RUN(the_sections_are_the_width_the_format_says);
    RUN(a_unit_record_puts_the_skip_after_the_formation_legs);
    RUN(a_file_that_is_not_there_is_refused);
    RUN(a_save_that_carries_no_fingerprint_still_loads);
    RUN(the_mission_kill_counts_come_back);
    RUN(a_save_made_beside_portable_ini_lands_in_its_folder);

    if (!no_data) {
        TEST_SUITE("Map fingerprint");
        RUN(a_save_records_the_fingerprint_of_the_map_it_was_played_on);
        RUN(a_save_whose_map_has_changed_is_refused_by_name);
        RUN(a_save_whose_map_is_missing_is_refused_by_name);
    }

    teardown();
    remove(SCRATCH);
    TEST_REPORT();
}
