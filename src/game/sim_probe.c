/*
 * sim_probe.c: the cross-platform simulation gate.
 *
 * test_trig proves the engine's own trigonometry returns the same bits
 * everywhere. This proves the rest: that a real battle, driven through
 * the real mover and the real combat path, reaches the same simulation
 * hash on Windows, macOS, Linux and in the browser. Between them they
 * are what lets the four platforms share one room.
 *
 * It runs on a synthetic world with synthetic unit definitions, so it
 * needs no game files and CI can run it on every platform. The number
 * it prints is TAK_SimHash over a fixed workload, folded over the run,
 * and it is pinned below. A platform that disagrees fails here rather
 * than desyncing a player's match ten minutes in.
 *
 * When a deliberate change to the simulation moves the number, take the
 * new one from a run and say in the commit what moved it.
 */

#include "tak_battle_config.h"
#include "tak_features.h"
#include "tak_fog.h"
#include "tak_memory.h"
#include "tak_moveinfo.h"
#include "tak_occupancy.h"
#include "tak_pathing.h"
#include "tak_rules.h"
#include "tak_savegame.h"
#include "tak_sim_hash.h"
#include "tak_unit.h"
#include "tak_world.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The pinned answer. Every platform in CI has to reach this. Retaken
 * when the computer's lodestone upgrade (A-020) grew the AI's share of
 * the hash. */
#define SIM_PROBE_HASH 0x90d110d7u
/* The same battle on a hill with Line of Sight on, so what each side sees
 * decides what it shoots: once by the original's sight and once by true
 * 3D sight (D-061). Taken when sight began to follow the original, with
 * the lodestone upgrade in the AI's hash. */
#define SIM_PROBE_SIGHT_HASH 0x4f17b8a0u
#define SIM_PROBE_SIGHT_3D_HASH 0xff2c4121u
/* The flat battle with four walkers sent into the rows and columns the
 * original closes, which the whole map opens (D-062). Taken with the
 * lodestone upgrade in the AI's hash. */
#define SIM_PROBE_WHOLE_MAP_HASH 0xf76ef25du

#define PB_TILES   192      /* 16 px tiles per side, so a 3072 px map */
#define PB_GROUND  64       /* flat height, clear of the water line */
#define PB_TICKS   1800
#define PB_SAMPLE  60
#define PB_HILL_X  1500
#define PB_HILL_Z  1560
#define PB_HILL_R  520

enum { PB_DEF_WALKER = 0, PB_DEF_ARCHER, PB_DEF_COUNT };

static void pb_fill_def(UnitDef *d, const char *name, const char *mclass,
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
    d->cap_flags = UNIT_CAP_MOVE | UNIT_CAP_STOP | UNIT_CAP_ATTACK;
    d->footprint_x = 1;
    d->footprint_z = 1;
}

/* An arced shot with a spray angle, so the launch runs through every
 * angle the migration touched: the aim, the spread and the flight. */
static void pb_fill_weapon(UnitDef *d) {
    UnitWeapon *w = &d->weapons[0];
    d->num_weapons = 1;
    memset(w, 0, sizeof(*w));
    strncpy(w->name, "TESTBOW", sizeof(w->name) - 1);
    strncpy(w->type, "Ballistic", sizeof(w->type) - 1);
    w->is_gravity = 1;
    w->gravity_adjust = 1.0f;
    w->range = 480;
    w->damage = 9;
    w->reload_ticks = 45;
    w->velocity_pps = 620;
    w->spray_angle = 1200;
    w->area_of_effect = 24;
    w->edge_effectiveness = 0.25f;
    w->explosion_idx = -1;
}

/* A flat world with an occupancy layer, two move classes and two
 * synthetic defs. Returns NULL if anything could not be built. */
static GameWorld *pb_world(int sight, uint32_t enhancements) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.line_of_sight = sight;
    cfg.enhancements = enhancements;
    cfg.seed = 0x5eed1234u;
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return NULL;
    GameWorld *w = World_Get();
    if (!w) return NULL;
    w->map_pixels_w = PB_TILES * 16;
    w->map_pixels_h = PB_TILES * 16;
    w->viewport_w = 640;
    w->viewport_h = 480;
    w->water_height = 0;
    w->tnt.width_tiles = PB_TILES;
    w->tnt.height_tiles = PB_TILES;
    w->tnt.height_w = PB_TILES + 1;
    w->tnt.height_h = PB_TILES + 1;
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    w->tnt.heightmap = (uint8_t *)tak_malloc(hn);
    if (!w->tnt.heightmap) return NULL;
    memset(w->tnt.heightmap, PB_GROUND, hn);
    if (sight) {
        /* A low cone under the battle, 96 over the plain at its top, so
         * height buys reach and the ground record has slopes to read. */
        for (int z = 0; z < w->tnt.height_h; z++)
            for (int x = 0; x < w->tnt.height_w; x++) {
                int dx = x * 16 - PB_HILL_X, dz = z * 16 - PB_HILL_Z;
                if (dx * dx + dz * dz >= PB_HILL_R * PB_HILL_R) continue;
                int d = 0;
                while ((d + 1) * (d + 1) <= dx * dx + dz * dz) d++;
                w->tnt.heightmap[z * w->tnt.height_w + x] =
                    (uint8_t)(PB_GROUND + 96 * (PB_HILL_R - d) / PB_HILL_R);
            }
    }

    /* Two footprints, as the shipped GROUND2 and GROUND3 have. A wall
     * of one tile units is thinner than a path cell. */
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

    if (!Occ_Ensure(w)) return NULL;
    if (sight && Fog_Init(w) != 0) return NULL;
    TAK_PathCacheReset();
    World_MarkLoaded();

    UnitDef defs[PB_DEF_COUNT];
    pb_fill_def(&defs[PB_DEF_WALKER], "TESTSWORD", "TESTSMALL", 1.4f, 200);
    pb_fill_def(&defs[PB_DEF_ARCHER], "TESTARCHR", "TESTBIG", 2.2f, 400);
    pb_fill_weapon(&defs[PB_DEF_ARCHER]);
    /* The archer draws its targets at random, and its script releases
     * each shot at port 23 a moment into FireWeapon, so both paths run
     * on every platform. */
    defs[PB_DEF_ARCHER].fire_at_will_random = 1;
    if (Units_DebugSetDefs(defs, PB_DEF_COUNT) != PB_DEF_COUNT) return NULL;
    static const uint32_t fire[] = {
        0x10022000u,               /* the weapon index */
        0x10021001u, 300u,         /* push 300 */
        0x10013000u,               /* sleep */
        0x10021001u, 23u,          /* push port 23 */
        0x10021002u, 0u,           /* push the weapon index */
        0x10082000u,               /* set unit value */
        0x10022000u, 0x10065000u,  /* return */
    };
    static const char *const names[] = { "FireWeapon" };
    static const uint32_t offsets[] = { 0 };
    if (Units_DebugSetDefScript(PB_DEF_ARCHER, fire,
                                (int)(sizeof(fire) / sizeof(fire[0])),
                                names, offsets, 1) != 0) return NULL;
    if (!Units_GetDef(PB_DEF_ARCHER)->script_launches) return NULL;
    return w;
}

/* Two hostile lines that walk into each other and shoot. The walk puts
 * every heading, direction vector and subpixel step through the
 * engine's own trigonometry, and the archers put the aim angle, the
 * spray and the arc through it. */
static int pb_battle(int sight, uint32_t enhancements, int edge,
                     uint32_t *out_hash, int *out_shots) {
    GameWorld *w = pb_world(sight, enhancements);
    if (!w) return 0;
    /* Walkers far from the fight, bound for the map's last cells. */
    static const int32_t edge_to[4][2] = {
        { 3060, 1700 }, { 3060, 3060 }, { 1700, 3060 }, { 2400, 3050 }
    };
    for (int i = 0; edge && i < 4; i++) {
        int e = Units_Spawn(PB_DEF_WALKER, 1, 0, 2600 + i * 40, 2600);
        if (e < 0) return 0;
        Units_CommandMoveUnit(e, edge_to[i][0], edge_to[i][1]);
    }
    const int32_t mid_x = 1600, mid_y = 1600;
    int line[8];
    for (int i = 0; i < 8; i++) {
        int a = Units_Spawn(i & 1 ? PB_DEF_ARCHER : PB_DEF_WALKER, 1, 0,
                            mid_x - 560, mid_y - 112 + i * 32);
        int b = Units_Spawn(i & 1 ? PB_DEF_ARCHER : PB_DEF_WALKER, 2, 1,
                            mid_x + 560, mid_y - 112 + i * 32);
        if (a < 0 || b < 0) return 0;
        line[i] = a;
        Units_CommandMoveUnit(b, mid_x - 240, mid_y);
    }
    /* The first side goes as a formation: a line at its slowest unit's
     * pace that turns to a heading, and a second line queued behind, so
     * the pace, the turn and the queue are pinned too. */
    for (int i = 0; i < 8; i++) {
        UnitMoveLeg go = { mid_x + 240, mid_y - 112 + i * 32, (1u << 24) | 1u, 40000, 1, 1 };
        UnitMoveLeg back = { mid_x - 80, mid_y - 112 + i * 32, (1u << 24) | 2u, 12000, 1, 0 };
        if (!Units_OrderMoveLeg(line[i], &go, 0) ||
            !Units_OrderMoveLeg(line[i], &back, 1)) return 0;
    }

    uint32_t h = TAK_SIM_HASH_SEED;
    int shots = 0;
    if (sight) for (int p = 1; p <= 2; p++) Fog_Update(w, p);
    for (int t = 0; t < PB_TICKS; t++) {
        /* Each side's sight five times a second, as a battle has it. */
        if (sight)
            for (int p = 1; p <= 2; p++)
                if ((t + p) % 12 == 0) Fog_Update(w, p);
        Units_TickEngines();
        if ((t + 1) % PB_SAMPLE == 0) h = TAK_HashU32(h, TAK_SimHash());
        int live = 0;
        const Projectile *p = Units_GetProjectiles(&live);
        for (int i = 0; p && i < live; i++) if (p[i].alive) { shots++; break; }
    }
    *out_hash = h;
    *out_shots = shots;

    Units_ClearInstances();
    World_End(NULL);
    TAK_PathCacheReset();
    return 1;
}

/* ── --death: the death types, a self destruct and the sea ────────────
 *
 * Archers with an explosion weapon against archers with a fire weapon,
 * every unit's Killed writing the death type it heard back as its corpse
 * type, so a fire kill leaves the chain's second body and an explosion
 * kill its third. One unit self destructs at once and one by Ctrl+D.
 * Four out on a pocket of sea die by explosion, fire, a blow and fire.
 * Three of them leave a body, which lies there unplaced.
 * A save is taken at PD_SAVE_AT, with a shot carrying its type in the
 * air, and the battle run on from it has to reach the same hash. */
#define SIM_PROBE_DEATH_FOLD 0x490f7207u
#define SIM_PROBE_DEATH_END  0xbfbc9bdeu

enum { PD_WALKER = 0, PD_EXPL, PD_FIRE, PD_COUNT };
#define PD_SEA_TILE0 16
#define PD_SEA_TILE1 40
#define PD_SEA_LEVEL 40
#define PD_KILL_SEA  900
#define PD_SAVE_AT   1000

static GameWorld *pd_world(void) {
    BattleConfig cfg;
    BattleConfig_SetDefaults(&cfg);
    cfg.line_of_sight = 0;
    cfg.seed = 0x5eed1234u;
    cfg.players[0].kind = TAK_SLOT_HUMAN;
    cfg.players[1].kind = TAK_SLOT_HUMAN;
    cfg.monarch_expendable = 1;
    if (World_BeginLoad(NULL, &cfg, "synthetic", "aramon") != 0) return NULL;
    GameWorld *w = World_Get();
    if (!w) return NULL;
    w->map_pixels_w = PB_TILES * 16;
    w->map_pixels_h = PB_TILES * 16;
    w->viewport_w = 640;
    w->viewport_h = 480;
    w->water_height = PD_SEA_LEVEL;
    w->tnt.width_tiles = PB_TILES;
    w->tnt.height_tiles = PB_TILES;
    w->tnt.height_w = PB_TILES + 1;
    w->tnt.height_h = PB_TILES + 1;
    size_t hn = (size_t)w->tnt.height_w * (size_t)w->tnt.height_h;
    w->tnt.heightmap = (uint8_t *)tak_malloc(hn);
    if (!w->tnt.heightmap) return NULL;
    memset(w->tnt.heightmap, PB_GROUND, hn);
    for (int y = PD_SEA_TILE0; y <= PD_SEA_TILE1; y++)
        for (int x = PD_SEA_TILE0; x <= PD_SEA_TILE1; x++)
            w->tnt.heightmap[(size_t)y * w->tnt.height_w + x] = 8;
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
    if (!Occ_Ensure(w)) return NULL;
    TAK_PathCacheReset();
    World_MarkLoaded();

    FeatureDef fd[3];
    memset(fd, 0, sizeof fd);
    strncpy(fd[0].name, "PD_DEAD1", 39); strncpy(fd[0].feature_dead, "PD_DEAD2", 39);
    strncpy(fd[1].name, "PD_DEAD2", 39); strncpy(fd[1].feature_dead, "PD_DEAD3", 39);
    strncpy(fd[2].name, "PD_DEAD3", 39);
    for (int i = 0; i < 3; i++) {
        fd[i].footprint_x = 1; fd[i].footprint_z = 1; fd[i].blocking = 1;
        fd[i].reclaimable = 1; fd[i].decompose_time = 10;
    }
    if (Features_DebugSetDefs(fd, 3) != 3) return NULL;

    UnitDef defs[PD_COUNT];
    pb_fill_def(&defs[PD_WALKER], "TESTSWORD", "TESTSMALL", 1.4f, 120);
    pb_fill_def(&defs[PD_EXPL], "TESTEXPL", "TESTBIG", 2.2f, 300);
    pb_fill_def(&defs[PD_FIRE], "TESTFIRE", "TESTBIG", 2.2f, 300);
    pb_fill_weapon(&defs[PD_EXPL]);
    pb_fill_weapon(&defs[PD_FIRE]);
    defs[PD_EXPL].weapons[0].damage = 30;
    defs[PD_FIRE].weapons[0].damage = 30;
    defs[PD_EXPL].weapons[0].death_cause = (uint8_t)Units_DeathCauseOf("explosion");
    defs[PD_FIRE].weapons[0].death_cause = (uint8_t)Units_DeathCauseOf("fire");
    for (int i = 0; i < PD_COUNT; i++)
        strncpy(defs[i].corpse, "PD_DEAD1", sizeof(defs[i].corpse) - 1);
    defs[PD_EXPL].fire_at_will_random = 1;
    defs[PD_FIRE].fire_at_will_random = 1;
    /* This probe pins death types, not aim. Unled shots keep the battle
     * its pins and its blind check were cut for. */
    defs[PD_EXPL].weapons[0].dont_lead = 1;
    defs[PD_FIRE].weapons[0].dont_lead = 1;
    if (Units_DebugSetDefs(defs, PD_COUNT) != PD_COUNT) return NULL;
    /* The gate's FireWeapon, then Killed at 11 writing the death type
     * back as the corpse type. */
    static const uint32_t code[] = {
        0x10022000u, 0x10021001u, 300u, 0x10013000u, 0x10021001u, 23u,
        0x10021002u, 0u, 0x10082000u, 0x10022000u, 0x10065000u,
        0x10022000u, 0x10022000u, 0x10022000u,
        0x10021002u, 2u, 0x10023002u, 1u,
        0x10021001u, 0u, 0x10065000u
    };
    static const char *const names2[] = { "FireWeapon", "Killed" };
    static const uint32_t offs2[] = { 0, 11 };
    static const char *const names1[] = { "Killed" };
    static const uint32_t offs1[] = { 0 };
    if (Units_DebugSetDefScript(PD_EXPL, code, 21, names2, offs2, 2) != 0) return NULL;
    if (Units_DebugSetDefScript(PD_FIRE, code, 21, names2, offs2, 2) != 0) return NULL;
    if (Units_DebugSetDefScript(PD_WALKER, code + 11, 10, names1, offs1, 1) != 0) return NULL;
    /* A one-node stub model: a loaded script attaches only to a model. */
    for (int i = 0; i < PD_COUNT; i++)
        for (int c = 0; c < 12; c++) {
            UnitMesh *m = (UnitMesh *)tak_calloc(1, sizeof(UnitMesh));
            if (!m) return NULL;
            m->node_count = 1;
            strcpy(m->nodes[0].name, "base");
            m->nodes[0].parent = -1;
            ((UnitDef *)Units_GetDef(i))->mesh_per_color[c] = m;
        }
    return w;
}

typedef struct PdStats { int corpses[4]; int sinking; int shots; } PdStats;

static void pd_stats(PdStats *s) {
    memset(s, 0, sizeof *s);
    GameWorld *w = World_Get();
    for (int i = 0; w && i < w->feature_count; i++) {
        const FeatureDef *fd = Features_GetByIndex(w->features[i].global_idx);
        if (!fd || strncmp(fd->name, "PD_DEAD", 7) != 0 || w->features[i].unplaced) continue;
        s->corpses[fd->name[7] - '0']++;
    }
    s->sinking = Units_DebugSinkingBodies(NULL);
    int live = 0;
    const Projectile *p = Units_GetProjectiles(&live);
    for (int i = 0; p && i < live; i++)
        if (p[i].alive && p[i].death_cause) s->shots++;
}

static int g_pd_sea[4], g_pd_sd[2];

static void pd_setup(void) {
    const int32_t mid_x = 1600, mid_y = 1600;
    for (int i = 0; i < 8; i++) {
        int a = Units_Spawn(i & 1 ? PD_EXPL : PD_WALKER, 1, 0, mid_x - 560, mid_y - 112 + i * 32);
        int b = Units_Spawn(i & 1 ? PD_FIRE : PD_WALKER, 2, 1, mid_x + 560, mid_y - 112 + i * 32);
        Units_CommandMoveUnit(b, mid_x - 240, mid_y);
        Units_CommandMoveUnit(a, mid_x + 240, mid_y);
    }
    for (int k = 0; k < 4; k++)
        g_pd_sea[k] = Units_Spawn(k & 1 ? PD_EXPL : PD_WALKER, 2, 1, 400 + k * 64, 400);
    g_pd_sd[0] = Units_Spawn(PD_EXPL, 1, 0, 2800, 2800);
    g_pd_sd[1] = Units_Spawn(PD_WALKER, 1, 0, 2800, 2600);
}

static void pd_events(int t) {
    if (t == 300) Units_SelfDestructNow(g_pd_sd[0]);
    if (t == 310) Units_ToggleSelfDestruct(&g_pd_sd[1], 1);
    if (t == PD_KILL_SEA) {
        Units_DebugKillHandleBy(g_pd_sea[0], "explosion");
        Units_DebugKillHandleBy(g_pd_sea[1], "fire");
        Units_DebugKillHandleBy(g_pd_sea[2], "");
        Units_DebugKillHandleBy(g_pd_sea[3], "fire");
    }
}

/* From `start` to the end, the hash folded from PD_SAVE_AT on. With
 * save_out it writes a save at PD_SAVE_AT. */
static int pd_run(int start, uint8_t **save_out, size_t *save_len,
                  uint32_t *out_fold, uint32_t *out_end, PdStats *mid) {
    uint32_t h = TAK_SIM_HASH_SEED;
    for (int t = start; t < PB_TICKS; t++) {
        pd_events(t);
        if (t == PD_SAVE_AT) {
            if (mid) pd_stats(mid);
            if (save_out) {
                char err[256] = "";
                *save_out = Save_WriteMemory(save_len, err, sizeof err);
                if (!*save_out) { fprintf(stderr, "death probe: save: %s\n", err); return 0; }
            }
        }
        Units_TickEngines();
        if ((t + 1) % PB_SAMPLE == 0 && t >= PD_SAVE_AT) h = TAK_HashU32(h, TAK_SimHash());
    }
    *out_fold = h;
    *out_end = TAK_SimHash();
    return 1;
}

static void pd_end(void) {
    Units_ClearInstances();
    World_End(NULL);
    TAK_PathCacheReset();
}

static int pd_main(int print_only) {
    uint32_t fold[2], endh[2];
    PdStats mid;
    uint8_t *save = NULL;
    size_t len = 0;
    if (!pd_world()) { fprintf(stderr, "death probe: no world\n"); return 1; }
    pd_setup();
    if (!pd_run(0, &save, &len, &fold[0], &endh[0], &mid)) return 1;
    pd_end();
    printf("death probe: at the save %d, %d and %d bodies, %d sinking, %d shots with a type\n",
           mid.corpses[1], mid.corpses[2], mid.corpses[3], mid.sinking, mid.shots);
    if (!pd_world()) return 1;
    char err[256] = "";
    TAK_SaveGame *sg = Save_ReadMemory(save, len, err, sizeof err);
    int rc = sg ? Save_Apply(sg, err, sizeof err) : -1;
    if (sg) Save_ReadClose(sg);
    tak_free(save);
    if (rc != 0) { fprintf(stderr, "death probe: load: %s\n", err); return 1; }
    if (!pd_run(PD_SAVE_AT, NULL, NULL, &fold[1], &endh[1], NULL)) return 1;
    pd_end();
    printf("death probe: fold %08x end %08x, from the save fold %08x end %08x\n",
           (unsigned)fold[0], (unsigned)endh[0], (unsigned)fold[1], (unsigned)endh[1]);
    if (fold[0] != fold[1] || endh[0] != endh[1]) {
        fprintf(stderr, "death probe: the battle run on from its save does not agree\n");
        return 1;
    }
    if (print_only) return 0;
    /* A run where none of these deaths happened would pin nothing. */
    if (!mid.corpses[3] || !mid.sinking || !mid.shots) {
        fprintf(stderr, "death probe: a death type never reached a body, the pin is blind\n");
        return 1;
    }
    const uint32_t want_fold = SIM_PROBE_DEATH_FOLD, want_end = SIM_PROBE_DEATH_END;
    if (fold[0] != want_fold || endh[0] != want_end) {
        fprintf(stderr, "death probe: expected fold %08x end %08x\n",
                (unsigned)want_fold, (unsigned)want_end);
        return 1;
    }
    printf("death probe: agrees with the pinned run\n");
    return 0;
}

static int pb_check(const char *what, int sight, uint32_t enhancements,
                    int edge, uint32_t pin, int print_only) {
    uint32_t h = 0;
    int shots = 0;
    if (!pb_battle(sight, enhancements, edge, &h, &shots)) {
        fprintf(stderr, "sim probe: the synthetic battle%s would not start\n", what);
        return 1;
    }
    printf("sim probe%s: hash %08x, %d ticks with a shot in the air\n",
           what, (unsigned)h, shots);
    if (print_only) return 0;

    /* A battle where nothing ever flew would pin a number that proves
     * nothing about the paths this gate exists for. */
    if (shots <= 0) {
        fprintf(stderr, "sim probe%s: no shot ever flew, the gate is blind\n", what);
        return 1;
    }
    if (h != pin) {
        fprintf(stderr, "sim probe%s: hash %08x, expected %08x. This platform "
                        "does not agree with the others.\n",
                what, (unsigned)h, (unsigned)pin);
        return 1;
    }
    printf("sim probe%s: agrees with the pinned run\n", what);
    return 0;
}

int main(int argc, char **argv) {
    /* --print takes the numbers without asserting them, which is how a
     * deliberate change to the simulation gets its new pins. */
    int print_only = 0, death = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--print") == 0) print_only = 1;
        if (strcmp(argv[i], "--death") == 0) death = 1;
    }
    if (death) return pd_main(print_only);
    int failed = 0;
    failed |= pb_check("", 0, 0, 0, SIM_PROBE_HASH, print_only);
    failed |= pb_check(" (sight)", 1, 0, 0, SIM_PROBE_SIGHT_HASH, print_only);
    failed |= pb_check(" (true 3D sight)", 1, 1u << TAK_ENH_TRUE_3D_SIGHT, 0,
                       SIM_PROBE_SIGHT_3D_HASH, print_only);
    failed |= pb_check(" (whole map)", 0, 1u << TAK_ENH_WHOLE_MAP, 1,
                       SIM_PROBE_WHOLE_MAP_HASH, print_only);
    return failed;
}
