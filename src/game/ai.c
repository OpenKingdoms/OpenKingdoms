#include "tak_ai.h"
#include "tak_terrain.h"
#include "tak_ai_influence.h"
#include "tak_ai_squad.h"
#include "tak_ai_htn.h"
#include "tak_ai_plan.h"
#include "tak_economy.h"
#include "tak_mission.h"
#include "tak_mission_script.h"
#include "tak_battle_config.h"
#include "tak_fog.h"
#include "tak_unit.h"
#include "tak_world.h"
#include "tak_hpi.h"
#include "tak_features.h"
#include "tak_memory.h"
#include "tak_bytes.h"
#include "tak_pathing.h"
#include "tak_sim_hash.h"
#include "tak_trig.h"
#include <SDL.h>

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

/* The most units a grid question near one point is let answer before
 * the AI scans every unit instead. */
#define AI_NEAR_CAP 8192
#include <stdlib.h>
#include <string.h>

/* AI profile: data/ai/*.txt console-cmd lines `weight <unit> <0-100>`
 * / `limit <unit> <n|-1>` (digs:ai). Unlisted types default 50 / -1,
 * an unlisted fighter its peers' weight (A-012). */
#define AI_MAX_DEFS 512
static float   g_ai_weight[AI_MAX_DEFS];
static int32_t g_ai_limit[AI_MAX_DEFS];
/* Whether a weight line named the type, and what a type no line names
 * weighs instead: the mean of the named fighters in a list it is in. */
static uint8_t g_ai_listed[AI_MAX_DEFS];
static float   g_ai_peer_weight[AI_MAX_DEFS];
static int     g_ai_profile_loaded = 0;
/* The profile loaded, the mission's aiprofile or "default". */
static char    g_ai_profile_name[64];
static uint32_t g_ai_rng = 0x2A5F19C7u;

/* Seats told to fight without some of A-007 to A-012, for measuring. */
static int g_ai_tactics_off[TAK_MAX_PLAYERS + 1];

/* A point past the base's radius, and the base. */
static int ai_beyond_home(int p, int32_t x, int32_t y);
static void ai_home_point(int p, int32_t *x, int32_t *y);
static int ai_home_known(int p);
/* A point within reach px of home a kept monarch may stand on (A-017),
 * and how far out it builds. */
static int ai_monarch_ground(int p, int32_t x, int32_t y, int32_t reach);
#define AI_MONARCH_BUILD_PX 2048

static uint32_t ai_rand(uint32_t n) {
    g_ai_rng = g_ai_rng * 1664525u + 1013904223u;   /* deterministic LCG */
    return n ? (g_ai_rng >> 8) % n : 0;
}

/* A campaign mission's map. */
static int ai_on_mission(const GameWorld *w) {
    return w && (w->mission.objective_count > 0 || w->mission.placement_count > 0);
}

/* A battle counts one of the two clocks and leaves the other at nought. */
static int ai_clock(const GameWorld *w) {
    return w ? w->skirmish_elapsed_ticks + w->mission_elapsed_ticks : 0;
}

/* A seat the computer plays. On a mission map that is a seat the file
 * calls strategic, which the original gives the full share of its
 * brain (legacy:177742, legacy:19335, legacy:23721). */
static int ai_seat_plays(const GameWorld *w, int p) {
    if (!w || p < 1 || p > TAK_MAX_PLAYERS) return 0;
    if (w->cfg.players[p - 1].kind != TAK_SLOT_AI) return 0;
    if (!ai_on_mission(w)) return 1;
    const MissionSeat *s = p < TAK_MISSION_PLAYER_LINES ? &w->mission.seats[p] : NULL;
    return s && s->present && s->strategic;
}

/* A unit a mission's order list keeps from the computer player, as the
 * original's lists clear the flag its brain recruits by (legacy:228755,
 * legacy:15594, legacy:16227). */
static int ai_held(const GameWorld *w, int i) {
    return ai_on_mission(w) && MissionOrders_Holds(i);
}

/* A seat the computer fights. A mission's neutral seat is every seat's
 * ally in the original (legacy:177720-177727), so no wave goes for it. */
static int ai_foe(int p, int q) {
    return Units_PlayersAreEnemies(p, q) && !Units_HoldsFireOn(p, q);
}

static int ai_stricmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a;
        int cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : *b;
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

void TAK_AI_ResetProfile(void) { g_ai_profile_loaded = 0; }

static int ai_def_is_mobile_combat(const UnitDef *def);

/* An unnamed fighter weighs the mean of the named fighters in its build
 * list. The original gives it 100 (legacy:19792), which makes Veruna's
 * unnamed Centaur most of what a castle trains. Ours (A-012). */
static void ai_profile_peers(void) {
    for (int i = 0; i < AI_MAX_DEFS; i++) g_ai_peer_weight[i] = g_ai_weight[i];
    static uint8_t set[AI_MAX_DEFS];
    memset(set, 0, sizeof(set));
    int defs = Units_GetDefCount();
    if (defs > AI_MAX_DEFS) defs = AI_MAX_DEFS;
    for (int d = 0; d < defs; d++) {
        int kids[32];
        /* The data set's menus: the profile outlives a mission's roster. */
        int n = Units_GetBuildMenu(d, kids, 32);
        int32_t sum = 0;
        int named = 0;
        for (int k = 0; k < n; k++) {
            if (kids[k] < 0 || kids[k] >= AI_MAX_DEFS || !g_ai_listed[kids[k]]) continue;
            if (!ai_def_is_mobile_combat(Units_GetDef(kids[k]))) continue;
            sum += (int32_t)g_ai_weight[kids[k]];
            named++;
        }
        if (named == 0) continue;
        /* A whole number, the same on every machine. */
        for (int k = 0; k < n; k++) {
            int c = kids[k];
            if (c < 0 || c >= AI_MAX_DEFS || g_ai_listed[c] || set[c]) continue;
            if (!ai_def_is_mobile_combat(Units_GetDef(c))) continue;
            g_ai_peer_weight[c] = (float)(sum / named);
            set[c] = 1;
        }
    }
}

/* A mission's own profile, ai\<aiprofile>.txt, else the default
 * (legacy:169124-169128, legacy:206363). A skirmish keeps the default. */
static int ai_profile_read(const char *name, void **data, uint32_t *size) {
    char path[96];
    snprintf(path, sizeof(path), "data/ai/%s.txt", name);
    if (VFS_ReadFile(path, data, size) == 0 && *data) return 1;
    snprintf(path, sizeof(path), "ai/%s.txt", name);
    return VFS_ReadFile(path, data, size) == 0 && *data;
}

static void ai_profile_load(void) {
    const GameWorld *w = World_Get();
    const char *want = ai_on_mission(w) && w->mission.ai_profile[0]
                     ? w->mission.ai_profile : "default";
    if (g_ai_profile_loaded && ai_stricmp(g_ai_profile_name, want) == 0) return;
    g_ai_profile_loaded = 1;
    snprintf(g_ai_profile_name, sizeof(g_ai_profile_name), "%s", want);
    for (int i = 0; i < AI_MAX_DEFS; i++) {
        g_ai_weight[i] = 50.0f;
        g_ai_limit[i]  = -1;
        g_ai_listed[i] = 0;
    }
    void *data = NULL;
    uint32_t size = 0;
    if (!ai_profile_read(want, &data, &size)) {
        data = NULL;
        if (!ai_profile_read("default", &data, &size)) {
            ai_profile_peers();
            return;
        }
    }
    char *txt = (char *)tak_malloc(size + 1);
    if (!txt) { tak_free(data); return; }
    memcpy(txt, data, size);
    txt[size] = '\0';
    tak_free(data);
    int n_weights = 0, n_limits = 0;
    for (char *line = strtok(txt, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        while (*line == ' ' || *line == '\t') line++;
        if (line[0] == '/' || line[0] == '\0') continue;
        char cmd[16], name[40];
        float val;
        if (sscanf(line, "%15s %39s %f", cmd, name, &val) != 3) continue;
        int def = Units_FindDefByName(name);
        if (def < 0 || def >= AI_MAX_DEFS) continue;
        if (ai_stricmp(cmd, "weight") == 0) {
            if (val < 0.0f) val = 0.0f;
            if (val > 100.0f) val = 100.0f;
            g_ai_weight[def] = val;
            g_ai_listed[def] = 1;
            n_weights++;
        } else if (ai_stricmp(cmd, "limit") == 0) {
            g_ai_limit[def] = (int32_t)val;
            n_limits++;
        }
    }
    tak_free(txt);
    ai_profile_peers();
    fprintf(stderr, "AI profile: %d weights, %d limits\n",
            n_weights, n_limits);
}

/* What a type is over the water (A-013), worked out once a match: a transport
 * of walkers by sea or air, its maker, a yard (a structure that is one), its
 * builder, and a walker that puts up a yard or a walking maker (A-019). */
enum { AI_NAVAL_TRANSPORT = 1, AI_NAVAL_MAKER = 2, AI_NAVAL_YARD = 4,
       AI_NAVAL_YARD_BUILDER = 8, AI_NAVAL_WARSHIP = 16, AI_NAVAL_WARSHIP_MAKER = 32,
       AI_NAVAL_SHIPS_ONLY = 64, AI_NAVAL_SOURCE_BUILDER = 128 };
static uint8_t g_ai_def_naval[AI_MAX_DEFS];
static int     g_ai_naval_ready;

/* A mover whose class needs water under it. */
static int ai_def_is_ship(const UnitDef *d) {
    const GameWorld *world = World_Get();
    if (!d || !world || d->can_fly || !d->movement_class[0]) return 0;
    const MoveClassDef *mc = TAK_MoveInfo_Find(&world->moveinfo, d->movement_class);
    return mc && mc->min_water_depth > 0;
}

static void ai_naval_defs(void) {
    if (g_ai_naval_ready) return;
    g_ai_naval_ready = 1;
    memset(g_ai_def_naval, 0, sizeof(g_ai_def_naval));
    int defs = Units_GetDefCount();
    if (defs > AI_MAX_DEFS) defs = AI_MAX_DEFS;
    for (int i = 0; i < defs; i++) {
        const UnitDef *d = Units_GetDef(i);
        if (d && d->max_velocity > 0.0f && !d->commander &&
            (d->cap_flags & UNIT_CAP_TRANSPORT) && d->transport_capacity > 0 &&
            (d->can_fly || ai_def_is_ship(d)))
            g_ai_def_naval[i] |= AI_NAVAL_TRANSPORT;
        if (d && ai_def_is_ship(d) && d->num_weapons > 0 && !(d->cap_flags & UNIT_CAP_BUILDER))
            g_ai_def_naval[i] |= AI_NAVAL_WARSHIP;
    }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < defs; i++) {
            const UnitDef *d = Units_GetDef(i);
            if (!d || !(d->cap_flags & UNIT_CAP_BUILDER)) continue;
            int kids[32];
            int n = Units_GetBuildMenu(i, kids, 32);
            for (int k = 0; k < n; k++) {
                if (kids[k] < 0 || kids[k] >= AI_MAX_DEFS) continue;
                uint8_t f = g_ai_def_naval[kids[k]];
                if (pass == 0 && (f & AI_NAVAL_TRANSPORT)) {
                    g_ai_def_naval[i] |= AI_NAVAL_MAKER;
                    if (d->max_velocity <= 0.0f) g_ai_def_naval[i] |= AI_NAVAL_YARD;
                }
                if (pass == 1 && (f & AI_NAVAL_YARD))
                    g_ai_def_naval[i] |= AI_NAVAL_YARD_BUILDER;
                const UnitDef *kd = Units_GetDef(kids[k]);
                if (pass == 1 && d->max_velocity > 0.0f && kids[k] != i && kd &&
                    ((f & AI_NAVAL_YARD) || ((f & AI_NAVAL_MAKER) && kd->max_velocity > 0.0f)))
                    g_ai_def_naval[i] |= AI_NAVAL_SOURCE_BUILDER;
                if (pass == 0 && (f & AI_NAVAL_WARSHIP))
                    g_ai_def_naval[i] |= AI_NAVAL_WARSHIP_MAKER;
            }
            /* What it trains is all ships, so a seat done with the sea has
             * no training for it. */
            if (pass == 0) {
                int ships = 0, others = 0;
                for (int k = 0; k < n; k++) {
                    const UnitDef *kd = kids[k] >= 0 ? Units_GetDef(kids[k]) : NULL;
                    if (!kd || kd->max_velocity <= 0.0f) continue;
                    if (ai_def_is_ship(kd)) ships++;
                    else others++;
                }
                if (ships > 0 && others == 0) g_ai_def_naval[i] |= AI_NAVAL_SHIPS_ONLY;
            }
        }
    }
}

static int ai_naval_is(int def_idx, int flag) {
    ai_naval_defs();
    return def_idx >= 0 && def_idx < AI_MAX_DEFS && (g_ai_def_naval[def_idx] & flag);
}

/* The weight a seat prices and draws a type by. */
static float ai_weight_of(int player_id, int def_idx) {
    if (def_idx < 0 || def_idx >= AI_MAX_DEFS) return 50.0f;
    if (!g_ai_listed[def_idx] && player_id >= 0 && player_id <= TAK_MAX_PLAYERS &&
        !(g_ai_tactics_off[player_id] & TAK_AI_TACTIC_MIX))
        return g_ai_peer_weight[def_idx];
    return g_ai_weight[def_idx];
}

/* The thinking seat's units by type, counted once a think over the
 * slots it began with. A spawn makes it stale; later slots are scanned. */
typedef struct {
    const Unit *units;
    int live, on, check, mismatches, checks;
    int p, base, n;                  /* n = -1: stale */
    int pending_econ, pending_prod;
    int owned[AI_MAX_DEFS];
    int finished[AI_MAX_DEFS];
} AiCensus;
static AiCensus g_ai_census = { .on = 1, .n = -1 };

static int ai_def_is_mana_economy(const UnitDef *def);
static int ai_pending_is_production(const UnitDef *def);

/* The def a builder of the seat is on its way to raise, or -1. Its frame
 * goes up when it gets there (legacy:12063-12147), so until then the
 * seat counts the order as the frame. */
static int ai_on_way_def(const Unit *u) {
    return u->alive == UNIT_ALIVE_ACTIVE && u->cmd_kind == UNIT_CMD_BUILD &&
           u->build_held && u->build_target < 0 ? u->build_def : -1;
}

static int ai_census_ready(const Unit *units, int unit_count, int p) {
    AiCensus *c = &g_ai_census;
    if (!c->on || !c->live || units != c->units || p != c->p) return 0;
    if (unit_count < c->base) return 0;
    if (c->n < 0) {
        memset(c->owned, 0, sizeof(c->owned));
        memset(c->finished, 0, sizeof(c->finished));
        c->pending_econ = c->pending_prod = 0;
        for (int i = 0; i < c->base; i++) {
            const Unit *u = &units[i];
            if ((u->alive != UNIT_ALIVE_ACTIVE && u->alive != UNIT_ALIVE_TRANSPORTED) ||
                u->player_id != p) continue;
            if ((int)u->def_idx < AI_MAX_DEFS) {
                c->owned[u->def_idx]++;
                if (!u->under_construction) c->finished[u->def_idx]++;
            }
            int way = ai_on_way_def(u);
            if (way >= 0 && way < AI_MAX_DEFS) c->owned[way]++;
            /* What counts as under way stands on the map, as its scans read it. */
            if (way < 0 && (!u->under_construction || u->alive != UNIT_ALIVE_ACTIVE))
                continue;
            const UnitDef *d = Units_GetDef(way >= 0 ? way : u->def_idx);
            if (ai_def_is_mana_economy(d)) c->pending_econ = 1;
            if (ai_pending_is_production(d)) c->pending_prod = 1;
        }
        c->n = c->base;
    }
    return 1;
}

/* The scan every count was before the census, over units [from, n). A
 * unit aboard a ferry still counts: the original tallies the instances
 * that exist (docs/notes/2026-09-04-legacy-ai.md). */
static void ai_scan_owned(const Unit *units, int from, int unit_count,
                          int player_id, int def_idx, int *owned, int *finished) {
    for (int i = from; i < unit_count; i++) {
        if (units[i].alive != UNIT_ALIVE_ACTIVE &&
            units[i].alive != UNIT_ALIVE_TRANSPORTED) continue;
        if (units[i].player_id != player_id) continue;
        if (ai_on_way_def(&units[i]) == def_idx) (*owned)++;
        if ((int)units[i].def_idx != def_idx) continue;
        (*owned)++;
        if (!units[i].under_construction) (*finished)++;
    }
}

static void ai_census_verify(int same) {
    g_ai_census.checks++;
    if (!same) g_ai_census.mismatches++;
}

/* How many of a type the seat has, and how many of those are built. */
static void ai_owned_of(const Unit *units, int unit_count, int player_id,
                        int def_idx, int *owned, int *finished) {
    int n = 0, f = 0, from = 0;
    if (def_idx >= 0 && def_idx < AI_MAX_DEFS &&
        ai_census_ready(units, unit_count, player_id)) {
        n = g_ai_census.owned[def_idx];
        f = g_ai_census.finished[def_idx];
        from = g_ai_census.n;
    }
    ai_scan_owned(units, from, unit_count, player_id, def_idx, &n, &f);
    if (g_ai_census.check && from > 0) {
        int rn = 0, rf = 0;
        ai_scan_owned(units, 0, unit_count, player_id, def_idx, &rn, &rf);
        ai_census_verify(rn == n && rf == f);
    }
    *owned = n;
    *finished = f;
}

static int ai_count_owned(const Unit *units, int unit_count,
                          int player_id, int def_idx) {
    int n, f;
    ai_owned_of(units, unit_count, player_id, def_idx, &n, &f);
    return n;
}

static int ai_limit_allows(const Unit *units, int unit_count,
                           int player_id, int def_idx) {
    if (Units_TypeCapReached(player_id, def_idx)) return 0;
    if (def_idx < 0 || def_idx >= AI_MAX_DEFS) return 1;
    int32_t lim = g_ai_limit[def_idx];
    if (lim < 0) return 1;
    return ai_count_owned(units, unit_count, player_id, def_idx) < lim;
}

/* The stall test: income under spend, or level with an empty pool
 * (legacy:19933-19934). */
static int ai_player_stalling(const GameWorld *world, int player_id) {
    int32_t diff = Economy_GetIncome(&world->economy, player_id)
                 - Economy_GetSpend(&world->economy, player_id);
    return diff < 0 ||
           (diff == 0 && Economy_GetMana(&world->economy, player_id) <= 0);
}

static uint32_t g_ai_think_serial;

/* Every unit the seat has, the original's per-player count, counted once
 * a think for every seat. */
static int ai_units_of(int player_id) {
    static int counts[TAK_MAX_PLAYERS + 1];
    static uint32_t at_think;
    static int at_count = -1;
    static const Unit *at_units;
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (at_think != g_ai_think_serial || count != at_count || units != at_units) {
        memset(counts, 0, sizeof(counts));
        for (int i = 0; units && i < count; i++)
            if ((units[i].alive == UNIT_ALIVE_ACTIVE ||
                 units[i].alive == UNIT_ALIVE_TRANSPORTED) &&
                units[i].player_id <= TAK_MAX_PLAYERS)
                counts[units[i].player_id]++;
        at_think = g_ai_think_serial;
        at_count = count;
        at_units = units;
    }
    return player_id >= 0 && player_id <= TAK_MAX_PLAYERS ? counts[player_id] : 0;
}

/* The original's build score for one type (legacy:19944-20054): 1, or
 * 21 armed. A type with the FBI builder key and none in the yard adds
 * a band by what the seat owns against the profile limit, cut while
 * stalling (legacy:19951-19971, key at legacy:162955). First of a type
 * x4, second x2, a ship x3 (legacy:20033-20041), capped at 100. The
 * mana building rules are the economy goal's, and the brake on types
 * costing over 500 (legacy:19980) is not in. */
static int32_t ai_build_score(const Unit *units, int unit_count,
                              int player_id, int def_idx) {
    const UnitDef *d = Units_GetDef(def_idx);
    if (!d || d->is_feature) return 0;   /* legacy:20042 */
    int owned, finished;
    ai_owned_of(units, unit_count, player_id, def_idx, &owned, &finished);
    const GameWorld *world = World_Get();
    int32_t score = d->num_weapons > 0 ? 21 : 1;
    if ((d->cap_flags & UNIT_CAP_BUILDER) && owned == finished) {
        int stall = world ? ai_player_stalling(world, player_id) : 0;
        int32_t lim = (def_idx >= 0 && def_idx < AI_MAX_DEFS)
                    ? g_ai_limit[def_idx] : -1;
        if (lim < 3)               score += 15 / (stall ? 3 : 1);
        else if (lim / 4 >= owned) score += 30 / (stall + 1);
        else if (lim / 2 >= owned) score += 10 / (stall + 1);
        else                       score += 6 / (stall + 1);
    }
    if (owned == 0) score *= 4;
    else if (owned == 1) score *= 2;
    /* Only the ship classes give a minimum depth (legacy:163200). */
    if (world && d->movement_class[0]) {
        const MoveClassDef *mc = TAK_MoveInfo_Find(&world->moveinfo,
                                                   d->movement_class);
        if (mc && mc->min_water_depth > -1) score *= 3;
    }
    return score > 100 ? 100 : score;
}

/* What a draw weighs a type by: profile weight times build score over
 * 100 in whole numbers, so a low weight on a low score is never drawn
 * (legacy:21281-21294). */
static int32_t ai_desirability(const Unit *units, int unit_count,
                               int player_id, int def_idx) {
    int32_t w = (int32_t)ai_weight_of(player_id, def_idx);
    if (w <= 0) return 0;
    return w * ai_build_score(units, unit_count, player_id, def_idx) / 100;
}

int TAK_AI_ClampDifficulty(int difficulty) {
    if (difficulty < 0) return 0;
    if (difficulty > 3) return 3;
    return difficulty;
}

int TAK_AI_PursuitRadius(int sight_distance, int weapon_range, int difficulty) {
    static const int scale_pct[4] = { 50, 100, 150, 200 };
    int base = sight_distance > weapon_range ? sight_distance : weapon_range;
    if (base <= 0) return 0;
    difficulty = TAK_AI_ClampDifficulty(difficulty);
    return (base * scale_pct[difficulty] + 99) / 100;
}

static int ai_unit_is_monarch(const UnitDef *def) {
    if (!def) return 0;
    if (strstr(def->category, "Monarch")) return 1;
    if (strstr(def->unitname, "KING")) return 1;
    if (strstr(def->unitname, "QUEEN")) return 1;
    return 0;
}

static int ai_unit_can_fight_or_move(const Unit *u, const UnitDef *def) {
    if (!u || !def) return 0;
    if (u->alive != UNIT_ALIVE_ACTIVE) return 0;
    if (u->under_construction) return 0;
    return def->max_velocity > 0.0f ||
           def->num_weapons > 0 ||
           (def->cap_flags & UNIT_CAP_BUILDER);
}

static int ai_def_is_mana_economy(const UnitDef *def) {
    if (!def) return 0;
    if (ai_unit_is_monarch(def)) return 0;
    /* Nearly every TAK structure carries some mogrium storage (keeps
     * store 200, lodestones 1000), so raw mana fields can't classify a
     * building. A builder-capable structure's primary function is
     * production — treat only non-builders as economy buildings. */
    if (def->cap_flags & UNIT_CAP_BUILDER) return 0;
    /* A caster's mana pool is no lodestone: the original's mana building
     * is a structure on a sacred site (legacy:163237). */
    if (def->max_velocity > 0.0f) return 0;
    if (def->max_mana > 0 || def->mogrium_storage > 0 ||
        def->mana_recharge_per_sec > 0.0f ||
        def->mogrium_income_per_sec > 0.0f) {
        return 1;
    }
    if (strstr(def->unitname, "LODE") || strstr(def->unitname, "MANA"))
        return 1;
    return 0;
}

static int ai_scan_pending_econ(const Unit *units, int from, int unit_count,
                                int player_id) {
    for (int i = from; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != player_id) continue;
        int way = ai_on_way_def(u);
        if (way >= 0 && ai_def_is_mana_economy(Units_GetDef(way))) return 1;
        if (!u->under_construction) continue;
        if (ai_def_is_mana_economy(Units_GetDef(u->def_idx))) return 1;
    }
    return 0;
}

static int ai_player_has_pending_economy_build(const Unit *units,
                                               int unit_count,
                                               int player_id) {
    int from = 0, r = 0;
    if (ai_census_ready(units, unit_count, player_id)) {
        r = g_ai_census.pending_econ;
        from = g_ai_census.n;
    }
    if (!r) r = ai_scan_pending_econ(units, from, unit_count, player_id);
    if (g_ai_census.check && from > 0)
        ai_census_verify(r == ai_scan_pending_econ(units, 0, unit_count,
                                                   player_id));
    return r;
}

static int ai_def_is_combat_unit(const UnitDef *def) {
    if (!def) return 0;
    if (def->max_velocity <= 0.0f) return 0;
    if (def->num_weapons > 0) return 1;
    if (strstr(def->category, "ATTACK")) return 1;
    return 0;
}

/* A frame that holds back the next production structure. */
static int ai_pending_is_production(const UnitDef *def) {
    if (!def || ai_def_is_mana_economy(def)) return 0;
    if (def->max_velocity > 0.0f) return 0;
    return (def->cap_flags & UNIT_CAP_BUILDER) != 0;
}

static int ai_scan_pending_prod(const Unit *units, int from, int unit_count,
                                int player_id) {
    for (int i = from; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != player_id) continue;
        int way = ai_on_way_def(u);
        if (way >= 0 && ai_pending_is_production(Units_GetDef(way))) return 1;
        if (!u->under_construction) continue;
        if (ai_pending_is_production(Units_GetDef(u->def_idx))) return 1;
    }
    return 0;
}

static int ai_player_has_pending_production_structure(const Unit *units,
                                                      int unit_count,
                                                      int player_id) {
    int from = 0, r = 0;
    if (ai_census_ready(units, unit_count, player_id)) {
        r = g_ai_census.pending_prod;
        from = g_ai_census.n;
    }
    if (!r) r = ai_scan_pending_prod(units, from, unit_count, player_id);
    if (g_ai_census.check && from > 0)
        ai_census_verify(r == ai_scan_pending_prod(units, 0, unit_count,
                                                   player_id));
    return r;
}

static int ai_try_start_build_def(int actor_idx, int build_def);
static int ai_def_is_mobile_producer(int def_idx);

static int ai_try_start_economy_build(const Unit *units,
                                      int unit_count,
                                      int actor_idx,
                                      const UnitDef *actor_def) {
    if (!units || actor_idx < 0 || actor_idx >= unit_count || !actor_def)
        return 0;
    const Unit *actor = &units[actor_idx];
    if (!(actor_def->cap_flags & UNIT_CAP_BUILDER)) return 0;
    if (actor->cmd_kind == UNIT_CMD_BUILD || actor->build_target >= 0) return 0;
    if (ai_player_has_pending_economy_build(units, unit_count,
                                            actor->player_id)) {
        return 0;
    }

    int buildables[32];
    int n = Units_GetBuildables((int)actor->def_idx, buildables,
                                (int)(sizeof(buildables) / sizeof(buildables[0])));
    int build_def = -1;
    for (int i = 0; i < n; i++) {
        const UnitDef *bd = Units_GetDef(buildables[i]);
        if (!ai_def_is_mana_economy(bd)) continue;
        /* Yardmap-'S' buildings are sited on a sacred site instead of
         * scattered round the builder (legacy:21427). The expansion
         * pass below owns them. */
        if (bd->yardmap_sacred) continue;
        build_def = buildables[i];
        break;
    }
    if (build_def < 0) return 0;
    return ai_try_start_build_def(actor_idx, build_def);
}

/* Route checks one site search may spend, and how near a spot that
 * just failed one a candidate is passed by without spending another. */
#define AI_SITE_REACH_CHECKS 12
#define AI_SITE_SKIP_PX      48
/* Sacred pads one expansion pass may route check. */
#define AI_PAD_REACH_CHECKS  3
/* Draws of the original's placement and the route checks they may spend,
 * the lane our own floor keeps between buildings, how many sites short of
 * it a ring keeps as the last resort, and the pads and buildings a search
 * lists (A-014). */
#define AI_SITE_GRID_TRIES   30
#define AI_SITE_GRID_CHECKS  4
#define AI_SITE_GAP_PX       48
#define AI_SITE_CRAMPED      6
#define AI_SITE_PADS         64
#define AI_SITE_BUILDINGS    1024

static int ai_within(int32_t x, int32_t y, int32_t cx, int32_t cy, int32_t r);
static int ai_site_failed(int player_id, int32_t x, int32_t y, int now);
static void ai_remember_failed_site(int player_id, int32_t x, int32_t y,
                                    int now);

/* Whether the builder can walk to where it would work this site, by
 * the pathfinder on its own movement class, as the original checks
 * the site it chose before ordering the build (legacy:17327). The
 * route has to end inside the builder's working distance, because a
 * search that ran out of nodes hands back the way to its best cell. */
static int ai_site_route_end(const Unit *units, int actor_idx, int build_def,
                             int32_t x, int32_t y, int32_t *ex, int32_t *ey);

static int ai_site_reachable(const Unit *units, int actor_idx,
                             int build_def, int32_t x, int32_t y) {
    int32_t ex, ey;
    return ai_site_route_end(units, actor_idx, build_def, x, y, &ex, &ey);
}

/* And where its route ends, the builder's own spot when it needs none. */
static int ai_site_route_end(const Unit *units, int actor_idx, int build_def,
                             int32_t x, int32_t y, int32_t *ex, int32_t *ey) {
    const GameWorld *world = World_Get();
    const Unit *actor = &units[actor_idx];
    const UnitDef *ad = Units_GetDef((int)actor->def_idx);
    const UnitDef *bd = Units_GetDef(build_def);
    *ex = actor->world_x;
    *ey = actor->world_y;
    if (!world || !ad) return 1;
    /* A structure builds where it stands and a flyer goes straight. */
    if (ad->max_velocity <= 0.0f || ad->can_fly) return 1;
    TAK_PathQuery q;
    memset(&q, 0, sizeof(q));
    q.move_class = ad->movement_class[0]
                 ? TAK_MoveInfo_Find(&world->moveinfo, ad->movement_class)
                 : NULL;
    q.fallback_max_slope = ad->max_slope;
    q.player_id = actor->player_id;
    q.self_plus1 = actor_idx + 1;
    q.compress = 1;
    TAK_Path path;
    int n = TAK_PathPlanQuery(world, actor->world_x, actor->world_y,
                              x, y, &q, &path);
    if (n <= 0) return 0;
    if (n > TAK_PATH_MAX_WAYPOINTS) n = TAK_PATH_MAX_WAYPOINTS;
    int fx = (bd && bd->footprint_x > 0) ? bd->footprint_x : 2;
    int fz = (bd && bd->footprint_z > 0) ? bd->footprint_z : 2;
    int32_t reach = ad->build_distance > 0 ? ad->build_distance : 32;
    *ex = path.x[n - 1];
    *ey = path.y[n - 1];
    return ai_within(path.x[n - 1], path.y[n - 1], x, y,
                     (fx + fz) * 8 + 12 + reach);
}

/* The floor of the square root, in whole numbers for the simulation. */
static int32_t ai_isqrt(int64_t v) {
    if (v <= 0) return 0;
    int64_t r = 0, bit = (int64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return (int32_t)r;
}

/* Under A-019 a shore site is asked as the engine works it: from a point on
 * the builder's side clear of the footprint, within the half diagonal, 12 px
 * and its build distance (builder_in_reach, unit_set_build_goal_at). */
static int ai_shore_reachable(const Unit *units, int actor_idx, int build_def,
                              int32_t x, int32_t y) {
    const GameWorld *world = World_Get();
    const Unit *actor = &units[actor_idx];
    const UnitDef *ad = Units_GetDef((int)actor->def_idx);
    const UnitDef *bd = Units_GetDef(build_def);
    if (!world || !ad || !bd) return 0;
    if (ad->max_velocity <= 0.0f || ad->can_fly) return 1;
    int fx = bd->footprint_x > 0 ? bd->footprint_x : 1;
    int fz = bd->footprint_z > 0 ? bd->footprint_z : 1;
    int32_t back = ai_isqrt(64 * (int64_t)(fx * fx + fz * fz)) + 12;
    int32_t work = back + (ad->build_distance > 0 ? ad->build_distance : 32);
    int64_t vx = (int64_t)actor->world_x - x, vy = (int64_t)actor->world_y - y;
    int32_t len = ai_isqrt(vx * vx + vy * vy);
    if (len == 0) { vx = 0; vy = 1; len = 1; }
    int32_t gx = x + (int32_t)(vx * back / len), gy = y + (int32_t)(vy * back / len);
    for (int k = 0; k <= 8; k++) {
        int32_t r = back + 16 * k;
        int32_t px = x + (int32_t)(vx * r / len), py = y + (int32_t)(vy * r / len);
        if (Units_CanStandAt(actor_idx, px, py)) { gx = px; gy = py; break; }
    }
    TAK_PathQuery q;
    memset(&q, 0, sizeof(q));
    q.move_class = ad->movement_class[0]
                 ? TAK_MoveInfo_Find(&world->moveinfo, ad->movement_class) : NULL;
    q.fallback_max_slope = ad->max_slope;
    q.player_id = actor->player_id;
    q.self_plus1 = actor_idx + 1;
    q.compress = 1;
    TAK_Path path;
    int n = TAK_PathPlanQuery(world, actor->world_x, actor->world_y, gx, gy, &q, &path);
    if (n <= 0) return 0;
    if (n > TAK_PATH_MAX_WAYPOINTS) n = TAK_PATH_MAX_WAYPOINTS;
    return ai_within(path.x[n - 1], path.y[n - 1], x, y, work - 16);
}

/* The sites the seat's builders are on their way to. Nothing stands on
 * them yet, so a search reads them to keep a second builder off (ours,
 * the frame used to reserve the site). */
#define AI_ON_WAY_MAX 32
typedef struct AiOnWay {
    int      n;
    int      def[AI_ON_WAY_MAX];
    int32_t  x[AI_ON_WAY_MAX];
    int32_t  y[AI_ON_WAY_MAX];
} AiOnWay;

static void ai_on_way_read(const Unit *units, int unit_count, int p, AiOnWay *w) {
    w->n = 0;
    for (int i = 0; i < unit_count && w->n < AI_ON_WAY_MAX; i++) {
        if (units[i].player_id != p) continue;
        int def = ai_on_way_def(&units[i]);
        if (def < 0) continue;
        w->def[w->n] = def;
        w->x[w->n] = units[i].cmd_x;
        w->y[w->n] = units[i].cmd_y;
        w->n++;
    }
}

/* A building of def at (x, y) would overlap one the seat has on its way. */
static int ai_on_way_overlaps(const AiOnWay *w, int def, int32_t x, int32_t y) {
    const UnitDef *d = Units_GetDef(def);
    int32_t hw = (d && d->footprint_x > 0 ? d->footprint_x : 1) * 8;
    int32_t hh = (d && d->footprint_z > 0 ? d->footprint_z : 1) * 8;
    for (int k = 0; k < w->n; k++) {
        const UnitDef *o = Units_GetDef(w->def[k]);
        int32_t ow = (o && o->footprint_x > 0 ? o->footprint_x : 1) * 8;
        int32_t oh = (o && o->footprint_z > 0 ? o->footprint_z : 1) * 8;
        int32_t dx = x - w->x[k], dy = y - w->y[k];
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        if (dx < hw + ow && dy < hh + oh) return 1;
    }
    return 0;
}

/* Where a tower's site search starts and how far it keeps from the
 * seat's other towers, set for the length of one tower build. The
 * original keeps a list of its own defences and a query for the ones
 * within a range of a point (legacy:20985), and nothing in it calls the
 * query, so what is done with the knowledge here is ours (A-009). */
#define AI_TOWER_REACH_PX   384
#define AI_TOWER_SPACING_PX 160
static int     g_ai_site_for_tower;
static int     g_ai_site_at_home;
static int32_t g_ai_site_cx, g_ai_site_cy;
/* The seat whose kept monarch is searching for a site, or 0, and how far
 * from home it may build this think (A-017). */
static int     g_ai_site_kept;
static int32_t g_ai_site_reach = AI_MONARCH_BUILD_PX;

static int ai_def_is_tower(const UnitDef *def);

/* The seat's towers, listed once a site search and not once a
 * candidate. Nothing spawns during the search. */
static int g_ai_towers[TAK_MAX_UNITS];
static int g_ai_tower_n;

static void ai_list_own_towers(const Unit *units, int p) {
    int count = 0;
    (void)Units_GetActive(&count);
    g_ai_tower_n = 0;
    for (int i = 0; i < count; i++) {
        const Unit *t = &units[i];
        if (t->alive != UNIT_ALIVE_ACTIVE || t->player_id != p) continue;
        if (!ai_def_is_tower(Units_GetDef(t->def_idx))) continue;
        g_ai_towers[g_ai_tower_n++] = i;
    }
}

static int ai_near_own_tower(const Unit *units, const AiOnWay *on_way,
                             int32_t x, int32_t y) {
    for (int k = 0; k < g_ai_tower_n; k++) {
        const Unit *t = &units[g_ai_towers[k]];
        if (ai_within(x, y, t->world_x, t->world_y, AI_TOWER_SPACING_PX))
            return 1;
    }
    for (int k = 0; k < on_way->n; k++) {
        if (ai_def_is_tower(Units_GetDef(on_way->def[k])) &&
            ai_within(x, y, on_way->x[k], on_way->y[k], AI_TOWER_SPACING_PX))
            return 1;
    }
    return 0;
}

typedef struct AiSiteSearch {
    const Unit *units;
    int      actor_idx;
    int      build_def;
    int      now;
    int      checks;                  /* route checks left */
    int      bad_n;
    int32_t  bad_x[AI_SITE_REACH_CHECKS];
    int32_t  bad_y[AI_SITE_REACH_CHECKS];
    /* Cramped sites a ring passed by, nearest first, the last resort. */
    int      keep_cramped;
    int      cramped_n;
    int32_t  cramped_x[AI_SITE_CRAMPED];
    int32_t  cramped_y[AI_SITE_CRAMPED];
    /* The sacred pads and every building, as boxes, listed once a search. */
    int      pad_n;
    int32_t  pad[AI_SITE_PADS][4];
    int      spacing;
    AiOnWay  on_way;
} AiSiteSearch;

static int32_t g_ai_site_built[AI_SITE_BUILDINGS][4];
static int     g_ai_site_built_n;

static void ai_site_list_ground(AiSiteSearch *s, const GameWorld *world) {
    s->spacing = 1;
    for (int i = 0; world && world->features && i < world->feature_count &&
                    s->pad_n < AI_SITE_PADS; i++) {
        const FeatureDef *fd = Features_GetByIndex(world->features[i].global_idx);
        if (!fd || fd->sacred_site <= 0.0f) continue;
        int32_t *b = s->pad[s->pad_n++];
        b[0] = world->features[i].tile_x * 16;
        b[1] = world->features[i].tile_z * 16;
        b[2] = b[0] + (fd->footprint_x > 0 ? fd->footprint_x : 1) * 16;
        b[3] = b[1] + (fd->footprint_z > 0 ? fd->footprint_z : 1) * 16;
    }
    int count = 0;
    (void)Units_GetActive(&count);
    g_ai_site_built_n = 0;
    for (int i = 0; i < count && g_ai_site_built_n < AI_SITE_BUILDINGS; i++) {
        const Unit *o = &s->units[i];
        if (o->alive != UNIT_ALIVE_ACTIVE) continue;
        const UnitDef *od = Units_GetDef(o->def_idx);
        if (!od || od->is_feature || od->max_velocity > 0.0f) continue;
        int32_t *b = g_ai_site_built[g_ai_site_built_n++];
        b[0] = o->world_x;
        b[1] = o->world_y;
        b[2] = (od->footprint_x > 0 ? od->footprint_x : 2) * 8;
        b[3] = (od->footprint_z > 0 ? od->footprint_z : 2) * 8;
    }
    /* A site a builder of the seat is on its way to stands for its frame. */
    for (int k = 0; k < s->on_way.n && g_ai_site_built_n < AI_SITE_BUILDINGS; k++) {
        const UnitDef *od = Units_GetDef(s->on_way.def[k]);
        if (!od || od->max_velocity > 0.0f) continue;
        int32_t *b = g_ai_site_built[g_ai_site_built_n++];
        b[0] = s->on_way.x[k];
        b[1] = s->on_way.y[k];
        b[2] = (od->footprint_x > 0 ? od->footprint_x : 2) * 8;
        b[3] = (od->footprint_z > 0 ? od->footprint_z : 2) * 8;
    }
}

/* A footprint on a sacred pad, which the original's search turns down
 * (legacy:20394-20436). */
static int ai_site_on_pad(const AiSiteSearch *s, int32_t x, int32_t y, int32_t hx, int32_t hz) {
    for (int i = 0; i < s->pad_n; i++) {
        const int32_t *b = s->pad[i];
        if (x - hx < b[2] && x + hx > b[0] && y - hz < b[3] && y + hz > b[1]) return 1;
    }
    return 0;
}

/* A footprint within AI_SITE_GAP_PX of a building. The gap is ours, for
 * two small types that draw one square of the grid (A-014). */
static int ai_site_cramped(int32_t x, int32_t y, int32_t hx, int32_t hz) {
    for (int i = 0; i < g_ai_site_built_n; i++) {
        const int32_t *b = g_ai_site_built[i];
        if (abs(b[0] - x) < hx + b[2] + AI_SITE_GAP_PX &&
            abs(b[1] - y) < hz + b[3] + AI_SITE_GAP_PX) return 1;
    }
    return 0;
}

/* The route check on a site: 1 taken, 0 passed by. */
static int ai_site_route(AiSiteSearch *s, int32_t x, int32_t y,
                         int32_t *out_x, int32_t *out_y) {
    s->checks--;
    if (ai_site_reachable(s->units, s->actor_idx, s->build_def, x, y)) {
        *out_x = x;
        *out_y = y;
        return 1;
    }
    if (s->bad_n < AI_SITE_REACH_CHECKS) {
        s->bad_x[s->bad_n] = x;
        s->bad_y[s->bad_n] = y;
        s->bad_n++;
    }
    return 0;
}

/* One candidate: 1 taken, 0 passed by, -1 the search is spent. */
static int ai_site_try(AiSiteSearch *s, int32_t x, int32_t y,
                       int32_t *out_x, int32_t *out_y) {
    if (s->checks <= 0) return -1;
    /* A site no unit stands on, so a summons never waits on the army. */
    if (!Units_IsBuildSiteFree(s->build_def, x, y)) return 0;
    if (ai_on_way_overlaps(&s->on_way, s->build_def, x, y)) return 0;
    if (ai_site_failed(s->units[s->actor_idx].player_id, x, y, s->now))
        return 0;
    if (g_ai_site_for_tower && ai_near_own_tower(s->units, &s->on_way, x, y))
        return 0;
    if (g_ai_site_kept && !ai_monarch_ground(g_ai_site_kept, x, y, g_ai_site_reach))
        return 0;
    for (int i = 0; i < s->bad_n; i++) {
        if (ai_within(x, y, s->bad_x[i], s->bad_y[i], AI_SITE_SKIP_PX))
            return 0;
    }
    if (s->spacing) {
        const UnitDef *bd = Units_GetDef(s->build_def);
        int32_t hx = (bd && bd->footprint_x > 0 ? bd->footprint_x : 2) * 8;
        int32_t hz = (bd && bd->footprint_z > 0 ? bd->footprint_z : 2) * 8;
        if (ai_site_on_pad(s, x, y, hx, hz)) return 0;
        if (ai_site_cramped(x, y, hx, hz)) {
            if (s->keep_cramped && s->cramped_n < AI_SITE_CRAMPED) {
                s->cramped_x[s->cramped_n] = x;
                s->cramped_y[s->cramped_n] = y;
                s->cramped_n++;
            }
            return 0;
        }
    }
    return ai_site_route(s, x, y, out_x, out_y);
}

/* A number under n, 0 when n is under two, as the original draws. */
static uint32_t ai_rand_floor(int n) {
    return n < 2 ? 0u : ai_rand((uint32_t)n);
}

static int ai_floor16(int32_t v) {
    return (int)(v >= 0 ? v / 16 : -((-v + 15) / 16));
}

/* The seat's build grid (legacy:20283): squares pitch cells across, set
 * off by a fixed shift, drawn once a match and kept by the seed. A type
 * that floats has the wider one. */
typedef struct AiBuildGrid { int pitch_x, pitch_y, shift_x, shift_y, margin; } AiBuildGrid;

static uint32_t ai_grid_draw(uint32_t *r, int n) {
    *r = *r * 1664525u + 1013904223u;
    return n < 2 ? 0u : (*r >> 8) % (uint32_t)n;
}

static void ai_build_grid(const GameWorld *world, int p, int floats, AiBuildGrid *g) {
    uint32_t r = ((world ? world->cfg.seed : 0u) ^ 0x6A09E667u) * 0x9E3779B1u +
                 (uint32_t)p * 2u + (floats ? 1u : 0u);
    g->margin = floats ? 9 : 6;
    g->pitch_x = g->margin + 8 + (int)ai_grid_draw(&r, floats ? 20 : 10);
    g->pitch_y = g->margin + 8 + (int)ai_grid_draw(&r, 3);
    g->shift_x = (int)ai_grid_draw(&r, g->pitch_x) - g->pitch_x / 2;
    g->shift_y = (int)ai_grid_draw(&r, g->pitch_y) - g->pitch_y / 2;
}

/* A type with a water depth to keep, ships and what stands in the sea. */
static int ai_def_floats(const GameWorld *world, const UnitDef *d) {
    if (!d) return 0;
    if (world && d->movement_class[0]) {
        const MoveClassDef *mc = TAK_MoveInfo_Find(&world->moveinfo, d->movement_class);
        if (mc) return mc->min_water_depth > -1;
    }
    return d->min_water_depth > -1;
}

/* How far from its anchor a build goes up, in px: five times the class
 * the builder asks for, in cells (legacy:17409-17423). A mover 800, a
 * monarch's 560 (legacy:17353). A structure 560, the monarch's second of
 * a type 400 (legacy:17300-17307). */
static int32_t ai_site_radius(const Unit *units, int unit_count, int actor_idx,
                              const UnitDef *ad, const UnitDef *bd, int build_def) {
    if (bd && bd->max_velocity > 0.0f) return ad && ad->commander ? 560 : 800;
    if (ad && ad->commander &&
        ai_count_owned(units, unit_count, units[actor_idx].player_id, build_def) > 0)
        return 400;
    return 560;
}

/* The original's placement (legacy:20311): thirty draws round the anchor,
 * each snapped to a square of the seat's grid and set inside it so its
 * footprint leaves the margin to the next square. The route check is the
 * builder's own (legacy:17327). */
static int ai_grid_site(AiSiteSearch *s, int32_t ax, int32_t ay, int32_t radius,
                        int32_t *out_x, int32_t *out_y) {
    const GameWorld *world = World_Get();
    const UnitDef *bd = Units_GetDef(s->build_def);
    int fx = (bd && bd->footprint_x > 0) ? bd->footprint_x : 2;
    int fz = (bd && bd->footprint_z > 0) ? bd->footprint_z : 2;
    AiBuildGrid g;
    ai_build_grid(world, s->units[s->actor_idx].player_id, ai_def_floats(world, bd), &g);
    int32_t reach = radius + (g.pitch_x > g.pitch_y ? g.pitch_x : g.pitch_y) * 32;
    Terrain_BlockingBegin(world, ax - reach, ay - reach, ax + reach, ay + reach);
    int found = 0;
    for (int k = 0; k < AI_SITE_GRID_TRIES && !found; k++) {
        int32_t r = (int32_t)ai_rand_floor(radius);
        float a = (float)ai_rand(65536) * (6.2831855f / 65536.0f);
        int32_t px = ax - (int32_t)(tak_sinf(a) * (float)r);
        int32_t py = ay - (int32_t)(tak_cosf(a) * (float)r);
        int cx = ai_floor16(px - fx * 8 + 8), cy = ai_floor16(py - fz * 8 + 8);
        cx = cx / g.pitch_x * g.pitch_x + g.shift_x +
             (int)ai_rand_floor(g.pitch_x - fx - g.margin);
        cy = cy / g.pitch_y * g.pitch_y + g.shift_y +
             (int)ai_rand_floor(g.pitch_y - fz - g.margin);
        int t = ai_site_try(s, cx * 16 + fx * 8, cy * 16 + fz * 8, out_x, out_y);
        if (t < 0) break;
        found = t;
    }
    Terrain_BlockingEnd();
    return found;
}

/* A clear site for a build: the original's grid round home, or round the
 * builder when it is out past home. Where that finds nothing, a small map
 * or an island, an expanding ring round the builder, tile-aligned to 16 px
 * attr cells, takes the nearest site that leaves the gap, and failing that
 * the nearest there is, so the seat never stops building for want of room
 * (A-014). A site has to be clear, walkable to, and not one a builder of
 * this seat lately gave up on. */
static int ai_find_clear_site(const Unit *units, int actor_idx, int build_def,
                              int32_t *out_x, int32_t *out_y) {
    const UnitDef *bd = Units_GetDef(build_def);
    const UnitDef *ad = Units_GetDef((int)units[actor_idx].def_idx);
    const GameWorld *world = World_Get();
    int p = units[actor_idx].player_id;
    int32_t cx = units[actor_idx].world_x, cy = units[actor_idx].world_y;
    if (g_ai_site_for_tower || g_ai_site_at_home) { cx = g_ai_site_cx; cy = g_ai_site_cy; }
    int fx = (bd && bd->footprint_x > 0) ? bd->footprint_x : 2;
    int fz = (bd && bd->footprint_z > 0) ? bd->footprint_z : 2;
    int larger = fx > fz ? fx : fz;
    const int step = 16;
    int start_r = larger * 8 + step;
    const int max_r = 768;
    AiSiteSearch s;
    memset(&s, 0, sizeof(s));
    s.units = units;
    s.actor_idx = actor_idx;
    s.build_def = build_def;
    s.now = ai_clock(world);
    s.checks = AI_SITE_REACH_CHECKS;
    int unit_count = 0;
    (void)Units_GetActive(&unit_count);
    ai_on_way_read(units, unit_count, units[actor_idx].player_id, &s.on_way);
    if (g_ai_site_for_tower)
        ai_list_own_towers(units, p);
    if (!(g_ai_tactics_off[p] & TAK_AI_TACTIC_SPACING)) {
        ai_site_list_ground(&s, world);
        s.keep_cramped = 1;
        /* A tower has its own anchor and stays near it (A-009). */
        if (!g_ai_site_for_tower) {
            int count = 0;
            (void)Units_GetActive(&count);
            int32_t ax = cx, ay = cy;
            if (!g_ai_site_at_home && ai_home_known(p) && !ai_beyond_home(p, cx, cy))
                ai_home_point(p, &ax, &ay);
            s.checks = AI_SITE_GRID_CHECKS;
            s.keep_cramped = 0;
            if (ai_grid_site(&s, ax, ay,
                             ai_site_radius(units, count, actor_idx, ad, bd, build_def),
                             out_x, out_y))
                return 1;
            s.keep_cramped = 1;
            s.checks += AI_SITE_REACH_CHECKS - AI_SITE_GRID_CHECKS;
        }
    }
    /* Every footprint the rings can test, with a tile to spare for the
     * snap. */
    int reach = max_r + larger * 8 + 32;
    Terrain_BlockingBegin(world, cx - reach, cy - reach, cx + reach, cy + reach);
    int found = 0;
    for (int r = start_r; r <= max_r && !found; r += step) {
        int t = 0;
        for (int dx = -r; dx <= r && !t; dx += step) {
            if ((t = ai_site_try(&s, cx + dx, cy - r, out_x, out_y)) != 0) break;
            t = ai_site_try(&s, cx + dx, cy + r, out_x, out_y);
        }
        for (int dy = -r + step; dy <= r - step && !t; dy += step) {
            if ((t = ai_site_try(&s, cx - r, cy + dy, out_x, out_y)) != 0) break;
            t = ai_site_try(&s, cx + r, cy + dy, out_x, out_y);
        }
        if (t != 0) found = t;
    }
    Terrain_BlockingEnd();
    if (found > 0) return 1;
    for (int k = 0; k < s.cramped_n && s.checks > 0; k++) {
        if (ai_site_route(&s, s.cramped_x[k], s.cramped_y[k], out_x, out_y)) return 1;
    }
    return 0;
}

static int ai_trace(void);

/* Every build the AI starts: the order makes the census stale. 1 when
 * the builder took it. */
static int g_ai_last_begun_def = -1;
static int ai_begin_building(int actor_idx, int build_def,
                             int32_t x, int32_t y) {
    int took = Units_OrderBuild(actor_idx, build_def, x, y, 0, 0);
    g_ai_census.n = -1;
    g_ai_last_begun_def = build_def;
    return took;
}

/* A walking producer of the seat's under construction or on its way. */
static int ai_producer_pending(const Unit *units, int player_id) {
    int count = 0;
    (void)Units_GetActive(&count);
    for (int i = 0; i < count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != player_id) continue;
        int def = u->under_construction ? (int)u->def_idx : ai_on_way_def(u);
        if (def >= 0 && ai_def_is_mobile_producer(def)) return 1;
    }
    return 0;
}

/* Set when the last start was refused by the seat's mana, which ends
 * the look: the original draws once a think (legacy:17991-18010). */
static int g_ai_gate_refused;

static int ai_try_start_build_def(int actor_idx, int build_def) {
    const Unit *units = Units_GetActive(NULL);
    g_ai_gate_refused = 0;
    if (!units) return 0;
    if (ai_trace()) {
        const UnitDef *tb = Units_GetDef(build_def);
        fprintf(stderr, "AI: start build def %d %s by actor %d\n",
                build_def, tb ? tb->unitname : "?", actor_idx);
    }
    const Unit *actor = &units[actor_idx];
    if (build_def < 0) return 0;
    /* Factory production: a structure producing a mobile unit creates
     * it at its own build spot (legacy:9342+ QueryBuildInfo →
     * Unit_Create), never at a caller-chosen map placement site.
     * Units_BeginBuildingForUnit handles the in-yard spawn. */
    const UnitDef *bd = Units_GetDef(build_def);
    const UnitDef *ad = Units_GetDef((int)actor->def_idx);
    /* A starved seat holds back what earns no income: a factory trains
     * it down to 0.2333 of what the seat asks for (legacy:9392), a
     * walking builder starts it down to 0.7 (legacy:12127). */
    if (bd && ad) {
        const GameWorld *sw = World_Get();
        float share = sw ? Economy_GetShare(&sw->economy, actor->player_id) : 1.0f;
        int earns = bd->mogrium_income_per_sec >= 0.01f;
        int factory = ad->max_velocity <= 0.0f;
        g_ai_gate_refused = 1;
        if (!earns && share < (factory ? 0.23333333f : 0.7f))
            return 0;
        /* A walking producer is paced as a castle is, at 0.7 and one under
         * way at a time (legacy:17201, :17271-17290), A-018. */
        if (ai_def_is_mobile_producer(build_def) &&
            (share < 0.7f || ai_producer_pending(units, actor->player_id)))
            return 0;
        /* Below 0.7 a factory passes over a product dearer than 500, all
         * but one time in 2 + (cost - 500) / 300, while the seat owns fewer
         * than 30 to 59 units (legacy:18001-18010, the draw's bound computed
         * at 0x40dd73-0x40dd8b). */
        if (factory && share < 0.7f && bd->build_cost > 500 &&
            ai_rand((uint32_t)((bd->build_cost - 500) / 300 + 2)) != 0 &&
            ai_units_of(actor->player_id) < 30 + (int)ai_rand(30))
            return 0;
        g_ai_gate_refused = 0;
    }
    if (bd && ad && bd->max_velocity > 0.0f && ad->max_velocity <= 0.0f) {
        return ai_begin_building(actor_idx, build_def,
                                 actor->world_x, actor->world_y);
    }
    int32_t bx, by;
    if (!ai_find_clear_site(units, actor_idx, build_def, &bx, &by)) return 0;
    return ai_begin_building(actor_idx, build_def, bx, by);
}

/* Weighted-random pick over qualifying entries, the original's
 * reservoir draw in whole numbers (legacy:21300, the draw itself at
 * legacy:21338-21341), honoring profile limits; falls back to the
 * rest if the pick can't start, unless the seat's mana refused it. */
static int ai_try_start_build_from_list(int actor_idx,
                                        const int *buildables,
                                        int buildable_count,
                                        int (*predicate)(const UnitDef *)) {
    if (!buildables || buildable_count <= 0 || !predicate) return 0;
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    if (!units) return 0;
    int player_id = units[actor_idx].player_id;

    int pick = -1;
    int32_t total = 0;
    for (int i = 0; i < buildable_count; i++) {
        const UnitDef *bd = Units_GetDef(buildables[i]);
        if (!predicate(bd)) continue;
        if (!ai_limit_allows(units, unit_count, player_id, buildables[i]))
            continue;
        int32_t w = ai_desirability(units, unit_count, player_id,
                                    buildables[i]);
        if (w <= 0) continue;
        total += w;
        if ((int32_t)ai_rand((uint32_t)total) < w) pick = i;
    }
    if (pick >= 0 && ai_try_start_build_def(actor_idx, buildables[pick]))
        return 1;
    if (pick >= 0 && g_ai_gate_refused) return 0;
    for (int i = 0; i < buildable_count; i++) {
        if (i == pick) continue;
        const UnitDef *bd = Units_GetDef(buildables[i]);
        if (!predicate(bd)) continue;
        if (!ai_limit_allows(units, unit_count, player_id, buildables[i]))
            continue;
        if (ai_desirability(units, unit_count, player_id,
                            buildables[i]) <= 0) continue;
        if (ai_try_start_build_def(actor_idx, buildables[i])) return 1;
    }
    return 0;
}

/* TAK_AI_TRACE=1 logs build decisions to stderr. */
static int ai_trace(void) {
    static int v = -1;
    if (v < 0) v = getenv("TAK_AI_TRACE") ? 1 : 0;
    return v;
}

static int ai_try_start_production_structure_build(const Unit *units,
                                                   int unit_count,
                                                   int actor_idx,
                                                   const UnitDef *actor_def) {
    if (!units || actor_idx < 0 || actor_idx >= unit_count || !actor_def)
        return 0;
    const Unit *actor = &units[actor_idx];
    if (!(actor_def->cap_flags & UNIT_CAP_BUILDER)) return 0;
    if (actor->cmd_kind == UNIT_CMD_BUILD || actor->build_target >= 0) return 0;
    /* One structure frame at a time. A producer already standing is no
     * reason to stop: the original keeps adding producers up to the
     * profile's limit for the type (legacy:16254-16266), which the
     * candidate loop below checks. */
    if (ai_player_has_pending_production_structure(units, unit_count,
                                                   actor->player_id)) return 0;

    int buildables[32];
    int n = Units_GetBuildables((int)actor->def_idx, buildables,
                                (int)(sizeof(buildables) / sizeof(buildables[0])));
    /* A builder out past home puts its hall up at home (A-012). */
    int p = actor->player_id;
    int at_home = !(g_ai_tactics_off[p] & TAK_AI_TACTIC_EXPAND) &&
                  ai_beyond_home(p, actor->world_x, actor->world_y);
    if (at_home) {
        ai_home_point(p, &g_ai_site_cx, &g_ai_site_cy);
        g_ai_site_cx &= ~15;
        g_ai_site_cy &= ~15;
        g_ai_site_at_home = 1;
    }
    /* Every candidate in list order, not just the first: a site search
     * can fail for one structure and succeed for the next. Profile
     * limits and weights apply as for any build (legacy:19859). */
    int started = 0;
    for (int i = 0; i < n && !started; i++) {
        const UnitDef *bd = Units_GetDef(buildables[i]);
        if (!bd || ai_def_is_mana_economy(bd)) continue;
        if (!(bd->cap_flags & UNIT_CAP_BUILDER)) continue;
        int child_buildables[32];
        int cn = Units_GetBuildables(buildables[i], child_buildables,
                                     (int)(sizeof(child_buildables) / sizeof(child_buildables[0])));
        int produces_combat = 0;
        for (int c = 0; c < cn && !produces_combat; c++) {
            if (ai_def_is_combat_unit(Units_GetDef(child_buildables[c])))
                produces_combat = 1;
        }
        int allowed = ai_limit_allows(units, unit_count, p, buildables[i]);
        int32_t w = ai_desirability(units, unit_count, p, buildables[i]);
        if (ai_trace()) {
            fprintf(stderr, "AI: production candidate %s: children=%d combat=%d limit_ok=%d weight=%d\n",
                    bd->unitname, cn, produces_combat, allowed, (int)w);
        }
        if (!produces_combat || !allowed || w <= 0) continue;
        if (ai_try_start_build_def(actor_idx, buildables[i])) {
            if (ai_trace()) fprintf(stderr, "AI: started production structure %s\n", bd->unitname);
            started = 1;
        } else if (ai_trace()) {
            fprintf(stderr, "AI: could not site %s, trying the next\n", bd->unitname);
        }
    }
    g_ai_site_at_home = 0;
    return started;
}

/* What a producer's draw covers: the troops in its list and the
 * walking builders with them, never a monarch. The original draws over
 * every mobile type in the list (legacy:21300-21343), and its build
 * score is what makes a builder likely early and rare later. */
static int ai_def_is_trainable(const UnitDef *def) {
    if (!def || def->max_velocity <= 0.0f) return 0;
    if (def->commander || ai_unit_is_monarch(def)) return 0;
    return ai_def_is_combat_unit(def) ||
           (def->cap_flags & UNIT_CAP_BUILDER) != 0;
}

static int ai_try_start_combat_production(const Unit *units,
                                          int unit_count,
                                          int actor_idx,
                                          const UnitDef *actor_def) {
    if (!units || actor_idx < 0 || actor_idx >= unit_count || !actor_def)
        return 0;
    const Unit *actor = &units[actor_idx];
    if (!(actor_def->cap_flags & UNIT_CAP_BUILDER)) return 0;
    if (actor->under_construction) return 0;
    /* One order per producer. The original asks the producer's own
     * mission list and never the player (legacy:17992-17997), so a
     * seat with many producers starts many units a pass. */
    if (actor->cmd_kind == UNIT_CMD_BUILD || actor->build_target >= 0) return 0;

    int buildables[32];
    int n = Units_GetBuildables((int)actor->def_idx, buildables,
                                (int)(sizeof(buildables) / sizeof(buildables[0])));
    return ai_try_start_build_from_list(actor_idx, buildables, n,
                                        ai_def_is_trainable);
}

static int ai_ride_bound_for(int p, int32_t x, int32_t y);
static int ai_upgrading(int p, int i);
static int ai_upg_claims(int p, int32_t x, int32_t y);

/* A sacred pad this lodestone can take now, placed as the expansion
 * places it (legacy:21442): no mana building within 128 px, site clear,
 * and not one the seat remembers a builder failing to get to.
 * Only sacredsite features count, not the henge decor (legacy:20483). */
static int ai_pad_site(const GameWorld *world, const Unit *units,
                       int unit_count, int p, const AiOnWay *on_way,
                       int feature_idx, int lode_def,
                       int32_t *out_x, int32_t *out_y) {
    const FeatureDef *fd =
        Features_GetByIndex(world->features[feature_idx].global_idx);
    if (!fd || fd->sacred_site <= 0.0f) return 0;
    const UnitDef *ld = Units_GetDef(lode_def);
    int lfx = (ld && ld->footprint_x > 0) ? ld->footprint_x : 2;
    int lfz = (ld && ld->footprint_z > 0) ? ld->footprint_z : 2;
    int32_t wx = world->features[feature_idx].tile_x * 16 + lfx * 8;
    int32_t wy = world->features[feature_idx].tile_z * 16 + lfz * 8;
    static int near[AI_NEAR_CAP];
    int nn = Units_Candidates(wx - 128, wy - 128, wx + 128, wy + 128, near, AI_NEAR_CAP);
    for (int k = 0; k < (nn < 0 ? unit_count : nn); k++) {
        int u = nn < 0 ? k : near[k];
        if (u < 0 || u >= unit_count) continue;
        if (units[u].alive != UNIT_ALIVE_ACTIVE) continue;
        if (!ai_def_is_mana_economy(Units_GetDef(units[u].def_idx))) continue;
        int64_t dx = (int64_t)units[u].world_x - wx;
        int64_t dy = (int64_t)units[u].world_y - wy;
        if (dx * dx + dy * dy < 128 * 128) return 0;
    }
    for (int k = 0; k < on_way->n; k++) {
        if (ai_def_is_mana_economy(Units_GetDef(on_way->def[k])) &&
            ai_within(wx, wy, on_way->x[k], on_way->y[k], 128))
            return 0;
    }
    if (ai_site_failed(p, wx, wy, ai_clock(world))) return 0;
    if (ai_ride_bound_for(p, wx, wy) || ai_upg_claims(p, wx, wy)) return 0;
    /* A site the enemy is standing on in more strength than we are is
     * not one to send a builder to, and not a free one to plan on. The
     * original counts the enemies near a site against what it allows
     * before it goes (legacy:16680-16686). */
    if (AI_Influence_At(p, AI_INF_THREAT, wx, wy) >
        AI_Influence_At(p, AI_INF_PRESENCE, wx, wy)) return 0;
    /* A kept monarch takes a pad on its own ground with no enemy seen by. */
    if (g_ai_site_kept == p && (!ai_monarch_ground(p, wx, wy, g_ai_site_reach) ||
                                AI_Influence_At(p, AI_INF_THREAT, wx, wy) > 0)) return 0;
    if (!Units_IsBuildSiteClear(lode_def, wx, wy)) return 0;
    *out_x = wx;
    *out_y = wy;
    return 1;
}

/* Expansion (legacy:21427 → :20447): send an idle mobile builder to
 * the nearest sacred site that passes placement and build its
 * lodestone on the pad itself. A blocked pad is skipped, never built
 * beside, because off the pad it is invalid (legacy:20483). */
/* A builder bound for a pad rides when it is this far off by the crow's
 * road and a transport is free, and whatever the distance when it cannot
 * walk there. A ride it could walk has to save this much of the way
 * (A-016). */
#define AI_RIDE_FAR_PX   1536
#define AI_RIDE_SAVES_PX 512
static int ai_ride_start(const GameWorld *world, const Unit *units, int unit_count,
                         int builder, int32_t pad_x, int32_t pad_y, int walks, int now);

/* The first pad building in a builder's list, the one its sacred search
 * places, or -1. The yardmap picks the search, exactly as legacy
 * dispatches on the first yardmap code (legacy:21427). */
static int ai_pad_def_of(int builder_def) {
    int buildables[32];
    int n = Units_GetBuildables(builder_def, buildables, 32);
    for (int i = 0; i < n; i++) {
        const UnitDef *bd = Units_GetDef(buildables[i]);
        if (bd && bd->yardmap_sacred) return buildables[i];
    }
    return -1;
}

/* The builder that took the last pad, which may be another than the
 * one the step was asked of. */
static int g_ai_pad_taker = -1;

/* An idle walking builder of the seat that stands nearer the pad's middle
 * than the actor, walks there and would put up a pad building no dearer
 * than the actor's, or -1. Each of the original's builders looks for the
 * pad nearest itself (legacy:21427), so it, not the actor, takes the pad. */
#define AI_PAD_KEEPERS 16
static int ai_builder_free(const Unit *u, const UnitDef *def);
static int ai_in_ferry(int p, int i);
static int ai_riding(int p, int i);
static int ai_walks_to(const GameWorld *world, const MoveClassDef *mc, int slope,
                       int h, int32_t ax, int32_t ay, int32_t x, int32_t y);
static int ai_pad_keeper(const GameWorld *world, const Unit *units, int unit_count,
                         int actor_idx, int lode, int feature_idx) {
    const Unit *actor = &units[actor_idx];
    const FeatureDef *fd = Features_GetByIndex(world->features[feature_idx].global_idx);
    int32_t cx = world->features[feature_idx].tile_x * 16 + (fd && fd->footprint_x > 0 ? fd->footprint_x : 2) * 8;
    int32_t cy = world->features[feature_idx].tile_z * 16 + (fd && fd->footprint_z > 0 ? fd->footprint_z : 2) * 8;
    int64_t ax = (int64_t)actor->world_x - cx, ay = (int64_t)actor->world_y - cy;
    int64_t best_d2 = ax * ax + ay * ay;
    int p = actor->player_id, best = -1, seen = 0;
    int32_t cost = Units_GetDef(lode)->build_cost;
    for (int i = 0; i < unit_count && seen < AI_PAD_KEEPERS; i++) {
        const Unit *u = &units[i];
        if (i == actor_idx || u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p ||
            ai_held(world, i)) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!d || !(d->cap_flags & UNIT_CAP_BUILDER) || d->max_velocity <= 0.0f ||
            d->commander || ai_unit_is_monarch(d) || ai_def_is_ship(d) ||
            !ai_builder_free(u, d)) continue;
        if (ai_in_ferry(p, i) || ai_riding(p, i) || ai_upgrading(p, i)) continue;
        int kl = ai_pad_def_of((int)u->def_idx);
        if (kl < 0 || Units_GetDef(kl)->build_cost > cost) continue;
        seen++;
        int64_t dx = (int64_t)u->world_x - cx, dy = (int64_t)u->world_y - cy;
        if (dx * dx + dy * dy >= best_d2) continue;
        if (!ai_limit_allows(units, unit_count, p, kl)) continue;
        const MoveClassDef *mc = d->movement_class[0]
            ? TAK_MoveInfo_Find(&world->moveinfo, d->movement_class) : NULL;
        if (!d->can_fly && !ai_walks_to(world, mc, d->max_slope, i, u->world_x, u->world_y, cx, cy))
            continue;
        best = i;
        best_d2 = dx * dx + dy * dy;
    }
    return best;
}

static int ai_try_expand_to_sacred_site(const GameWorld *world,
                                        const Unit *units, int unit_count,
                                        int actor_idx,
                                        const UnitDef *actor_def) {
    if (!world || !actor_def) return 0;
    if (!(actor_def->cap_flags & UNIT_CAP_BUILDER)) return 0;
    if (actor_def->max_velocity <= 0.0f) return 0;
    const Unit *actor = &units[actor_idx];
    if (actor->cmd_kind == UNIT_CMD_BUILD || actor->build_target >= 0)
        return 0;

    int lode = ai_pad_def_of((int)actor->def_idx);
    if (lode < 0) return 0;
    if (!ai_limit_allows(units, unit_count, actor->player_id, lode)) return 0;
    AiOnWay on_way;
    ai_on_way_read(units, unit_count, actor->player_id, &on_way);
    g_ai_pad_taker = actor_idx;

    /* The nearest pad the builder can walk to (legacy:17327). One it
     * cannot is remembered as failed, which takes it off the plan's
     * count of free sites as well, and the next nearest is tried. */
    for (int tries = 0; tries < AI_PAD_REACH_CHECKS; tries++) {
        int64_t best_d2 = INT64_MAX;
        int32_t best_x = 0, best_y = 0;
        int best_i = -1;
        for (int i = 0; i < world->feature_count; i++) {
            int32_t wx, wy;
            if (!ai_pad_site(world, units, unit_count, actor->player_id, &on_way,
                             i, lode, &wx, &wy)) continue;
            int64_t dx = (int64_t)actor->world_x - wx;
            int64_t dy = (int64_t)actor->world_y - wy;
            int64_t d2 = dx * dx + dy * dy;
            if (d2 < best_d2) { best_d2 = d2; best_x = wx; best_y = wy; best_i = i; }
        }
        if (best_d2 == INT64_MAX) return 0;
        int k = ai_pad_keeper(world, units, unit_count, actor_idx, lode, best_i);
        if (k >= 0) {
            int kl = ai_pad_def_of((int)units[k].def_idx);
            int32_t kx, ky;
            if (ai_pad_site(world, units, unit_count, actor->player_id, &on_way,
                            best_i, kl, &kx, &ky) &&
                ai_site_reachable(units, k, kl, kx, ky)) {
                g_ai_pad_taker = k;
                return ai_begin_building(k, kl, kx, ky);
            }
        }
        int walks = ai_site_reachable(units, actor_idx, lode, best_x, best_y);
        if (walks && best_d2 <= (int64_t)AI_RIDE_FAR_PX * AI_RIDE_FAR_PX)
            return ai_begin_building(actor_idx, lode, best_x, best_y);
        if (ai_ride_start(world, units, unit_count, actor_idx, best_x, best_y, walks,
                          ai_clock(world))) return 1;
        if (walks) return ai_begin_building(actor_idx, lode, best_x, best_y);
        ai_remember_failed_site(actor->player_id, best_x, best_y, ai_clock(world));
    }
    return 0;
}

static int64_t ai_dist2_units(const Unit *a, const Unit *b) {
    int64_t dx = (int64_t)b->world_x - a->world_x;
    int64_t dy = (int64_t)b->world_y - a->world_y;
    return dx * dx + dy * dy;
}

/* ── Strategic layer ──────────────────────────────────────────────────
 *
 * One record per player slot. Bases are tracked for every open slot so
 * an AI can answer a hit on an ally's base; only AI slots act. */

/* A hit this close to the base counts as an attack on it, and units
 * this close to home answer it. Wave units further out keep going. */
#define AI_BASE_RADIUS    1280
#define AI_DEFEND_RADIUS  1536
/* A wave that never reaches its launch strength goes anyway on
 * this cadence, so a seat whose production has stopped still
 * presses. */
#define AI_WAVE_PATIENCE  1800
/* A base threat lapses this long after the last hit (60 Hz ticks). */
#define AI_THREAT_TTL     600
/* Engagement radius floor: 5 x range class cells x 16 px, class 10
 * for mobiles and 5 for builders (legacy:17400, :17428). A unit below
 * a quarter HP divides it by 5 with a 160 px floor (legacy:17705). */
#define AI_ENGAGE_MOBILE  800
#define AI_ENGAGE_BUILDER 400
#define AI_ENGAGE_HURT_MIN 160
/* Build sites a seat remembers failing at: how many, for how long
 * (60 Hz ticks), and how near one a new site may not be. */
#define AI_FAILED_SITES       16
#define AI_FAILED_SITE_TTL    3600
#define AI_FAILED_SITE_RADIUS 128

typedef struct AiPlayer {
    int      active;          /* AI slot */
    int      base_known;
    int32_t  base_x, base_y;
    /* Wave target (legacy:15365 pick, legacy:18250 march). */
    int      target_player;
    int      target_handle;
    uint32_t target_stable_id;
    int32_t  target_x, target_y;
    int      target_reachable;   /* a walker has a route to it */
    /* The enemy strength last seen around the target, which target it
     * was seen around and when. A wave that has been thrown back does
     * not forget what threw it the moment the fog closes. */
    int32_t  target_strength;
    uint32_t target_strength_id;
    int      target_strength_tick;   /* -1 = never seen */
    /* Last enemy that hit something at the base. */
    int      threat_player;
    int      threat_handle;
    uint32_t threat_stable_id;
    int32_t  threat_x, threat_y;
    int      threat_tick;     /* -1 = none */
    int      threat_pending;
    int      threat_from_map; /* read off the influence map, not a hit */
    /* The monarch's build think waits after it takes a hit (legacy:15092). */
    int      build_freeze_until;
    int      freeze_pending;
    /* Sites a builder gave up on or had no route to, each until its
     * tick, written round robin. */
    int32_t  fail_x[AI_FAILED_SITES];
    int32_t  fail_y[AI_FAILED_SITES];
    int      fail_until[AI_FAILED_SITES];
    int      fail_next;
    /* A cut off seat's armed ships last think, and until when it leaves
     * the sea alone after losing them all (A-015). */
    int      fleet_last;
    int      sea_lost_until;
} AiPlayer;

static AiPlayer g_ai_players[TAK_MAX_PLAYERS + 1];

/* Past the base's radius, where a builder needs cover. */
static int ai_beyond_home(int p, int32_t x, int32_t y) {
    const AiPlayer *ap = &g_ai_players[p];
    return ap->base_known && !ai_within(x, y, ap->base_x, ap->base_y, AI_BASE_RADIUS);
}

static void ai_home_point(int p, int32_t *x, int32_t *y) {
    *x = g_ai_players[p].base_x;
    *y = g_ai_players[p].base_y;
}

static int ai_home_known(int p) {
    return g_ai_players[p].base_known;
}

/* A kept monarch's ground: within reach of home and twice as near home as
 * any enemy's, or the heart of home on any map, where it stands to fight
 * (A-017). */
#define AI_MONARCH_GROUND_PX 1280
#define AI_MONARCH_CORE_PX   480

static int ai_monarch_ground(int p, int32_t x, int32_t y, int32_t reach) {
    const AiPlayer *ap = &g_ai_players[p];
    if (!ap->base_known) return 1;
    int64_t dx = (int64_t)x - ap->base_x, dy = (int64_t)y - ap->base_y;
    int64_t home = dx * dx + dy * dy;
    if (home <= (int64_t)AI_MONARCH_CORE_PX * AI_MONARCH_CORE_PX) return 1;
    if (home > (int64_t)reach * reach) return 0;
    const GameWorld *world = World_Get();
    for (int q = 1; q <= TAK_MAX_PLAYERS; q++) {
        const AiPlayer *e = &g_ai_players[q];
        if (q == p || !e->base_known || !ai_foe(p, q)) continue;
        /* A seat out of the game threatens nothing from its home. */
        if (world && (world->stats[q].eliminated || world->resigned[q])) continue;
        int64_t ex = (int64_t)x - e->base_x, ey = (int64_t)y - e->base_y;
        if (ex * ex + ey * ey < 4 * home) return 0;
    }
    return 1;
}

/* A monarch the game rides on, of a seat that keeps it home. */
static int ai_monarch_kept(const GameWorld *world, int p, const UnitDef *d) {
    return world && d && (d->commander || ai_unit_is_monarch(d)) &&
           !world->cfg.monarch_expendable && p >= 1 && p <= TAK_MAX_PLAYERS &&
           !(g_ai_tactics_off[p] & TAK_AI_TACTIC_MONARCH);
}

/* The longest any of a type's attacks reaches. */
static int32_t ai_def_reach(const UnitDef *d) {
    int32_t r = 0;
    for (int k = 0; d && k < d->num_weapons && k < 3; k++)
        if (d->weapons[k].range > r) r = d->weapons[k].range;
    return r;
}

/* A fight a kept monarch goes to: in its reach where it stands, at the
 * heart of home, or on its ground where we are as strong. Kept to the
 * heart, only the first two. */
static int g_ai_kept_heart;
static int ai_monarch_may_take(int p, const Unit *u, const UnitDef *d, const Unit *t) {
    if (ai_within(u->world_x, u->world_y, t->world_x, t->world_y, ai_def_reach(d)))
        return 1;
    if (!ai_monarch_ground(p, t->world_x, t->world_y,
                           g_ai_kept_heart ? AI_MONARCH_CORE_PX : AI_MONARCH_GROUND_PX))
        return 0;
    const AiPlayer *ap = &g_ai_players[p];
    if (ap->base_known &&
        ai_within(t->world_x, t->world_y, ap->base_x, ap->base_y, AI_MONARCH_CORE_PX))
        return 1;
    return AI_Influence_At(p, AI_INF_THREAT, t->world_x, t->world_y) <=
           AI_Influence_At(p, AI_INF_PRESENCE, t->world_x, t->world_y);
}

/* [from][to][0 = attack, 1 = march], read by tests. */
static int g_ai_orders[TAK_MAX_PLAYERS + 1][TAK_MAX_PLAYERS + 1][2];
static int g_ai_defence_orders[TAK_MAX_PLAYERS + 1];
static int g_ai_last_tick = -1;
static uint32_t g_ai_seed = 0x2A5F19C7u;

/* ── Groups ──────────────────────────────────────────────────────────
 *
 * The original gathers a seat's spare fighters into numbered groups,
 * each with its own members, launch threshold, target and mode, odd
 * ids from 21 for attack groups and from 51 for raid groups
 * (legacy:16187 forms them, legacy:18250 runs them). A seat here keeps
 * up to AI_GROUPS of them. A unit's group is kept by handle and
 * cleared when the handle is forgotten. */
#define AI_GROUPS     8
/* A seat that walks to its enemy keeps to these, and a save's first part
 * holds these. The rest are for a seat with waves at sea (A-013). */
#define AI_GROUPS_LAND 4
#define AI_MEMBER_CAP TAK_MAX_UNITS
/* The member table a save held before the pool grew to 8192. */
#define AI_SAVE_OLD_MEMBERS 2048u

/* A holding group stands on the ground it went out to (A-012). An escort
 * covers a builder bound for a sacred pad, as the original's spare
 * fighters go with its expedition (legacy:16320-16328). */
enum { AI_GROUP_FREE = 0, AI_GROUP_FORMING, AI_GROUP_MARCHING, AI_GROUP_HOLDING };
/* A ferry group rides a transport over water to its target (A-013). */
enum { AI_GROUP_ATTACK = 0, AI_GROUP_RAID, AI_GROUP_ESCORT, AI_GROUP_FERRY };

typedef struct AiGroup {
    int      mode;
    int      kind;
    int      launch;          /* members it went out with */
    int      target_player;
    int      target_handle;   /* -1 for a raid, which goes at a point */
    uint32_t target_stable_id;
    int32_t  target_x, target_y;
    int      formed_tick;
} AiGroup;

static AiGroup g_ai_groups[TAK_MAX_PLAYERS + 1][AI_GROUPS];
static int g_ai_counts[TAK_MAX_PLAYERS + 1][TAK_AI_COUNT_KINDS];
/* The tick a seat's first wave went ashore over water, -1 before. Read
 * by measuring runs only, like the counts. */
static int g_ai_first_landing[TAK_MAX_PLAYERS + 1];
static uint8_t g_ai_member[AI_MEMBER_CAP];      /* slot + 1, 0 for none */

/* An expedition is in the original's band from 2 (legacy:16187). */
static int ai_group_name(const AiGroup *g, int slot) {
    if (g->kind == AI_GROUP_ESCORT) return 2 + 2 * slot;
    return (g->kind == AI_GROUP_RAID ? 51 : 21) + 2 * slot;
}

/* Where each group of the seat thinking stands, its members and their
 * strength, read once a think by ai_groups_update. */
static int64_t g_ai_group_sx[AI_GROUPS], g_ai_group_sy[AI_GROUPS];
static int     g_ai_group_n[AI_GROUPS];
static int32_t g_ai_group_value[AI_GROUPS];

/* A group out in the field: marching or holding, not a raid or one
 * still crossing the water. */
static int ai_group_in_field(const AiGroup *g) {
    return (g->mode == AI_GROUP_MARCHING || g->mode == AI_GROUP_HOLDING) &&
           g->kind != AI_GROUP_RAID && g->kind != AI_GROUP_FERRY;
}

/* ── Over the water (A-013) ────────────────────────────────────────────
 * A seat cut off from its target by water builds a transport and carries
 * a wave over, one ferry at a time. Ours: the original never does. */
enum { AI_FERRY_NONE = 0, AI_FERRY_GATHER, AI_FERRY_LOADING, AI_FERRY_SAILING,
       AI_FERRY_LANDING };

typedef struct AiFerry {
    int      stage;
    int      slot;            /* the group aboard */
    int      transport;
    uint32_t transport_id;
    int32_t  pick_x, pick_y;  /* where the wave boards, and the water off it */
    int32_t  pick_sx, pick_sy;
    int32_t  land_x, land_y;  /* where it goes ashore, and the water off it */
    int32_t  sea_x, sea_y;
    int32_t  sail_x, sail_y;  /* where the ship was last sent on from */
    int      tick;            /* the stage began */
    int      tries;           /* landings ordered */
    int      cooldown_until;  /* no ferry before this tick */
    int      build_until;     /* no water build before this tick */
    int      aggro;           /* the transport's posture before it sailed */
    /* A builder riding to a pad instead of a wave: its handle and id, the
     * id 0 on a wave's ferry, and the pad (A-016). */
    int      rider;
    uint32_t rider_id;
    int32_t  ride_x, ride_y;
} AiFerry;
#define AI_FERRY_WORDS 19
/* Ferries a seat may run at once, and the walkers waiting at home that
 * call for each one past the first. The pauses are the seat's, kept on
 * its first ferry. */
#define AI_FERRIES         3
#define AI_FERRY_HOME_EACH 30

static AiFerry g_ai_ferry[TAK_MAX_PLAYERS + 1][AI_FERRIES];
/* What a ferry goes for, chosen afresh each think of a seat cut off. */
typedef struct AiFerryAim {
    int      handle, player;
    uint32_t id;
    int32_t  x, y, guard;
} AiFerryAim;
static AiFerryAim g_ai_ferry_aim[TAK_MAX_PLAYERS + 1];
/* Whether a transport is on its way for the seat that is thinking. */
static int g_ai_ferry_coming[TAK_MAX_PLAYERS + 1];
/* Whether the seat is cut off this think, read before anything asks. */
static int g_ai_cut_off[TAK_MAX_PLAYERS + 1];
/* The water by each seat's target, by ship and target (A-013). */
#define AI_SEA_CACHE 8
typedef struct AiSeaCache { int def; int32_t tx, ty, x, y; int ok; } AiSeaCache;
static AiSeaCache g_ai_sea[TAK_MAX_PLAYERS + 1][AI_SEA_CACHE];
static int g_ai_sea_next[TAK_MAX_PLAYERS + 1];

/* A seat's lodestone upgrade under way (A-020), what a pad it could not
 * raise the new one on, and readings of its unit count and losses every
 * 15 s that its calm is judged by. */
#define AI_UPG_SAMPLES 10
#define AI_UPG_BAD     4
typedef struct AiUpgrade {
    int32_t stage, tick;
    int32_t lode, lode_id, builder, builder_id;
    int32_t def, x, y, walk_x, walk_y;
    int32_t bad_x[AI_UPG_BAD], bad_y[AI_UPG_BAD], bad_next;
    int32_t next;
    int32_t at[AI_UPG_SAMPLES], units[AI_UPG_SAMPLES], losses[AI_UPG_SAMPLES];
} AiUpgrade;
#define AI_UPG_WORDS (13 + 2 * AI_UPG_BAD + 3 * AI_UPG_SAMPLES)
static AiUpgrade g_ai_upg[TAK_MAX_PLAYERS + 1];

static void ai_upg_clear(AiUpgrade *g) {
    memset(g, 0, sizeof(*g));
    g->lode = g->builder = -1;
    for (int k = 0; k < AI_UPG_BAD; k++) g->bad_x[k] = g->bad_y[k] = -1;
    for (int k = 0; k < AI_UPG_SAMPLES; k++) g->at[k] = -1;
}

static void ai_upg_words(const AiUpgrade *g, int32_t *w) {
    w[0] = g->stage;  w[1] = g->tick;   w[2] = g->lode;  w[3] = g->lode_id;
    w[4] = g->builder; w[5] = g->builder_id; w[6] = g->def; w[7] = g->x;
    w[8] = g->y;      w[9] = g->walk_x; w[10] = g->walk_y; w[11] = g->next;
    w[12] = g->bad_next;
    for (int k = 0; k < AI_UPG_BAD; k++) {
        w[13 + 2 * k] = g->bad_x[k];
        w[14 + 2 * k] = g->bad_y[k];
    }
    for (int k = 0; k < AI_UPG_SAMPLES; k++) {
        w[13 + 2 * AI_UPG_BAD + 3 * k] = g->at[k];
        w[14 + 2 * AI_UPG_BAD + 3 * k] = g->units[k];
        w[15 + 2 * AI_UPG_BAD + 3 * k] = g->losses[k];
    }
}

static void ai_upg_from_words(AiUpgrade *g, const int32_t *w) {
    g->stage = w[0];  g->tick = w[1];   g->lode = w[2];  g->lode_id = w[3];
    g->builder = w[4]; g->builder_id = w[5]; g->def = w[6]; g->x = w[7];
    g->y = w[8];      g->walk_x = w[9]; g->walk_y = w[10]; g->next = w[11];
    g->bad_next = w[12];
    for (int k = 0; k < AI_UPG_BAD; k++) {
        g->bad_x[k] = w[13 + 2 * k];
        g->bad_y[k] = w[14 + 2 * k];
    }
    for (int k = 0; k < AI_UPG_SAMPLES; k++) {
        g->at[k]     = w[13 + 2 * AI_UPG_BAD + 3 * k];
        g->units[k]  = w[14 + 2 * AI_UPG_BAD + 3 * k];
        g->losses[k] = w[15 + 2 * AI_UPG_BAD + 3 * k];
    }
}

static void ai_reset_state(void) {
    memset(g_ai_players, 0, sizeof(g_ai_players));
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) {
        g_ai_players[p].target_handle = -1;
        g_ai_players[p].target_reachable = 1;
        g_ai_players[p].threat_handle = -1;
        g_ai_players[p].threat_tick = -1;
        g_ai_players[p].target_strength_tick = -1;
    }
    memset(g_ai_orders, 0, sizeof(g_ai_orders));
    memset(g_ai_defence_orders, 0, sizeof(g_ai_defence_orders));
    memset(g_ai_tactics_off, 0, sizeof(g_ai_tactics_off));
    memset(g_ai_groups, 0, sizeof(g_ai_groups));
    memset(g_ai_member, 0, sizeof(g_ai_member));
    memset(g_ai_counts, 0, sizeof(g_ai_counts));
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) g_ai_first_landing[p] = -1;
    memset(g_ai_ferry, 0, sizeof(g_ai_ferry));
    memset(g_ai_ferry_coming, 0, sizeof(g_ai_ferry_coming));
    memset(g_ai_cut_off, 0, sizeof(g_ai_cut_off));
    memset(g_ai_sea, 0, sizeof(g_ai_sea));
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) {
        for (int k = 0; k < AI_FERRIES; k++) {
            g_ai_ferry[p][k].transport = -1;
            g_ai_ferry[p][k].rider = -1;
        }
        g_ai_ferry_aim[p].handle = -1;
    }
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) ai_upg_clear(&g_ai_upg[p]);
    g_ai_naval_ready = 0;
    g_ai_rng = g_ai_seed;     /* derived from the session seed */
    AI_Influence_Reset();
}

void TAK_AI_BeginMatch(uint32_t seed) {
    g_ai_seed = 0x2A5F19C7u ^ (seed * 0x9E3779B1u);
    ai_reset_state();
    g_ai_last_tick = -1;
}

/* The AI's share of the simulation hash. Its state is file static
 * here, so the composite in src/game/sim_hash.c calls in rather than
 * reaching across. Covers the generator, the last tick the AI ran, the
 * per player records and the order matrices.
 *
 * g_ai_last_tick is the one to watch. TAK_AI_TickSkirmish resets every
 * target, threat and order when the tick count did not climb, and
 * neither World_End nor Units_ClearInstances touches it, so a load that
 * does not restore the actual variable quietly amnesias the AI on its
 * first step. */
uint32_t TAK_SimHash_AI(uint32_t h) {
    h = TAK_HashU32(h, g_ai_rng);
    h = TAK_HashI32(h, g_ai_last_tick);
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) {
        const AiPlayer *a = &g_ai_players[p];
        h = TAK_HashI32(h, a->active);
        h = TAK_HashI32(h, a->base_known);
        h = TAK_HashI32(h, a->base_x);
        h = TAK_HashI32(h, a->base_y);
        h = TAK_HashI32(h, a->target_player);
        h = TAK_HashI32(h, a->target_handle);
        h = TAK_HashU32(h, a->target_stable_id);
        h = TAK_HashI32(h, a->target_x);
        h = TAK_HashI32(h, a->target_y);
        h = TAK_HashI32(h, a->threat_player);
        h = TAK_HashI32(h, a->threat_handle);
        h = TAK_HashU32(h, a->threat_stable_id);
        h = TAK_HashI32(h, a->threat_x);
        h = TAK_HashI32(h, a->threat_y);
        h = TAK_HashI32(h, a->threat_tick);
        h = TAK_HashI32(h, a->threat_pending);
        h = TAK_HashI32(h, a->threat_from_map);
        h = TAK_HashI32(h, a->build_freeze_until);
        h = TAK_HashI32(h, a->freeze_pending);
        h = TAK_HashI32(h, g_ai_defence_orders[p]);
        for (int q = 0; q <= TAK_MAX_PLAYERS; q++) {
            h = TAK_HashI32(h, g_ai_orders[p][q][0]);
            h = TAK_HashI32(h, g_ai_orders[p][q][1]);
        }
        h = TAK_HashI32(h, a->fail_next);
        for (int k = 0; k < AI_FAILED_SITES; k++) {
            h = TAK_HashI32(h, a->fail_x[k]);
            h = TAK_HashI32(h, a->fail_y[k]);
            h = TAK_HashI32(h, a->fail_until[k]);
        }
        h = TAK_HashI32(h, a->target_reachable);
        h = TAK_HashI32(h, a->target_strength);
        h = TAK_HashU32(h, a->target_strength_id);
        h = TAK_HashI32(h, a->target_strength_tick);
        for (int s = 0; s < AI_GROUPS; s++) {
            const AiGroup *g = &g_ai_groups[p][s];
            h = TAK_HashI32(h, g->mode);
            h = TAK_HashI32(h, g->kind);
            h = TAK_HashI32(h, g->launch);
            h = TAK_HashI32(h, g->target_player);
            h = TAK_HashI32(h, g->target_handle);
            h = TAK_HashU32(h, g->target_stable_id);
            h = TAK_HashI32(h, g->target_x);
            h = TAK_HashI32(h, g->target_y);
            h = TAK_HashI32(h, g->formed_tick);
        }
        h = TAK_HashI32(h, a->fleet_last);
        h = TAK_HashI32(h, a->sea_lost_until);
        for (int k = 0; k < AI_FERRIES; k++) {
            const AiFerry *f = &g_ai_ferry[p][k];
            h = TAK_HashI32(h, f->stage);
            h = TAK_HashI32(h, f->slot);
            h = TAK_HashI32(h, f->transport);
            h = TAK_HashU32(h, f->transport_id);
            h = TAK_HashI32(h, f->pick_x);
            h = TAK_HashI32(h, f->pick_y);
            h = TAK_HashI32(h, f->pick_sx);
            h = TAK_HashI32(h, f->pick_sy);
            h = TAK_HashI32(h, f->land_x);
            h = TAK_HashI32(h, f->land_y);
            h = TAK_HashI32(h, f->sea_x);
            h = TAK_HashI32(h, f->sea_y);
            h = TAK_HashI32(h, f->tick);
            h = TAK_HashI32(h, f->tries);
            h = TAK_HashI32(h, f->cooldown_until);
            h = TAK_HashI32(h, f->build_until);
            h = TAK_HashI32(h, f->aggro);
            h = TAK_HashI32(h, f->sail_x);
            h = TAK_HashI32(h, f->sail_y);
            h = TAK_HashI32(h, f->rider);
            h = TAK_HashU32(h, f->rider_id);
            h = TAK_HashI32(h, f->ride_x);
            h = TAK_HashI32(h, f->ride_y);
        }
        int32_t uw[AI_UPG_WORDS];
        ai_upg_words(&g_ai_upg[p], uw);
        for (int k = 0; k < AI_UPG_WORDS; k++) h = TAK_HashI32(h, uw[k]);
    }
    /* Membership, four handles to a word, over the slots in use: the
     * rest of the table is empty and the pool is large. */
    int live = 0;
    (void)Units_GetActive(&live);
    if (live < 0) live = 0;
    if (live > AI_MEMBER_CAP) live = AI_MEMBER_CAP;
    for (int i = 0; i < live; i += 4) {
        h = TAK_HashU32(h, (uint32_t)g_ai_member[i] |
                           ((uint32_t)g_ai_member[i + 1] << 8) |
                           ((uint32_t)g_ai_member[i + 2] << 16) |
                           ((uint32_t)g_ai_member[i + 3] << 24));
    }
    return h;
}

/* ── The AI in a save ────────────────────────────────────────────
 *
 * The same fields TAK_SimHash_AI covers, in the same order, written at
 * explicit widths through tak_bytes.h. Nothing here is a struct handed
 * to a write call, so the 32 bit Windows build, the wasm32 browser
 * build and the 64 bit builds all read each other's saves. */

#define AI_SAVE_PLAYER_FIELDS 19
#define AI_SAVE_PLAYERS       (TAK_MAX_PLAYERS + 1)
#define AI_SAVE_HEAD          8u
#define AI_SAVE_PER_PLAYER    ((AI_SAVE_PLAYER_FIELDS + 1) * 4u)
#define AI_SAVE_ORDERS        ((uint32_t)AI_SAVE_PLAYERS *                                (uint32_t)AI_SAVE_PLAYERS * 2u * 4u)
#define AI_SAVE_BYTES         (AI_SAVE_HEAD +                                (uint32_t)AI_SAVE_PLAYERS * AI_SAVE_PER_PLAYER +                                AI_SAVE_ORDERS)

/* The failed sites follow the order matrices, so a save from before
 * them is this one's prefix: fail_next, then x, y and until a site.
 * The wave target's reachability is the tail after those, so a save
 * from before it is a prefix of this one in the same way. */
#define AI_SAVE_FAIL_PER_PLAYER ((AI_FAILED_SITES * 3 + 1) * 4u)
#define AI_SAVE_FAIL_BYTES    (AI_SAVE_BYTES + (uint32_t)AI_SAVE_PLAYERS * AI_SAVE_FAIL_PER_PLAYER)
#define AI_SAVE_REACH_BYTES   (AI_SAVE_FAIL_BYTES + (uint32_t)AI_SAVE_PLAYERS * 4u)
/* And the strength last seen at the target, three words a seat. */
#define AI_SAVE_STRENGTH_BYTES (AI_SAVE_REACH_BYTES + (uint32_t)AI_SAVE_PLAYERS * 12u)
/* And the groups, nine words each, with who is in which. */
#define AI_SAVE_GROUPS_BYTES  (AI_SAVE_STRENGTH_BYTES + \
                               (uint32_t)AI_SAVE_PLAYERS * AI_GROUPS_LAND * 36u + \
                               (uint32_t)AI_MEMBER_CAP)
/* And each seat's first ferry. */
#define AI_SAVE_FERRY_BYTES   (AI_SAVE_GROUPS_BYTES + \
                               (uint32_t)AI_SAVE_PLAYERS * AI_FERRY_WORDS * 4u)
/* And its other ferries and the groups past the land's. A save from
 * before them has none. */
#define AI_SAVE_SEA_PER_SEAT  ((AI_FERRIES - 1) * AI_FERRY_WORDS * 4u + \
                               (AI_GROUPS - AI_GROUPS_LAND) * 36u + 2u * 4u + \
                               AI_FERRIES * 4u * 4u)
#define AI_SAVE_FULL_BYTES    (AI_SAVE_FERRY_BYTES + \
                               (uint32_t)AI_SAVE_PLAYERS * AI_SAVE_SEA_PER_SEAT)

/* And each seat's lodestone upgrade (A-020). */
#define AI_SAVE_UPGRADE_BYTES (AI_SAVE_FULL_BYTES + \
                               (uint32_t)AI_SAVE_PLAYERS * AI_UPG_WORDS * 4u)

unsigned int TAK_AI_StateBytes(void) { return (unsigned int)AI_SAVE_UPGRADE_BYTES; }
unsigned int TAK_AI_DebugStateBytesBeforeUpgrade(void) { return (unsigned int)AI_SAVE_FULL_BYTES; }
unsigned int TAK_AI_DebugStateBytesBeforeSea(void) { return (unsigned int)AI_SAVE_FERRY_BYTES; }

static void ai_save_group(uint8_t *p, const AiGroup *g) {
    tak_put_i32(p + 0,  g->mode);
    tak_put_i32(p + 4,  g->kind);
    tak_put_i32(p + 8,  g->launch);
    tak_put_i32(p + 12, g->target_player);
    tak_put_i32(p + 16, g->target_handle);
    tak_put_u32(p + 20, g->target_stable_id);
    tak_put_i32(p + 24, g->target_x);
    tak_put_i32(p + 28, g->target_y);
    tak_put_i32(p + 32, g->formed_tick);
}

static void ai_load_group(const uint8_t *p, AiGroup *g) {
    g->mode             = tak_get_i32(p + 0);
    g->kind             = tak_get_i32(p + 4);
    g->launch           = tak_get_i32(p + 8);
    g->target_player    = tak_get_i32(p + 12);
    g->target_handle    = tak_get_i32(p + 16);
    g->target_stable_id = tak_get_u32(p + 20);
    g->target_x         = tak_get_i32(p + 24);
    g->target_y         = tak_get_i32(p + 28);
    g->formed_tick      = tak_get_i32(p + 32);
}

static void ai_save_ferry(uint8_t *p, const AiFerry *f) {
    const int32_t w[AI_FERRY_WORDS] = {
        f->stage, f->slot, f->transport, (int32_t)f->transport_id,
        f->pick_x, f->pick_y, f->pick_sx, f->pick_sy,
        f->land_x, f->land_y, f->sea_x, f->sea_y,
        f->tick, f->tries, f->cooldown_until, f->build_until, f->aggro,
        f->sail_x, f->sail_y,
    };
    for (int k = 0; k < AI_FERRY_WORDS; k++) tak_put_i32(p + 4 * k, w[k]);
}

static void ai_load_ferry(const uint8_t *p, AiFerry *f) {
    int32_t w[AI_FERRY_WORDS];
    for (int k = 0; k < AI_FERRY_WORDS; k++) w[k] = tak_get_i32(p + 4 * k);
    f->stage = w[0];         f->slot = w[1];
    f->transport = w[2];     f->transport_id = (uint32_t)w[3];
    f->pick_x = w[4];        f->pick_y = w[5];
    f->pick_sx = w[6];       f->pick_sy = w[7];
    f->land_x = w[8];        f->land_y = w[9];
    f->sea_x = w[10];        f->sea_y = w[11];
    f->tick = w[12];         f->tries = w[13];
    f->cooldown_until = w[14]; f->build_until = w[15];
    f->aggro = w[16];
    f->sail_x = w[17];       f->sail_y = w[18];
}

void TAK_AI_SaveState(unsigned char *out) {
    if (!out) return;
    uint8_t *p = (uint8_t *)out;
    tak_put_u32(p + 0, g_ai_rng);
    tak_put_i32(p + 4, g_ai_last_tick);
    p += AI_SAVE_HEAD;
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        const AiPlayer *a = &g_ai_players[q];
        tak_put_i32(p + 0,  a->active);
        tak_put_i32(p + 4,  a->base_known);
        tak_put_i32(p + 8,  a->base_x);
        tak_put_i32(p + 12, a->base_y);
        tak_put_i32(p + 16, a->target_player);
        tak_put_i32(p + 20, a->target_handle);
        tak_put_u32(p + 24, a->target_stable_id);
        tak_put_i32(p + 28, a->target_x);
        tak_put_i32(p + 32, a->target_y);
        tak_put_i32(p + 36, a->threat_player);
        tak_put_i32(p + 40, a->threat_handle);
        tak_put_u32(p + 44, a->threat_stable_id);
        tak_put_i32(p + 48, a->threat_x);
        tak_put_i32(p + 52, a->threat_y);
        tak_put_i32(p + 56, a->threat_tick);
        tak_put_i32(p + 60, a->threat_pending);
        tak_put_i32(p + 64, a->threat_from_map);
        tak_put_i32(p + 68, a->build_freeze_until);
        tak_put_i32(p + 72, a->freeze_pending);
        tak_put_i32(p + 76, g_ai_defence_orders[q]);
        p += AI_SAVE_PER_PLAYER;
    }
    for (int from = 0; from < AI_SAVE_PLAYERS; from++) {
        for (int to = 0; to < AI_SAVE_PLAYERS; to++) {
            tak_put_i32(p + 0, g_ai_orders[from][to][0]);
            tak_put_i32(p + 4, g_ai_orders[from][to][1]);
            p += 8;
        }
    }
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        const AiPlayer *a = &g_ai_players[q];
        tak_put_i32(p, a->fail_next);
        p += 4;
        for (int k = 0; k < AI_FAILED_SITES; k++) {
            tak_put_i32(p + 0, a->fail_x[k]);
            tak_put_i32(p + 4, a->fail_y[k]);
            tak_put_i32(p + 8, a->fail_until[k]);
            p += 12;
        }
    }
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        tak_put_i32(p, g_ai_players[q].target_reachable);
        p += 4;
    }
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        const AiPlayer *a = &g_ai_players[q];
        tak_put_i32(p + 0, a->target_strength);
        tak_put_u32(p + 4, a->target_strength_id);
        tak_put_i32(p + 8, a->target_strength_tick);
        p += 12;
    }
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        for (int s = 0; s < AI_GROUPS_LAND; s++) {
            ai_save_group(p, &g_ai_groups[q][s]);
            p += 36;
        }
    }
    memcpy(p, g_ai_member, AI_MEMBER_CAP);
    p += AI_MEMBER_CAP;
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        ai_save_ferry(p, &g_ai_ferry[q][0]);
        p += AI_FERRY_WORDS * 4;
    }
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        for (int k = 1; k < AI_FERRIES; k++) {
            ai_save_ferry(p, &g_ai_ferry[q][k]);
            p += AI_FERRY_WORDS * 4;
        }
        for (int s = AI_GROUPS_LAND; s < AI_GROUPS; s++) {
            ai_save_group(p, &g_ai_groups[q][s]);
            p += 36;
        }
        tak_put_i32(p + 0, g_ai_players[q].fleet_last);
        tak_put_i32(p + 4, g_ai_players[q].sea_lost_until);
        p += 8;
        for (int k = 0; k < AI_FERRIES; k++) {
            tak_put_i32(p + 0, g_ai_ferry[q][k].rider);
            tak_put_u32(p + 4, g_ai_ferry[q][k].rider_id);
            tak_put_i32(p + 8, g_ai_ferry[q][k].ride_x);
            tak_put_i32(p + 12, g_ai_ferry[q][k].ride_y);
            p += 16;
        }
    }
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        int32_t uw[AI_UPG_WORDS];
        ai_upg_words(&g_ai_upg[q], uw);
        for (int k = 0; k < AI_UPG_WORDS; k++) tak_put_i32(p + 4 * k, uw[k]);
        p += AI_UPG_WORDS * 4;
    }
}

int TAK_AI_LoadState(const unsigned char *in, unsigned int len) {
    if (!in || len < AI_SAVE_BYTES) return -1;
    const uint8_t *p = (const uint8_t *)in;
    g_ai_rng = tak_get_u32(p + 0);
    g_ai_last_tick = tak_get_i32(p + 4);
    p += AI_SAVE_HEAD;
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        AiPlayer *a = &g_ai_players[q];
        a->active             = tak_get_i32(p + 0);
        a->base_known         = tak_get_i32(p + 4);
        a->base_x             = tak_get_i32(p + 8);
        a->base_y             = tak_get_i32(p + 12);
        a->target_player      = tak_get_i32(p + 16);
        a->target_handle      = tak_get_i32(p + 20);
        a->target_stable_id   = tak_get_u32(p + 24);
        a->target_x           = tak_get_i32(p + 28);
        a->target_y           = tak_get_i32(p + 32);
        a->threat_player      = tak_get_i32(p + 36);
        a->threat_handle      = tak_get_i32(p + 40);
        a->threat_stable_id   = tak_get_u32(p + 44);
        a->threat_x           = tak_get_i32(p + 48);
        a->threat_y           = tak_get_i32(p + 52);
        a->threat_tick        = tak_get_i32(p + 56);
        a->threat_pending     = tak_get_i32(p + 60);
        a->threat_from_map    = tak_get_i32(p + 64);
        a->build_freeze_until = tak_get_i32(p + 68);
        a->freeze_pending     = tak_get_i32(p + 72);
        g_ai_defence_orders[q] = tak_get_i32(p + 76);
        p += AI_SAVE_PER_PLAYER;
    }
    for (int from = 0; from < AI_SAVE_PLAYERS; from++) {
        for (int to = 0; to < AI_SAVE_PLAYERS; to++) {
            g_ai_orders[from][to][0] = tak_get_i32(p + 0);
            g_ai_orders[from][to][1] = tak_get_i32(p + 4);
            p += 8;
        }
    }
    /* A save from before the failed sites carries none. */
    int has_fails = len >= AI_SAVE_FAIL_BYTES;
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        AiPlayer *a = &g_ai_players[q];
        a->fail_next = 0;
        memset(a->fail_x, 0, sizeof(a->fail_x));
        memset(a->fail_y, 0, sizeof(a->fail_y));
        memset(a->fail_until, 0, sizeof(a->fail_until));
        if (!has_fails) continue;
        a->fail_next = tak_get_i32(p);
        p += 4;
        for (int k = 0; k < AI_FAILED_SITES; k++) {
            a->fail_x[k]     = tak_get_i32(p + 0);
            a->fail_y[k]     = tak_get_i32(p + 4);
            a->fail_until[k] = tak_get_i32(p + 8);
            p += 12;
        }
    }
    /* A save from before the reachability flag marched everywhere. */
    int has_reach = len >= AI_SAVE_REACH_BYTES;
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        if (!has_reach) { g_ai_players[q].target_reachable = 1; continue; }
        g_ai_players[q].target_reachable = tak_get_i32(p);
        p += 4;
    }
    /* A save from before the tactical layer has seen nothing yet. */
    int has_strength = len >= AI_SAVE_STRENGTH_BYTES;
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
        AiPlayer *a = &g_ai_players[q];
        a->target_strength = 0;
        a->target_strength_id = 0;
        a->target_strength_tick = -1;
        if (!has_strength) continue;
        a->target_strength      = tak_get_i32(p + 0);
        a->target_strength_id   = tak_get_u32(p + 4);
        a->target_strength_tick = tak_get_i32(p + 8);
        p += 12;
    }
    /* A save from before the groups has every fighter ungrouped, and
     * the next think gathers them again. */
    memset(g_ai_groups, 0, sizeof(g_ai_groups));
    memset(g_ai_member, 0, sizeof(g_ai_member));
    /* A save from before the 8192 unit pool holds 2048 members. */
    uint32_t groups_end = AI_SAVE_STRENGTH_BYTES +
                          (uint32_t)AI_SAVE_PLAYERS * AI_GROUPS_LAND * 36u;
    if (len >= groups_end + AI_SAVE_OLD_MEMBERS) {
        for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
            for (int s = 0; s < AI_GROUPS_LAND; s++) {
                ai_load_group(p, &g_ai_groups[q][s]);
                p += 36;
            }
        }
        uint32_t members = len - groups_end;
        if (members > AI_MEMBER_CAP) members = AI_MEMBER_CAP;
        memcpy(g_ai_member, p, members);
    }
    /* A save from before the ferries has none under way. */
    memset(g_ai_ferry, 0, sizeof(g_ai_ferry));
    for (int q = 0; q < AI_SAVE_PLAYERS; q++)
        for (int k = 0; k < AI_FERRIES; k++) {
            g_ai_ferry[q][k].transport = -1;
            g_ai_ferry[q][k].rider = -1;
        }
    if (len >= AI_SAVE_FERRY_BYTES) {
        const uint8_t *f8 = (const uint8_t *)in + AI_SAVE_GROUPS_BYTES;
        for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
            ai_load_ferry(f8, &g_ai_ferry[q][0]);
            f8 += AI_FERRY_WORDS * 4;
        }
    }
    if (len >= AI_SAVE_FULL_BYTES) {
        const uint8_t *f8 = (const uint8_t *)in + AI_SAVE_FERRY_BYTES;
        for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
            for (int k = 1; k < AI_FERRIES; k++) {
                ai_load_ferry(f8, &g_ai_ferry[q][k]);
                f8 += AI_FERRY_WORDS * 4;
            }
            for (int s = AI_GROUPS_LAND; s < AI_GROUPS; s++) {
                ai_load_group(f8, &g_ai_groups[q][s]);
                f8 += 36;
            }
            g_ai_players[q].fleet_last = tak_get_i32(f8 + 0);
            g_ai_players[q].sea_lost_until = tak_get_i32(f8 + 4);
            f8 += 8;
            for (int k = 0; k < AI_FERRIES; k++) {
                g_ai_ferry[q][k].rider = tak_get_i32(f8 + 0);
                g_ai_ferry[q][k].rider_id = tak_get_u32(f8 + 4);
                g_ai_ferry[q][k].ride_x = tak_get_i32(f8 + 8);
                g_ai_ferry[q][k].ride_y = tak_get_i32(f8 + 12);
                f8 += 16;
            }
        }
    }
    /* A save from before the upgrades has none under way and no readings. */
    for (int q = 0; q < AI_SAVE_PLAYERS; q++) ai_upg_clear(&g_ai_upg[q]);
    if (len >= AI_SAVE_UPGRADE_BYTES) {
        const uint8_t *u8 = (const uint8_t *)in + AI_SAVE_FULL_BYTES;
        for (int q = 0; q < AI_SAVE_PLAYERS; q++) {
            int32_t uw[AI_UPG_WORDS];
            for (int k = 0; k < AI_UPG_WORDS; k++) uw[k] = tak_get_i32(u8 + 4 * k);
            ai_upg_from_words(&g_ai_upg[q], uw);
            u8 += AI_UPG_WORDS * 4;
        }
    }
    /* The influence maps are rebuilt on the next think and are not in
     * the file. Dropping the stale ones keeps a load from planning
     * against ground it read a session ago. */
    AI_Influence_Reset();
    return 0;
}

/* The movement tests want one number for the AI's state. It is the
 * composite's AI share seeded on its own, so the repo keeps a single
 * simulation hash rather than a second one that can drift from it. */
unsigned int TAK_AI_DebugStateHash(void) {
    return (unsigned int)TAK_SimHash_AI(TAK_SIM_HASH_SEED);
}

int TAK_AI_DebugHostileOrders(int from_player, int to_player, int attacks_only) {
    if (from_player < 1 || from_player > TAK_MAX_PLAYERS) return 0;
    if (to_player < 1 || to_player > TAK_MAX_PLAYERS) return 0;
    int n = g_ai_orders[from_player][to_player][0];
    if (!attacks_only) n += g_ai_orders[from_player][to_player][1];
    return n;
}

int TAK_AI_DebugDefenceOrders(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return 0;
    return g_ai_defence_orders[player_id];
}

int TAK_AI_DebugAttackPlayer(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return 0;
    return g_ai_players[player_id].target_player;
}

int TAK_AI_DebugWaveTarget(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return -1;
    return g_ai_players[player_id].target_handle;
}

int TAK_AI_DebugWaveTargetReachable(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return 1;
    return g_ai_players[player_id].target_reachable;
}

/* Said for tests and the trace only: it is read off the plan each
 * think and decides nothing, so it is in neither the hash nor a save. */
static const char *g_ai_wave_reason[TAK_MAX_PLAYERS + 1];

void TAK_AI_DebugSetTactics(int player_id, int mask) {
    if (player_id < 0 || player_id > TAK_MAX_PLAYERS) return;
    g_ai_tactics_off[player_id] = TAK_AI_TACTIC_ALL & ~mask;
}

int TAK_AI_DebugFirstLanding(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return -1;
    return g_ai_first_landing[player_id];
}

int TAK_AI_DebugFerryAim(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return -1;
    return g_ai_ferry_aim[player_id].handle;
}

int TAK_AI_DebugFerryLanding(int player_id, int32_t *x, int32_t *y) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return 0;
    for (int k = 0; k < AI_FERRIES; k++) {
        const AiFerry *f = &g_ai_ferry[player_id][k];
        if (f->stage == AI_FERRY_NONE) continue;
        *x = f->land_x;
        *y = f->land_y;
        return 1;
    }
    return 0;
}

int TAK_AI_DebugOverWater(int handle, int32_t hx, int32_t hy, int32_t ex, int32_t ey) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    const GameWorld *world = World_Get();
    if (!units || !world || handle < 0 || handle >= count) return 0;
    const Unit *u = &units[handle];
    const UnitDef *d = Units_GetDef(u->def_idx);
    if (!d || d->can_fly || d->max_velocity <= 0.0f || !d->movement_class[0]) return 0;
    const MoveClassDef *mc = TAK_MoveInfo_Find(&world->moveinfo, d->movement_class);
    return TAK_PathGroundConnected(world, mc, (int)d->max_slope, u->world_x, u->world_y, ex, ey) &&
           !TAK_PathGroundConnected(world, mc, (int)d->max_slope, u->world_x, u->world_y, hx, hy);
}

int TAK_AI_DebugFerryStage(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return 0;
    for (int k = 0; k < AI_FERRIES; k++)
        if (g_ai_ferry[player_id][k].stage != AI_FERRY_NONE)
            return g_ai_ferry[player_id][k].stage;
    return 0;
}

int TAK_AI_DebugFerries(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return 0;
    int n = 0;
    for (int k = 0; k < AI_FERRIES; k++) n += g_ai_ferry[player_id][k].stage != AI_FERRY_NONE;
    return n;
}

const char *TAK_AI_DebugWaveReason(int player_id) {
    if (player_id < 0 || player_id > TAK_MAX_PLAYERS) return "";
    return g_ai_wave_reason[player_id] ? g_ai_wave_reason[player_id] : "";
}

int TAK_AI_DebugGroupOf(int handle) {
    if (handle < 0 || handle >= AI_MEMBER_CAP || !g_ai_member[handle]) return 0;
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (!units || handle >= count) return 0;
    int p = units[handle].player_id, slot = g_ai_member[handle] - 1;
    if (p < 0 || p > TAK_MAX_PLAYERS || slot >= AI_GROUPS) return 0;
    return ai_group_name(&g_ai_groups[p][slot], slot);
}

int TAK_AI_DebugCount(int player_id, int kind) {
    if (player_id < 0 || player_id > TAK_MAX_PLAYERS) return 0;
    if (kind < 0 || kind >= TAK_AI_COUNT_KINDS) return 0;
    return g_ai_counts[player_id][kind];
}

int TAK_AI_DebugGroupMode(int player_id, int group_name) {
    if (player_id < 0 || player_id > TAK_MAX_PLAYERS) return 0;
    for (int s = 0; s < AI_GROUPS; s++) {
        const AiGroup *g = &g_ai_groups[player_id][s];
        if (g->mode != AI_GROUP_FREE && ai_group_name(g, s) == group_name)
            return g->mode;
    }
    return 0;
}

void TAK_AI_DebugSetWaveTarget(int player_id, int handle) {
    if (player_id < 0 || player_id > TAK_MAX_PLAYERS) return;
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (!units || handle < 0 || handle >= count) return;
    AiPlayer *ap = &g_ai_players[player_id];
    ap->target_player = units[handle].player_id;
    ap->target_handle = handle;
    ap->target_stable_id = units[handle].stable_id;
    ap->target_x = units[handle].world_x;
    ap->target_y = units[handle].world_y;
    ap->target_reachable = 1;
}

/* A seat in the battle. A mission's seats are the ones its lines name,
 * whatever the lobby's slots say. */
static int ai_valid_player(const GameWorld *world, int p) {
    if (!world || p < 1 || p > TAK_MAX_PLAYERS) return 0;
    if (world->cfg.players[p - 1].kind != TAK_SLOT_CLOSED) return 1;
    return ai_on_mission(world) && p < TAK_MISSION_PLAYER_LINES &&
           world->mission.seats[p].present;
}

static int ai_players_allied(int a, int b) {
    if (a == b) return 0;
    int ta = Units_PlayerTeamId(a);
    int tb = Units_PlayerTeamId(b);
    return ta > 0 && ta == tb;
}

static int ai_within(int32_t x, int32_t y, int32_t cx, int32_t cy, int32_t r) {
    int64_t dx = (int64_t)x - cx;
    int64_t dy = (int64_t)y - cy;
    return dx * dx + dy * dy <= (int64_t)r * r;
}

/* Whether the seat still remembers failing at a site near this one. */
static int ai_site_failed(int player_id, int32_t x, int32_t y, int now) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return 0;
    const AiPlayer *ap = &g_ai_players[player_id];
    for (int k = 0; k < AI_FAILED_SITES; k++) {
        if (ap->fail_until[k] <= now) continue;
        if (ai_within(x, y, ap->fail_x[k], ap->fail_y[k],
                      AI_FAILED_SITE_RADIUS)) return 1;
    }
    return 0;
}

/* A site remembered already has its time renewed, so one bad spot
 * never fills the list. */
static void ai_remember_failed_site(int player_id, int32_t x, int32_t y,
                                    int now) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return;
    AiPlayer *ap = &g_ai_players[player_id];
    int slot = -1;
    for (int k = 0; k < AI_FAILED_SITES && slot < 0; k++) {
        if (ap->fail_until[k] > now &&
            ap->fail_x[k] == x && ap->fail_y[k] == y) slot = k;
    }
    if (slot < 0) {
        slot = (int)((uint32_t)ap->fail_next % AI_FAILED_SITES);
        ap->fail_next = (slot + 1) % AI_FAILED_SITES;
    }
    ap->fail_x[slot] = x;
    ap->fail_y[slot] = y;
    ap->fail_until[slot] = now + AI_FAILED_SITE_TTL;
}

void TAK_AI_DebugBuildGrid(int player_id, int floats, int *pitch_x, int *pitch_y,
                           int *shift_x, int *shift_y, int *margin) {
    AiBuildGrid g;
    ai_build_grid(World_Get(), player_id, floats, &g);
    *pitch_x = g.pitch_x;
    *pitch_y = g.pitch_y;
    *shift_x = g.shift_x;
    *shift_y = g.shift_y;
    *margin = g.margin;
}

int TAK_AI_DebugFindSite(int actor_idx, int build_def, int32_t *x, int32_t *y) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (!units || actor_idx < 0 || actor_idx >= count || !x || !y) return 0;
    return ai_find_clear_site(units, actor_idx, build_def, x, y);
}

int TAK_AI_DebugFailedSites(int player_id) {
    if (player_id < 1 || player_id > TAK_MAX_PLAYERS) return 0;
    const GameWorld *w = World_Get();
    int now = ai_clock(w);
    int n = 0;
    for (int k = 0; k < AI_FAILED_SITES; k++) {
        if (g_ai_players[player_id].fail_until[k] > now) n++;
    }
    return n;
}

/* Octagonal distance, the shape the original's target scorer uses. */
static int32_t ai_approx_dist(int64_t dx, int64_t dy) {
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    int64_t d = dx > dy ? dx + dy / 2 : dy + dx / 2;
    return d > INT32_MAX ? INT32_MAX : (int32_t)d;
}

static int ai_visible_to(const GameWorld *world, int p, const Unit *t) {
    /* The computer never picks a cloaked enemy (legacy:15401,
     * legacy:17732). */
    if (t->cloaked && (int)t->player_id != p) return 0;
    if (!world->cfg.line_of_sight) return 1;
    return Fog_IsVisibleForPlayer(world, p, t->world_x, t->world_y);
}

static int ai_def_is_mobile_combat(const UnitDef *def) {
    return def && !(def->cap_flags & UNIT_CAP_BUILDER) &&
           ai_def_is_combat_unit(def);
}

/* Home is the start position: the map datum the AI builds around.
 * Without one (mission maps) fall back to the monarch, then any
 * structure. */
/* A mission seat's home is among its buildings, as a campaign brain never
 * sends its builders to a start position (legacy:18774-18777): the one
 * that trains nearest the middle of them, else the nearest. Ours. */
static int ai_mission_home(const Unit *units, int unit_count, int p,
                           int32_t *x, int32_t *y) {
    int64_t sx = 0, sy = 0;
    int n = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p || u->under_construction ||
            !d || d->is_feature || d->max_velocity > 0.0f) continue;
        sx += u->world_x;
        sy += u->world_y;
        n++;
    }
    if (n == 0) return 0;
    int64_t cx = sx / n, cy = sy / n, best_d = 0;
    int best = -1, best_trains = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p || u->under_construction ||
            !d || d->is_feature || d->max_velocity > 0.0f) continue;
        int trains = (d->cap_flags & UNIT_CAP_BUILDER) != 0;
        int64_t dx = u->world_x - cx, dy = u->world_y - cy, d2 = dx * dx + dy * dy;
        if (best >= 0 && (trains < best_trains || (trains == best_trains && d2 >= best_d)))
            continue;
        best = i;
        best_trains = trains;
        best_d = d2;
    }
    *x = units[best].world_x;
    *y = units[best].world_y;
    return 1;
}

static void ai_update_bases(const GameWorld *world, const Unit *units,
                            int unit_count) {
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        AiPlayer *ap = &g_ai_players[p];
        ap->active = ai_seat_plays(world, p);
        if (!ai_valid_player(world, p)) { ap->base_known = 0; continue; }
        int found = ai_on_mission(world) &&
                    ai_mission_home(units, unit_count, p, &ap->base_x, &ap->base_y);
        for (int s = 0; s < world->num_start_positions && !found; s++) {
            const StartPos *sp = &world->start_positions[s];
            if (sp->player != p) continue;
            ap->base_x = sp->x * 16;
            ap->base_y = sp->z * 16;
            found = 1;
        }
        int structure = -1;
        for (int i = 0; i < unit_count && !found; i++) {
            const Unit *u = &units[i];
            if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
            const UnitDef *d = Units_GetDef(u->def_idx);
            if (!d) continue;
            if (ai_unit_is_monarch(d)) {
                ap->base_x = u->world_x;
                ap->base_y = u->world_y;
                found = 1;
            } else if (structure < 0 && d->max_velocity <= 0.0f) {
                structure = i;
            }
        }
        if (!found && structure >= 0) {
            ap->base_x = units[structure].world_x;
            ap->base_y = units[structure].world_y;
            found = 1;
        }
        ap->base_known = found;
    }
}

/* units.c reports every enemy hit here. A hit near the base becomes
 * the base threat. A hit on the monarch arms its build freeze and drops
 * its build (legacy:15087-15100). The rest waits for the next AI tick. */
void TAK_AI_ForgetUnit(int handle) {
    if (handle < 0) return;
    if (handle < AI_MEMBER_CAP) g_ai_member[handle] = 0;
    for (int p = 0; p <= TAK_MAX_PLAYERS; p++) {
        AiPlayer *ap = &g_ai_players[p];
        if (ap->target_handle == handle) {
            ap->target_handle = -1;
            ap->target_stable_id = 0;
        }
        if (ap->threat_handle == handle) {
            ap->threat_handle = -1;
            ap->threat_stable_id = 0;
            ap->threat_player = 0;
            ap->threat_tick = -1;
            ap->threat_from_map = 0;
        }
    }
}

void TAK_AI_NotifyDamage(int victim_handle, int shooter_handle) {
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    if (!units) return;
    if (victim_handle < 0 || victim_handle >= unit_count) return;
    if (shooter_handle < 0 || shooter_handle >= unit_count) return;
    const Unit *v = &units[victim_handle];
    const Unit *s = &units[shooter_handle];
    int p = v->player_id;
    if (p < 1 || p > TAK_MAX_PLAYERS) return;
    if (s->player_id < 1 || s->player_id > TAK_MAX_PLAYERS) return;
    if (!ai_foe(p, s->player_id)) return;
    AiPlayer *ap = &g_ai_players[p];
    const UnitDef *vd = Units_GetDef(v->def_idx);
    /* The seat is read from the world, never from a record an earlier
     * battle left behind. */
    const GameWorld *w = World_Get();
    int ai_seat = w && w->loaded && ai_seat_plays(w, p);
    if (ai_seat && vd && vd->commander) {
        ap->freeze_pending = 1;
        /* With the build dropped, the return fire that follows answers
         * the shooter (legacy:15113-15170). A monarch that would not
         * answer keeps building rather than stand idle. */
        if (v->cmd_kind == UNIT_CMD_BUILD && !ai_held(w, victim_handle) &&
            Units_CanAnswer(victim_handle, shooter_handle))
            Units_StopUnit(victim_handle);
    }
    if (!ap->base_known) return;
    if (!ai_within(v->world_x, v->world_y, ap->base_x, ap->base_y,
                   AI_BASE_RADIUS)) {
        return;
    }
    ap->threat_player = s->player_id;
    ap->threat_handle = shooter_handle;
    ap->threat_stable_id = s->stable_id;
    ap->threat_x = s->world_x;
    ap->threat_y = s->world_y;
    ap->threat_pending = 1;
}

/* units.c reports a mover that gave its order up. A build order's site
 * goes into the seat's list of failed sites. The seat is read from the
 * world, as it is for a hit. */
void TAK_AI_NotifyGiveUp(int handle) {
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    if (!units || handle < 0 || handle >= unit_count) return;
    const Unit *u = &units[handle];
    if (u->cmd_kind != UNIT_CMD_BUILD) return;
    int p = u->player_id;
    if (p < 1 || p > TAK_MAX_PLAYERS) return;
    const GameWorld *w = World_Get();
    if (!w || !w->loaded || !ai_seat_plays(w, p)) return;
    ai_remember_failed_site(p, u->cmd_x, u->cmd_y, ai_clock(w));
}

/* Map-driven threat (A-002): the most exposed cell, one where seen
 * enemy strength outweighs our presence and something of ours stands,
 * names the first seen enemy inside it. Refreshed while it lasts. */
static int ai_map_threat(const GameWorld *world, const Unit *units,
                         int unit_count, int p, int now) {
    AiPlayer *ap = &g_ai_players[p];
    int w, h;
    AI_Influence_Size(&w, &h);
    int32_t best = 0;
    int bcx = -1, bcy = -1;
    for (int cy = 0; cy < h; cy++) {
        for (int cx = 0; cx < w; cx++) {
            int32_t e = AI_Influence_Exposure(p, cx << AI_INF_CELL_SHIFT,
                                              cy << AI_INF_CELL_SHIFT);
            if (e > best) { best = e; bcx = cx; bcy = cy; }
        }
    }
    if (bcx < 0) return 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *t = &units[i];
        if (t->alive != UNIT_ALIVE_ACTIVE) continue;
        if (!ai_valid_player(world, t->player_id)) continue;
        if (!ai_foe(p, t->player_id)) continue;
        int cx, cy;
        if (!AI_Influence_CellOf(t->world_x, t->world_y, &cx, &cy)) continue;
        if (cx != bcx || cy != bcy) continue;
        if (!ai_visible_to(world, p, t)) continue;
        ap->threat_player = t->player_id;
        ap->threat_handle = i;
        ap->threat_stable_id = t->stable_id;
        ap->threat_x = t->world_x;
        ap->threat_y = t->world_y;
        ap->threat_tick = now;
        ap->threat_from_map = 1;
        return 1;
    }
    return 0;
}

/* A reported hit becomes the live threat, which lapses after the TTL
 * or with its attacker. Runs for every open seat, so an AI ally sees a
 * hit on a human's base too. */
static void ai_promote_threat(const GameWorld *world, const Unit *units,
                              int unit_count, int p, int now) {
    AiPlayer *ap = &g_ai_players[p];
    if (ap->threat_pending) {
        ap->threat_tick = now;
        ap->threat_pending = 0;
        ap->threat_from_map = 0;
    }
    if (ap->threat_tick < 0) return;
    int h = ap->threat_handle;
    int live = h >= 0 && h < unit_count &&
               units[h].alive == UNIT_ALIVE_ACTIVE &&
               units[h].stable_id == ap->threat_stable_id &&
               ai_foe(p, units[h].player_id);
    if (!live || now - ap->threat_tick > AI_THREAT_TTL) {
        ap->threat_tick = -1;
        ap->threat_handle = -1;
        ap->threat_player = 0;
        ap->threat_from_map = 0;
    } else if (ai_visible_to(world, p, &units[h])) {
        ap->threat_x = units[h].world_x;
        ap->threat_y = units[h].world_y;
    }
}

static void ai_update_threat(const GameWorld *world, const Unit *units,
                             int unit_count, int p, int now) {
    AiPlayer *ap = &g_ai_players[p];
    ai_promote_threat(world, units, unit_count, p, now);
    /* A hit outranks the map, a lapsed or map-born threat follows it. */
    if (ap->threat_tick < 0 || ap->threat_from_map) {
        ai_map_threat(world, units, unit_count, p, now);
    }
}

/* Own threat first. With none, an ally's (the original only exempts
 * allies from targeting, legacy:15365, it has no help rule). */
static const AiPlayer *ai_effective_threat(const GameWorld *world, int p,
                                           int *out_is_allied) {
    *out_is_allied = 0;
    if (g_ai_players[p].threat_tick >= 0) return &g_ai_players[p];
    for (int q = 1; q <= TAK_MAX_PLAYERS; q++) {
        if (!ai_valid_player(world, q) || !ai_players_allied(p, q)) continue;
        if (g_ai_players[q].threat_tick < 0) continue;
        *out_is_allied = 1;
        return &g_ai_players[q];
    }
    return NULL;
}

/* Movement classes one pick asks about (A-005). */
#define AI_WAVE_PROBERS 4

/* Whether a unit's own ground reaches a spot, off the cached
 * connected ground rather than a search (legacy:15473, legacy:18385,
 * A-005). Terrain only, and yes wherever it cannot be sure. */
static int ai_unit_ground_reaches(const Unit *u, const UnitDef *d,
                                  int32_t x, int32_t y) {
    const GameWorld *world = World_Get();
    if (!world || !u || !d) return 1;
    if (d->can_fly || d->max_velocity <= 0.0f) return 1;
    const MoveClassDef *mc = d->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo,
                                               d->movement_class)
                           : NULL;
    return TAK_PathGroundConnected(world, mc, d->max_slope,
                                   u->world_x, u->world_y, x, y);
}

/* A spot some walker of the seat reaches, asked one walker a
 * movement class because they do not share ground (A-005). With
 * no walkers nothing marches and the answer is yes. */
static int ai_wave_route_ok(const Unit *units, const int *probers,
                            int n_probers, int32_t x, int32_t y) {
    if (n_probers <= 0) return 1;
    for (int k = 0; k < n_probers; k++) {
        const Unit *u = &units[probers[k]];
        if (ai_unit_ground_reaches(u, Units_GetDef((int)u->def_idx),
                                   x, y)) return 1;
    }
    return 0;
}

/* One walking fighter per movement class, as the original asks the
 * attacker it is scoring for (A-005). */
static void ai_add_prober(const Unit *units, int i, const UnitDef *ud,
                          int *probers, int *n_probers) {
    if (*n_probers >= AI_WAVE_PROBERS || ud->can_fly || ud->max_velocity <= 0.0f)
        return;
    for (int k = 0; k < *n_probers; k++) {
        const UnitDef *pd = Units_GetDef((int)units[probers[k]].def_idx);
        if (pd && pd->max_slope == ud->max_slope &&
            ai_stricmp(pd->movement_class, ud->movement_class) == 0) return;
    }
    probers[(*n_probers)++] = i;
}

/* The original's target scorer (legacy:15365) from a centre and a
 * reference point: every unit of every non-allied player is scored
 * INT_MAX over two randomly smoothed distances, then divided for being
 * unseen (2..20), unarmed (2..10), unfinished (1..3), immobile (1..3)
 * and for its owner's small share of the world's units (1..20). Best
 * reachable score wins: the original takes a candidate only when the
 * pathfinder answers for the attacker (legacy:15473), so a target the
 * army cannot walk to never raises the best. With nothing reachable
 * the best of the rest is given with *reachable 0, -1 with no enemy. */
static int ai_walker_reaches(const GameWorld *world, const Unit *units, int i,
                             const UnitDef *def, const Unit *t);

static int ai_score_targets(const GameWorld *world, const Unit *units,
                            int unit_count, int p, int32_t cx, int32_t cy,
                            int32_t rx, int32_t ry, const int *probers,
                            int n_probers, int *reachable) {
    int counts[TAK_MAX_PLAYERS + 1] = { 0 };
    int total = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE) continue;
        if (u->player_id >= 1 && u->player_id <= TAK_MAX_PLAYERS) {
            counts[u->player_id]++;
            total++;
        }
    }
    int best = -1;
    int32_t best_score = 0;
    int alt = -1;
    int32_t alt_score = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *t = &units[i];
        if (t->alive != UNIT_ALIVE_ACTIVE) continue;
        int q = t->player_id;
        if (!ai_valid_player(world, q) || !ai_foe(p, q)) continue;
        const UnitDef *td = Units_GetDef(t->def_idx);
        if (!td) continue;
        /* A wall scores nothing (legacy:20042). */
        if (td->is_feature) continue;
        uint32_t d1 = (uint32_t)ai_approx_dist((int64_t)t->world_x - cx,
                                               (int64_t)t->world_y - cy);
        uint32_t d2 = (uint32_t)ai_approx_dist((int64_t)t->world_x - rx,
                                               (int64_t)t->world_y - ry);
        int32_t a = (int32_t)((ai_rand(d1 / 8) + ai_rand(d1 / 8)) / 4) + 1;
        int32_t b = (int32_t)((ai_rand(d2 / 2) + ai_rand(d2 / 2)) / 4) + 1;
        int32_t score = (INT32_MAX / a) / b;
        if (!ai_visible_to(world, p, t))
            score /= (int32_t)(ai_rand(10) + 1 + ai_rand(10));
        if (td->num_weapons <= 0)
            score /= (int32_t)(ai_rand(5) + 1 + ai_rand(5));
        if (t->under_construction)
            score /= (int32_t)(ai_rand(3) + 1);
        if (td->max_velocity <= 0.0f)
            score /= (int32_t)(ai_rand(3) + 1);
        int share = total / (counts[q] < 20 ? 20 : counts[q]);
        if (share > 20) share = 20;
        score /= (int32_t)(ai_rand((uint32_t)share) + 1);
        /* A-002: tilt toward cells where the enemy is weak and
         * valuable, a quarter to four times the original's score. */
        int32_t tilt = AI_Influence_Weakness(p, t->world_x, t->world_y) / 8;
        if (tilt < -6) tilt = -6;
        if (tilt > 24) tilt = 24;
        int64_t tilted = (int64_t)score * (8 + tilt) / 8;
        score = tilted > INT32_MAX ? INT32_MAX : (int32_t)tilted;
        if (score > alt_score) { alt_score = score; alt = i; }
        if (score <= best_score) continue;
        if (!ai_wave_route_ok(units, probers, n_probers,
                              t->world_x, t->world_y)) continue;
        if (n_probers > 0) {
            int any = 0;
            for (int k = 0; k < n_probers && !any; k++)
                any = ai_walker_reaches(world, units, probers[k],
                                        Units_GetDef(units[probers[k]].def_idx), t);
            if (!any) continue;
        }
        best_score = score;
        best = i;
    }
    *reachable = 1;
    if (best < 0) { best = alt; *reachable = 0; }
    return best;
}

/* The seat's wave target, scored from the centre of its fighters and one
 * drawn at random. With nothing reachable the best of the rest is kept
 * for the seat's flyers and the walkers hold (A-005). */
static void ai_pick_wave_target(const GameWorld *world, const Unit *units,
                                int unit_count, int p) {
    AiPlayer *ap = &g_ai_players[p];
    int64_t sx = 0, sy = 0;
    int mine = 0;
    int probers[AI_WAVE_PROBERS];
    int n_probers = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE) continue;
        if (u->player_id != p || u->under_construction) continue;
        const UnitDef *ud = Units_GetDef(u->def_idx);
        if (!ai_def_is_mobile_combat(ud)) continue;
        ai_add_prober(units, i, ud, probers, &n_probers);
        sx += u->world_x;
        sy += u->world_y;
        mine++;
    }
    int32_t cx = ap->base_x, cy = ap->base_y;
    int32_t rx = ap->base_x, ry = ap->base_y;
    if (mine > 0) {
        cx = (int32_t)(sx / mine);
        cy = (int32_t)(sy / mine);
        /* The second distance runs from one random member. */
        int pick = (int)ai_rand((uint32_t)mine);
        for (int i = 0; i < unit_count; i++) {
            const Unit *u = &units[i];
            if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
            if (u->under_construction) continue;
            if (!ai_def_is_mobile_combat(Units_GetDef(u->def_idx))) continue;
            if (pick-- == 0) { rx = u->world_x; ry = u->world_y; break; }
        }
    }
    int reachable = 1;
    int best = ai_score_targets(world, units, unit_count, p, cx, cy, rx, ry,
                                probers, n_probers, &reachable);
    if (best < 0) {
        ap->target_player = 0;
        ap->target_handle = -1;
        ap->target_reachable = 1;
        return;
    }
    ap->target_player = units[best].player_id;
    ap->target_handle = best;
    ap->target_stable_id = units[best].stable_id;
    ap->target_x = units[best].world_x;
    ap->target_y = units[best].world_y;
    ap->target_reachable = reachable;
    if (ai_trace()) {
        fprintf(stderr, "AI %d: wave target player %d unit %d at (%d,%d)"
                " reachable %d\n",
                p, ap->target_player, best, ap->target_x, ap->target_y,
                reachable);
    }
}

/* A live target is kept and its position followed. The original
 * re-picks 1 pass in 250 (legacy:18250) but every new group picks
 * afresh; with one wave target per player, 1 tick in 30 keeps waves
 * rotating between enemies. */
static void ai_update_wave_target(const GameWorld *world, const Unit *units,
                                  int unit_count, int p) {
    AiPlayer *ap = &g_ai_players[p];
    int h = ap->target_handle;
    int live = h >= 0 && h < unit_count &&
               units[h].alive == UNIT_ALIVE_ACTIVE &&
               units[h].stable_id == ap->target_stable_id &&
               ai_foe(p, units[h].player_id);
    if (live && ai_rand(30) != 0) {
        ap->target_x = units[h].world_x;
        ap->target_y = units[h].world_y;
        return;
    }
    ai_pick_wave_target(world, units, unit_count, p);
}

static int32_t ai_engage_radius(const Unit *u, const UnitDef *def) {
    int32_t reach = def->sight_distance;
    for (int w = 0; w < def->num_weapons; w++) {
        if (def->weapons[w].range > reach) reach = def->weapons[w].range;
    }
    int32_t r = (def->cap_flags & UNIT_CAP_BUILDER) ? AI_ENGAGE_BUILDER
                                                     : AI_ENGAGE_MOBILE;
    if (u->max_health > 0 && u->health < u->max_health / 4) {
        r /= 5;
        if (r < AI_ENGAGE_HURT_MIN) r = AI_ENGAGE_HURT_MIN;
    }
    return reach + r;
}

static void ai_count_order(int from, int to, int kind) {
    if (from < 1 || from > TAK_MAX_PLAYERS) return;
    if (to < 1 || to > TAK_MAX_PLAYERS) return;
    g_ai_orders[from][to][kind]++;
}

/* Whether a unit of class mc fits on the ground at (x, y), off the planner's
 * clearance map and so with no pass over the features. */
static int ai_class_fits(const GameWorld *world, const MoveClassDef *mc, const UnitDef *d,
                         int32_t x, int32_t y) {
    int fx = mc && mc->footprint_x > 0 ? mc->footprint_x : d->footprint_x > 0 ? d->footprint_x : 2;
    int tx = (int)(x >> 4) - fx / 2, ty = (int)(y >> 4) - fx / 2;
    if (tx < 0 || ty < 0) return 0;
    return TAK_PathClearanceAt(world, mc, d->max_slope, tx, ty) >= fx;
}

/* The longest a melee blow lands, as units.c caps it. */
#define AI_MELEE_REACH_PX 40

/* Whether walker i could come within its weapons' reach of a target, by
 * ground it can walk. The original takes no target it has no route to in
 * reach of (legacy:15461-15473), and one ordered at a boat or over the
 * water never stands to be gathered for a crossing. */
static int ai_walker_reaches(const GameWorld *world, const Unit *units, int i,
                             const UnitDef *def, const Unit *t) {
    const UnitDef *td = Units_GetDef(t->def_idx);
    if (!world || !td || def->can_fly || def->max_velocity <= 0.0f || ai_def_is_ship(def))
        return 1;
    const Unit *u = &units[i];
    const MoveClassDef *mc = def->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo, def->movement_class) : NULL;
    /* A target on what the walker cannot stand on, a mage on the water or a
     * yard, is no ground to walk to, whatever the nearest ground joins. */
    if (!td->can_fly && !ai_def_is_ship(td) && Units_CanStandAt(i, t->world_x, t->world_y) &&
        TAK_PathGroundConnected(world, mc, def->max_slope, u->world_x, u->world_y,
                                t->world_x, t->world_y)) return 1;
    int32_t range = 32;
    for (int k = 0; k < def->num_weapons; k++) {
        int32_t wr = def->weapons[k].range;
        if (wr > AI_MELEE_REACH_PX && Units_WeaponIsMelee((int)u->def_idx, k))
            wr = AI_MELEE_REACH_PX;
        if (wr > range) range = wr;
    }
    /* A building is hit at its edge. */
    if (td->max_velocity <= 0.0f)
        range += (td->footprint_x > td->footprint_z ? td->footprint_x : td->footprint_z) * 8;
    /* It already reaches from where it stands. */
    if (ai_within(u->world_x, u->world_y, t->world_x, t->world_y, range)) return 1;
    static const int8_t dirs[8][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 },
                                       { -1, 0 }, { -1, -1 }, { 0, -1 }, { 1, -1 } };
    for (int ring = 0; ring < 2; ring++) {
        /* Diagonals run long by the root of two, so a third off them. */
        int32_t r = ring == 0 ? range * 2 / 3 : range / 3;
        for (int k = 0; k < 8; k++) {
            int32_t px = t->world_x + dirs[k][0] * r, py = t->world_y + dirs[k][1] * r;
            if (!ai_class_fits(world, mc, def, px, py)) continue;
            if (TAK_PathGroundConnected(world, mc, def->max_slope, u->world_x, u->world_y, px, py))
                return 1;
        }
    }
    return 0;
}

/* Combat think (legacy:17624): a unit with no fight on its hands takes
 * the nearest seen enemy inside max(sight, range) plus its engagement
 * radius, as a fight on its leash. Marching units divert too, which is
 * ours. One holding fire takes none (legacy:181894). */
static int ai_engage_nearby(const GameWorld *world, const Unit *units,
                            int unit_count, int actor_idx,
                            const UnitDef *def) {
    const Unit *u = &units[actor_idx];
    if (u->cmd_kind != UNIT_CMD_NONE && u->cmd_kind != UNIT_CMD_MOVE) return 0;
    if (u->aggro_mode == UNIT_AGGRO_PASSIVE) return 0;
    int32_t r = ai_engage_radius(u, def);
    int kept = ai_monarch_kept(world, u->player_id, def);
    int64_t best_d2 = (int64_t)r * r + 1;
    int best = -1;
    /* Only the units the grid has near; the lower slot wins a tie, as
     * the scan in slot order had it. */
    static int near[AI_NEAR_CAP];
    int nn = Units_Candidates(u->world_x - r, u->world_y - r, u->world_x + r,
                              u->world_y + r, near, AI_NEAR_CAP);
    for (int k = 0; k < (nn < 0 ? unit_count : nn); k++) {
        int i = nn < 0 ? k : near[k];
        if (i < 0 || i >= unit_count) continue;
        const Unit *t = &units[i];
        if (i == actor_idx || t->alive != UNIT_ALIVE_ACTIVE) continue;
        if (!ai_valid_player(world, t->player_id)) continue;
        if (!ai_foe(u->player_id, t->player_id)) continue;
        int64_t d2 = ai_dist2_units(u, t);
        if (d2 > best_d2 || (d2 == best_d2 && i > best)) continue;
        if (d2 == best_d2 && best >= 0 && i == best) continue;
        if (!ai_visible_to(world, u->player_id, t)) continue;
        if (!Units_CanAttackTarget(actor_idx, i)) continue;
        if (!Units_FightMayTake(actor_idx, i)) continue;
        if (kept && !ai_monarch_may_take(u->player_id, u, def, t)) continue;
        if (!ai_walker_reaches(world, units, actor_idx, def, t)) continue;
        best_d2 = d2;
        best = i;
    }
    if (best < 0 || !Units_CommandFightUnit(actor_idx, best)) return 0;
    ai_count_order(u->player_id, units[best].player_id, 0);
    return 1;
}

/* A unit the seat commits to a fight goes offensive, whatever stance
 * its file gave it (legacy:18889, legacy:18905). */
static void ai_commit(const Unit *units, int actor_idx) {
    if (units[actor_idx].aggro_mode != UNIT_AGGRO_OFFENSIVE)
        Units_OrderSetAggro(actor_idx, UNIT_AGGRO_OFFENSIVE);
}

/* Base defence: units at home answer the last hit on the base, or on
 * an ally's base when their own is quiet. Only idle units leave for
 * an ally. Our addition, see docs/MANUAL_DEVIATIONS.md A-001. */
static int ai_defend(const GameWorld *world, const Unit *units,
                     int unit_count, int actor_idx, int p,
                     const AiPlayer *threat, int allied) {
    const AiPlayer *ap = &g_ai_players[p];
    const Unit *u = &units[actor_idx];
    if (!ap->base_known) return 0;
    /* Units at home answer, and so do units already near the threat
     * (an expansion under attack). */
    if (!ai_within(u->world_x, u->world_y, ap->base_x, ap->base_y,
                   AI_DEFEND_RADIUS) &&
        !ai_within(u->world_x, u->world_y, threat->threat_x,
                   threat->threat_y, AI_DEFEND_RADIUS)) {
        return 0;
    }
    if (u->cmd_kind == UNIT_CMD_ATTACK) return 1;   /* already fighting */
    if (allied && u->cmd_kind != UNIT_CMD_NONE) return 0;
    int h = threat->threat_handle;
    /* A boat off the shore or arms over the water it cannot get at are no
     * fight for this walker. */
    if (h >= 0 && h < unit_count && !ai_walker_reaches(world, units, actor_idx,
                                                       Units_GetDef(u->def_idx), &units[h]))
        return 0;
    ai_commit(units, actor_idx);
    if (h >= 0 && h < unit_count && ai_visible_to(world, p, &units[h]) &&
        Units_CanAttackTarget(actor_idx, h)) {
        Units_CommandAttackUnit(actor_idx, h);
        ai_count_order(p, threat->threat_player, 0);
        g_ai_defence_orders[p]++;
        return 1;
    }
    if (u->cmd_kind == UNIT_CMD_MOVE &&
        u->cmd_x == threat->threat_x && u->cmd_y == threat->threat_y) {
        return 1;
    }
    Units_CommandMoveUnit(actor_idx, threat->threat_x, threat->threat_y);
    ai_count_order(p, threat->threat_player, 1);
    g_ai_defence_orders[p]++;
    return 1;
}

/* Wave dispatch (legacy:18250): attack the target when it can be seen,
 * else march on its position. A walker whose own ground does not
 * reach the target is left where it is, the way the original drops a
 * member the pathfinder answers nothing for (legacy:18385). A flyer
 * goes either way. */
static void ai_dispatch_at(const GameWorld *world, const Unit *units,
                           int unit_count, int actor_idx, int p,
                           const UnitDef *def, int target_player, int h,
                           int32_t tx, int32_t ty) {
    if (h < 0 || h >= unit_count) return;
    if (!ai_unit_ground_reaches(&units[actor_idx], def, tx, ty)) return;
    if (!ai_walker_reaches(world, units, actor_idx, def, &units[h])) return;
    ai_commit(units, actor_idx);
    if (ai_visible_to(world, p, &units[h]) &&
        Units_CanAttackTarget(actor_idx, h)) {
        Units_CommandAttackUnit(actor_idx, h);
        ai_count_order(p, target_player, 0);
        return;
    }
    Units_CommandMoveUnit(actor_idx, tx, ty);
    ai_count_order(p, target_player, 1);
}

static void ai_dispatch_wave(const GameWorld *world, const Unit *units,
                             int unit_count, int actor_idx, int p,
                             const UnitDef *def) {
    const AiPlayer *ap = &g_ai_players[p];
    ai_dispatch_at(world, units, unit_count, actor_idx, p, def,
                   ap->target_player, ap->target_handle, ap->target_x,
                   ap->target_y);
}

/* ── A squad on the march (A-010) ───────────────────────────────────
 * Far from the target the group pulls back a member that has run
 * ahead of it, which stands until the rest close (src/game/ai_squad.c).
 * Near it every member goes on at the target, as the original's do.
 * 1 when it gave the member its order for this think. */
#define AI_SQUAD_ENGAGE 480

static int32_t ai_squad_dist(int32_t ax, int32_t ay, int32_t bx, int32_t by) {
    int64_t dx = (int64_t)ax - bx, dy = (int64_t)ay - by;
    uint64_t v = (uint64_t)(dx * dx + dy * dy), r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return (int32_t)r;
}

/* How far a group's members are from its target, summed once a group
 * a think rather than once a member, which at a thousand units a seat
 * was a million steps. */
static uint32_t g_ai_think_serial;
typedef struct AiSquadRead {
    uint32_t think;
    int32_t  tx, ty;
    int      have_spread;
    int      n;
    int64_t  sum;
} AiSquadRead;
static AiSquadRead g_ai_squad_read[AI_GROUPS];

static AiSquadRead *ai_squad_read(int slot, int32_t tx, int32_t ty) {
    AiSquadRead *r = &g_ai_squad_read[slot];
    if (r->think != g_ai_think_serial || r->tx != tx || r->ty != ty ||
        !Units_DebugGridQueries()) {
        r->think = g_ai_think_serial;
        r->tx = tx;
        r->ty = ty;
        r->have_spread = 0;
    }
    return r;
}

static int ai_squad_step(const Unit *units, int unit_count, int i, int p,
                         int slot) {
    if (slot < 0 || slot >= AI_GROUPS) return 0;
    const AiGroup *g = &g_ai_groups[p][slot];
    if (g->mode != AI_GROUP_MARCHING || g->kind != AI_GROUP_ATTACK) return 0;
    if (g_ai_tactics_off[p] & TAK_AI_TACTIC_SQUAD) return 0;
    const Unit *u = &units[i];
    int32_t tx = g->target_x, ty = g->target_y;
    int32_t d = ai_squad_dist(u->world_x, u->world_y, tx, ty);
    if (d <= AI_SQUAD_ENGAGE) return 0;
    AiSquadRead *rd = ai_squad_read(slot, tx, ty);
    if (!rd->have_spread) {
        int n = 0;
        int64_t sum = 0;
        for (int j = 0; j < unit_count && j < AI_MEMBER_CAP; j++) {
            if (g_ai_member[j] != slot + 1 || units[j].player_id != p) continue;
            if (units[j].alive != UNIT_ALIVE_ACTIVE) continue;
            sum += ai_squad_dist(units[j].world_x, units[j].world_y, tx, ty);
            n++;
        }
        rd->n = n;
        rd->sum = sum;
        rd->have_spread = 1;
    }
    int n = rd->n;
    int64_t sum = rd->sum;
    int moving = u->cmd_kind == UNIT_CMD_MOVE;
    if (!AI_Squad_ShouldWait(d, sum, n, moving)) return 0;
    if (moving) {
        Units_OrderStop(i);
        g_ai_counts[p][TAK_AI_COUNT_SQUAD_WAITS]++;
    }
    return 1;
}

/* ── The tactical layer ──────────────────────────────────────────────
 *
 * The goal planner says the seat is attacking. tak_ai_htn.h says what
 * the wave does about it: scout, mass, strike or hold. Our addition,
 * see docs/MANUAL_DEVIATIONS.md A-006 and A-007. */

/* How far round home an idle unit goes, five times its class in cells
 * (legacy:17687-17703), and the draws for a spot (legacy:17815-17860). */
#define AI_ROAM_FIGHTER_PX 800
#define AI_ROAM_BUILDER_PX 560
#define AI_ROAM_MONARCH_PX 400
#define AI_ROAM_DRAWS      10
/* Own walkers this near make an idle builder a crowd. */
#define AI_CROWD_PX        48

/* The staging point is home. A seat with no base masses where it
 * stands. */
static int ai_at_stage(const AiPlayer *ap, const Unit *u) {
    if (!ap->base_known) return 1;
    return ai_within(u->world_x, u->world_y, ap->base_x, ap->base_y,
                     AI_DEFEND_RADIUS);
}

/* What the wave reader picked besides the state: who would look, who
 * would raid and where. Read fresh every think and kept nowhere. */
typedef struct AiWaveRead {
    int     scout;                          /* handle, or -1 */
    int     raiders[AI_HTN_RAID_SIZE];
    int     raider_count;
    int32_t raid_x, raid_y;
} AiWaveRead;

/* How long a seen strength is believed once the fog has closed over
 * it, and the long wait after which a wave goes whatever waits. */
#define AI_STRENGTH_MEMORY 3600
#define AI_WAVE_SIEGE      (3 * AI_WAVE_PATIENCE)
/* A raid is worth it on a cell at least this much more valuable than
 * it is defended. */
#define AI_RAID_MIN_WEAKNESS 4

/* The softest enemy building the seat can see that is not where the
 * wave is going anyway: the one whose ground is worth most over what
 * defends it. 0 when nothing is worth a raid. The maps spread a unit
 * over the cells round it, so the question is asked of a building and
 * not of a cell, or a raid would be sent at the empty ground beside a
 * monarch. */
static int ai_find_raid(const GameWorld *world, const Unit *units,
                        int unit_count, int p, const AiPlayer *ap,
                        int32_t *out_x, int32_t *out_y) {
    int tcx = -1, tcy = -1;
    if (!AI_Influence_CellOf(ap->target_x, ap->target_y, &tcx, &tcy)) return 0;
    int32_t best = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *t = &units[i];
        if (t->alive != UNIT_ALIVE_ACTIVE) continue;
        if (!ai_valid_player(world, t->player_id) ||
            !ai_foe(p, t->player_id)) continue;
        const UnitDef *td = Units_GetDef(t->def_idx);
        if (!td || td->is_feature || td->max_velocity > 0.0f) continue;
        if (AI_UnitAssetValue(td, world->cfg.monarch_expendable) <= 0) continue;
        if (!ai_visible_to(world, p, t)) continue;
        int cx = 0, cy = 0;
        AI_Influence_CellOf(t->world_x, t->world_y, &cx, &cy);
        if (cx == tcx && cy == tcy) continue;
        int32_t k = AI_Influence_Weakness(p, t->world_x, t->world_y);
        if (k < AI_RAID_MIN_WEAKNESS || k <= best) continue;
        best = k;
        *out_x = t->world_x;
        *out_y = t->world_y;
    }
    return best > 0;
}

static int ai_member_slot(const Unit *units, int handle, int p) {
    if (handle < 0 || handle >= AI_MEMBER_CAP || !g_ai_member[handle]) return -1;
    if (units[handle].player_id != p) return -1;
    return g_ai_member[handle] - 1;
}

/* Too hurt to be gathered: under a third of its hit points, the widest
 * of the three marks the original ejects a member at. */
static int ai_unit_hurt(const Unit *u) {
    return u->max_health > 0 && u->health * 3 < u->max_health;
}

/* A march home is not a march out, and only the second holds a scout
 * or a raid back. */
static int ai_marching_out(const AiPlayer *ap, const Unit *u) {
    if (u->cmd_kind != UNIT_CMD_MOVE) return 0;
    /* Nor is a cut off seat's ship going to its berth (A-013). */
    if (g_ai_cut_off[u->player_id] && ai_def_is_ship(Units_GetDef(u->def_idx))) return 0;
    return !(ap->base_known && ai_within(u->cmd_x, u->cmd_y, ap->base_x, ap->base_y,
                                         AI_ROAM_FIGHTER_PX));
}

static void ai_group_disband(const Unit *units, int unit_count, int p, int slot) {
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
        if (units[i].player_id == p && g_ai_member[i] == slot + 1)
            g_ai_member[i] = 0;
    }
    memset(&g_ai_groups[p][slot], 0, sizeof(AiGroup));
}

/* The radius a group's spread is weighed against, the original's value
 * for its attack groups and for its raid band (legacy:19426,
 * legacy:19450). */
#define AI_COHESION_ATTACK 200000
#define AI_COHESION_RAID   500000

/* How near a group in the field a loose fighter joins it, how far from
 * its point a holding member walks back, and how far past the pad from
 * home an escort stands, so it is off the site (A-012). */
#define AI_REGROUP_PX      1536
#define AI_HOLD_PX         192
#define AI_ESCORT_STANDOFF 160

static void ai_fall_back(const Unit *units, int actor_idx, int p);

/* The member furthest from the group's mean position leaves it while
 * its distance squared is at least the member count times the radius,
 * until one is left (legacy:15845-15927). A straggler comes home to be
 * gathered again, as a hurt member does. Gives how many left. */
static int ai_group_stragglers(const Unit *units, int unit_count, int p,
                               int slot, int n) {
    const AiGroup *g = &g_ai_groups[p][slot];
    int64_t radius = g->kind == AI_GROUP_RAID ? AI_COHESION_RAID
                                              : AI_COHESION_ATTACK;
    int64_t sx = 0, sy = 0;
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
        if (g_ai_member[i] != slot + 1 || units[i].player_id != p) continue;
        sx += units[i].world_x;
        sy += units[i].world_y;
    }
    int left = 0;
    while (n > 1) {
        int64_t mx = sx / n, my = sy / n;
        int far = -1;
        int64_t far_d = 0;
        for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
            if (g_ai_member[i] != slot + 1 || units[i].player_id != p) continue;
            int64_t dx = units[i].world_x - mx, dy = units[i].world_y - my;
            int64_t d = dx * dx + dy * dy;
            if (d > far_d) { far_d = d; far = i; }
        }
        if (far < 0 || far_d < (int64_t)n * radius) break;
        g_ai_member[far] = 0;
        sx -= units[far].world_x;
        sy -= units[far].world_y;
        n--;
        left++;
        g_ai_counts[p][TAK_AI_COUNT_STRAGGLERS]++;
        ai_fall_back(units, far, p);
    }
    return left;
}

/* The nearest group out in the field, from home, with fewer members
 * than it went out with, or -1 (legacy:16083-16120). Holding groups and
 * escorts count with the rest under A-012. Reads the group positions
 * ai_groups_update gathered. */
static int ai_group_to_reinforce(int p, const int *members) {
    const AiPlayer *ap = &g_ai_players[p];
    if (!ap->base_known) return -1;
    int hold = !(g_ai_tactics_off[p] & TAK_AI_TACTIC_HOLD);
    int best = -1;
    int64_t best_d = 0;
    for (int s = 0; s < AI_GROUPS; s++) {
        const AiGroup *g = &g_ai_groups[p][s];
        if (hold ? !ai_group_in_field(g)
                 : (g->mode != AI_GROUP_MARCHING || g->kind != AI_GROUP_ATTACK)) continue;
        if (members[s] <= 0 || members[s] >= g->launch) continue;
        int64_t dx = g_ai_group_sx[s] / members[s] - ap->base_x;
        int64_t dy = g_ai_group_sy[s] / members[s] - ap->base_y;
        int64_t d = dx * dx + dy * dy;
        if (best < 0 || d < best_d) { best = s; best_d = d; }
    }
    return best;
}

/* The nearest group in the field a fighter at a point can join, or -1:
 * one holding or escorting within reach px (0 for any), or one marching
 * near enough that its cohesion keeps the newcomer. */
static int ai_nearest_field_group(int p, int32_t x, int32_t y, int32_t reach) {
    int best = -1;
    int64_t best_d = 0;
    for (int s = 0; s < AI_GROUPS; s++) {
        const AiGroup *g = &g_ai_groups[p][s];
        if (!ai_group_in_field(g) || g_ai_group_n[s] <= 0) continue;
        int64_t dx = g_ai_group_sx[s] / g_ai_group_n[s] - x;
        int64_t dy = g_ai_group_sy[s] / g_ai_group_n[s] - y;
        int64_t d = dx * dx + dy * dy;
        if (g->mode == AI_GROUP_HOLDING || g->kind == AI_GROUP_ESCORT) {
            if (reach > 0 && d > (int64_t)reach * reach) continue;
        } else if (d >= (int64_t)(g_ai_group_n[s] + 1) * AI_COHESION_ATTACK) {
            continue;
        }
        if (best < 0 || d < best_d) { best = s; best_d = d; }
    }
    return best;
}

/* Idle at the staging point, in no group and fit to fight. */
/* Whether unit i is the transport of a ferry under way for the seat. */
static int ai_in_ferry(int p, int i) {
    for (int k = 0; k < AI_FERRIES; k++)
        if (g_ai_ferry[p][k].stage != AI_FERRY_NONE && g_ai_ferry[p][k].transport == i) return 1;
    return 0;
}

static int ai_ferries_under_way(int p) {
    int n = 0;
    for (int k = 0; k < AI_FERRIES; k++) n += g_ai_ferry[p][k].stage != AI_FERRY_NONE;
    return n;
}

/* Wave ferries only, what the walkers at home call for is weighed by. */
static int ai_waves_under_way(int p) {
    int n = 0;
    for (int k = 0; k < AI_FERRIES; k++)
        n += g_ai_ferry[p][k].stage != AI_FERRY_NONE && !g_ai_ferry[p][k].rider_id;
    return n;
}

/* How many ferries the walkers waiting at home call for. */
static int ai_ferries_wanted(int p, int home) {
    if (g_ai_tactics_off[p] & TAK_AI_TACTIC_CONVOY) return 1;
    int n = 1 + home / AI_FERRY_HOME_EACH;
    return n > AI_FERRIES ? AI_FERRIES : n;
}

/* The transports a cut off seat keeps for crossings this think, the largest
 * holds. One with a hold and guns past those is a warship (A-015). */
static int g_ai_kept[TAK_MAX_PLAYERS + 1][AI_FERRIES];
static int g_ai_kept_n[TAK_MAX_PLAYERS + 1];

static int ai_transport_kept(int p, int i, const Unit *u) {
    if (!g_ai_cut_off[p] || !ai_naval_is((int)u->def_idx, AI_NAVAL_TRANSPORT)) return 0;
    if (u->cargo_count > 0 || (g_ai_tactics_off[p] & TAK_AI_TACTIC_FLEET) ||
        !ai_naval_is((int)u->def_idx, AI_NAVAL_WARSHIP)) return 1;
    for (int k = 0; k < g_ai_kept_n[p]; k++)
        if (g_ai_kept[p][k] == i) return 1;
    return 0;
}

/* A warship of a cut off seat that is the fleet's to order: none of a
 * ferry's and none kept. */
static int ai_ship_in_fleet(int p, int i, const Unit *u) {
    return g_ai_cut_off[p] && !(g_ai_tactics_off[p] & TAK_AI_TACTIC_FLEET) &&
           !u->under_construction && u->cargo_count == 0 &&
           ai_naval_is((int)u->def_idx, AI_NAVAL_WARSHIP) &&
           !ai_in_ferry(p, i) && !ai_transport_kept(p, i, u);
}

static int ai_is_spare(const AiPlayer *ap, const Unit *units, int i, int p) {
    const Unit *u = &units[i];
    if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) return 0;
    if (ai_held(World_Get(), i)) return 0;
    if (ai_in_ferry(p, i)) return 0;
    if (ai_transport_kept(p, i, u) || ai_ship_in_fleet(p, i, u)) return 0;
    if (g_ai_member[i] || u->under_construction) return 0;
    if (u->cmd_kind != UNIT_CMD_NONE || ai_unit_hurt(u)) return 0;
    if (!ai_def_is_mobile_combat(Units_GetDef(u->def_idx))) return 0;
    return ai_at_stage(ap, u);
}

static int ai_group_free_slot(int p) {
    int slots = g_ai_cut_off[p] && !(g_ai_tactics_off[p] & TAK_AI_TACTIC_CONVOY)
              ? AI_GROUPS : AI_GROUPS_LAND;
    for (int s = 0; s < slots; s++)
        if (g_ai_groups[p][s].mode == AI_GROUP_FREE) return s;
    return -1;
}

static int ai_wave_due(const GameWorld *world, int p, int now, int period);
static int ai_home_cut_off(const GameWorld *world, const Unit *units,
                           int unit_count, int p, int32_t x, int32_t y);
static int ai_walks_to(const GameWorld *world, const MoveClassDef *mc, int slope,
                       int h, int32_t ax, int32_t ay, int32_t x, int32_t y);

/* A group whose errand is done picks its next target from where it stands
 * (legacy:18293, legacy:18343) and presses on when it can take it, else
 * holds the ground it is on (A-012). */
static void ai_group_next(const GameWorld *world, const Unit *units,
                          int unit_count, int p, int slot, int now,
                          int errand_done, int may_answer) {
    AiPlayer *ap = &g_ai_players[p];
    AiGroup *g = &g_ai_groups[p][slot];
    int n = g_ai_group_n[slot];
    if (n <= 0) return;
    int32_t cx = (int32_t)(g_ai_group_sx[slot] / n);
    int32_t cy = (int32_t)(g_ai_group_sy[slot] / n);
    AiGroupState gs;
    memset(&gs, 0, sizeof(gs));
    /* A hit on the seat's own, or an exposure the maps found, that the
     * caller lets this group answer. */
    int th = ap->threat_handle;
    gs.threat = may_answer && ap->threat_tick >= 0 && th >= 0 && th < unit_count &&
                units[th].alive == UNIT_ALIVE_ACTIVE &&
                units[th].stable_id == ap->threat_stable_id;
    gs.escorting = g->kind == AI_GROUP_ESCORT && g->mode == AI_GROUP_MARCHING;
    gs.errand_done = errand_done;
    int next = -1, reachable = 1;
    if (!gs.threat && errand_done) {
        int32_t rx = cx, ry = cy;
        int probers[AI_WAVE_PROBERS];
        int n_probers = 0;
        int pick = (int)ai_rand((uint32_t)n);
        for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
            if (g_ai_member[i] != slot + 1 || units[i].player_id != p) continue;
            ai_add_prober(units, i, Units_GetDef(units[i].def_idx), probers, &n_probers);
            if (pick-- == 0) { rx = units[i].world_x; ry = units[i].world_y; }
        }
        next = ai_score_targets(world, units, unit_count, p, cx, cy, rx, ry,
                                probers, n_probers, &reachable);
    }

    gs.next_known = next >= 0 && reachable;
    gs.next_seen = gs.next_known && ai_visible_to(world, p, &units[next]);
    gs.value = g_ai_group_value[slot];
    gs.siege_due = ai_wave_due(world, p, now, AI_WAVE_SIEGE);
    if (gs.next_known) {
        gs.enemy_at_next = AI_Influence_At(p, AI_INF_THREAT, units[next].world_x,
                                           units[next].world_y);
        /* What the seat last saw round the same target still counts. */
        if (ap->target_strength_id == units[next].stable_id &&
            ap->target_strength_tick >= 0 &&
            now - ap->target_strength_tick <= AI_STRENGTH_MEMORY &&
            ap->target_strength > gs.enemy_at_next)
            gs.enemy_at_next = ap->target_strength;
    }
    AiTask task = AI_Htn_GroupTask(&gs, NULL);
    if (task == AI_TASK_DEFEND) {
        g->mode = AI_GROUP_MARCHING;
        g->kind = AI_GROUP_ATTACK;
        g->target_player = units[th].player_id;
        g->target_handle = th;
        g->target_stable_id = units[th].stable_id;
        g->target_x = ap->threat_x;
        g->target_y = ap->threat_y;
        return;
    }
    if (task == AI_TASK_ESCORT || !errand_done) return;
    if (task == AI_TASK_STRIKE && gs.next_known) {
        g->mode = AI_GROUP_MARCHING;
        g->kind = AI_GROUP_ATTACK;
        g->target_player = units[next].player_id;
        g->target_handle = next;
        g->target_stable_id = units[next].stable_id;
        g->target_x = units[next].world_x;
        g->target_y = units[next].world_y;
        g_ai_counts[p][TAK_AI_COUNT_PRESSED]++;
        return;
    }
    /* Ground at home is the gathering's: the group gives its members
     * back to it. */
    if (ap->base_known && ai_within(cx, cy, ap->base_x, ap->base_y, AI_DEFEND_RADIUS)) {
        ai_group_disband(units, unit_count, p, slot);
        return;
    }
    if (g->mode == AI_GROUP_HOLDING) return;
    /* An escort holds the guard point it went to, a group that won
     * its fight the ground it won. */
    g->mode = AI_GROUP_HOLDING;
    g->target_handle = -1;
    g->target_stable_id = 0;
    if (g->kind != AI_GROUP_ESCORT) {
        g->target_x = cx & ~15;
        g->target_y = cy & ~15;
    }
    g->kind = AI_GROUP_ATTACK;
    g_ai_counts[p][TAK_AI_COUNT_HOLDS]++;
}

/* One pass over the seat's groups before it thinks about its army: who
 * is still a member, who is too hurt to stay one, which groups are
 * spent, and which spare fighters join the group that is forming.
 * Gives the forming group's slot, or -1.
 *
 * A member is ejected below its hit points over three, four or five,
 * drawn each time, as the original draws it (legacy:18364). A group
 * down to a third of what it went out with is spent and its members
 * are loose again, the original's disband back into the parent
 * (legacy:18250). A group whose target has died takes the seat's, or
 * under A-012 picks its next from where it stands or holds there. A
 * seat cut off by water with a boat coming (A-013) is ferrying. */
static int ai_groups_update(const GameWorld *world, const Unit *units,
                            int unit_count, int p, int now, int ferrying) {
    AiPlayer *ap = &g_ai_players[p];
    int hold = !(g_ai_tactics_off[p] & TAK_AI_TACTIC_HOLD);
    int members[AI_GROUPS] = { 0 };
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
        const Unit *u = &units[i];
        if (!g_ai_member[i] || u->player_id != p) continue;
        int slot = g_ai_member[i] - 1;
        const UnitDef *d = Units_GetDef(u->def_idx);
        /* One aboard a ferry is still in its group. */
        int carried = u->alive == UNIT_ALIVE_TRANSPORTED && slot < AI_GROUPS &&
                      g_ai_groups[p][slot].kind == AI_GROUP_FERRY;
        if ((u->alive != UNIT_ALIVE_ACTIVE && !carried) || u->under_construction ||
            slot >= AI_GROUPS || g_ai_groups[p][slot].mode == AI_GROUP_FREE ||
            !ai_def_is_mobile_combat(d) || ai_held(world, i) ||
            ai_transport_kept(p, i, u) || ai_ship_in_fleet(p, i, u)) {
            g_ai_member[i] = 0;
            continue;
        }
        if (!carried && ai_unit_hurt(u) &&
            u->health < u->max_health / (int)(ai_rand(3) + 3)) {
            g_ai_member[i] = 0;
            g_ai_counts[p][TAK_AI_COUNT_EJECTED]++;
            continue;
        }
        members[slot]++;
    }
    /* A group holding or covering a builder is tied to its point, and
     * a member away from it walks back, so cohesion asks it nothing. */
    for (int s = 0; s < AI_GROUPS; s++) {
        const AiGroup *g = &g_ai_groups[p][s];
        if (g->mode == AI_GROUP_FREE || members[s] < 2) continue;
        if (g->mode == AI_GROUP_HOLDING || g->kind == AI_GROUP_ESCORT ||
            g->kind == AI_GROUP_FERRY) continue;
        members[s] -= ai_group_stragglers(units, unit_count, p, s, members[s]);
    }
    /* Where each group stands and what it weighs, once a think. */
    for (int s = 0; s < AI_GROUPS; s++) {
        g_ai_group_sx[s] = g_ai_group_sy[s] = 0;
        g_ai_group_n[s] = 0;
        g_ai_group_value[s] = 0;
    }
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
        if (!g_ai_member[i] || units[i].player_id != p) continue;
        int s = g_ai_member[i] - 1;
        g_ai_group_sx[s] += units[i].world_x;
        g_ai_group_sy[s] += units[i].world_y;
        g_ai_group_n[s]++;
        g_ai_group_value[s] += AI_UnitCombatValue(Units_GetDef(units[i].def_idx));
    }
    /* A threat at home, and of those a hit rather than a reading of
     * the maps. */
    int home_threat = ap->threat_tick >= 0 && ap->base_known &&
                      ai_within(ap->threat_x, ap->threat_y, ap->base_x, ap->base_y,
                                AI_DEFEND_RADIUS);
    int home_hit = home_threat && !ap->threat_from_map;
    int forming = -1;
    for (int s = 0; s < AI_GROUPS; s++) {
        AiGroup *g = &g_ai_groups[p][s];
        if (g->mode == AI_GROUP_FREE) continue;
        if (g->mode == AI_GROUP_FORMING) {
            if (members[s] == 0) { memset(g, 0, sizeof(*g)); continue; }
            forming = s;
            continue;
        }
        /* A ferry's group is its ferry's until it is ashore. */
        if (g->kind == AI_GROUP_FERRY) {
            if (members[s] == 0) ai_group_disband(units, unit_count, p, s);
            continue;
        }
        if (members[s] == 0 || members[s] * 3 <= g->launch) {
            /* Under A-012 what is left of a group on quiet ground away
             * from home holds it and draws the next reinforcements,
             * rather than walk home. */
            int quiet = hold && members[s] > 0 && g->kind != AI_GROUP_RAID &&
                        g_ai_group_n[s] > 0;
            if (quiet) {
                int32_t gx = (int32_t)(g_ai_group_sx[s] / g_ai_group_n[s]);
                int32_t gy = (int32_t)(g_ai_group_sy[s] / g_ai_group_n[s]);
                quiet = ai_beyond_home(p, gx, gy) &&
                        AI_Influence_At(p, AI_INF_THREAT, gx, gy) <= 0;
                if (quiet && g->mode != AI_GROUP_HOLDING) {
                    g->mode = AI_GROUP_HOLDING;
                    g->kind = AI_GROUP_ATTACK;
                    g->target_handle = -1;
                    g->target_stable_id = 0;
                    g->target_x = gx & ~15;
                    g->target_y = gy & ~15;
                    g_ai_counts[p][TAK_AI_COUNT_HOLDS]++;
                }
            }
            if (!quiet) {
                ai_group_disband(units, unit_count, p, s);
                g_ai_counts[p][TAK_AI_COUNT_SPENT]++;
                continue;
            }
        }
        if (g->kind == AI_GROUP_RAID) continue;
        int h = g->target_handle;
        int live = h >= 0 && h < unit_count &&
                   units[h].alive == UNIT_ALIVE_ACTIVE &&
                   units[h].stable_id == g->target_stable_id;
        if (g->kind == AI_GROUP_ESCORT && g->mode == AI_GROUP_MARCHING) {
            /* Its errand lasts while the builder is at the pad's work,
             * and only a hit at home calls it off. */
            int done = !(live && units[h].cmd_kind == UNIT_CMD_BUILD);
            if (done || home_hit)
                ai_group_next(world, units, unit_count, p, s, now, done, home_hit);
            continue;
        }
        if (g->mode == AI_GROUP_HOLDING) {
            /* Idle, it answers a threat at home or one near it. */
            int near = 0;
            if (ap->threat_tick >= 0 && g_ai_group_n[s] > 0)
                near = ai_within((int32_t)(g_ai_group_sx[s] / g_ai_group_n[s]),
                                 (int32_t)(g_ai_group_sy[s] / g_ai_group_n[s]),
                                 ap->threat_x, ap->threat_y, AI_REGROUP_PX);
            ai_group_next(world, units, unit_count, p, s, now, 1, home_threat || near);
            continue;
        }
        /* A-013: while a boat comes, a walker that cannot reach a target
         * over water, or its shore, goes back to the gathering, and so
         * does a ship sent at one on land. */
        if (ferrying && live && g->kind == AI_GROUP_ATTACK && g->mode == AI_GROUP_MARCHING) {
            int over_water = -1;
            for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
                if (g_ai_member[i] != s + 1 || units[i].player_id != p ||
                    units[i].alive != UNIT_ALIVE_ACTIVE) continue;
                const UnitDef *md = Units_GetDef(units[i].def_idx);
                if (md->can_fly) continue;
                int ship = ai_def_is_ship(md);
                const MoveClassDef *mmc = md->movement_class[0]
                    ? TAK_MoveInfo_Find(&world->moveinfo, md->movement_class) : NULL;
                if (ship ? Units_CanStandAt(i, units[h].world_x, units[h].world_y)
                         : ai_walks_to(world, mmc, md->max_slope, i, units[i].world_x,
                                       units[i].world_y, units[h].world_x, units[h].world_y))
                    continue;
                if (over_water < 0)
                    over_water = ai_home_cut_off(world, units, unit_count, p,
                                                 units[h].world_x, units[h].world_y);
                if (!over_water) break;
                g_ai_member[i] = 0;
                members[s]--;
            }
            if (members[s] <= 0) {
                ai_group_disband(units, unit_count, p, s);
                continue;
            }
        }
        /* On ground that walks to the seat's target, one no member can get
         * at any more is as good as gone. */
        if (live && !g_ai_cut_off[p] && g->kind == AI_GROUP_ATTACK &&
            g->mode == AI_GROUP_MARCHING) {
            int reached = 0, seen = 0;
            for (int i = 0; i < unit_count && i < AI_MEMBER_CAP && !reached; i++) {
                if (g_ai_member[i] != s + 1 || units[i].player_id != p ||
                    units[i].alive != UNIT_ALIVE_ACTIVE) continue;
                seen = 1;
                reached = ai_walker_reaches(world, units, i, Units_GetDef(units[i].def_idx),
                                            &units[h]);
            }
            if (seen && !reached) live = 0;
        }
        if (live) {
            g->target_x = units[h].world_x;
            g->target_y = units[h].world_y;
            /* A wave still nearer home than its target turns back when
             * home is hit. */
            if (hold && home_hit && g_ai_group_n[s] > 0) {
                int64_t gx = g_ai_group_sx[s] / g_ai_group_n[s];
                int64_t gy = g_ai_group_sy[s] / g_ai_group_n[s];
                int64_t hx = gx - ap->base_x, hy = gy - ap->base_y;
                int64_t tx = gx - g->target_x, ty = gy - g->target_y;
                if (hx * hx + hy * hy < tx * tx + ty * ty)
                    ai_group_next(world, units, unit_count, p, s, now, 0, 1);
            }
        } else if (hold) {
            ai_group_next(world, units, unit_count, p, s, now, 1, home_threat);
        } else if (ap->target_handle >= 0 && ap->target_handle < unit_count) {
            g->target_player = ap->target_player;
            g->target_handle = ap->target_handle;
            g->target_stable_id = ap->target_stable_id;
            g->target_x = ap->target_x;
            g->target_y = ap->target_y;
        } else {
            ai_group_disband(units, unit_count, p, s);
        }
    }
    /* Spare fighters: idle at the staging point, in no group and fit
     * to fight. One pass in ten they all go to the nearest group out
     * in the field that is under strength (legacy:16335-16340).
     * Otherwise they join the group that is forming, and open one when
     * there is none and a slot is free. With every slot taken they go
     * to the nearest group in the field under A-012. */
    int spares = 0;
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++)
        spares += ai_is_spare(ap, units, i, p);
    if (spares > 0 && ai_rand(10) == 0) {
        int s = ai_group_to_reinforce(p, members);
        if (s >= 0) {
            for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
                if (!ai_is_spare(ap, units, i, p)) continue;
                g_ai_member[i] = (uint8_t)(s + 1);
                g_ai_counts[p][TAK_AI_COUNT_REINFORCED]++;
            }
            return forming;
        }
    }
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
        if (!ai_is_spare(ap, units, i, p)) continue;
        if (forming < 0) {
            forming = ai_group_free_slot(p);
            if (forming < 0) {
                int s = hold ? ai_nearest_field_group(p, ap->base_x, ap->base_y, 0) : -1;
                if (s < 0) break;
                for (int j = i; j < unit_count && j < AI_MEMBER_CAP; j++) {
                    if (!ai_is_spare(ap, units, j, p)) continue;
                    g_ai_member[j] = (uint8_t)(s + 1);
                    g_ai_counts[p][TAK_AI_COUNT_REINFORCED]++;
                }
                break;
            }
            AiGroup *g = &g_ai_groups[p][forming];
            memset(g, 0, sizeof(*g));
            g->mode = AI_GROUP_FORMING;
            g->kind = AI_GROUP_ATTACK;
            g->target_handle = -1;
            g->formed_tick = now;
        }
        g_ai_member[i] = (uint8_t)(forming + 1);
    }
    return forming;
}

/* ── Ferrying a wave (A-013) ───────────────────────────────────────── */

/* A landing is looked for this far round the target on this grid, this
 * far off it, this far from one that failed, and costs this many px for
 * each point of enemy strength there. */
#define AI_LANDING_REACH     2560
#define AI_LANDING_STEP      64
#define AI_LANDING_STANDOFF  448
#define AI_LANDING_AVOID     256
#define AI_LANDING_THREAT_PX 8
/* How much of a ship's way in to a landing is weighed for arms (A-019). */
#define AI_SEA_APPROACH_PX   1024
/* Open water a ship waits in: tiles spare round its footprint, and px
 * kept from other ships and from yards. */
#define AI_SEA_MARGIN   2
#define AI_SEA_CROWD_PX 160
#define AI_SEA_YARD_PX  384
/* A crossing that stopped this far on from its last order sails on. */
#define AI_SAIL_LEG_PX  256
/* A ship short of way this long, and how far round it its side's idle
 * ships are sent off, and the grid an idle ship looks for a berth on. */
#define AI_SAIL_STALL_TICKS 60
#define AI_SAIL_CLEAR_PX    384
#define AI_BERTH_STEP       128
/* How far enemy arms are felt, in 256 px rings, and the guard a target
 * with none is weighed as having. */
#define AI_GUARD_RINGS 3
#define AI_GUARD_FLOOR 8
/* How long gathering, loading and a crossing may take, the wait before a
 * failed ferry is tried again and before one lost at sea is (60 Hz
 * ticks), and the landings tried. */
#define AI_FERRY_GATHER_TICKS 3600
#define AI_FERRY_LOAD_TICKS   7200
#define AI_FERRY_SAIL_TICKS   10800
#define AI_FERRY_RETRY        1800
#define AI_FERRY_LOST_RETRY   5400
#define AI_FERRY_LANDINGS     3
/* How far inland the first ashore stand off the landing, in px. */
#define AI_BEACH_PX           192

/* Shore builds a seat's search may route check, and how far round home
 * or the target it looks for water, in px. */
#define AI_SHORE_CHECKS 12
#define AI_SHORE_REACH  2048
/* The square of open water a yard wants past its pad, in cells. */
#define AI_SHORE_OPEN_CELLS 20
/* Armed ships a cut off seat wants past those it sees of the enemy's and at
 * most, how long it leaves the sea alone after losing them all (5 minutes
 * at 60 Hz), and the walkers ashore that make a foothold (A-015). */
#define AI_FLEET_BASE       2
#define AI_FLEET_MAX        8
#define AI_SEA_LOST_TICKS   18000
#define AI_FOOTHOLD_WALKERS 4
/* Walkers at home from which a cut off seat with no transport saves for
 * one (A-019). */
#define AI_SEA_SAVE_WALKERS 4

static int ai_floats_at(const GameWorld *world, const MoveClassDef *mc,
                        int slope, int32_t x, int32_t y);

/* The water nearest a seat's target that a ship floats on, by terrain
 * alone, kept by ship and target. A loaded game finds the same, since
 * nothing that moves can change it. */

static int ai_target_water(const GameWorld *world, int p, int ship_def,
                           int32_t *wx, int32_t *wy) {
    const AiPlayer *ap = &g_ai_players[p];
    AiSeaCache *c = g_ai_sea[p];
    for (int i = 0; i < AI_SEA_CACHE; i++)
        if (c[i].def == ship_def + 1 && c[i].tx == ap->target_x && c[i].ty == ap->target_y) {
            *wx = c[i].x;
            *wy = c[i].y;
            return c[i].ok;
        }
    const UnitDef *d = Units_GetDef(ship_def);
    const MoveClassDef *mc = d && d->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo, d->movement_class) : NULL;
    int slope = d ? (int)d->max_slope : 0;
    int ok = 0;
    int32_t x = 0, y = 0;
    for (int r = 0; r <= AI_SHORE_REACH && !ok; r += 64) {
        for (int k = -r; k <= r && !ok; k += 64) {
            const int32_t s[4][2] = {
                { ap->target_x + k, ap->target_y - r }, { ap->target_x + k, ap->target_y + r },
                { ap->target_x - r, ap->target_y + k }, { ap->target_x + r, ap->target_y + k },
            };
            for (int i = 0; i < 4 && !ok; i++)
                if (ai_floats_at(world, mc, slope, s[i][0], s[i][1])) {
                    ok = 1;
                    x = s[i][0];
                    y = s[i][1];
                }
        }
    }
    AiSeaCache *e = &c[g_ai_sea_next[p]++ % AI_SEA_CACHE];
    e->def = ship_def + 1;
    e->tx = ap->target_x;
    e->ty = ap->target_y;
    e->x = x;
    e->y = y;
    e->ok = ok;
    *wx = x;
    *wy = y;
    return ok;
}

/* The target water of one ship type, looked for once a caller. */
typedef struct AiSeaMemo { int def, ok; int32_t x, y; } AiSeaMemo;

/* Whether a ship of def_idx at (x, y), or one launched from a yard
 * there, could sail to the water by the seat's target. A flyer can. */
static int ai_sails_to_target(const GameWorld *world, int p, int def_idx, int yard,
                              int32_t x, int32_t y, AiSeaMemo *memo) {
    const UnitDef *d = Units_GetDef(def_idx);
    if (!d || !ai_def_is_ship(d)) return 1;
    if (memo->def != def_idx) {
        memo->def = def_idx;
        memo->ok = ai_target_water(world, p, def_idx, &memo->x, &memo->y);
    }
    if (!memo->ok) return 0;
    const MoveClassDef *mc = TAK_MoveInfo_Find(&world->moveinfo, d->movement_class);
    if (!yard) return TAK_PathGroundConnected(world, mc, d->max_slope, x, y, memo->x, memo->y);
    static const int8_t dirs[8][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 },
                                       { -1, 0 }, { -1, -1 }, { 0, -1 }, { 1, -1 } };
    for (int r = 96; r <= 288; r += 96)
        for (int k = 0; k < 8; k++) {
            int32_t px = x + dirs[k][0] * r, py = y + dirs[k][1] * r;
            if (Units_IsBuildSiteFree(def_idx, px, py) &&
                TAK_PathGroundConnected(world, mc, d->max_slope, px, py, memo->x, memo->y))
                return 1;
        }
    return 0;
}

/* The seat's best transport free to carry a wave: built, empty, fit,
 * doing nothing but standing or moving, and able to get there. The
 * largest hold wins, then the nearest home. -1 for none. */
static int ai_ferry_transport(const GameWorld *world, const Unit *units, int unit_count,
                              int p) {
    const AiPlayer *ap = &g_ai_players[p];
    AiSeaMemo memo = { -1, 0, 0, 0 };
    int best = -1, best_cap = 0;
    int64_t best_d = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
        if (u->under_construction || u->carried_by >= 0 || u->cargo_count > 0) continue;
        if (!ai_naval_is((int)u->def_idx, AI_NAVAL_TRANSPORT) || ai_in_ferry(p, i)) continue;
        if (ai_held(World_Get(), i)) continue;
        /* Nor does a fight hold it, one of its own or left from a strike it
         * went on before the seat knew it was cut off. */
        if (u->cmd_kind != UNIT_CMD_NONE && u->cmd_kind != UNIT_CMD_MOVE &&
            u->cmd_kind != UNIT_CMD_ATTACK) continue;
        if (ai_unit_hurt(u)) continue;
        if (!ai_sails_to_target(world, p, (int)u->def_idx, 0, u->world_x, u->world_y, &memo))
            continue;
        int cap = Units_GetDef(u->def_idx)->transport_capacity;
        int64_t dx = u->world_x - ap->base_x, dy = u->world_y - ap->base_y;
        int64_t d = dx * dx + dy * dy;
        if (best >= 0 && (cap < best_cap || (cap == best_cap && d >= best_d))) continue;
        best = i;
        best_cap = cap;
        best_d = d;
    }
    return best;
}

/* Whether a ship of class mc floats at (x, y) with room for its hull and
 * the margin all round, as the route planner places it. */
static int ai_floats_at(const GameWorld *world, const MoveClassDef *mc,
                        int slope, int32_t x, int32_t y) {
    int fx = (mc && mc->footprint_x > 0 ? mc->footprint_x : 2) + 2 * AI_SEA_MARGIN;
    int fz = (mc && mc->footprint_z > 0 ? mc->footprint_z : 2) + 2 * AI_SEA_MARGIN;
    int tx = (int)(x >> 4) - fx / 2, ty = (int)(y >> 4) - fz / 2;
    if (tx < 0 || ty < 0) return 0;
    int c = TAK_PathClearanceAt(world, mc, slope, tx, ty);
    return c >= fx && c >= fz;
}

/* Another ship lies close by, or a yard whose launches would push a
 * ship waiting there, so it could be boxed in or moved off. */
static int ai_ships_near(const Unit *units, int unit_count, int t, int32_t x, int32_t y) {
    for (int i = 0; i < unit_count; i++) {
        if (i == t || units[i].alive != UNIT_ALIVE_ACTIVE) continue;
        if (units[i].cmd_kind == UNIT_CMD_MOVE &&
            ai_within(units[i].cmd_x, units[i].cmd_y, x, y, AI_SEA_CROWD_PX) &&
            ai_def_is_ship(Units_GetDef(units[i].def_idx))) return 1;
        if (!ai_within(units[i].world_x, units[i].world_y, x, y, AI_SEA_YARD_PX)) continue;
        if (ai_naval_is((int)units[i].def_idx, AI_NAVAL_YARD)) return 1;
        if (!ai_within(units[i].world_x, units[i].world_y, x, y, AI_SEA_CROWD_PX)) continue;
        if (ai_def_is_ship(Units_GetDef(units[i].def_idx))) return 1;
    }
    return 0;
}

/* Whether ship i has room where it stands, in water with a margin round
 * its hull and off the way out of its side's yards. */
static int ai_ship_settled(const GameWorld *world, const Unit *units, int unit_count,
                           int p, int i) {
    const UnitDef *d = Units_GetDef(units[i].def_idx);
    const MoveClassDef *mc = d && d->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo, d->movement_class) : NULL;
    if (!d || !ai_floats_at(world, mc, d->max_slope, units[i].world_x, units[i].world_y))
        return 0;
    for (int k = 0; k < unit_count; k++) {
        if (units[k].alive != UNIT_ALIVE_ACTIVE || units[k].player_id != p) continue;
        if (ai_naval_is((int)units[k].def_idx, AI_NAVAL_YARD) &&
            ai_within(units[k].world_x, units[k].world_y, units[i].world_x, units[i].world_y,
                      AI_SEA_YARD_PX)) return 0;
    }
    return 1;
}

/* Open water ship i can sail to, nearest home, a wide square of it if the
 * shore has one, with no other ship or yard close by and off the stalled
 * ship avoid when there is one. 1 and the spot when found. */
static int ai_ship_berth(const GameWorld *world, const Unit *units, int unit_count,
                         int p, int i, int avoid, int32_t *out_x, int32_t *out_y) {
    const AiPlayer *ap = &g_ai_players[p];
    const UnitDef *d = Units_GetDef(units[i].def_idx);
    if (!d || !ap->base_known) return 0;
    const MoveClassDef *mc = d->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo, d->movement_class) : NULL;
    for (int open = 1; open >= 0; open--) {
        for (int r = AI_BERTH_STEP; r <= AI_SHORE_REACH; r += AI_BERTH_STEP) {
            for (int k = -r; k <= r; k += AI_BERTH_STEP) {
                const int32_t c[4][2] = {
                    { ap->base_x + k, ap->base_y - r }, { ap->base_x + k, ap->base_y + r },
                    { ap->base_x - r, ap->base_y + k }, { ap->base_x + r, ap->base_y + k },
                };
                for (int n = 0; n < 4; n++) {
                    int32_t x = c[n][0] & ~15, y = c[n][1] & ~15;
                    if (!ai_within(x, y, ap->base_x, ap->base_y, AI_SHORE_REACH)) continue;
                    if (open) {
                        int tx = (int)(x >> 4) - AI_SHORE_OPEN_CELLS / 2;
                        int ty = (int)(y >> 4) - AI_SHORE_OPEN_CELLS / 2;
                        if (tx < 0 || ty < 0 ||
                            TAK_PathClearanceAt(world, mc, d->max_slope, tx, ty) <
                                AI_SHORE_OPEN_CELLS) continue;
                    } else if (!ai_floats_at(world, mc, d->max_slope, x, y)) continue;
                    if (avoid >= 0 && ai_within(x, y, units[avoid].world_x, units[avoid].world_y,
                                                2 * AI_SAIL_CLEAR_PX)) continue;
                    if (!TAK_PathGroundConnected(world, mc, d->max_slope, units[i].world_x,
                                                 units[i].world_y, x, y)) continue;
                    if (ai_ships_near(units, unit_count, i, x, y)) continue;
                    /* A ship already at its spot is not sent to it again. */
                    if (avoid >= 0 && ai_within(x, y, units[i].world_x, units[i].world_y,
                                                AI_SEA_CROWD_PX)) continue;
                    *out_x = x;
                    *out_y = y;
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* Ship i sails for a berth, one order, not one a think. */
static void ai_ship_to_berth(const GameWorld *world, const Unit *units, int unit_count,
                             int p, int i, int avoid) {
    int32_t x = 0, y = 0;
    if (ai_ship_berth(world, units, unit_count, p, i, avoid, &x, &y))
        Units_CommandMoveUnit(i, x, y);
}

/* A ship under way stalled behind its side's idle ships sends them to a
 * berth, as a yard does those on its pad (M-012). Its route is planned in
 * its class's cells and knows nothing of their hulls. */
static void ai_ship_clear_way(const GameWorld *world, const Unit *units, int unit_count,
                              int p, int t) {
    const Unit *tu = &units[t];
    if (tu->stall_esc <= 0 && tu->wp_stall < AI_SAIL_STALL_TICKS) return;
    for (int i = 0; i < unit_count; i++) {
        const Unit *o = &units[i];
        if (i == t || o->alive != UNIT_ALIVE_ACTIVE || o->player_id != p) continue;
        if (o->cmd_kind != UNIT_CMD_NONE || o->under_construction) continue;
        if (!ai_def_is_ship(Units_GetDef(o->def_idx)) || ai_held(world, i)) continue;
        if (!ai_within(o->world_x, o->world_y, tu->world_x, tu->world_y, AI_SAIL_CLEAR_PX))
            continue;
        ai_ship_to_berth(world, units, unit_count, p, i, t);
    }
}

/* Enemy arms round each 256 px cell, every one the target choice knows
 * of, built in the think of a seat with a ferry to plan (A-013). */
static int32_t g_ai_guard[AI_INF_MAX_W * AI_INF_MAX_H];
static int g_ai_guard_w, g_ai_guard_h;

static void ai_guard_build(const GameWorld *world, const Unit *units,
                           int unit_count, int p) {
    int w = (world->map_pixels_w + AI_INF_CELL_PX - 1) >> AI_INF_CELL_SHIFT;
    int h = (world->map_pixels_h + AI_INF_CELL_PX - 1) >> AI_INF_CELL_SHIFT;
    g_ai_guard_w = w < 1 ? 1 : w > AI_INF_MAX_W ? AI_INF_MAX_W : w;
    g_ai_guard_h = h < 1 ? 1 : h > AI_INF_MAX_H ? AI_INF_MAX_H : h;
    memset(g_ai_guard, 0, sizeof(g_ai_guard));
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->under_construction) continue;
        if (!ai_valid_player(world, u->player_id) ||
            !ai_foe(p, u->player_id)) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!d || d->num_weapons <= 0) continue;
        int32_t v = AI_UnitCombatValue(d);
        int cx = (int)(u->world_x >> AI_INF_CELL_SHIFT), cy = (int)(u->world_y >> AI_INF_CELL_SHIFT);
        /* Halved for each ring out, three rings. */
        for (int dy = -AI_GUARD_RINGS; dy <= AI_GUARD_RINGS; dy++) {
            int y = cy + dy;
            if (y < 0 || y >= g_ai_guard_h) continue;
            for (int dx = -AI_GUARD_RINGS; dx <= AI_GUARD_RINGS; dx++) {
                int x = cx + dx;
                if (x < 0 || x >= g_ai_guard_w) continue;
                int ring = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
                g_ai_guard[y * AI_INF_MAX_W + x] += v >> ring;
            }
        }
    }
}

static int32_t ai_guard_at(int32_t x, int32_t y) {
    int cx = (int)(x >> AI_INF_CELL_SHIFT), cy = (int)(y >> AI_INF_CELL_SHIFT);
    if (x < 0 || y < 0 || cx >= g_ai_guard_w || cy >= g_ai_guard_h) return 0;
    return g_ai_guard[cy * AI_INF_MAX_W + cx];
}

/* The most enemy arms a flight from (ax, ay) to (bx, by) passes over, read
 * every half cell of the line (A-019). */
static int32_t ai_guard_on_way(int32_t ax, int32_t ay, int32_t bx, int32_t by) {
    int32_t len = ai_approx_dist((int64_t)bx - ax, (int64_t)by - ay);
    int steps = len / (AI_INF_CELL_PX / 2);
    int32_t most = 0;
    for (int k = 1; k < steps; k++) {
        int32_t g = ai_guard_at(ax + (int32_t)((int64_t)(bx - ax) * k / steps),
                                ay + (int32_t)((int64_t)(by - ay) * k / steps));
        if (g > most) most = g;
    }
    return most;
}

static int ai_walks_to(const GameWorld *world, const MoveClassDef *mc, int slope,
                       int h, int32_t ax, int32_t ay, int32_t x, int32_t y);

/* The enemy asset on the target's ground worth most for the arms round
 * it, so a wave lands by an outlying building, lodestone or builder
 * rather than into the army. The seat's target without a walker. */
static void ai_ferry_aim(const GameWorld *world, const Unit *units,
                         int unit_count, int p) {
    const AiPlayer *ap = &g_ai_players[p];
    AiFerryAim *a = &g_ai_ferry_aim[p];
    a->handle = ap->target_handle;
    a->player = ap->target_player;
    a->id = ap->target_stable_id;
    a->x = ap->target_x;
    a->y = ap->target_y;
    a->guard = ai_guard_at(a->x, a->y);
    /* A walker the water stops, so a wader's ground does not set the aim. */
    int h = -1, stopped = -1;
    for (int i = 0; i < unit_count && stopped < 0; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p || u->under_construction)
            continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!ai_def_is_mobile_combat(d) || d->can_fly || ai_def_is_ship(d)) continue;
        if (h < 0) h = i;
        if (!ai_unit_ground_reaches(u, d, ap->target_x, ap->target_y)) stopped = i;
    }
    if (stopped >= 0 && !(g_ai_tactics_off[p] & TAK_AI_TACTIC_LANDING)) h = stopped;
    if (h < 0 || ap->target_handle < 0) return;
    const UnitDef *hd = Units_GetDef(units[h].def_idx);
    const MoveClassDef *mc = hd->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo, hd->movement_class) : NULL;
    int64_t best = -1;
    for (int i = 0; i < unit_count; i++) {
        const Unit *t = &units[i];
        if (t->alive != UNIT_ALIVE_ACTIVE) continue;
        if (!ai_valid_player(world, t->player_id) ||
            !ai_foe(p, t->player_id)) continue;
        const UnitDef *td = Units_GetDef(t->def_idx);
        if (!td || td->is_feature) continue;
        int32_t asset = AI_UnitAssetValue(td, world->cfg.monarch_expendable);
        if (asset <= 0) continue;
        int32_t guard = ai_guard_at(t->world_x, t->world_y);
        int64_t score = (int64_t)asset * 256 / (guard + AI_GUARD_FLOOR);
        if (score <= best) continue;
        if (!ai_walks_to(world, mc, hd->max_slope, h, ap->target_x, ap->target_y,
                         t->world_x, t->world_y)) continue;
        best = score;
        a->handle = i;
        a->player = t->player_id;
        a->id = t->stable_id;
        a->x = t->world_x;
        a->y = t->world_y;
        a->guard = guard;
    }
}

/* Where a transport sets a rider down for a walk to (tx, ty) and the water
 * it stands off at, a ship's within its unloading reach: nearest past the
 * standoff, else nearest at all, never by a failed one. 1 when found. */
static int ai_landing_point(const GameWorld *world, const Unit *units, int unit_count,
                            int t, int rider, int32_t tx, int32_t ty, int32_t *out_x,
                            int32_t *out_y, int32_t *sea_x, int32_t *sea_y,
                            int avoid, int32_t ax, int32_t ay) {
    const Unit *tu = &units[t];
    const UnitDef *td = Units_GetDef(tu->def_idx);
    const UnitDef *rd = Units_GetDef(units[rider].def_idx);
    if (!world || !td || !rd) return 0;
    const MoveClassDef *rmc = rd->movement_class[0]
                            ? TAK_MoveInfo_Find(&world->moveinfo, rd->movement_class)
                            : NULL;
    const MoveClassDef *tmc = td->movement_class[0]
                            ? TAK_MoveInfo_Find(&world->moveinfo, td->movement_class)
                            : NULL;
    int32_t reach = td->transport_distance > 0 ? td->transport_distance : 160;
    static const int8_t dirs[8][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 },
                                       { -1, 0 }, { -1, -1 }, { 0, -1 }, { 1, -1 } };
    int found = 0, near_found = 0;
    int32_t best = 0, near_best = 0;
    int32_t x0 = (tx - AI_LANDING_REACH) & ~15, y0 = (ty - AI_LANDING_REACH) & ~15;
    /* A flyer of a seat cut off is shot at all the way in, so the arms it
     * flies over count. */
    int on_way = td->can_fly && tu->player_id <= TAK_MAX_PLAYERS && g_ai_cut_off[tu->player_id] &&
                 !(g_ai_tactics_off[tu->player_id] & TAK_AI_TACTIC_LANDING);
    int sea_way = !td->can_fly && tu->player_id <= TAK_MAX_PLAYERS && g_ai_cut_off[tu->player_id] &&
                  !(g_ai_tactics_off[tu->player_id] & TAK_AI_TACTIC_LANDING);
    for (int32_t y = y0; y <= ty + AI_LANDING_REACH; y += AI_LANDING_STEP) {
        if (y < 32 || y >= world->map_pixels_h - 32) continue;
        for (int32_t x = x0; x <= tx + AI_LANDING_REACH; x += AI_LANDING_STEP) {
            if (x < 32 || x >= world->map_pixels_w - 32) continue;
            int32_t d = ai_approx_dist((int64_t)x - tx, (int64_t)y - ty);
            if (d > AI_LANDING_REACH) continue;
            int far = d >= AI_LANDING_STANDOFF;
            /* Ground the enemy holds costs more to land on. */
            int32_t threat = ai_guard_at(x, y);
            if (on_way) threat += ai_guard_on_way(tu->world_x, tu->world_y, x, y);
            if (threat > 0) d += threat * AI_LANDING_THREAT_PX;
            if (far ? (found && d >= best) : (found || (near_found && d >= near_best)))
                continue;
            if (avoid && ai_within(x, y, ax, ay, AI_LANDING_AVOID)) continue;
            if (!Units_CanStandAt(rider, x, y)) continue;
            if (!Units_CanSetDownAt((int)units[rider].def_idx, x, y)) continue;
            if (!TAK_PathGroundConnected(world, rmc, rd->max_slope, x, y, tx, ty)) continue;
            int32_t wx = x, wy = y;
            if (!td->can_fly) {
                int shore = 0;
                /* Inside the reach the unload closes to, so the drop
                 * starts from where the ship stops (legacy:14532). */
                for (int k = 0; k < 24 && !shore; k++) {
                    int32_t r = (k / 8 + 1) * (reach - 34 - 80) / 3;
                    wx = x + dirs[k & 7][0] * r;
                    wy = y + dirs[k & 7][1] * r;
                    shore = Units_CanStandAt(t, wx, wy) &&
                            ai_floats_at(world, tmc, td->max_slope, wx, wy) &&
                            !ai_ships_near(units, unit_count, t, wx, wy) &&
                            TAK_PathGroundConnected(world, tmc, td->max_slope,
                                                    tu->world_x, tu->world_y, wx, wy);
                }
                if (!shore) continue;
                if (sea_way) {
                    int32_t sl = ai_approx_dist((int64_t)wx - tu->world_x, (int64_t)wy - tu->world_y);
                    int32_t bx = wx, by = wy;
                    if (sl > AI_SEA_APPROACH_PX) {
                        bx = wx + (int32_t)((int64_t)(tu->world_x - wx) * AI_SEA_APPROACH_PX / sl);
                        by = wy + (int32_t)((int64_t)(tu->world_y - wy) * AI_SEA_APPROACH_PX / sl);
                    } else { bx = tu->world_x; by = tu->world_y; }
                    int32_t sea = ai_guard_at(wx, wy) + ai_guard_on_way(bx, by, wx, wy);
                    d += sea * AI_LANDING_THREAT_PX;
                    if (far ? (found && d >= best) : (found || (near_found && d >= near_best)))
                        continue;
                }
            }
            if (far) { found = 1; best = d; }
            else { near_found = 1; near_best = d; }
            *out_x = x;
            *out_y = y;
            *sea_x = wx;
            *sea_y = wy;
        }
    }
    return found || near_found;
}

/* Of riders, the one a landing is hardest on: the widest, then the one
 * that takes the least slope. An unload ends at the first one its spot
 * will not take (legacy:14569-14574), so a landing has to suit that one. */
static int ai_hardest_rider(const GameWorld *world, const Unit *units, const int *riders, int n) {
    int best = riders[0];
    int32_t best_score = INT32_MIN;
    for (int k = 0; k < n; k++) {
        const UnitDef *d = Units_GetDef(units[riders[k]].def_idx);
        const MoveClassDef *mc = d && d->movement_class[0]
                               ? TAK_MoveInfo_Find(&world->moveinfo, d->movement_class) : NULL;
        int32_t fx = mc && mc->footprint_x > 0 ? mc->footprint_x : d ? d->footprint_x : 0;
        int32_t score = fx * 256 - (d ? (int32_t)d->max_slope : 0);
        if (score > best_score) { best_score = score; best = riders[k]; }
    }
    return best;
}

/* The ferry is over: its group, whatever is left of it, goes on as an
 * attack group, and the seat waits a while before it ferries again. */
static void ai_ferry_end(int p, AiFerry *f, int now, int cooldown) {
    if (ai_trace() && cooldown)
        fprintf(stderr, "AI %d: ferry given up at stage %d\n", p, f->stage);
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (units && f->transport >= 0 && f->transport < count &&
        units[f->transport].alive == UNIT_ALIVE_ACTIVE &&
        units[f->transport].stable_id == f->transport_id &&
        !ai_held(World_Get(), f->transport))
        Units_OrderSetAggro(f->transport, f->aggro);
    if (!f->rider_id && f->slot >= 0 && f->slot < AI_GROUPS &&
        g_ai_groups[p][f->slot].kind == AI_GROUP_FERRY)
        g_ai_groups[p][f->slot].kind = AI_GROUP_ATTACK;
    f->stage = AI_FERRY_NONE;
    f->transport = -1;
    f->transport_id = 0;
    f->rider = -1;
    f->rider_id = 0;
    AiFerry *seat = &g_ai_ferry[p][0];
    if (now + cooldown > seat->cooldown_until) seat->cooldown_until = now + cooldown;
}

/* A transport of the seat with riders still aboard and no ferry to sail
 * sets them down by home, or where it is when it finds no shore there. */
static void ai_ferry_set_down(const GameWorld *world, const Unit *units, int unit_count,
                              int p, int t) {
    const AiPlayer *ap = &g_ai_players[p];
    int rider = -1;
    for (int i = 0; i < unit_count && rider < 0; i++)
        if (units[i].alive == UNIT_ALIVE_TRANSPORTED && units[i].carried_by == t) rider = i;
    if (rider < 0) return;
    int32_t lx = units[t].world_x, ly = units[t].world_y, sx = 0, sy = 0;
    int in_hold[64];
    int n = 0;
    for (int i = 0; i < unit_count && n < 64; i++)
        if (units[i].alive == UNIT_ALIVE_TRANSPORTED && units[i].carried_by == t) in_hold[n++] = i;
    if (ap->base_known)
        ai_landing_point(world, units, unit_count, t, ai_hardest_rider(world, units, in_hold, n),
                         ap->base_x, ap->base_y, &lx, &ly, &sx, &sy, 0, 0, 0);
    if (ai_trace())
        fprintf(stderr, "AI %d: transport %d sets its riders down at (%d,%d)\n", p, t, lx, ly);
    Units_OrderUnload(t, lx, ly);
}

/* The seat's first transport standing idle with riders aboard and no
 * ferry of its own, or -1. */
static int ai_ferry_stray(const Unit *units, int unit_count, int p) {
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p || u->cargo_count <= 0) continue;
        if (u->cmd_kind != UNIT_CMD_NONE || !ai_naval_is((int)u->def_idx, AI_NAVAL_TRANSPORT))
            continue;
        if (ai_in_ferry(p, i) || ai_held(World_Get(), i)) continue;
        return i;
    }
    return -1;
}

/* The members of the ferry's group still ashore and fit to carry, up to
 * cap, within 256 px of the boarding point when near is set. */
static int ai_ferry_riders(const Unit *units, int unit_count, int p, int slot, int t,
                           int near, int32_t px, int32_t py, int *out, int cap) {
    int n = 0;
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP && n < cap; i++) {
        if (i == t || g_ai_member[i] != slot + 1 || units[i].player_id != p) continue;
        if (units[i].alive != UNIT_ALIVE_ACTIVE || !Units_CanCarry(t, i)) continue;
        if (near && !ai_within(units[i].world_x, units[i].world_y, px, py, 256)) continue;
        out[n++] = i;
    }
    return n;
}

/* The forming group in slot boards the seat's free transport, walking to
 * a shore first for a ship. Who it cannot carry stays behind, a flyer
 * going at the target itself. 1 when the ferry is under way. */
static int ai_ferry_launch(const GameWorld *world, const Unit *units,
                           int unit_count, int p, int slot, int now) {
    AiPlayer *ap = &g_ai_players[p];
    AiFerry *seat = &g_ai_ferry[p][0];
    AiFerry *f = NULL;
    for (int k = 0; k < AI_FERRIES && !f; k++)
        if (g_ai_ferry[p][k].stage == AI_FERRY_NONE) f = &g_ai_ferry[p][k];
    const AiFerryAim *aim = &g_ai_ferry_aim[p];
    int t = ai_ferry_transport(world, units, unit_count, p);
    if (!f || t < 0 || aim->handle < 0) return 0;
    const UnitDef *td = Units_GetDef(units[t].def_idx);
    int riders[64];
    int n = 0;
    int cap = td->transport_capacity < 64 ? td->transport_capacity : 64;
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP && n < cap; i++) {
        if (i == t || g_ai_member[i] != slot + 1 || units[i].player_id != p) continue;
        if (units[i].alive != UNIT_ALIVE_ACTIVE || !ai_at_stage(ap, &units[i])) continue;
        if (ai_unit_hurt(&units[i]) || !Units_CanCarry(t, i)) continue;
        riders[n++] = i;
    }
    if (n == 0) {
        seat->cooldown_until = now + AI_FERRY_RETRY;
        return 0;
    }
    /* A type no landing suits stays behind, not the whole wave for it. */
    int ok = 0;
    while (n > 0 && !ok) {
        int hard = ai_hardest_rider(world, units, riders, n);
        ok = ai_landing_point(world, units, unit_count, t, hard, aim->x, aim->y,
                              &f->land_x, &f->land_y, &f->sea_x, &f->sea_y, 0, 0, 0);
        f->pick_x = units[riders[0]].world_x;
        f->pick_y = units[riders[0]].world_y;
        if (ok && !td->can_fly)
            ok = ai_landing_point(world, units, unit_count, t, hard, ap->base_x, ap->base_y,
                                  &f->pick_x, &f->pick_y, &f->pick_sx, &f->pick_sy, 0, 0, 0);
        if (ok) break;
        int kept = 0, drop = (int)units[hard].def_idx;
        for (int k = 0; k < n; k++)
            if ((int)units[riders[k]].def_idx != drop) riders[kept++] = riders[k];
        n = kept;
    }
    if (!ok) {
        seat->cooldown_until = now + AI_FERRY_RETRY;
        return 0;
    }
    g_ai_member[t] = 0;
    /* A transport under way holds its fire, so a fight never takes it off
     * its errand. Under A-019 an armed one holds its ground with fire on,
     * shooting as it sails, and its move or unload is not broken off. */
    f->aggro = units[t].aggro_mode;
    Units_OrderSetAggro(t, td->num_weapons > 0 && !(g_ai_tactics_off[p] & TAK_AI_TACTIC_LANDING)
                           ? UNIT_AGGRO_DEFENSIVE : UNIT_AGGRO_PASSIVE);
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
        if (g_ai_member[i] != slot + 1 || units[i].player_id != p) continue;
        int aboard = 0;
        for (int k = 0; k < n && !aboard; k++) aboard = riders[k] == i;
        if (aboard) continue;
        g_ai_member[i] = 0;
        const UnitDef *d = Units_GetDef(units[i].def_idx);
        if (d && d->can_fly && units[i].cmd_kind == UNIT_CMD_NONE)
            ai_dispatch_at(world, units, unit_count, i, p, d, aim->player,
                           aim->handle, aim->x, aim->y);
    }
    if (td->can_fly) {
        Units_OrderLoadList(t, riders, n, 0);
        f->stage = AI_FERRY_LOADING;
    } else {
        for (int k = 0; k < n; k++) Units_CommandMoveUnit(riders[k], f->pick_x, f->pick_y);
        Units_CommandMoveUnit(t, f->pick_sx, f->pick_sy);
        f->stage = AI_FERRY_GATHER;
    }
    AiGroup *g = &g_ai_groups[p][slot];
    g->mode = AI_GROUP_MARCHING;
    g->kind = AI_GROUP_FERRY;
    g->launch = n;
    g->target_player = aim->player;
    g->target_handle = aim->handle;
    g->target_stable_id = aim->id;
    g->target_x = aim->x;
    g->target_y = aim->y;
    f->slot = slot;
    f->transport = t;
    f->transport_id = units[t].stable_id;
    f->tick = now;
    f->tries = 0;
    g_ai_counts[p][TAK_AI_COUNT_FERRIES]++;
    if (ai_trace())
        fprintf(stderr, "AI %d: ferry of %d aboard %s from (%d,%d) for (%d,%d) at unit %d "
                "guard %d\n", p, n, td->unitname, f->pick_x, f->pick_y, f->land_x, f->land_y,
                aim->handle, aim->guard);
    return 1;
}

/* A ferry's turn each think: board once the wave is at the shore, sail
 * once it is aboard, set it down off the landing, and attack once it is
 * ashore. A stage that drags tries another landing or gives up. */
/* Whether a ride is under way for the seat. */
static int ai_ride_under_way(int p) {
    for (int k = 0; k < AI_FERRIES; k++)
        if (g_ai_ferry[p][k].stage != AI_FERRY_NONE && g_ai_ferry[p][k].rider_id) return 1;
    return 0;
}

/* Whether a ride under way is bound for the pad at (x, y): nobody else's. */
static int ai_ride_bound_for(int p, int32_t x, int32_t y) {
    for (int k = 0; k < AI_FERRIES; k++) {
        const AiFerry *f = &g_ai_ferry[p][k];
        if (f->stage != AI_FERRY_NONE && f->rider_id &&
            ai_within(x, y, f->ride_x, f->ride_y, 128)) return 1;
    }
    return 0;
}

/* Whether unit i is the builder of a ride under way, the ride's to order. */
static int ai_riding(int p, int i) {
    for (int k = 0; k < AI_FERRIES; k++) {
        const AiFerry *f = &g_ai_ferry[p][k];
        if (f->stage != AI_FERRY_NONE && f->rider_id && f->rider == i) return 1;
    }
    return 0;
}

/* The seat's transport free and nearest builder b that can carry it. */
static int ai_ride_transport(const Unit *units, int unit_count, int p, int b) {
    int best = -1;
    int64_t best_d = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
        if (u->under_construction || u->carried_by >= 0 || u->cargo_count > 0) continue;
        if (!ai_naval_is((int)u->def_idx, AI_NAVAL_TRANSPORT) || ai_in_ferry(p, i)) continue;
        if (ai_held(World_Get(), i)) continue;
        if (u->cmd_kind != UNIT_CMD_NONE && u->cmd_kind != UNIT_CMD_MOVE) continue;
        if (ai_unit_hurt(u) || !Units_CanCarry(i, b)) continue;
        int64_t d = ai_dist2_units(u, &units[b]);
        if (best >= 0 && d >= best_d) continue;
        best = i;
        best_d = d;
    }
    return best;
}

/* A builder of the seat rides a free transport to the ground by a pad, the
 * trick of the Dark Mason on a Ghost Ship (A-016). Never the monarch, one
 * ride at a time, and not to where enemy arms stand near. 1 when under way. */
static int ai_ride_start(const GameWorld *world, const Unit *units, int unit_count,
                         int builder, int32_t pad_x, int32_t pad_y, int walks, int now) {
    const Unit *bu = &units[builder];
    int p = bu->player_id;
    const UnitDef *bd = Units_GetDef(bu->def_idx);
    if (!bd || bd->commander || ai_unit_is_monarch(bd)) return 0;
    if (g_ai_tactics_off[p] & TAK_AI_TACTIC_RIDE) return 0;
    if (ai_ride_under_way(p)) return 0;
    AiFerry *f = NULL;
    for (int k = 0; k < AI_FERRIES && !f; k++)
        if (g_ai_ferry[p][k].stage == AI_FERRY_NONE) f = &g_ai_ferry[p][k];
    if (!f) return 0;
    int t = ai_ride_transport(units, unit_count, p, builder);
    if (t < 0) return 0;
    const UnitDef *td = Units_GetDef(units[t].def_idx);
    ai_guard_build(world, units, unit_count, p);
    if (ai_guard_at(pad_x, pad_y) > 0) return 0;
    if (!ai_landing_point(world, units, unit_count, t, builder, pad_x, pad_y,
                          &f->land_x, &f->land_y, &f->sea_x, &f->sea_y, 0, 0, 0)) return 0;
    if (walks && ai_approx_dist((int64_t)f->land_x - pad_x, (int64_t)f->land_y - pad_y) +
                 AI_RIDE_SAVES_PX >
                 ai_approx_dist((int64_t)bu->world_x - pad_x, (int64_t)bu->world_y - pad_y))
        return 0;
    if (!td->can_fly &&
        !ai_landing_point(world, units, unit_count, t, builder, bu->world_x, bu->world_y,
                          &f->pick_x, &f->pick_y, &f->pick_sx, &f->pick_sy, 0, 0, 0)) return 0;
    g_ai_member[t] = 0;
    f->aggro = units[t].aggro_mode;
    Units_OrderSetAggro(t, UNIT_AGGRO_PASSIVE);
    if (td->can_fly) {
        Units_OrderLoadList(t, &builder, 1, 0);
        f->stage = AI_FERRY_LOADING;
    } else {
        Units_CommandMoveUnit(builder, f->pick_x, f->pick_y);
        Units_CommandMoveUnit(t, f->pick_sx, f->pick_sy);
        f->stage = AI_FERRY_GATHER;
    }
    f->slot = -1;
    f->transport = t;
    f->transport_id = units[t].stable_id;
    f->rider = builder;
    f->rider_id = bu->stable_id;
    f->ride_x = pad_x;
    f->ride_y = pad_y;
    f->tick = now;
    f->tries = 0;
    g_ai_counts[p][TAK_AI_COUNT_RIDES]++;
    if (ai_trace())
        fprintf(stderr, "AI %d: %s rides %s for the pad at (%d,%d), down at (%d,%d)\n", p,
                bd->unitname, td->unitname, pad_x, pad_y, f->land_x, f->land_y);
    return 1;
}

/* A ride's turn each think. It ends when the builder is ashore, and the seat
 * then builds on the pad as it would any other. A hold left with the builder
 * in it sets it down as any stray does. */
static void ai_ride_step(const Unit *units, int unit_count, int p, AiFerry *f, int now) {
    int t = f->transport, b = f->rider;
    if (t < 0 || t >= unit_count || units[t].alive != UNIT_ALIVE_ACTIVE ||
        units[t].stable_id != f->transport_id || ai_held(World_Get(), t)) {
        ai_ferry_end(p, f, now, AI_FERRY_LOST_RETRY);
        return;
    }
    const Unit *tu = &units[t];
    const UnitDef *td = Units_GetDef(tu->def_idx);
    int alive = b >= 0 && b < unit_count && units[b].stable_id == f->rider_id &&
                (units[b].alive == UNIT_ALIVE_ACTIVE || units[b].alive == UNIT_ALIVE_TRANSPORTED);
    if (!alive) {
        if (tu->cmd_kind == UNIT_CMD_LOAD) Units_OrderStop(t);
        ai_ferry_end(p, f, now, AI_FERRY_RETRY);
        return;
    }
    int aboard = units[b].alive == UNIT_ALIVE_TRANSPORTED && units[b].carried_by == t;
    int age = now - f->tick;
    if (f->stage == AI_FERRY_GATHER) {
        int ship_in = ai_within(tu->world_x, tu->world_y, f->pick_sx, f->pick_sy, 128) ||
                      tu->cmd_kind == UNIT_CMD_NONE;
        int here = ai_within(units[b].world_x, units[b].world_y, f->pick_x, f->pick_y, 256);
        if (!(ship_in && here) && age <= AI_FERRY_GATHER_TICKS) return;
        Units_OrderLoadList(t, &b, 1, 0);
        f->stage = AI_FERRY_LOADING;
        f->tick = now;
        return;
    }
    if (f->stage == AI_FERRY_LOADING) {
        if (!aboard) {
            if (tu->cmd_kind == UNIT_CMD_LOAD && age <= AI_FERRY_GATHER_TICKS) return;
            if (tu->cmd_kind == UNIT_CMD_LOAD) Units_OrderStop(t);
            ai_ferry_end(p, f, now, AI_FERRY_RETRY);
            return;
        }
        if (td->can_fly) {
            Units_OrderUnload(t, f->land_x, f->land_y);
            f->stage = AI_FERRY_LANDING;
        } else {
            Units_CommandMoveUnit(t, f->sea_x, f->sea_y);
            f->sail_x = tu->world_x;
            f->sail_y = tu->world_y;
            f->stage = AI_FERRY_SAILING;
        }
        f->tick = now;
        return;
    }
    if (!aboard) {
        ai_ferry_end(p, f, now, 0);
        return;
    }
    if (f->stage == AI_FERRY_SAILING) {
        int there = ai_within(tu->world_x, tu->world_y, f->sea_x, f->sea_y, 128);
        if (!there && tu->cmd_kind == UNIT_CMD_MOVE && age <= AI_FERRY_SAIL_TICKS) return;
        Units_OrderUnload(t, f->land_x, f->land_y);
        f->stage = AI_FERRY_LANDING;
        f->tick = now;
        return;
    }
    if (tu->cmd_kind == UNIT_CMD_UNLOAD && age <= AI_FERRY_SAIL_TICKS) return;
    ai_ferry_end(p, f, now, AI_FERRY_RETRY);
}

static void ai_ferry_step(const GameWorld *world, const Unit *units,
                          int unit_count, int p, AiFerry *f, int now) {
    if (f->stage == AI_FERRY_NONE) return;
    if (f->rider_id) {
        ai_ride_step(units, unit_count, p, f, now);
        return;
    }
    int t = f->transport;
    const AiGroup *g = f->slot >= 0 && f->slot < AI_GROUPS ? &g_ai_groups[p][f->slot] : NULL;
    if (!g || g->kind != AI_GROUP_FERRY || t < 0 || t >= unit_count ||
        units[t].alive != UNIT_ALIVE_ACTIVE || units[t].stable_id != f->transport_id ||
        ai_held(world, t)) {
        /* A crossing lost with its transport waits longer to try again. */
        int lost = g && g->kind == AI_GROUP_FERRY;
        g_ai_counts[p][TAK_AI_COUNT_FERRIES_SUNK] +=
            t < 0 || t >= unit_count || units[t].alive != UNIT_ALIVE_ACTIVE ||
            units[t].stable_id != f->transport_id;
        ai_ferry_end(p, f, now, lost ? AI_FERRY_LOST_RETRY : AI_FERRY_RETRY);
        return;
    }
    const Unit *tu = &units[t];
    const UnitDef *td = Units_GetDef(tu->def_idx);
    if (!td->can_fly) ai_ship_clear_way(world, units, unit_count, p, t);
    int aboard = 0, ashore = 0;
    int in_hold[64];
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
        if (units[i].player_id != p) continue;
        if (units[i].alive == UNIT_ALIVE_TRANSPORTED && units[i].carried_by == t) {
            /* Whoever is in the hold goes with the wave. */
            g_ai_member[i] = (uint8_t)(f->slot + 1);
            if (aboard < 64) in_hold[aboard] = i;
            aboard++;
        } else if (g_ai_member[i] == f->slot + 1 && units[i].alive == UNIT_ALIVE_ACTIVE) {
            ashore++;
        }
    }
    int age = now - f->tick;
    if (f->stage == AI_FERRY_GATHER) {
        int riders[64];
        int here = ai_ferry_riders(units, unit_count, p, f->slot, t, 1, f->pick_x,
                                   f->pick_y, riders, 64);
        int ship_in = ai_within(tu->world_x, tu->world_y, f->pick_sx, f->pick_sy, 128) ||
                      tu->cmd_kind == UNIT_CMD_NONE;
        if (ashore == 0) { ai_ferry_end(p, f, now, AI_FERRY_RETRY); return; }
        if (!(ship_in && here * 3 >= ashore * 2) && age <= AI_FERRY_GATHER_TICKS) return;
        if (here == 0) { ai_ferry_end(p, f, now, AI_FERRY_RETRY); return; }
        Units_OrderLoadList(t, riders, here, 0);
        f->stage = AI_FERRY_LOADING;
        f->tick = now;
        return;
    }
    if (f->stage == AI_FERRY_LOADING) {
        int done = tu->cmd_kind != UNIT_CMD_LOAD;
        if (aboard == 0) {
            if (done || age > AI_FERRY_LOAD_TICKS) ai_ferry_end(p, f, now, AI_FERRY_RETRY);
            return;
        }
        if (ashore > 0 && !done && age <= AI_FERRY_LOAD_TICKS) return;
        /* Who did not get aboard stays behind. */
        for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++)
            if (g_ai_member[i] == f->slot + 1 && units[i].player_id == p &&
                units[i].alive == UNIT_ALIVE_ACTIVE)
                g_ai_member[i] = 0;
        if (tu->cmd_kind == UNIT_CMD_LOAD) Units_OrderStop(t);
        if (td->can_fly) {
            Units_OrderUnload(t, f->land_x, f->land_y);
            f->stage = AI_FERRY_LANDING;
        } else {
            Units_CommandMoveUnit(t, f->sea_x, f->sea_y);
            f->sail_x = tu->world_x;
            f->sail_y = tu->world_y;
            f->stage = AI_FERRY_SAILING;
        }
        if (ai_trace())
            fprintf(stderr, "AI %d: ferry sails with %d aboard for (%d,%d)\n", p,
                    aboard, f->land_x, f->land_y);
        f->tick = now;
        f->tries = 1;
        return;
    }
    if (aboard == 0) {
        /* Set down at home again after the landings failed is no landing. */
        int home = f->tries > AI_FERRY_LANDINGS;
        if (!home) {
            g_ai_counts[p][TAK_AI_COUNT_LANDINGS]++;
            g_ai_counts[p][TAK_AI_COUNT_ASHORE] += ashore;
        }
        if (!home && g_ai_first_landing[p] < 0) g_ai_first_landing[p] = now;
        if (ai_trace()) fprintf(stderr, "AI %d: ferry %s %d\n", p,
                                home ? "came home with" : "landed", ashore);
        ai_ferry_end(p, f, now, home ? AI_FERRY_RETRY : 0);
        return;
    }
    if (f->stage == AI_FERRY_SAILING) {
        int there = ai_within(tu->world_x, tu->world_y, f->sea_x, f->sea_y, 128);
        if (!there && tu->cmd_kind == UNIT_CMD_MOVE && age <= AI_FERRY_SAIL_TICKS) return;
        if (!there && age <= AI_FERRY_SAIL_TICKS &&
            !ai_within(tu->world_x, tu->world_y, f->sail_x, f->sail_y, AI_SAIL_LEG_PX)) {
            /* A crossing cut short sails on from where it got to. */
            Units_CommandMoveUnit(t, f->sea_x, f->sea_y);
            f->sail_x = tu->world_x;
            f->sail_y = tu->world_y;
            return;
        }
        Units_OrderUnload(t, f->land_x, f->land_y);
        f->stage = AI_FERRY_LANDING;
        f->tick = now;
        return;
    }
    if (tu->cmd_kind == UNIT_CMD_UNLOAD && age <= AI_FERRY_SAIL_TICKS) {
        /* Those set down clear the landing for the rest, inland. */
        int32_t dx = g->target_x - f->land_x, dy = g->target_y - f->land_y;
        int32_t len = ai_approx_dist(dx, dy);
        int32_t bx = f->land_x, by = f->land_y;
        if (len > 0) {
            bx += (int32_t)((int64_t)dx * AI_BEACH_PX / len);
            by += (int32_t)((int64_t)dy * AI_BEACH_PX / len);
        }
        for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
            const Unit *u = &units[i];
            if (g_ai_member[i] != f->slot + 1 || u->player_id != p) continue;
            if (u->alive != UNIT_ALIVE_ACTIVE || u->cmd_kind != UNIT_CMD_NONE) continue;
            if (!ai_within(u->world_x, u->world_y, f->land_x, f->land_y, AI_BEACH_PX)) continue;
            Units_CommandMoveUnit(i, bx & ~15, by & ~15);
        }
        return;
    }
    /* The landing failed or dragged: another, and after a few the wave
     * is set down at home again. */
    const AiPlayer *ap = &g_ai_players[p];
    if (ai_trace())
        fprintf(stderr, "AI %d: ferry landing %d failed at (%d,%d), %d aboard, transport "
                "at (%d,%d) cmd %d\n", p, f->tries, f->land_x, f->land_y, aboard,
                tu->world_x, tu->world_y, tu->cmd_kind);
    int32_t aim_x = g->target_x, aim_y = g->target_y;
    if (f->tries >= AI_FERRY_LANDINGS) { aim_x = ap->base_x; aim_y = ap->base_y; }
    int32_t fail_x = f->land_x, fail_y = f->land_y;
    int hard = ai_hardest_rider(world, units, in_hold, aboard < 64 ? aboard : 64);
    if (f->tries <= AI_FERRY_LANDINGS &&
        ai_landing_point(world, units, unit_count, t, hard, aim_x, aim_y, &f->land_x, &f->land_y,
                         &f->sea_x, &f->sea_y, 1, fail_x, fail_y)) {
        if (td->can_fly) {
            Units_OrderUnload(t, f->land_x, f->land_y);
            f->stage = AI_FERRY_LANDING;
        } else {
            Units_CommandMoveUnit(t, f->sea_x, f->sea_y);
            f->sail_x = tu->world_x;
            f->sail_y = tu->world_y;
            f->stage = AI_FERRY_SAILING;
        }
        f->tries++;
        f->tick = now;
        return;
    }
    ai_ferry_end(p, f, now, AI_FERRY_RETRY);
    ai_ferry_set_down(world, units, unit_count, p, t);
}

static void ai_ferry_update(const GameWorld *world, const Unit *units,
                            int unit_count, int p, int now) {
    for (int k = 0; k < AI_FERRIES; k++)
        ai_ferry_step(world, units, unit_count, p, &g_ai_ferry[p][k], now);
}

/* The best transport a maker of def maker_def puts up for the seat, by
 * the largest hold the profile lets it have, or -1. */
static int ai_transport_usable(int p, int i, const Unit *u);

static int ai_transport_def_of(const Unit *units, int unit_count, int p,
                               int maker_def) {
    int kids[32];
    int n = Units_GetBuildables(maker_def, kids, 32);
    int best = -1, best_cap = 0;
    for (int k = 0; k < n; k++) {
        if (!ai_naval_is(kids[k], AI_NAVAL_TRANSPORT)) continue;
        if (ai_weight_of(p, kids[k]) <= 0.0f) continue;
        /* A hulk at the far shore or a ship on water that does not lead to
         * the target's holds no place under the profile's limit, or one
         * such hold would end the seat's crossings. */
        int32_t lim = kids[k] < AI_MAX_DEFS ? g_ai_limit[kids[k]] : -1;
        int fit = 0;
        AiSeaMemo memo = { -1, 0, 0, 0 };
        for (int i = 0; lim >= 0 && i < unit_count; i++)
            fit += units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == p &&
                   (int)units[i].def_idx == kids[k] && ai_transport_usable(p, i, &units[i]) &&
                   ai_sails_to_target(World_Get(), p, kids[k], 0, units[i].world_x,
                                      units[i].world_y, &memo);
        if (lim >= 0 && fit >= lim) continue;
        int cap = Units_GetDef(kids[k])->transport_capacity;
        if (cap > best_cap) { best = kids[k]; best_cap = cap; }
    }
    return best;
}

/* A warship a maker of def maker_def can put up for the seat, or -1. With
 * draw set, one drawn by the original's weights (legacy:21300). */
static int ai_warship_def_of(const Unit *units, int unit_count, int p, int maker_def, int draw) {
    int kids[32];
    int n = Units_GetBuildables(maker_def, kids, 32);
    int pick = -1;
    int32_t total = 0;
    for (int k = 0; k < n; k++) {
        if (!ai_naval_is(kids[k], AI_NAVAL_WARSHIP)) continue;
        if (ai_weight_of(p, kids[k]) <= 0.0f) continue;
        if (!ai_limit_allows(units, unit_count, p, kids[k])) continue;
        if (!draw) return kids[k];
        int32_t w = ai_desirability(units, unit_count, p, kids[k]);
        if (w < 1) w = 1;
        total += w;
        if ((int32_t)ai_rand((uint32_t)total) < w) pick = kids[k];
    }
    return pick;
}

/* The nearest step toward a first transport this think's builders can
 * take, 2 for none, read by the builders that may take it. */
static int g_ai_sea_depth[TAK_MAX_PLAYERS + 1];

/* Under A-019 the step a walker of def builder_def takes toward a seat's
 * first transport: a yard or a walking maker, as Zhon's Beast Lord, at
 * depth 0, or a walker that puts one up, as the Beast Tamer, at depth 1. */
static int ai_sea_step_of(const Unit *units, int unit_count, int p, int builder_def,
                          int *depth) {
    int kids[32];
    int n = Units_GetBuildables(builder_def, kids, 32);
    int best = -1, best_d = 2;
    for (int k = 0; k < n; k++) {
        const UnitDef *kd = Units_GetDef(kids[k]);
        if (!kd || kids[k] == builder_def) continue;
        int d = ai_naval_is(kids[k], AI_NAVAL_YARD) ? 0
              : ai_naval_is(kids[k], AI_NAVAL_MAKER) && kd->max_velocity > 0.0f ? 0
              : ai_naval_is(kids[k], AI_NAVAL_SOURCE_BUILDER) ? 1 : 2;
        if (d >= best_d || ai_weight_of(p, kids[k]) <= 0.0f ||
            !ai_limit_allows(units, unit_count, p, kids[k])) continue;
        best = kids[k];
        best_d = d;
    }
    if (depth) *depth = best_d;
    return best;
}

/* The yard a builder of def builder_def puts up for the seat, or -1. */
static int ai_yard_def_of(const Unit *units, int unit_count, int p,
                          int builder_def) {
    if (!(g_ai_tactics_off[p] & TAK_AI_TACTIC_LANDING))
        return ai_sea_step_of(units, unit_count, p, builder_def, NULL);
    int kids[32];
    int n = Units_GetBuildables(builder_def, kids, 32);
    for (int k = 0; k < n; k++) {
        if (!ai_naval_is(kids[k], AI_NAVAL_YARD)) continue;
        if (ai_weight_of(p, kids[k]) <= 0.0f) continue;
        if (ai_limit_allows(units, unit_count, p, kids[k])) return kids[k];
    }
    return -1;
}

/* Whether a square of open water lies in front of what goes up at (x, y):
 * past the pad of a yard, which faces south as the seat builds it, and
 * round a ship. */
static int ai_shore_open(const GameWorld *world, const MoveClassDef *mc, const UnitDef *sd,
                         int def_idx, int32_t x, int32_t y) {
    const UnitDef *d = Units_GetDef(def_idx);
    int32_t cy = y;
    if (d && d->max_velocity <= 0.0f) cy += d->footprint_z * 8 + AI_SHORE_OPEN_CELLS * 8;
    int tx = (int)(x >> 4) - AI_SHORE_OPEN_CELLS / 2;
    int ty = (int)(cy >> 4) - AI_SHORE_OPEN_CELLS / 2;
    if (tx < 0 || ty < 0) return 0;
    return TAK_PathClearanceAt(world, mc, sd->max_slope, tx, ty) >= AI_SHORE_OPEN_CELLS;
}

/* A site for def on water near home that ship_def's class sails from to
 * the water by the wave target, one the builder can get to, so what goes
 * up there can go to sea. 1 and the site when one is found. */
static int ai_shore_site(const Unit *units, int actor_idx, int p, int def_idx,
                         int ship_def, int32_t *out_x, int32_t *out_y) {
    const GameWorld *world = World_Get();
    const AiPlayer *ap = &g_ai_players[p];
    const UnitDef *sd = Units_GetDef(ship_def);
    if (!world || !ap->base_known || !sd || ap->target_handle < 0) return 0;
    int landing = !(g_ai_tactics_off[p] & TAK_AI_TACTIC_LANDING);
    const MoveClassDef *mc = sd->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo, sd->movement_class)
                           : NULL;
    int32_t wx = -1, wy = -1;
    if (!ai_target_water(world, p, ship_def, &wx, &wy)) return 0;
    int unit_count = 0;
    AiOnWay on_way;
    (void)Units_GetActive(&unit_count);
    ai_on_way_read(units, unit_count, p, &on_way);
    /* First with open water in front of it, so what it launches, and what
     * passes, has room. A shore with none takes the nearest there is. Near
     * home first, then near the builder, since home can lie far inland of
     * any bank a walker gets within reach of. */
    for (int near_builder = 0; near_builder < 2; near_builder++) {
        int32_t cx = near_builder ? units[actor_idx].world_x : ap->base_x;
        int32_t cy = near_builder ? units[actor_idx].world_y : ap->base_y;
        for (int room = 1; room >= 0; room--) {
            int checks = AI_SHORE_CHECKS;
            for (int r = 64; r <= AI_SHORE_REACH && checks > 0; r += 64) {
                for (int k = -r; k <= r && checks > 0; k += 64) {
                    const int32_t c[4][2] = {
                        { cx + k, cy - r }, { cx + k, cy + r },
                        { cx - r, cy + k }, { cx + r, cy + k },
                    };
                    for (int i = 0; i < 4 && checks > 0; i++) {
                        int32_t x = c[i][0] & ~15, y = c[i][1] & ~15;
                        if (!Units_IsBuildSiteFree(def_idx, x, y)) continue;
                        if (ai_on_way_overlaps(&on_way, def_idx, x, y)) continue;
                        if (g_ai_site_kept &&
                            !ai_monarch_ground(g_ai_site_kept, x, y, g_ai_site_reach))
                            continue;
                        if (!TAK_PathGroundConnected(world, mc, sd->max_slope, x, y, wx, wy))
                            continue;
                        if (room && !ai_shore_open(world, mc, sd, def_idx, x, y)) continue;
                        /* Under A-019 not where enemy arms would kill the frame. */
                        if (landing && ai_guard_at(x, y) > 0) continue;
                        checks--;
                        if (!(landing ? ai_shore_reachable(units, actor_idx, def_idx, x, y)
                                      : ai_site_reachable(units, actor_idx, def_idx, x, y)))
                            continue;
                        *out_x = x;
                        *out_y = y;
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

/* A build of def by the actor, a walker's yard or ship on water that
 * reaches the target's. A search that finds none holds the seat's water
 * builds back a while. */
static int ai_try_start_on_shore(int actor_idx, int def_idx, int p) {
    const UnitDef *d = Units_GetDef(def_idx);
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    const UnitDef *ad = units ? Units_GetDef(units[actor_idx].def_idx) : NULL;
    if (!d || !ad) return 0;
    int ship_def = def_idx;
    if (ai_naval_is(def_idx, AI_NAVAL_YARD))
        ship_def = ai_transport_def_of(units, unit_count, p, def_idx);
    const GameWorld *world = World_Get();
    if (ad->max_velocity <= 0.0f) {
        /* A yard trains only a ship that can sail to the target's water. */
        AiSeaMemo memo = { -1, 0, 0, 0 };
        if (ship_def >= 0 && world &&
            !ai_sails_to_target(world, p, ship_def, 1, units[actor_idx].world_x,
                                units[actor_idx].world_y, &memo))
            return 0;
        return ai_try_start_build_def(actor_idx, def_idx);
    }
    if (ship_def < 0 || !ai_def_is_ship(Units_GetDef(ship_def)))
        return ai_try_start_build_def(actor_idx, def_idx);
    int32_t x = 0, y = 0;
    if (!ai_shore_site(units, actor_idx, p, def_idx, ship_def, &x, &y)) {
        /* A kept monarch's ground is not the seat's, so the rest still look. */
        if (!g_ai_site_kept)
            g_ai_ferry[p][0].build_until = ai_clock(world) + AI_FERRY_RETRY;
        return 0;
    }
    return ai_begin_building(actor_idx, def_idx, x, y);
}

/* Read the wave state for the group that is forming and pick the
 * members with a part of their own: the one that would scout, the idle
 * one at the staging point nearest the target, and the ones that would
 * raid, the fastest there. A march out is the only order the seat
 * gives a member that is not fighting, so one member marching out
 * means the seat already has someone out. */
static int ai_seat_phase(const GameWorld *world, int p);

/* Whether a deadline of `period` ticks falls on this tick of the
 * seat's, counted from the seat's own phase so a seat that thinks off
 * tick 0 meets it too. */
static int ai_wave_due(const GameWorld *world, int p, int now, int period) {
    return ((now - ai_seat_phase(world, p)) % period) == 0;
}

int TAK_AI_DebugPatienceDue(const GameWorld *world, int player_id, int now) {
    return ai_wave_due(world, player_id, now, AI_WAVE_PATIENCE);
}

static void ai_read_wave(const GameWorld *world, const Unit *units,
                         int unit_count, int p, int now, int forming,
                         AiWaveState *ws, AiWaveRead *rd) {
    AiPlayer *ap = &g_ai_players[p];
    memset(ws, 0, sizeof(*ws));
    memset(rd, 0, sizeof(*rd));
    rd->scout = -1;
    ws->target_known = ap->target_handle >= 0 && ap->target_handle < unit_count;
    if (ws->target_known)
        ws->target_seen = ai_visible_to(world, p, &units[ap->target_handle]);
    ws->patience_due = ai_wave_due(world, p, now, AI_WAVE_PATIENCE);
    ws->siege_due = ai_wave_due(world, p, now, AI_WAVE_SIEGE);

    /* The strength at the target is what can be seen there now, or
     * what was last seen there while that is still believed. */
    if (ws->target_known) {
        uint32_t id = units[ap->target_handle].stable_id;
        int32_t seen = AI_Influence_At(p, AI_INF_THREAT, ap->target_x,
                                       ap->target_y);
        if (ws->target_seen || seen > 0) {
            ap->target_strength = seen;
            ap->target_strength_id = id;
            ap->target_strength_tick = now;
        }
        if (ap->target_strength_id == id && ap->target_strength_tick >= 0 &&
            now - ap->target_strength_tick <= AI_STRENGTH_MEMORY) {
            ws->enemy_at_target = ap->target_strength;
        }
    }

    int32_t scout_d = 0;
    int32_t raid_speed[AI_HTN_RAID_SIZE];
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
        if (u->under_construction || ai_held(world, i)) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!ai_def_is_mobile_combat(d)) continue;
        ws->members++;
        if (ai_marching_out(ap, u)) ws->marching = 1;
        if (forming < 0 || ai_member_slot(units, i, p) != forming) continue;
        if (u->cmd_kind != UNIT_CMD_NONE || !ai_at_stage(ap, u)) continue;
        ws->massed++;
        ws->wave_value += AI_UnitCombatValue(d);
        int32_t dist = ai_approx_dist((int64_t)u->world_x - ap->target_x,
                                      (int64_t)u->world_y - ap->target_y);
        if (rd->scout < 0 || dist < scout_d) { rd->scout = i; scout_d = dist; }
        /* The fastest at the staging point, earlier handle first. */
        int32_t speed = (int32_t)(d->max_velocity * 256.0f);
        int at = rd->raider_count;
        while (at > 0 && raid_speed[at - 1] < speed) at--;
        if (at < AI_HTN_RAID_SIZE) {
            int last = rd->raider_count < AI_HTN_RAID_SIZE ? rd->raider_count
                                                           : AI_HTN_RAID_SIZE - 1;
            for (int k = last; k > at; k--) {
                rd->raiders[k] = rd->raiders[k - 1];
                raid_speed[k] = raid_speed[k - 1];
            }
            rd->raiders[at] = i;
            raid_speed[at] = speed;
            if (rd->raider_count < AI_HTN_RAID_SIZE) rd->raider_count++;
        }
    }
    ws->launch = AI_Htn_LaunchCount(ws->members);
    if (ws->target_known && rd->raider_count == AI_HTN_RAID_SIZE)
        ws->raid_known = ai_find_raid(world, units, unit_count, p, ap,
                                      &rd->raid_x, &rd->raid_y);
}

/* What the members of one group face in the field, or with slot -1
 * what the seat's loose fighters do. Both sides off the same maps, a
 * cell counted once, so the two are spread alike and can be compared. */
static void ai_read_field(const Unit *units, int unit_count, int p, int slot,
                          AiWaveState *ws) {
    const AiPlayer *ap = &g_ai_players[p];
    int cells[16];
    int n_cells = 0;
    ws->field = 0;
    ws->field_value = ws->field_threat = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
        if (u->under_construction || ai_at_stage(ap, u)) continue;
        if (!ai_def_is_mobile_combat(Units_GetDef(u->def_idx))) continue;
        if (ai_member_slot(units, i, p) != slot) continue;
        ws->field++;
        int cx = 0, cy = 0;
        if (!AI_Influence_CellOf(u->world_x, u->world_y, &cx, &cy)) continue;
        int key = (cy << 8) | cx, dup = 0;
        for (int k = 0; k < n_cells && !dup; k++)
            if (cells[k] == key) dup = 1;
        if (dup || n_cells >= 16) continue;
        cells[n_cells++] = key;
        ws->field_value += AI_Influence_Cell(p, AI_INF_PRESENCE, cx, cy);
        ws->field_threat += AI_Influence_Cell(p, AI_INF_THREAT, cx, cy);
    }
}

/* The same member may be both the nearest and among the fastest, so
 * the part it plays is the one the plan has a use for. */
static AiRole ai_wave_role(const AiWaveRead *rd, const AiWavePlan *plan,
                           int handle) {
    int raids = 0;
    for (int k = 0; k < plan->step_count; k++)
        if (plan->steps[k] == AI_TASK_RAID) raids = 1;
    if (!raids) return handle == rd->scout ? AI_ROLE_SCOUT : AI_ROLE_MEMBER;
    for (int k = 0; k < rd->raider_count; k++)
        if (rd->raiders[k] == handle) return AI_ROLE_RAIDER;
    return AI_ROLE_MEMBER;
}

/* A spot round home unit i can walk to and stand on, or home's own point
 * left as it is. A walker's radius is its class's, a fifth of that at
 * least 160 px when badly hurt (legacy:17704-17708). */
static void ai_home_spot(const GameWorld *world, const Unit *units, int i, int p,
                         int32_t *x, int32_t *y) {
    const AiPlayer *ap = &g_ai_players[p];
    const Unit *u = &units[i];
    const UnitDef *d = Units_GetDef(u->def_idx);
    if (!world || !d || d->can_fly) return;
    int32_t radius = d->commander ? AI_ROAM_MONARCH_PX
                   : (d->cap_flags & UNIT_CAP_BUILDER) ? AI_ROAM_BUILDER_PX : AI_ROAM_FIGHTER_PX;
    if (u->max_health > 0 && u->health * 4 < u->max_health) {
        radius /= 5;
        if (radius < 160) radius = 160;
    }
    const MoveClassDef *mc = d->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo, d->movement_class) : NULL;
    for (int k = 0; k < AI_ROAM_DRAWS; k++) {
        int32_t r = (int32_t)ai_rand((uint32_t)radius);
        float a = (float)ai_rand(65536) * (6.2831855f / 65536.0f);
        int32_t px = (ap->base_x - (int32_t)(tak_sinf(a) * (float)r)) & ~15;
        int32_t py = (ap->base_y - (int32_t)(tak_cosf(a) * (float)r)) & ~15;
        if (px < 32 || py < 32 || !ai_class_fits(world, mc, d, px, py)) continue;
        if (!TAK_PathGroundConnected(world, mc, d->max_slope, u->world_x, u->world_y, px, py))
            continue;
        *x = px;
        *y = py;
        return;
    }
}

/* Whether another walker of the seat stands right on idle unit i. */
static int ai_unit_crowded(const Unit *units, int unit_count, int i, int p) {
    static int near[AI_NEAR_CAP];
    const Unit *u = &units[i];
    int nn = Units_Candidates(u->world_x - AI_CROWD_PX, u->world_y - AI_CROWD_PX,
                              u->world_x + AI_CROWD_PX, u->world_y + AI_CROWD_PX,
                              near, AI_NEAR_CAP);
    for (int k = 0; k < (nn < 0 ? unit_count : nn); k++) {
        int h = nn < 0 ? k : near[k];
        if (h == i || h < 0 || h >= unit_count) continue;
        const Unit *o = &units[h];
        if (o->alive != UNIT_ALIVE_ACTIVE || o->player_id != p) continue;
        const UnitDef *od = Units_GetDef(o->def_idx);
        if (!od || od->max_velocity <= 0.0f || od->can_fly) continue;
        if (ai_within(o->world_x, o->world_y, u->world_x, u->world_y, AI_CROWD_PX)) return 1;
    }
    return 0;
}

/* Bring a member in the field home. One order, not one a think. */
static void ai_fall_back(const Unit *units, int actor_idx, int p) {
    const AiPlayer *ap = &g_ai_players[p];
    const Unit *u = &units[actor_idx];
    if (!ap->base_known) return;
    if (u->cmd_kind == UNIT_CMD_MOVE &&
        ai_within(u->cmd_x, u->cmd_y, ap->base_x, ap->base_y, AI_ROAM_FIGHTER_PX)) return;
    /* Home is on land: a ship sent there packs into the nearest inlet. */
    const GameWorld *world = World_Get();
    if (world && ai_def_is_ship(Units_GetDef(u->def_idx))) {
        int count = 0;
        (void)Units_GetActive(&count);
        int32_t x = 0, y = 0;
        if (u->cmd_kind == UNIT_CMD_MOVE &&
            ai_within(u->cmd_x, u->cmd_y, ap->base_x, ap->base_y, AI_SHORE_REACH)) return;
        /* Its berth may lie past the gathering's radius, and there it stays. */
        if (ai_within(u->world_x, u->world_y, ap->base_x, ap->base_y, AI_SHORE_REACH) &&
            ai_ship_settled(world, units, count, p, actor_idx)) return;
        if (ai_ship_berth(world, units, count, p, actor_idx, -1, &x, &y)) {
            Units_CommandMoveUnit(actor_idx, x, y);
            return;
        }
    }
    /* A spot round home, not its one point, or the army packs on it. */
    int32_t hx = ap->base_x, hy = ap->base_y;
    if (!(g_ai_tactics_off[p] & TAK_AI_TACTIC_SPACING))
        ai_home_spot(world, units, actor_idx, p, &hx, &hy);
    Units_CommandMoveUnit(actor_idx, hx, hy);
}

static void ai_raid_at(const Unit *units, int actor_idx, int p,
                       const UnitDef *def, int target_player, int32_t x,
                       int32_t y) {
    if (!ai_unit_ground_reaches(&units[actor_idx], def, x, y)) return;
    ai_commit(units, actor_idx);
    Units_CommandMoveUnit(actor_idx, x, y);
    ai_count_order(p, target_player, 1);
}


/* A walking builder that is badly hurt with the enemy about drops what
 * it is doing and makes for home (legacy:17205-17231). Badly hurt is
 * under a quarter of its hit points, under an eighth when it carries a
 * weapon it can pay for, and twice either when its own mana is half
 * gone. The original sends it to a random point within 320 of the
 * brain's centre (legacy:17458), and so does this. */
#define AI_BUILDER_HOME_PX 320

static int ai_builder_retreats(const Unit *units, int actor_idx, int p,
                               const UnitDef *def) {
    const AiPlayer *ap = &g_ai_players[p];
    const Unit *u = &units[actor_idx];
    if (!ap->base_known || u->max_health <= 0) return 0;
    int armed = def->num_weapons > 0 &&
                (float)def->weapons[0].mana_per_shot <= u->mana + 0.01f;
    int mult = (u->mana_max > 0.0f && u->mana * 2.0f <= u->mana_max) ? 2 : 1;
    if (u->health >= u->max_health * mult / ((armed + 1) * 4)) return 0;
    if (AI_Influence_At(p, AI_INF_THREAT, u->world_x, u->world_y) <= 0) return 0;
    if (ai_within(u->world_x, u->world_y, ap->base_x, ap->base_y,
                  AI_BUILDER_HOME_PX)) return 0;
    if (u->cmd_kind == UNIT_CMD_MOVE &&
        ai_within(u->cmd_x, u->cmd_y, ap->base_x, ap->base_y,
                  AI_BUILDER_HOME_PX)) return 1;
    if (u->cmd_kind == UNIT_CMD_BUILD) {
        if (ai_on_way_def(u) >= 0) g_ai_census.n = -1;
        Units_StopUnit(actor_idx);
    }
    g_ai_counts[p][TAK_AI_COUNT_BUILDER_RETREATS]++;
    int32_t dx = (int32_t)ai_rand(2 * AI_BUILDER_HOME_PX + 1) - AI_BUILDER_HOME_PX;
    int32_t dy = (int32_t)ai_rand(2 * AI_BUILDER_HOME_PX + 1) - AI_BUILDER_HOME_PX;
    Units_CommandMoveUnit(actor_idx, ap->base_x + dx / 2, ap->base_y + dy / 2);
    return 1;
}

/* ── Rubble and fire under the remastered rules (A-011) ───────────────
 *
 * Rubble blocks until it is swept and a burning feature hurts what
 * stands in its reach (D-036). A seat's builders sweep the rubble its
 * units are stuck at, through the goal planner's sweep, and every unit
 * of the seat steps out of a fire first, through its footing. Neither
 * happens with the rules off. */

/* Rubble within this of a unit of the seat whose route failed or whose
 * stall ladder has begun is what that unit is stuck at. */
#define AI_RUBBLE_STUCK_PX 128
#define AI_RUBBLE_MAX      32
static int g_ai_rubble[AI_RUBBLE_MAX];   /* feature indices this think */
static int g_ai_rubble_n;

static int ai_unit_stuck(const Unit *u) {
    return u->alive == UNIT_ALIVE_ACTIVE && u->cmd_kind != UNIT_CMD_NONE &&
           (u->path_failed || u->stall_esc > 0);
}

static void ai_find_rubble(const GameWorld *world, const Unit *units,
                           int unit_count, int p) {
    g_ai_rubble_n = 0;
    if (!world->cfg.remastered || (g_ai_tactics_off[p] & TAK_AI_TACTIC_SWEEP)) return;
    for (int i = 0; world->features && i < world->feature_count &&
                    g_ai_rubble_n < AI_RUBBLE_MAX; i++) {
        const struct MapFeature *mf = &world->features[i];
        if (!mf->rubble) continue;
        int32_t fx = 0, fy = 0;
        if (Features_InstanceCentre(world, i, &fx, &fy) != 0) continue;
        int near = 0, taken = 0;
        for (int k = 0; k < unit_count && !taken; k++) {
            const Unit *u = &units[k];
            if (u->player_id != p || u->alive != UNIT_ALIVE_ACTIVE) continue;
            /* A builder of the seat already on it. */
            if (u->cmd_kind == UNIT_CMD_RECLAIM && u->target < 0 &&
                u->reclaim_tile_x == mf->tile_x && u->reclaim_tile_y == mf->tile_z)
                taken = 1;
            else if (!near && ai_unit_stuck(u) &&
                     ai_within(u->world_x, u->world_y, fx, fy, AI_RUBBLE_STUCK_PX))
                near = 1;
        }
        if (near && !taken) g_ai_rubble[g_ai_rubble_n++] = i;
    }
}

/* The planner's sweep: the builder clears the nearest such rubble, one
 * builder to each. */
static int ai_try_sweep(const GameWorld *world, const Unit *units,
                        int actor_idx, const UnitDef *def) {
    if (!(def->cap_flags & UNIT_CAP_RECLAIM) || def->max_velocity <= 0.0f) return 0;
    const Unit *u = &units[actor_idx];
    int best = -1;
    int64_t best_d = 0;
    int32_t bx = 0, by = 0;
    for (int k = 0; k < g_ai_rubble_n; k++) {
        int32_t fx = 0, fy = 0;
        if (g_ai_rubble[k] < 0 ||
            Features_InstanceCentre(world, g_ai_rubble[k], &fx, &fy) != 0) continue;
        if (g_ai_site_kept && !ai_monarch_ground(g_ai_site_kept, fx, fy, g_ai_site_reach))
            continue;
        int64_t dx = (int64_t)fx - u->world_x, dy = (int64_t)fy - u->world_y;
        int64_t d = dx * dx + dy * dy;
        if (best < 0 || d < best_d) { best = k; best_d = d; bx = fx; by = fy; }
    }
    if (best < 0 || !Units_OrderReclaimFeature(actor_idx, bx, by, -1)) return 0;
    g_ai_rubble[best] = -1;
    g_ai_counts[u->player_id][TAK_AI_COUNT_SWEEPS]++;
    return 1;
}

/* The fires that hurt, gathered once a think. A unit is in one when a
 * fire's centre is within its reach of the unit's model box, as the
 * burn measures it, and it walks to a point clear of every fire, trying
 * eight ways at growing distances. Each way weighs four for every fire
 * it passes, one for every step and one for every 24 px it gives up
 * toward where the unit is bound, and the lightest is taken. */
#define AI_FIRE_MAX    256
#define AI_FIRE_CLEAR  8      /* px kept from a fire's reach when clear */
#define AI_FIRE_STEPS  6      /* steps of 24 px tried each way */
static int32_t g_ai_fire_x[AI_FIRE_MAX], g_ai_fire_y[AI_FIRE_MAX];
static int     g_ai_fire_n;

static void ai_find_fires(const GameWorld *world, int p) {
    g_ai_fire_n = 0;
    if (!world->cfg.remastered || (g_ai_tactics_off[p] & TAK_AI_TACTIC_FIRE)) return;
    for (int i = 0; world->features && i < world->feature_count &&
                    g_ai_fire_n < AI_FIRE_MAX; i++) {
        if (world->features[i].fx != FEATURE_FX_BURNING) continue;
        int32_t x = 0, y = 0;
        if (Features_InstanceCentre(world, i, &x, &y) != 0) continue;
        g_ai_fire_x[g_ai_fire_n] = x;
        g_ai_fire_y[g_ai_fire_n] = y;
        g_ai_fire_n++;
    }
}

/* How far the unit's model reaches from its centre on the ground. */
static int32_t ai_body_reach(const UnitDef *def) {
    int32_t r = 8;
    const int16_t e[4] = { def->body_min_x_px, def->body_max_x_px,
                           def->body_min_z_px, def->body_max_z_px };
    for (int k = 0; k < 4; k++) {
        int32_t a = e[k] < 0 ? -e[k] : e[k];
        if (a > r) r = a;
    }
    return r;
}

/* Fires whose reach takes in a body of `body` px at (x, y). */
static int ai_fires_at(int32_t x, int32_t y, int32_t body) {
    int n = 0;
    for (int k = 0; k < g_ai_fire_n; k++)
        if (ai_within(x, y, g_ai_fire_x[k], g_ai_fire_y[k], FEATURE_BURN_REACH + body)) n++;
    return n;
}

/* How far apart two points are, near enough and in whole px: the longer
 * side and 106/256 of the shorter. */
static int32_t ai_octile(int32_t dx, int32_t dy) {
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    int32_t hi = dx > dy ? dx : dy, lo = dx > dy ? dy : dx;
    return hi + (lo * 106 >> 8);
}

/* 1 when the unit's footing took its think: it is stepping out of a
 * fire, or already walking somewhere clear of every one. */
static int ai_step_out_of_fire(const GameWorld *world, const Unit *units, int unit_count,
                               int i, const UnitDef *def, int p) {
    if (g_ai_fire_n <= 0) return 0;
    const Unit *u = &units[i];
    int32_t body = ai_body_reach(def);
    AiFootingState fs;
    fs.in_fire = ai_fires_at(u->world_x, u->world_y, body) > 0;
    fs.can_move = def->max_velocity > 0.0f && !u->flying;
    if (AI_Htn_FootingTask(&fs) != AI_TASK_EVADE) return 0;
    int32_t keep = body + AI_FIRE_CLEAR;
    if (u->cmd_kind == UNIT_CMD_MOVE && ai_fires_at(u->cmd_x, u->cmd_y, keep) == 0) return 1;
    /* Where the unit is bound: the unit it attacks, its order's point,
     * or else home. */
    int bound = 0;
    int32_t gx = 0, gy = 0;
    if (u->cmd_kind == UNIT_CMD_ATTACK && u->target >= 0 && u->target < unit_count &&
        units[u->target].alive == UNIT_ALIVE_ACTIVE) {
        bound = 1;
        gx = units[u->target].world_x;
        gy = units[u->target].world_y;
    } else if (u->cmd_kind == UNIT_CMD_MOVE || u->cmd_kind == UNIT_CMD_PATROL) {
        bound = 1;
        gx = u->cmd_x;
        gy = u->cmd_y;
    } else if (g_ai_players[p].base_known) {
        bound = 1;
        gx = g_ai_players[p].base_x;
        gy = g_ai_players[p].base_y;
    }
    int32_t g0 = bound ? ai_octile(gx - u->world_x, gy - u->world_y) : 0;
    static const int8_t dirs[8][2] = {
        { 2, 0 }, { -2, 0 }, { 0, 2 }, { 0, -2 }, { 1, 1 }, { -1, 1 }, { 1, -1 }, { -1, -1 }
    };
    int best = -1, best_cost = 0;
    int32_t bx = u->world_x, by = u->world_y;
    for (int step = 1; step <= AI_FIRE_STEPS; step++) {
        int32_t d = 24 * step;
        for (int k = 0; k < 8; k++) {
            int32_t tx = u->world_x + dirs[k][0] * d, ty = u->world_y + dirs[k][1] * d;
            if (tx < 16 || ty < 16 || tx > world->map_pixels_w - 16 ||
                ty > world->map_pixels_h - 16) continue;
            if (ai_fires_at(tx, ty, keep) > 0) continue;
            /* The way there, at its quarter points. */
            int cost = 0;
            for (int q = 1; q <= 3; q++)
                cost += ai_fires_at(u->world_x + (tx - u->world_x) * q / 4,
                                    u->world_y + (ty - u->world_y) * q / 4, body);
            cost = cost * 4 + step;
            if (bound) {
                int32_t g1 = ai_octile(gx - tx, gy - ty);
                if (g1 > g0) cost += (int)((g1 - g0) / 24);
            }
            if (best < 0 || cost < best_cost) {
                best = k;
                best_cost = cost;
                bx = tx;
                by = ty;
            }
        }
    }
    if (best < 0) return 0;
    if (ai_on_way_def(u) >= 0) g_ai_census.n = -1;
    Units_CommandMoveUnit(i, bx, by);
    g_ai_counts[p][TAK_AI_COUNT_FIRE_STEPS]++;
    return 1;
}

/* ── Covering the builders (A-012) ────────────────────────────────── */

/* A builder bound for a pad away from home takes the gathering with it,
 * as the original sends its spare fighters (legacy:16320-16328). They
 * stand past the pad until the work ends (A-012). */
static void ai_escort(const Unit *units, int unit_count, int p, int builder,
                      int forming, int now) {
    if (g_ai_tactics_off[p] & TAK_AI_TACTIC_EXPAND) return;
    const AiPlayer *ap = &g_ai_players[p];
    const Unit *b = &units[builder];
    if (!ap->base_known || b->cmd_kind != UNIT_CMD_BUILD) return;
    const UnitDef *pad = Units_GetDef(g_ai_last_begun_def);
    if (!pad || !pad->yardmap_sacred) return;
    if (forming < 0 || forming >= AI_GROUPS) return;
    AiGroup *g = &g_ai_groups[p][forming];
    if (g->mode != AI_GROUP_FORMING) return;
    int32_t px = b->cmd_x, py = b->cmd_y;
    if (!ai_beyond_home(p, px, py)) return;
    int n = 0;
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++)
        if (units[i].player_id == p && g_ai_member[i] == forming + 1) n++;
    if (n < 2) return;
    int64_t dx = (int64_t)px - ap->base_x, dy = (int64_t)py - ap->base_y;
    int32_t d = ai_approx_dist(dx, dy);
    if (d <= 0) d = 1;
    for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++)
        if (units[i].player_id == p && g_ai_member[i] == forming + 1)
            ai_commit(units, i);
    g->mode = AI_GROUP_MARCHING;
    g->kind = AI_GROUP_ESCORT;
    g->launch = n;
    g->target_player = p;
    g->target_handle = builder;
    g->target_stable_id = b->stable_id;
    int32_t gx = (int32_t)(px + dx * AI_ESCORT_STANDOFF / d);
    int32_t gy = (int32_t)(py + dy * AI_ESCORT_STANDOFF / d);
    const GameWorld *world = World_Get();
    if (world) {
        if (gx > world->map_pixels_w - 32) gx = world->map_pixels_w - 32;
        if (gy > world->map_pixels_h - 32) gy = world->map_pixels_h - 32;
    }
    if (gx < 32) gx = 32;
    if (gy < 32) gy = 32;
    g->target_x = gx & ~15;
    g->target_y = gy & ~15;
    g->formed_tick = now;
    g_ai_counts[p][TAK_AI_COUNT_ESCORTS]++;
}

/* ── Planner glue ────────────────────────────────────────────────────
 *
 * The goal planner (tak_ai_plan.h) reads an abstract state and prices
 * actions from the profile; this is where both come from and where
 * the chosen first step turns into a real build order. */

static int ai_def_is_tower(const UnitDef *def) {
    return def && def->max_velocity <= 0.0f && def->num_weapons > 0 &&
           !(def->cap_flags & UNIT_CAP_BUILDER);
}

static int ai_def_produces_combat(int def_idx) {
    int children[32];
    int n = Units_GetBuildables(def_idx, children, 32);
    for (int c = 0; c < n; c++) {
        if (ai_def_is_combat_unit(Units_GetDef(children[c]))) return 1;
    }
    return 0;
}

static int ai_def_is_factory(int def_idx) {
    const UnitDef *d = Units_GetDef(def_idx);
    if (!d || ai_def_is_mana_economy(d)) return 0;
    if (!(d->cap_flags & UNIT_CAP_BUILDER) || d->max_velocity > 0.0f) return 0;
    return ai_def_produces_combat(def_idx);
}

int TAK_AI_DebugIsProductionStructure(int def_idx) {
    return ai_def_is_factory(def_idx);
}

/* The profile loads on the first tick and resets every entry, so a
 * value set by a test marks the profile loaded to survive that. */
void TAK_AI_DebugSetLimit(int def_idx, int limit) {
    ai_profile_load();
    if (def_idx >= 0 && def_idx < AI_MAX_DEFS) g_ai_limit[def_idx] = limit;
}

void TAK_AI_DebugSetWeight(int def_idx, float weight) {
    ai_profile_load();
    if (def_idx < 0 || def_idx >= AI_MAX_DEFS) return;
    g_ai_weight[def_idx] = weight;
    g_ai_listed[def_idx] = 1;
}

float TAK_AI_DebugWeightOf(int player_id, int def_idx) {
    ai_profile_load();
    return ai_weight_of(player_id, def_idx);
}

/* A walking producer: Zhon summons its whole army from beast handlers
 * and their kin, and priests summon dragons. A monarch never counts,
 * as in ai_def_is_factory. */
static int ai_def_is_mobile_producer(int def_idx) {
    const UnitDef *d = Units_GetDef(def_idx);
    if (!d || ai_def_is_mana_economy(d) || d->commander) return 0;
    if (!(d->cap_flags & UNIT_CAP_BUILDER) || d->max_velocity <= 0.0f) return 0;
    int children[32];
    int n = Units_GetBuildables(def_idx, children, 32);
    for (int c = 0; c < n; c++) {
        if (ai_def_is_mobile_combat(Units_GetDef(children[c]))) return 1;
    }
    return 0;
}

static int ai_try_start_tower_build(const Unit *units, int unit_count,
                                    int actor_idx, const UnitDef *actor_def) {
    if (!(actor_def->cap_flags & UNIT_CAP_BUILDER)) return 0;
    int buildables[32];
    int n = Units_GetBuildables((int)units[actor_idx].def_idx, buildables, 32);
    /* A tower goes up between home and what threatens it, no further
     * out than AI_TOWER_REACH_PX, and clear of the seat's other towers
     * so they cover the approach instead of each other. The threat is
     * the last enemy that hit the base, or else the strongest seen
     * enemy cell round it. */
    int p = units[actor_idx].player_id;
    const AiPlayer *ap = &g_ai_players[p];
    if (ap->base_known) {
        int32_t tx = ap->base_x, ty = ap->base_y;
        if (ap->threat_tick >= 0) {
            tx = ap->threat_x;
            ty = ap->threat_y;
        } else {
            int bcx = 0, bcy = 0, w = 0, h = 0;
            int32_t best = 0;
            AI_Influence_Size(&w, &h);
            if (AI_Influence_CellOf(ap->base_x, ap->base_y, &bcx, &bcy)) {
                for (int cy = bcy - 3; cy <= bcy + 3; cy++) {
                    for (int cx = bcx - 3; cx <= bcx + 3; cx++) {
                        if (cx < 0 || cy < 0 || cx >= w || cy >= h) continue;
                        int32_t t = AI_Influence_Cell(p, AI_INF_THREAT, cx, cy);
                        if (t <= best) continue;
                        best = t;
                        tx = (cx << AI_INF_CELL_SHIFT) + AI_INF_CELL_PX / 2;
                        ty = (cy << AI_INF_CELL_SHIFT) + AI_INF_CELL_PX / 2;
                    }
                }
            }
        }
        int64_t dx = (int64_t)tx - ap->base_x, dy = (int64_t)ty - ap->base_y;
        int32_t dist = ai_approx_dist(dx, dy);
        g_ai_site_cx = ap->base_x;
        g_ai_site_cy = ap->base_y;
        if (dist > 0) {
            int32_t reach = dist < AI_TOWER_REACH_PX ? dist : AI_TOWER_REACH_PX;
            g_ai_site_cx += (int32_t)(dx * reach / dist);
            g_ai_site_cy += (int32_t)(dy * reach / dist);
        }
        g_ai_site_cx &= ~15;
        g_ai_site_cy &= ~15;
        g_ai_site_for_tower = 1;
    }
    (void)unit_count;
    int started = ai_try_start_build_from_list(actor_idx, buildables, n,
                                               ai_def_is_tower);
    g_ai_site_for_tower = 0;
    return started;
}

/* Mana cost per profile weight: weight 100 costs face value, weight 25
 * four times it, weight 0 or a full limit forbids (-1). */
static int32_t ai_action_cost(const Unit *units, int unit_count, int p,
                              int def_idx) {
    if (def_idx < 0 || def_idx >= AI_MAX_DEFS) return -1;
    const UnitDef *d = Units_GetDef(def_idx);
    if (!d) return -1;
    float wf = ai_weight_of(p, def_idx);
    int w = (int)wf;
    if (wf <= 0.0f) return -1;
    if (w < 1) w = 1;
    if (!ai_limit_allows(units, unit_count, p, def_idx)) return -1;
    /* What no draw would take is not the plan's to price. A mana
     * building is the economy goal's and never in a draw. */
    if (!ai_def_is_mana_economy(d) &&
        ai_desirability(units, unit_count, p, def_idx) <= 0) return -1;
    int32_t cost = d->build_cost > 0 ? d->build_cost : 1;
    return cost * 100 / w;
}

static void ai_plan_price(const Unit *units, int unit_count, int p,
                          AiPlanCosts *c, AiAction act, int def_idx) {
    if (def_idx < 0) return;
    int32_t cost = ai_action_cost(units, unit_count, p, def_idx);
    if (cost < 0) return;
    c->allowed[act] = 1;
    c->cost[act] = cost;
}

/* The freeze holds only the monarch's build think (legacy:17208, :17257). */
static int ai_build_frozen(const AiPlayer *ap, const UnitDef *def, int now) {
    return def && def->commander && now < ap->build_freeze_until;
}

/* A walking builder fighting on its own account is free to build: our
 * auto-acquire fabricates an order the original never gives, while a
 * mission the AI did give stands (legacy:17229-17238). A structure's
 * fight is its guns, so only an idle one counts. */
static int ai_builder_free(const Unit *u, const UnitDef *def) {
    if (u->under_construction || u->build_target >= 0) return 0;
    if (u->cmd_kind == UNIT_CMD_NONE) return 1;
    /* Nor does a walk out of a crowd hold it (A-014). */
    if (u->cmd_kind == UNIT_CMD_MOVE && def->max_velocity > 0.0f) return 1;
    return u->cmd_kind == UNIT_CMD_ATTACK && !u->attack_explicit &&
           def->max_velocity > 0.0f;
}

/* The most a standing producer's draw weighs another walking builder
 * by, kept as the seat's builder_want. */
static void ai_note_builder_want(const Unit *units, int unit_count, int p,
                                 const int *buildables, int n,
                                 AiPlanState *s) {
    for (int b = 0; b < n; b++) {
        const UnitDef *bd = Units_GetDef(buildables[b]);
        if (!bd || !(bd->cap_flags & UNIT_CAP_BUILDER)) continue;
        if (!ai_def_is_trainable(bd)) continue;
        if (!ai_limit_allows(units, unit_count, p, buildables[b])) continue;
        int32_t want = ai_desirability(units, unit_count, p, buildables[b]);
        if (want > s->builder_want) s->builder_want = want;
    }
}

/* Whether unit h of class mc walks from (ax, ay) to (x, y). The connected
 * ground says yes where it is unsure, as on the cells a building stands
 * on, so a spot h cannot stand on is asked of the ground round it. */
static int ai_walks_to(const GameWorld *world, const MoveClassDef *mc, int slope,
                       int h, int32_t ax, int32_t ay, int32_t x, int32_t y) {
    if (!TAK_PathGroundConnected(world, mc, slope, ax, ay, x, y)) return 0;
    if (Units_CanStandAt(h, x, y)) return 1;
    static const int8_t dirs[8][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 },
                                       { -1, 0 }, { -1, -1 }, { 0, -1 }, { 1, -1 } };
    int ground = 0;
    for (int r = 96; r <= 288; r += 96) {
        for (int k = 0; k < 8; k++) {
            int32_t px = x + dirs[k][0] * r, py = y + dirs[k][1] * r;
            if (!Units_CanStandAt(h, px, py)) continue;
            ground = 1;
            if (TAK_PathGroundConnected(world, mc, slope, ax, ay, px, py)) return 1;
        }
    }
    return !ground;
}

/* A class that walks water this deep wades over to an island (A-019). */
#define AI_WADER_DEPTH 255

/* Whether no walker of the seat, one a movement class and never a ship,
 * walks from home to (x, y) or the shore by it, or under A-019 only waders
 * under half its walkers by strength do. No for a seat with no walkers. */
static int ai_home_cut_off(const GameWorld *world, const Unit *units,
                           int unit_count, int p, int32_t x, int32_t y) {
    const AiPlayer *ap = &g_ai_players[p];
    int probers[AI_WAVE_PROBERS];
    int32_t value[AI_WAVE_PROBERS] = { 0 };
    int32_t total = 0, reach = 0;
    int n = 0, dry = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p || u->under_construction)
            continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!ai_def_is_mobile_combat(d) || ai_def_is_ship(d) || d->can_fly) continue;
        ai_add_prober(units, i, d, probers, &n);
        int32_t v = AI_UnitCombatValue(d);
        if (v < 1) v = 1;
        for (int k = 0; k < n; k++) {
            const UnitDef *pd = Units_GetDef(units[probers[k]].def_idx);
            if (pd->max_slope != d->max_slope ||
                ai_stricmp(pd->movement_class, d->movement_class) != 0) continue;
            value[k] += v;
            total += v;
            break;
        }
    }
    for (int k = 0; k < n; k++) {
        const UnitDef *d = Units_GetDef(units[probers[k]].def_idx);
        const MoveClassDef *mc = d->movement_class[0]
                               ? TAK_MoveInfo_Find(&world->moveinfo, d->movement_class)
                               : NULL;
        if (!ai_walks_to(world, mc, d->max_slope, probers[k], ap->base_x, ap->base_y, x, y))
            continue;
        reach += value[k];
        dry += mc && mc->max_water_depth < AI_WADER_DEPTH;
    }
    if (dry > 0 || world->water_height <= 0 || (g_ai_tactics_off[p] & TAK_AI_TACTIC_LANDING))
        return n > 0 && reach == 0;
    return n > 0 && reach * 2 < total;
}

/* A transport the seat can still ferry with: one going up, the ferry's
 * own, or one whole enough and empty. */
static int ai_transport_usable(int p, int i, const Unit *u) {
    if (u->under_construction) return 1;
    for (int k = 0; k < AI_FERRIES; k++) {
        const AiFerry *f = &g_ai_ferry[p][k];
        if (f->stage != AI_FERRY_NONE && f->transport == i && u->stable_id == f->transport_id)
            return 1;
    }
    return u->carried_by < 0 && u->cargo_count == 0 && !ai_unit_hurt(u);
}

/* What a cut off seat has toward a crossing (A-013): transports and the
 * producers free to make one, on water that leads to the target's, yards
 * going up, and the price of a yard and of a transport. */
static void ai_plan_read_naval(const GameWorld *world, const Unit *units, int unit_count,
                               int p, int now, AiPlanState *s, AiPlanCosts *c) {
    const AiPlayer *ap = &g_ai_players[p];
    AiSeaMemo memo = { -1, 0, 0, 0 };
    int yard_def = -1, transport_def = -1, home = 0, warship_def = -1;
    int ashore = 0, armed = 0;
    int landing = !(g_ai_tactics_off[p] & TAK_AI_TACTIC_LANDING);
    int sea_depth = 2, free_depth = 2;
    int32_t best_hold[AI_FERRIES] = { 0 };
    g_ai_kept_n[p] = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
        int di = (int)u->def_idx;
        const UnitDef *d = Units_GetDef(di);
        if (!d) continue;
        home += !u->under_construction && ai_def_is_mobile_combat(d) && !d->can_fly &&
                !ai_def_is_ship(d) && ai_at_stage(ap, u);
        /* A wave ashore on ground that walks to the target. */
        if (!u->under_construction && ai_def_is_mobile_combat(d) && !d->can_fly &&
            !ai_def_is_ship(d) && !ai_at_stage(ap, u)) {
            const MoveClassDef *wmc = d->movement_class[0]
                                    ? TAK_MoveInfo_Find(&world->moveinfo, d->movement_class) : NULL;
            ashore += TAK_PathGroundConnected(world, wmc, d->max_slope, u->world_x, u->world_y,
                                              ap->target_x, ap->target_y);
        }
        if (!u->under_construction && ai_naval_is(di, AI_NAVAL_WARSHIP)) armed++;
        /* The largest holds, earlier handles first, are kept for crossings. */
        if (!u->under_construction && ai_naval_is(di, AI_NAVAL_TRANSPORT)) {
            int32_t hold = d->transport_capacity;
            for (int k = 0; k < AI_FERRIES; k++) {
                if (hold <= best_hold[k]) continue;
                for (int m = AI_FERRIES - 1; m > k; m--) {
                    best_hold[m] = best_hold[m - 1];
                    g_ai_kept[p][m] = g_ai_kept[p][m - 1];
                }
                best_hold[k] = hold;
                g_ai_kept[p][k] = i;
                if (g_ai_kept_n[p] < AI_FERRIES) g_ai_kept_n[p]++;
                break;
            }
        }
        int way = ai_on_way_def(u);
        if (way >= 0 && ai_naval_is(way, AI_NAVAL_YARD)) s->yards_pending++;
        if (way >= 0 && ai_naval_is(way, AI_NAVAL_TRANSPORT) &&
            ai_sails_to_target(world, p, way, 0, u->cmd_x, u->cmd_y, &memo))
            s->transports++;
        if (ai_naval_is(di, AI_NAVAL_TRANSPORT) && ai_transport_usable(p, i, u) &&
            ai_sails_to_target(world, p, di, 0, u->world_x, u->world_y, &memo))
            s->transports++;
        if (u->under_construction) {
            if (ai_naval_is(di, AI_NAVAL_YARD)) s->yards_pending++;
            continue;
        }
        if (ai_naval_is(di, AI_NAVAL_MAKER)) {
            int td = ai_transport_def_of(units, unit_count, p, di);
            if (td >= 0 && d->max_velocity <= 0.0f &&
                !ai_sails_to_target(world, p, td, 1, u->world_x, u->world_y, &memo))
                td = -1;
            if (td >= 0) {
                s->ferry_makers++;
                int idle = d->max_velocity > 0.0f
                         ? !ai_build_frozen(ap, d, now) && ai_builder_free(u, d)
                         : u->cmd_kind == UNIT_CMD_NONE && u->build_target < 0;
                if (idle) s->ferry_makers_idle++;
                if (transport_def < 0) transport_def = td;
            }
        }
        if (ai_naval_is(di, AI_NAVAL_WARSHIP_MAKER)) {
            int wd = ai_warship_def_of(units, unit_count, p, di, 0);
            if (wd >= 0 && d->max_velocity <= 0.0f &&
                !ai_sails_to_target(world, p, wd, 1, u->world_x, u->world_y, &memo))
                wd = -1;
            if (wd >= 0) {
                int idle = d->max_velocity > 0.0f
                         ? !ai_build_frozen(ap, d, now) && ai_builder_free(u, d)
                         : u->cmd_kind == UNIT_CMD_NONE && u->build_target < 0;
                if (idle) s->fleet_makers_idle++;
                if (warship_def < 0) warship_def = wd;
            }
        }
        if (!landing && yard_def < 0 && d->max_velocity > 0.0f &&
            ai_naval_is(di, AI_NAVAL_YARD_BUILDER))
            yard_def = ai_yard_def_of(units, unit_count, p, di);
    }
    /* The nearest step toward a first transport any walker can take, one
     * that walks only once walkers wait at home for it (A-019). */
    for (int i = 0; landing && i < unit_count; i++) {
        const Unit *u = &units[i];
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p || u->under_construction ||
            !d || d->max_velocity <= 0.0f || !(d->cap_flags & UNIT_CAP_BUILDER)) continue;
        int depth = 2;
        int st = ai_sea_step_of(units, unit_count, p, (int)u->def_idx, &depth);
        if (st < 0 || (!ai_naval_is(st, AI_NAVAL_YARD) && home < AI_SEA_SAVE_WALKERS)) continue;
        if (depth < sea_depth) { sea_depth = depth; yard_def = st; }
        if (depth < free_depth && !ai_unit_is_monarch(d)) free_depth = depth;
    }
    g_ai_sea_depth[p] = sea_depth;
    /* A walking step already going up or on its way is a yard pending (A-019). */
    for (int i = 0; landing && yard_def >= 0 && !ai_naval_is(yard_def, AI_NAVAL_YARD) &&
                    i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
        s->yards_pending += (u->under_construction ? (int)u->def_idx : ai_on_way_def(u)) == yard_def;
    }
    /* With no maker yet the goal plans through what the yard would train,
     * and without a price for that it finds no plan at all. */
    if (transport_def < 0 && yard_def >= 0)
        transport_def = ai_transport_def_of(units, unit_count, p, yard_def);
    if (landing && transport_def < 0 && yard_def >= 0) {
        int st = ai_sea_step_of(units, unit_count, p, yard_def, NULL);
        if (st >= 0) transport_def = ai_transport_def_of(units, unit_count, p, st);
    }
    /* A water build that found no shore waits before it looks again. */
    if (now < g_ai_ferry[p][0].build_until) yard_def = transport_def = -1;
    /* A seat with no transport and walkers waiting saves for one, or its yard
     * and maker never see the efficiency they wait on (A-019). A step only a
     * kept monarch could take may find no shore, so it does not hold, and
     * nor does a mission, whose order lists may hold the maker. */
    int saving = landing && !ai_on_mission(world) && s->transports == 0 && transport_def >= 0 &&
                 (s->ferry_makers > 0 || s->yards_pending > 0 ||
                  (yard_def >= 0 && free_depth == sea_depth)) &&
                 home >= AI_SEA_SAVE_WALKERS &&
                 !(s->exposure > 0 && s->army_home * 2 < s->threat_home * 3);
    if (yard_def >= 0) {
        const UnitDef *yd = Units_GetDef(yard_def);
        c->allowed[AI_ACT_BUILD_YARD] = 1;
        c->cost[AI_ACT_BUILD_YARD] = yd->build_cost > 0 ? yd->build_cost : 1;
    }
    if (transport_def >= 0) {
        const UnitDef *td = Units_GetDef(transport_def);
        c->allowed[AI_ACT_TRAIN_TRANSPORT] = 1;
        c->cost[AI_ACT_TRAIN_TRANSPORT] = td->build_cost > 0 ? td->build_cost : 1;
    }
    g_ai_ferry_coming[p] = s->transports > 0 || s->ferry_makers > 0 ||
                           s->yards_pending > 0 || yard_def >= 0;
    s->ferry_want = ai_ferries_wanted(p, home);
    if (g_ai_kept_n[p] > s->ferry_want) g_ai_kept_n[p] = s->ferry_want;
    if (!(g_ai_tactics_off[p] & TAK_AI_TACTIC_FLEET)) {
        /* All its ships gone is the sea lost for a while, and a wave ashore
         * is land play again. The fleet is what the crossings leave. */
        AiPlayer *wap = &g_ai_players[p];
        if (wap->fleet_last > 0 && armed == 0) wap->sea_lost_until = now + AI_SEA_LOST_TICKS;
        wap->fleet_last = armed;
        s->fleet = armed;
        for (int k = 0; k < g_ai_kept_n[p]; k++)
            s->fleet -= ai_naval_is((int)units[g_ai_kept[p][k]].def_idx, AI_NAVAL_WARSHIP);
        s->sea_lost = now < wap->sea_lost_until;
        s->foothold = ashore >= AI_FOOTHOLD_WALKERS;
        int seen = 0;
        for (int i = 0; i < unit_count; i++) {
            const Unit *t = &units[i];
            if (t->alive != UNIT_ALIVE_ACTIVE || t->under_construction) continue;
            if (!ai_valid_player(world, t->player_id) ||
                !ai_foe(p, t->player_id)) continue;
            seen += ai_naval_is((int)t->def_idx, AI_NAVAL_WARSHIP) && ai_visible_to(world, p, t);
        }
        s->fleet_want = AI_FLEET_BASE + seen;
        if (s->fleet_want > AI_FLEET_MAX) s->fleet_want = AI_FLEET_MAX;
        if (warship_def >= 0 && now >= g_ai_ferry[p][0].build_until) {
            const UnitDef *wd = Units_GetDef(warship_def);
            c->allowed[AI_ACT_TRAIN_WARSHIP] = 1;
            c->cost[AI_ACT_TRAIN_WARSHIP] = wd->build_cost > 0 ? wd->build_cost : 1;
        }
    }
    /* Warships too: the economy goal's partial plan can open with any step. */
    if (saving) {
        c->allowed[AI_ACT_TRAIN] = 0;
        c->allowed[AI_ACT_BUILD_FACTORY] = 0;
        c->allowed[AI_ACT_BUILD_TOWER] = 0;
        c->allowed[AI_ACT_TRAIN_WARSHIP] = 0;
    }
    if (ai_trace())
        fprintf(stderr, "AI %d: cut off, transports %d makers %d/%d yards %d yard def %d "
                "transport def %d home %d depth %d saving %d\n", p, s->transports,
                s->ferry_makers_idle, s->ferry_makers, s->yards_pending, yard_def, transport_def,
                home, sea_depth, saving);
}

/* A build on its way counts where its frame will. */
static void ai_plan_note_on_way(int def_idx, AiPlanState *s) {
    const UnitDef *d = def_idx >= 0 ? Units_GetDef(def_idx) : NULL;
    if (!d) return;
    if (ai_def_is_mana_economy(d)) {
        s->lodestones_pending++;
        return;
    }
    if (!(d->cap_flags & UNIT_CAP_BUILDER)) return;
    if (d->max_velocity > 0.0f && !d->commander && !ai_unit_is_monarch(d))
        s->builders_pending++;
    if (ai_def_is_factory(def_idx) || ai_def_is_mobile_producer(def_idx))
        s->factories_pending++;
}

static void ai_plan_read(const GameWorld *world, const Unit *units,
                         int unit_count, int p, int now,
                         AiPlanState *s, AiPlanCosts *c) {
    const AiPlayer *ap = &g_ai_players[p];
    memset(s, 0, sizeof(*s));
    memset(c, 0, sizeof(*c));
    int32_t mana = Economy_GetMana(&world->economy, p);
    int32_t cap = Economy_GetMaxMana(&world->economy, p);
    s->mana_pct = cap > 0 ? (int32_t)((int64_t)mana * 100 / cap) : 0;
    s->stalling = ai_player_stalling(world, p);
    /* Build efficiency, the measure the original gates its picks on:
     * the pool with this tick's income in it over what the seat's builds
     * ask for, 1.0 with nothing building (legacy:235959-235983). */
    float share = Economy_GetShare(&world->economy, p);
    s->build_eff = share >= 1.0f ? 100 : share > 0.0f ? (int32_t)(share * 100.0f) : 0;
    int lode_def = -1, factory_def = -1, tower_def = -1, train_def = -1;
    int mobile_factory_def = -1;
    int32_t factory_want = 0, mobile_want = 0;
    /* One pad def per builder, the one it would place there. */
    int pad_defs[4];
    int pad_def_count = 0, lode_off_pad = 0;
    int32_t lode_cost = 0;
    int32_t train_cost = 0;

    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!d) continue;
        ai_plan_note_on_way(ai_on_way_def(u), s);
        if (ai_def_is_mana_economy(d)) {
            if (u->under_construction) s->lodestones_pending++;
            else s->lodestones++;
            continue;
        }
        if (d->cap_flags & UNIT_CAP_BUILDER) {
            int buildables[32];
            int n = Units_GetBuildables((int)u->def_idx, buildables, 32);
            if (d->max_velocity > 0.0f) {
                int this_pad = -1;
                for (int b = 0; b < n; b++) {
                    const UnitDef *bd = Units_GetDef(buildables[b]);
                    if (!bd) continue;
                    if (ai_def_is_mana_economy(bd)) {
                        if (!bd->yardmap_sacred) lode_off_pad = 1;
                        else if (this_pad < 0) this_pad = buildables[b];
                        int32_t lc = ai_action_cost(units, unit_count, p,
                                                    buildables[b]);
                        if (lc >= 0 && (lode_def < 0 || lc < lode_cost)) {
                            lode_def = buildables[b];
                            lode_cost = lc;
                        }
                    }
                    if (ai_def_is_tower(bd)) {
                        /* The first tower a draw would take. */
                        if (tower_def < 0 &&
                            ai_action_cost(units, unit_count, p,
                                           buildables[b]) >= 0)
                            tower_def = buildables[b];
                    } else if (ai_def_is_factory(buildables[b])) {
                        /* The most wanted factory the limit still
                         * allows, not the first in the list, so a seat
                         * at its castle limit moves on to the next kind. */
                        if (ai_limit_allows(units, unit_count, p, buildables[b])) {
                            int32_t want = ai_desirability(units, unit_count, p,
                                                           buildables[b]);
                            if (want > factory_want) {
                                factory_def = buildables[b];
                                factory_want = want;
                            }
                        }
                    } else if (ai_def_is_mobile_producer(buildables[b])) {
                        if (ai_limit_allows(units, unit_count, p, buildables[b])) {
                            int32_t want = ai_desirability(units, unit_count, p,
                                                           buildables[b]);
                            if (want > mobile_want) {
                                mobile_factory_def = buildables[b];
                                mobile_want = want;
                            }
                        }
                    }
                }
                if (!d->commander && !ai_unit_is_monarch(d)) {
                    if (u->under_construction) s->builders_pending++;
                    else s->builders++;
                }
                if (this_pad >= 0) {
                    int seen = 0;
                    for (int k = 0; k < pad_def_count; k++)
                        if (pad_defs[k] == this_pad) seen = 1;
                    if (!seen && pad_def_count < 4)
                        pad_defs[pad_def_count++] = this_pad;
                }
                if (!ai_build_frozen(ap, d, now) && ai_builder_free(u, d))
                    s->builders_idle++;
                /* A walking producer also trains as a factory does. */
                if (ai_def_is_mobile_producer((int)u->def_idx)) {
                    if (u->under_construction) { s->factories_pending++; continue; }
                    s->factories++;
                    ai_note_builder_want(units, unit_count, p, buildables, n, s);
                    if (ai_builder_free(u, d)) {
                        s->factories_idle++;
                        for (int b = 0; b < n; b++) {
                            if (!ai_def_is_mobile_combat(Units_GetDef(buildables[b])))
                                continue;
                            int32_t cost = ai_action_cost(units, unit_count, p,
                                                          buildables[b]);
                            if (cost < 0) continue;
                            if (train_def < 0 || cost < train_cost) {
                                train_def = buildables[b];
                                train_cost = cost;
                            }
                        }
                    }
                }
                continue;
            }
            int produces = 0, cheapest = -1;
            int32_t cheapest_cost = 0;
            for (int b = 0; b < n; b++) {
                if (!ai_def_is_combat_unit(Units_GetDef(buildables[b]))) continue;
                produces = 1;
                int32_t cost = ai_action_cost(units, unit_count, p, buildables[b]);
                if (cost < 0) continue;
                if (cheapest < 0 || cost < cheapest_cost) {
                    cheapest = buildables[b];
                    cheapest_cost = cost;
                }
            }
            if (!produces) continue;
            if (u->under_construction) { s->factories_pending++; continue; }
            s->factories++;
            ai_note_builder_want(units, unit_count, p, buildables, n, s);
            if (u->cmd_kind == UNIT_CMD_NONE && u->build_target < 0) {
                s->factories_idle++;
                if (cheapest >= 0 && (train_def < 0 || cheapest_cost < train_cost)) {
                    train_def = cheapest;
                    train_cost = cheapest_cost;
                }
            }
            continue;
        }
        if (!u->under_construction && ai_def_is_mobile_combat(d)) {
            int32_t v = AI_UnitCombatValue(d);
            s->army += v;
            if (ap->base_known && ai_within(u->world_x, u->world_y,
                                            ap->base_x, ap->base_y,
                                            AI_DEFEND_RADIUS)) {
                s->army_home += v;
            }
        }
    }

    for (int i = 0; i < unit_count; i++) {
        const Unit *t = &units[i];
        if (t->alive != UNIT_ALIVE_ACTIVE || t->under_construction) continue;
        if (!ai_valid_player(world, t->player_id)) continue;
        if (!ai_foe(p, t->player_id)) continue;
        if (!ai_visible_to(world, p, t)) continue;
        s->threat_total += AI_UnitCombatValue(Units_GetDef(t->def_idx));
    }
    if (ap->base_known) {
        s->threat_home = AI_Influence_At(p, AI_INF_THREAT, ap->base_x, ap->base_y);
    }
    int w, h;
    AI_Influence_Size(&w, &h);
    for (int cy = 0; cy < h; cy++) {
        for (int cx = 0; cx < w; cx++) {
            int32_t x = cx << AI_INF_CELL_SHIFT, y = cy << AI_INF_CELL_SHIFT;
            int32_t e = AI_Influence_Exposure(p, x, y);
            if (e > s->exposure) s->exposure = e;
            if (AI_Influence_Cell(p, AI_INF_ENEMY_VALUE, cx, cy) > 0) {
                int32_t k = AI_Influence_Weakness(p, x, y);
                if (k > s->enemy_weak) s->enemy_weak = k;
            }
        }
    }

    /* A pad is free when some builder could put its own lodestone on
     * it now, which is the def the expansion would place there. */
    AiOnWay on_way;
    ai_on_way_read(units, unit_count, p, &on_way);
    for (int i = 0; pad_def_count > 0 && i < world->feature_count; i++) {
        int32_t wx = 0, wy = 0;
        int fits = 0;
        for (int k = 0; k < pad_def_count && !fits; k++)
            fits = ai_pad_site(world, units, unit_count, p, &on_way, i,
                               pad_defs[k], &wx, &wy);
        if (!fits) continue;
        s->free_sites++;
        if (ap->base_known && ai_within(wx, wy, ap->base_x, ap->base_y, 2048))
            s->site_near++;
    }
    if (lode_def >= 0) {
        s->lode_target = 1 + s->free_sites / 2;
        /* Under A-012 a seat wants every free pad up to the profile's
         * limit, as the original sends a spare builder to the nearest
         * safe unclaimed site whenever it has one (legacy:16503). */
        if (!lode_off_pad && !(g_ai_tactics_off[p] & TAK_AI_TACTIC_EXPAND))
            s->lode_target = s->lodestones + s->lodestones_pending + s->free_sites;
        int32_t lim = g_ai_limit[lode_def];
        if (lim >= 0 && s->lode_target > lim) s->lode_target = lim;
        /* A lodestone bound to a pad is wanted only where one can go. */
        int most = s->lodestones + s->lodestones_pending + s->free_sites;
        if (!lode_off_pad && s->lode_target > most) s->lode_target = most;
    }
    s->target_known = ap->target_handle >= 0;
    ai_find_rubble(world, units, unit_count, p);
    s->rubble = g_ai_rubble_n;

    /* No structure makes an army here (Zhon): the builders summon a
     * walking producer instead. */
    if (factory_def < 0) factory_def = mobile_factory_def;
    c->allowed[AI_ACT_HOLD] = 1;
    c->allowed[AI_ACT_WAVE] = 1;
    /* A sweep costs nothing and pays its mana back (D-021). */
    c->allowed[AI_ACT_SWEEP] = g_ai_rubble_n > 0;
    c->cost[AI_ACT_SWEEP] = 1;
    ai_plan_price(units, unit_count, p, c, AI_ACT_BUILD_LODESTONE, lode_def);
    ai_plan_price(units, unit_count, p, c, AI_ACT_BUILD_FACTORY, factory_def);
    ai_plan_price(units, unit_count, p, c, AI_ACT_BUILD_TOWER, tower_def);
    ai_plan_price(units, unit_count, p, c, AI_ACT_TRAIN, train_def);
    if (factory_def >= 0 && !c->allowed[AI_ACT_TRAIN]) {
        /* No factory yet: the plan still needs a price for the unit
         * it will train, the cheapest the factory type produces. */
        int children[32];
        int n = Units_GetBuildables(factory_def, children, 32);
        int cheapest = -1;
        int32_t cheapest_cost = 0;
        for (int b = 0; b < n; b++) {
            if (!ai_def_is_combat_unit(Units_GetDef(children[b]))) continue;
            int32_t cost = ai_action_cost(units, unit_count, p, children[b]);
            if (cost < 0) continue;
            if (cheapest < 0 || cost < cheapest_cost) { cheapest = children[b]; cheapest_cost = cost; }
        }
        if (cheapest >= 0) {
            c->allowed[AI_ACT_TRAIN] = 1;
            c->cost[AI_ACT_TRAIN] = cheapest_cost;
            train_def = cheapest;
        }
    }
    c->unit_value = train_def >= 0 ? AI_UnitCombatValue(Units_GetDef(train_def)) : 0;
    if (c->allowed[AI_ACT_TRAIN] && c->unit_value < 1) c->unit_value = 1;
    c->tower_value = tower_def >= 0 ? AI_UnitCombatValue(Units_GetDef(tower_def)) : 0;
    if (c->allowed[AI_ACT_BUILD_TOWER] && c->tower_value < 1) c->tower_value = 1;
    /* A target some walker could not walk to from home, past water: one
     * shut in by rubble or a wall is not cut off (A-013). */
    s->cut_off = ap->target_handle >= 0 && ap->base_known &&
                 !(g_ai_tactics_off[p] & TAK_AI_TACTIC_NAVAL) &&
                 ai_home_cut_off(world, units, unit_count, p, ap->target_x, ap->target_y);
    g_ai_ferry_coming[p] = 0;
    g_ai_cut_off[p] = s->cut_off;
    if (s->cut_off) ai_plan_read_naval(world, units, unit_count, p, now, s, c);
}

/* Book a started action so the next actor this tick plans on it. */
static void ai_plan_note(AiPlanState *s, const AiPlanCosts *c, AiAction act) {
    switch (act) {
    case AI_ACT_BUILD_LODESTONE:
        s->builders_idle--; s->lodestones_pending++; break;
    case AI_ACT_BUILD_FACTORY:
        s->builders_idle--; s->factories_pending++; break;
    case AI_ACT_BUILD_TOWER:
        s->builders_idle--; s->army_home += c->tower_value; break;
    case AI_ACT_TRAIN:
        s->factories_idle--; s->army += c->unit_value; break;
    case AI_ACT_SWEEP:
        s->builders_idle--; s->rubble--; break;
    case AI_ACT_BUILD_YARD:
        s->builders_idle--; s->yards_pending++; break;
    case AI_ACT_TRAIN_TRANSPORT:
        s->ferry_makers_idle--; s->transports++; break;
    case AI_ACT_TRAIN_WARSHIP:
        s->fleet_makers_idle--; s->fleet++; break;
    default:
        break;
    }
}

static int ai_execute_build(const GameWorld *world, const Unit *units,
                            int unit_count, int actor_idx,
                            const UnitDef *def, AiAction act) {
    switch (act) {
    case AI_ACT_BUILD_LODESTONE:
        g_ai_pad_taker = actor_idx;
        if (ai_try_expand_to_sacred_site(world, units, unit_count, actor_idx, def))
            return 1;
        return ai_try_start_economy_build(units, unit_count, actor_idx, def);
    case AI_ACT_BUILD_FACTORY:
        return ai_try_start_production_structure_build(units, unit_count,
                                                       actor_idx, def);
    case AI_ACT_BUILD_TOWER:
        return ai_try_start_tower_build(units, unit_count, actor_idx, def);
    case AI_ACT_TRAIN:
        return ai_try_start_combat_production(units, unit_count, actor_idx, def);
    case AI_ACT_SWEEP:
        return ai_try_sweep(world, units, actor_idx, def);
    case AI_ACT_BUILD_YARD: {
        int p = units[actor_idx].player_id;
        int yd = ai_yard_def_of(units, unit_count, p, (int)units[actor_idx].def_idx);
        return yd >= 0 && ai_try_start_on_shore(actor_idx, yd, p);
    }
    case AI_ACT_TRAIN_TRANSPORT: {
        int p = units[actor_idx].player_id;
        int td = ai_transport_def_of(units, unit_count, p, (int)units[actor_idx].def_idx);
        return td >= 0 && ai_try_start_on_shore(actor_idx, td, p);
    }
    case AI_ACT_TRAIN_WARSHIP: {
        int p = units[actor_idx].player_id;
        int wd = ai_warship_def_of(units, unit_count, p, (int)units[actor_idx].def_idx, 1);
        return wd >= 0 && ai_try_start_on_shore(actor_idx, wd, p);
    }
    default:
        return 0;
    }
}

/* Where a seat's think goes, for the perf probe: the maps, the threat
 * and target, the plan read, the wave, the break-offs, the builders,
 * the fighters. */
double g_ai_prof_ms[7];
int    g_ai_prof_on;
static double ai_now_ms(void) {
    return (double)SDL_GetPerformanceCounter() * 1000.0 /
           (double)SDL_GetPerformanceFrequency();
}
#define AI_MARK(k) do { if (g_ai_prof_on) { double t_ = ai_now_ms();     g_ai_prof_ms[k] += t_ - ai_t; ai_t = t_; } } while (0)

/* ── A cut off seat's warships (A-015) ─────────────────────────────── */

/* What the fleet goes at this think: the enemy ship nearest it, and the
 * enemy building nearest it with water in gun range. */
typedef struct AiFleetRead {
    int     ship;           /* -1 for none */
    int     building;       /* -1 for none */
    int32_t mark_x, mark_y; /* the water it is shelled from */
    int     crossing;       /* the ship carrying a wave over, -1 for none */
    int     raider;         /* the enemy ship nearest it, -1 for none */
} AiFleetRead;
/* Enemy ships this near a crossing are fought, and a cover ship this far
 * from it closes to this much short of it, past AI_SAIL_CLEAR_PX (A-019). */
#define AI_COVER_FIGHT_PX 768
#define AI_COVER_NEAR_PX  576
#define AI_COVER_SHORT_PX 448

static int ai_weapon_reach(const UnitDef *d) {
    int32_t range = 0;
    for (int k = 0; k < d->num_weapons; k++)
        if (d->weapons[k].range > range) range = d->weapons[k].range;
    return range;
}

/* Water a ship of class mc at (x, y) can sail to, in reach of t. */
static int ai_sea_mark(const GameWorld *world, const MoveClassDef *mc, int slope,
                       int32_t x, int32_t y, const Unit *t, int32_t reach,
                       int32_t *out_x, int32_t *out_y) {
    static const int8_t dirs[8][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 },
                                       { -1, 0 }, { -1, -1 }, { 0, -1 }, { 1, -1 } };
    for (int ring = 0; ring < 2; ring++) {
        int32_t r = ring == 0 ? reach * 2 / 3 : reach / 3;
        for (int k = 0; k < 8; k++) {
            int32_t px = t->world_x + dirs[k][0] * r, py = t->world_y + dirs[k][1] * r;
            if (!ai_floats_at(world, mc, slope, px, py)) continue;
            if (!TAK_PathGroundConnected(world, mc, slope, x, y, px, py)) continue;
            *out_x = px & ~15;
            *out_y = py & ~15;
            return 1;
        }
    }
    return 0;
}

static AiTask ai_fleet_read(const GameWorld *world, const Unit *units, int unit_count,
                            int p, AiFleetRead *r) {
    const AiPlayer *ap = &g_ai_players[p];
    AiFleetState fs;
    memset(&fs, 0, sizeof(fs));
    r->ship = r->building = r->crossing = r->raider = -1;
    r->mark_x = r->mark_y = 0;
    if (!g_ai_cut_off[p] || (g_ai_tactics_off[p] & TAK_AI_TACTIC_FLEET)) return AI_TASK_STAND;
    /* A wave sailing over or setting down from a ship is covered (A-019). */
    for (int k = 0; k < AI_FERRIES && r->crossing < 0 &&
                    !(g_ai_tactics_off[p] & TAK_AI_TACTIC_LANDING); k++) {
        const AiFerry *f = &g_ai_ferry[p][k];
        int t = f->transport;
        if (f->rider_id || (f->stage != AI_FERRY_SAILING && f->stage != AI_FERRY_LANDING) ||
            t < 0 || t >= unit_count || units[t].alive != UNIT_ALIVE_ACTIVE ||
            units[t].stable_id != f->transport_id ||
            !ai_def_is_ship(Units_GetDef(units[t].def_idx))) continue;
        r->crossing = t;
    }
    int64_t sx = 0, sy = 0;
    const UnitDef *flag = NULL;
    int32_t reach = 0;
    int lead = -1;
    AiSeaMemo memo = { -1, 0, 0, 0 };
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p) continue;
        if (!ai_ship_in_fleet(p, i, u) || ai_unit_hurt(u)) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        /* A ship on a lake of its own is no part of it. */
        if (!ai_sails_to_target(world, p, (int)u->def_idx, 0, u->world_x, u->world_y, &memo))
            continue;
        fs.ships++;
        fs.value += AI_UnitCombatValue(d);
        sx += u->world_x;
        sy += u->world_y;
        int32_t rr = ai_weapon_reach(d);
        if (!flag || rr < reach) { flag = d; reach = rr; lead = i; }
    }
    if (!flag) return AI_TASK_STAND;
    int32_t cx = (int32_t)(sx / fs.ships), cy = (int32_t)(sy / fs.ships);
    const MoveClassDef *mc = flag->movement_class[0]
                           ? TAK_MoveInfo_Find(&world->moveinfo, flag->movement_class) : NULL;
    int32_t lx = units[lead].world_x, ly = units[lead].world_y;
    int64_t best_ship = INT64_MAX, best_bld = INT64_MAX, best_raider = INT64_MAX;
    for (int i = 0; i < unit_count; i++) {
        const Unit *t = &units[i];
        if (t->alive != UNIT_ALIVE_ACTIVE || t->under_construction) continue;
        if (!ai_valid_player(world, t->player_id) ||
            !ai_foe(p, t->player_id)) continue;
        const UnitDef *td = Units_GetDef(t->def_idx);
        if (!td || td->is_feature) continue;
        int64_t dx = (int64_t)t->world_x - cx, dy = (int64_t)t->world_y - cy;
        int64_t d2 = dx * dx + dy * dy;
        if (ai_def_is_ship(td)) {
            if (!ai_visible_to(world, p, t)) continue;
            if (!TAK_PathGroundConnected(world, mc, flag->max_slope, lx, ly,
                                         t->world_x, t->world_y)) continue;
            if (r->crossing >= 0) {
                const Unit *c = &units[r->crossing];
                int64_t cx2 = (int64_t)t->world_x - c->world_x, cy2 = (int64_t)t->world_y - c->world_y;
                int64_t c2 = cx2 * cx2 + cy2 * cy2;
                if (c2 <= (int64_t)AI_COVER_FIGHT_PX * AI_COVER_FIGHT_PX &&
                    (r->raider < 0 || c2 < best_raider)) { r->raider = i; best_raider = c2; }
            }
            fs.enemy_ships++;
            fs.enemy_value += AI_UnitCombatValue(td);
            if (ap->base_known && ai_within(t->world_x, t->world_y, ap->base_x, ap->base_y,
                                            AI_DEFEND_RADIUS)) fs.near_home = 1;
            if (d2 < best_ship) { best_ship = d2; r->ship = i; }
        } else if (td->max_velocity <= 0.0f && d2 < best_bld &&
                   AI_UnitAssetValue(td, world->cfg.monarch_expendable) > 0) {
            int32_t mx, my;
            if (!ai_sea_mark(world, mc, flag->max_slope, lx, ly, t, reach, &mx, &my)) continue;
            best_bld = d2;
            r->building = i;
            r->mark_x = mx;
            r->mark_y = my;
        }
    }
    fs.mark_known = r->building >= 0;
    fs.crossing = r->crossing >= 0;
    const char *why = NULL;
    AiTask task = AI_Htn_FleetTask(&fs, &why);
    if (ai_trace())
        fprintf(stderr, "AI %d: fleet %d worth %d against %d worth %d -> %s (%s)\n", p,
                fs.ships, fs.value, fs.enemy_ships, fs.enemy_value,
                AI_Htn_TaskName(task), why ? why : "");
    return task;
}

/* A warship under the fleet's task. One too hurt goes to a berth. */
static void ai_fleet_step(const GameWorld *world, const Unit *units, int unit_count,
                          int i, int p, const UnitDef *def, AiTask task, const AiFleetRead *r) {
    const Unit *u = &units[i];
    if (ai_unit_hurt(u)) {
        if (u->cmd_kind == UNIT_CMD_ATTACK ||
            (u->cmd_kind == UNIT_CMD_NONE && !ai_ship_settled(world, units, unit_count, p, i)))
            ai_ship_to_berth(world, units, unit_count, p, i, -1);
        return;
    }
    AiSeaMemo memo = { -1, 0, 0, 0 };
    if (!ai_sails_to_target(world, p, (int)u->def_idx, 0, u->world_x, u->world_y, &memo))
        task = AI_TASK_STAND;
    if (task == AI_TASK_ESCORT && r->crossing >= 0) {
        /* Sail with the crossing and fight the ships that come at it. */
        if (r->raider >= 0) {
            if (u->cmd_kind == UNIT_CMD_ATTACK && u->target == r->raider) return;
            ai_commit(units, i);
            Units_CommandAttackUnit(i, r->raider);
            ai_count_order(p, units[r->raider].player_id, 0);
            return;
        }
        const Unit *c = &units[r->crossing];
        if (ai_within(u->world_x, u->world_y, c->world_x, c->world_y, AI_COVER_NEAR_PX)) return;
        if (u->cmd_kind == UNIT_CMD_MOVE &&
            ai_within(u->cmd_x, u->cmd_y, c->world_x, c->world_y, AI_COVER_NEAR_PX)) return;
        if (u->cmd_kind != UNIT_CMD_NONE && u->cmd_kind != UNIT_CMD_MOVE &&
            u->cmd_kind != UNIT_CMD_ATTACK) return;
        int32_t dx = u->world_x - c->world_x, dy = u->world_y - c->world_y;
        int32_t len = ai_approx_dist(dx, dy);
        int32_t mx = c->world_x, my = c->world_y;
        if (len > 0) {
            mx += (int32_t)((int64_t)dx * AI_COVER_SHORT_PX / len);
            my += (int32_t)((int64_t)dy * AI_COVER_SHORT_PX / len);
        }
        ai_commit(units, i);
        Units_CommandMoveUnit(i, mx & ~15, my & ~15);
        return;
    }
    if (task == AI_TASK_HUNT && r->ship >= 0) {
        if (u->cmd_kind == UNIT_CMD_ATTACK && u->target == r->ship) return;
        ai_commit(units, i);
        Units_CommandAttackUnit(i, r->ship);
        ai_count_order(p, units[r->ship].player_id, 0);
        return;
    }
    if (u->cmd_kind == UNIT_CMD_ATTACK) return;
    if (task == AI_TASK_SHELL && r->building >= 0) {
        const Unit *t = &units[r->building];
        int32_t reach = ai_weapon_reach(def);
        if (ai_within(u->world_x, u->world_y, t->world_x, t->world_y, reach)) {
            ai_commit(units, i);
            Units_CommandAttackUnit(i, r->building);
            ai_count_order(p, t->player_id, 0);
            return;
        }
        if (u->cmd_kind == UNIT_CMD_NONE) {
            ai_commit(units, i);
            Units_CommandMoveUnit(i, r->mark_x, r->mark_y);
        }
        return;
    }
    if (u->cmd_kind == UNIT_CMD_NONE && !ai_ship_settled(world, units, unit_count, p, i))
        ai_ship_to_berth(world, units, unit_count, p, i, -1);
}

/* A cut off seat's free transport between crossings: a ship to a berth, a
 * flyer over home. One in a fight of its own leaves it, and one still
 * carrying is the set down's (A-013). */
static void ai_transport_home(const GameWorld *world, const Unit *units, int unit_count,
                              int i, int p, const UnitDef *def) {
    const AiPlayer *ap = &g_ai_players[p];
    const Unit *u = &units[i];
    if (!ap->base_known || u->cargo_count > 0 || u->under_construction) return;
    int fighting = u->cmd_kind == UNIT_CMD_ATTACK;
    if (u->cmd_kind != UNIT_CMD_NONE && !fighting) return;
    int home = ai_within(u->world_x, u->world_y, ap->base_x, ap->base_y, AI_SHORE_REACH);
    /* What comes to it at home it may answer where it stands. */
    if (fighting && home) return;
    if (def->can_fly) {
        if (!ai_within(u->world_x, u->world_y, ap->base_x, ap->base_y, AI_HOLD_PX))
            Units_CommandMoveUnit(i, ap->base_x, ap->base_y);
        return;
    }
    if (home && ai_ship_settled(world, units, unit_count, p, i)) return;
    ai_ship_to_berth(world, units, unit_count, p, i, -1);
}

/* ── A monarch the game rides on (A-017) ───────────────────────────── */

/* What a kept monarch's think comes to: free, taken by its walk home, kept
 * to the heart of home, or a build where it stands or else home. */
enum { AI_KEEP_FREE = 0, AI_KEEP_TOOK, AI_KEEP_HEART, AI_KEEP_BUILD_OR_HOME };
#define AI_MONARCH_FIRE_TICKS 120

/* A spot round home's point, as a hurt builder takes (legacy:17458). */
static void ai_monarch_send_home(const Unit *units, int i, int p) {
    const AiPlayer *ap = &g_ai_players[p];
    const Unit *u = &units[i];
    if (u->cmd_kind == UNIT_CMD_BUILD && ai_on_way_def(u) >= 0) g_ai_census.n = -1;
    if (u->cmd_kind != UNIT_CMD_NONE && u->cmd_kind != UNIT_CMD_MOVE) Units_StopUnit(i);
    int32_t dx = (int32_t)ai_rand(2 * AI_BUILDER_HOME_PX + 1) - AI_BUILDER_HOME_PX;
    int32_t dy = (int32_t)ai_rand(2 * AI_BUILDER_HOME_PX + 1) - AI_BUILDER_HOME_PX;
    Units_CommandMoveUnit(i, ap->base_x + dx / 2, ap->base_y + dy / 2);
    g_ai_counts[p][TAK_AI_COUNT_MONARCH_HOME]++;
}

/* A kept monarch's state before its builds, read by the table in
 * ai_htn.c: its ground, a chase off it, and the dangers that send it home
 * or keep it at the heart of home. */
static int ai_monarch_keep_home(const GameWorld *world, const Unit *units, int unit_count,
                                int i, int p, const UnitDef *def) {
    const AiPlayer *ap = &g_ai_players[p];
    const Unit *u = &units[i];
    if (!ap->base_known || def->max_velocity <= 0.0f) return AI_KEEP_FREE;
    AiMonarchState ms;
    memset(&ms, 0, sizeof(ms));
    ms.outside = !ai_monarch_ground(p, u->world_x, u->world_y, AI_MONARCH_GROUND_PX);
    ms.in_build_ground = ai_monarch_ground(p, u->world_x, u->world_y, AI_MONARCH_BUILD_PX);
    ms.building_in = u->cmd_kind == UNIT_CMD_BUILD &&
                     ai_monarch_ground(p, u->cmd_x, u->cmd_y, AI_MONARCH_BUILD_PX);
    int32_t threat = AI_Influence_At(p, AI_INF_THREAT, u->world_x, u->world_y);
    ms.outmatched = threat > AI_Influence_At(p, AI_INF_PRESENCE, u->world_x, u->world_y);
    ms.hurt = u->max_health > 0 && u->health * 2 < u->max_health;
    ms.at_core = ai_within(u->world_x, u->world_y, ap->base_x, ap->base_y, AI_MONARCH_CORE_PX);
    ms.heading_home = u->cmd_kind == UNIT_CMD_MOVE &&
                      ai_within(u->cmd_x, u->cmd_y, ap->base_x, ap->base_y, AI_MONARCH_CORE_PX);
    int32_t reach = ai_def_reach(def);
    if (u->cmd_kind == UNIT_CMD_ATTACK && u->target >= 0 && u->target < unit_count) {
        const Unit *t = &units[u->target];
        ms.chase_out = t->alive == UNIT_ALIVE_ACTIVE &&
                       !ai_monarch_ground(p, t->world_x, t->world_y, AI_MONARCH_GROUND_PX) &&
                       !ai_within(u->world_x, u->world_y, t->world_x, t->world_y, reach);
    }
    /* A shot it cannot answer, by the last hit units.c keeps on it. */
    int shooter = -1;
    if (u->hit_by && Units_SimTick() - u->hit_tick <= AI_MONARCH_FIRE_TICKS)
        shooter = Units_FindByStableId(u->hit_by);
    if (shooter >= 0 && shooter < unit_count && units[shooter].alive == UNIT_ALIVE_ACTIVE &&
        ai_foe(p, units[shooter].player_id) &&
        !(u->cmd_kind == UNIT_CMD_ATTACK && u->target == shooter)) {
        const Unit *sh = &units[shooter];
        ms.under_fire = !ai_visible_to(world, p, sh) ||
                        !ai_within(u->world_x, u->world_y, sh->world_x, sh->world_y, reach);
    }
    const char *why = NULL;
    AiTask task = AI_Htn_MonarchTask(&ms, &why);
    if (task == AI_TASK_GO_HOME) {
        ai_monarch_send_home(units, i, p);
        if (ai_trace())
            fprintf(stderr, "AI %d: monarch goes home, %s\n", p, why ? why : "");
        return AI_KEEP_TOOK;
    }
    if (task == AI_TASK_ON_WAY_HOME) return AI_KEEP_TOOK;
    if (task == AI_TASK_KEEP_HEART) return AI_KEEP_HEART;
    if (task == AI_TASK_BUILD_OR_HOME) return AI_KEEP_BUILD_OR_HOME;
    return AI_KEEP_FREE;
}

/* ── Which attack a fight takes (legacy:19008-19242) ───────────────── */

/* The original's bands of areaofeffect: a blow at one unit, and the line
 * between a near blast and a wide one (legacy:19097, :19124, :19208). */
#define AI_ARMS_SINGLE_AOE 51
#define AI_ARMS_WIDE_AOE   200

/* Slot s of unit i is wanted against t when paid for and able to hurt it:
 * at one unit, a blast with friends under a fifth of the enemy, a wide one
 * under a third of three or more, or a hurt monarch's (legacy:19050-19214). */
static int ai_arms_wanted(const GameWorld *world, const Unit *units, int unit_count,
                          int i, int p, const UnitDef *def, int s, int t, int hurt) {
    if (s >= def->num_weapons) return 0;
    const UnitWeapon *wp = &def->weapons[s];
    const Unit *u = &units[i];
    const Unit *tu = &units[t];
    const UnitDef *td = Units_GetDef(tu->def_idx);
    if (wp->mana_per_shot > 0) {
        float have = def->max_mana > 0 ? u->mana
                                       : (float)Economy_GetMana(&world->economy, p);
        if (have < (float)wp->mana_per_shot) return 0;
    }
    /* What units.c lets the attack take (legacy:249578-249586, :21149-21160). */
    if (tu->flying && (wp->no_air_weapon || Units_WeaponIsMelee((int)u->def_idx, s))) return 0;
    if (!tu->flying && wp->to_air_weapon) return 0;
    if (td && Units_ComputeWeaponDamageForCategory(wp, td->damage_category) <= 0) return 0;
    if (td && wp->mind_control == UNIT_SPELL_MIND && td->cant_be_captured) return 0;
    if (td && wp->mind_control == UNIT_SPELL_STONE && td->cant_be_stoned) return 0;
    if (td && wp->mind_control == UNIT_SPELL_FROZEN && td->cant_be_frozen) return 0;
    if (wp->paralyzer && (tu->paralyzed_ticks || (td && td->immune_to_paralyzer))) return 0;
    int32_t aoe = wp->area_of_effect;
    if (aoe < AI_ARMS_SINGLE_AOE) return 1;
    /* What the seat sees inside the blast, the target among them. */
    int enemies = 1, friends = 0;
    static int near[AI_NEAR_CAP];
    int nn = Units_Candidates(tu->world_x - aoe, tu->world_y - aoe, tu->world_x + aoe,
                              tu->world_y + aoe, near, AI_NEAR_CAP);
    for (int k = 0; k < (nn < 0 ? unit_count : nn); k++) {
        int h = nn < 0 ? k : near[k];
        if (h < 0 || h >= unit_count || h == t) continue;
        const Unit *o = &units[h];
        if (o->alive != UNIT_ALIVE_ACTIVE || o->under_construction) continue;
        if (!ai_within(o->world_x, o->world_y, tu->world_x, tu->world_y, aoe)) continue;
        if ((int)o->player_id == p || ai_players_allied(p, o->player_id)) {
            if (ai_visible_to(world, p, o)) friends++;
            continue;
        }
        const UnitDef *od = Units_GetDef(o->def_idx);
        if (!od || od->is_feature || !ai_foe(p, o->player_id)) continue;
        if (ai_visible_to(world, p, o)) enemies++;
    }
    if (aoe < AI_ARMS_WIDE_AOE) return friends * 5 < enemies || hurt;
    return enemies > 2 && (friends * 3 < enemies || hurt);
}

/* A computer's unit that can switch attacks takes the one that serves
 * the fight in hand, through the order a player's button gives. */
static void ai_pick_arms(const GameWorld *world, const Unit *units, int unit_count,
                         int i, int p, const UnitDef *def) {
    if (g_ai_tactics_off[p] & TAK_AI_TACTIC_WEAPONS) return;
    if (def->num_weapons < 2 || !(def->cap_flags & UNIT_CAP_W_SWITCH)) return;
    const Unit *u = &units[i];
    int held = u->weapon_slot < def->num_weapons ? u->weapon_slot : 0;
    AiWeaponState ws;
    memset(&ws, 0, sizeof(ws));
    ws.held = held;
    int t = u->target;
    /* On a move order the weapons' own pick is the target in its sights. */
    if (t < 0 && u->cmd_kind == UNIT_CMD_MOVE && u->pass_id) t = Units_FindByStableId(u->pass_id);
    ws.target = t >= 0 && t < unit_count && u->cmd_kind != UNIT_CMD_GUARD &&
                u->cmd_kind != UNIT_CMD_REPAIR && u->cmd_kind != UNIT_CMD_RECLAIM &&
                u->cmd_kind != UNIT_CMD_LOAD && u->cmd_kind != UNIT_CMD_BOARD &&
                units[t].alive == UNIT_ALIVE_ACTIVE && !units[t].under_construction &&
                ai_foe(p, units[t].player_id);
    if (ws.target) {
        int hurt = (def->commander || ai_unit_is_monarch(def)) &&
                   u->health < u->max_health / 3;
        ws.secondary_wanted = ai_arms_wanted(world, units, unit_count, i, p, def, 1, t, hurt);
        ws.special_wanted = ai_arms_wanted(world, units, unit_count, i, p, def, 2, t, hurt);
        /* The primary in hand kills it in two (legacy:19225-19236). */
        int spare = held == 0 && units[t].health / 2 <= def->weapons[0].damage;
        ws.secondary_spared = spare && !def->weapons[1].mind_control &&
                              def->weapons[1].area_of_effect < AI_ARMS_WIDE_AOE;
        ws.special_spared = spare && def->num_weapons > 2 && !def->weapons[2].mind_control &&
                            def->weapons[2].area_of_effect < AI_ARMS_WIDE_AOE;
    } else {
        /* A plain short attack at a tenth of the reserve or less stays in
         * hand (legacy:19029-19040). */
        const UnitWeapon *wp = &def->weapons[held];
        ws.held_kept = !wp->mind_control && !wp->paralyzer &&
                       wp->area_of_effect < AI_ARMS_WIDE_AOE &&
                       (float)wp->mana_per_shot <= u->mana_max * 0.1f;
    }
    const char *why = NULL;
    AiTask task = AI_Htn_WeaponTask(&ws, &why);
    int slot = held;
    if (task == AI_TASK_ARM_PRIMARY) slot = 0;
    else if (task == AI_TASK_ARM_SECONDARY) slot = 1;
    else if (task == AI_TASK_ARM_SPECIAL) slot = 2;
    else if (task == AI_TASK_LET_GO && ai_rand(10) == 0) slot = 0;
    if (slot == held || slot >= def->num_weapons) return;
    if (!Units_OrderSwitchWeapon(i, slot)) return;
    if (slot == 1) g_ai_counts[p][TAK_AI_COUNT_ARMED_SECONDARY]++;
    if (slot == 2) g_ai_counts[p][TAK_AI_COUNT_ARMED_SPECIAL]++;
    if (ai_trace())
        fprintf(stderr, "AI %d: %s takes %s, %s\n", p, def->unitname,
                def->weapons[slot].name, why ? why : "");
}

void TAK_AI_DebugPickArms(int handle) {
    const GameWorld *world = World_Get();
    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    if (!world || !units || handle < 0 || handle >= unit_count) return;
    const Unit *u = &units[handle];
    const UnitDef *d = Units_GetDef(u->def_idx);
    if (!d || u->alive != UNIT_ALIVE_ACTIVE || u->player_id < 1 ||
        u->player_id > TAK_MAX_PLAYERS) return;
    ai_pick_arms(world, units, unit_count, handle, u->player_id, d);
}

/* ── Lodestone upgrades (A-020) ───────────────────────────────────
 * Ours: a seat takes down a basic lodestone with a player's self destruct
 * (legacy:122248-122294) and raises a better one on the pad. */
#define AI_UPG_SAMPLE_TICKS 900     /* a reading every 15 s */
#define AI_UPG_GROWTH_TICKS 7200    /* the unit count grew over 2 minutes */
#define AI_UPG_LOSS_TICKS   1800    /* losses read over 30 s */
#define AI_UPG_WALK_TICKS   3600    /* the builder gets to the pad in a minute */
#define AI_UPG_REMOVE_TICKS 900
#define AI_UPG_SITE_TICKS   1200    /* the new frame goes up in 20 s */
enum { AI_UPG_NONE = 0, AI_UPG_WALK, AI_UPG_REMOVE, AI_UPG_BUILD };

int TAK_AI_DebugUpgradeStage(int player_id) {
    return player_id >= 1 && player_id <= TAK_MAX_PLAYERS ? g_ai_upg[player_id].stage : 0;
}

static int ai_upgrading(int p, int i) {
    return g_ai_upg[p].stage != AI_UPG_NONE && g_ai_upg[p].builder == i;
}

/* The pad an upgrade under way holds, never free for another build. */
static int ai_upg_claims(int p, int32_t x, int32_t y) {
    const AiUpgrade *g = &g_ai_upg[p];
    return g->stage != AI_UPG_NONE && ai_within(x, y, g->x, g->y, 128);
}

/* The seat's units, counted here rather than through ai_units_of, whose
 * snapshot a call this early in the think would move for the factories. */
static int ai_upg_units(const Unit *units, int unit_count, int p) {
    int n = 0;
    for (int i = 0; i < unit_count; i++)
        n += units[i].player_id == p && (units[i].alive == UNIT_ALIVE_ACTIVE ||
                                         units[i].alive == UNIT_ALIVE_TRANSPORTED);
    return n;
}

static void ai_upg_sample(const GameWorld *world, const Unit *units, int unit_count,
                          int p, int now) {
    AiUpgrade *g = &g_ai_upg[p];
    int last = (g->next + AI_UPG_SAMPLES - 1) % AI_UPG_SAMPLES;
    if (g->at[last] >= 0 && now >= g->at[last] &&
        now - g->at[last] < AI_UPG_SAMPLE_TICKS) return;
    g->at[g->next] = now;
    g->units[g->next] = ai_upg_units(units, unit_count, p);
    g->losses[g->next] = world->stats[p].losses;
    g->next = (g->next + 1) % AI_UPG_SAMPLES;
}

/* The newest reading at least `ago` ticks old, -1 for none. */
static int ai_upg_reading(const AiUpgrade *g, int now, int ago) {
    int best = -1;
    for (int k = 0; k < AI_UPG_SAMPLES; k++)
        if (g->at[k] >= 0 && now - g->at[k] >= ago && (best < 0 || g->at[k] > g->at[best]))
            best = k;
    return best;
}

/* More units than 2 minutes ago, and under one loss a second of late. */
static int ai_upg_calm(const GameWorld *world, const Unit *units, int unit_count,
                       int p, int now) {
    const AiUpgrade *g = &g_ai_upg[p];
    int grown = ai_upg_reading(g, now, AI_UPG_GROWTH_TICKS);
    int lost = ai_upg_reading(g, now, AI_UPG_LOSS_TICKS);
    if (grown < 0 || lost < 0 || ai_upg_units(units, unit_count, p) <= g->units[grown])
        return 0;
    int64_t n = (int64_t)world->stats[p].losses - g->losses[lost];
    return n * 60 < (int64_t)(now - g->at[lost]);
}

/* A finished pad building of the seat's earning less than `better`, the
 * only kind it may take down. */
static int ai_upg_basic(const Unit *u, int p, const UnitDef *better) {
    const UnitDef *d = u ? Units_GetDef(u->def_idx) : NULL;
    return d && better && u->alive == UNIT_ALIVE_ACTIVE && u->player_id == p &&
           !u->under_construction && d->yardmap_sacred && d->max_velocity <= 0.0f &&
           !(d->cap_flags & UNIT_CAP_BUILDER) && !d->commander &&
           d->mogrium_income_per_sec > 0.0f &&
           d->mogrium_income_per_sec < better->mogrium_income_per_sec;
}

/* The one place the computer takes down a unit it owns. */
static int ai_upg_remove(const Unit *units, int unit_count, int p, int h, int better) {
    int ok = h >= 0 && h < unit_count && ai_upg_basic(&units[h], p, Units_GetDef(better));
    assert(ok);
    if (!ok) return 0;
    if (Units_SelfDestructing(h)) return 1;
    return Units_ToggleSelfDestruct(&h, 1) == 1;
}

/* The pad building a builder makes that earns most, the profile allowing. */
static int ai_upg_def_of(const Unit *units, int unit_count, int p, int builder_def) {
    int kids[32], best = -1;
    int n = Units_GetBuildables(builder_def, kids, 32);
    for (int k = 0; k < n; k++) {
        const UnitDef *d = Units_GetDef(kids[k]);
        if (!d || !d->yardmap_sacred || !(d->mogrium_income_per_sec > 0.0f)) continue;
        if (ai_weight_of(p, kids[k]) <= 0.0f ||
            !ai_limit_allows(units, unit_count, p, kids[k])) continue;
        if (best < 0 || d->mogrium_income_per_sec > Units_GetDef(best)->mogrium_income_per_sec)
            best = kids[k];
    }
    return best;
}

/* Where `def` goes on the pad lodestone `h` stands on, with `h` gone: the
 * pad's top left cell first, as the expansion places (legacy:21442), then
 * the other corners a larger footprint covers the pad from. */
static int ai_upg_site(const GameWorld *world, const Unit *units, int h, int def,
                       int32_t *x, int32_t *y) {
    const Unit *l = &units[h];
    const UnitDef *ld = Units_GetDef(l->def_idx), *nd = Units_GetDef(def);
    if (!ld || !nd) return 0;
    int lfx = ld->footprint_x > 0 ? ld->footprint_x : 2, lfz = ld->footprint_z > 0 ? ld->footprint_z : 2;
    int nfx = nd->footprint_x > 0 ? nd->footprint_x : 2, nfz = nd->footprint_z > 0 ? nd->footprint_z : 2;
    for (int i = 0; i < world->feature_count; i++) {
        const FeatureDef *fd = Features_GetByIndex(world->features[i].global_idx);
        if (!fd || fd->sacred_site <= 0.0f) continue;
        int32_t tx = world->features[i].tile_x, tz = world->features[i].tile_z;
        if (!ai_within(l->world_x, l->world_y, tx * 16 + lfx * 8, tz * 16 + lfz * 8, 8)) continue;
        for (int corner = 0; corner < 4; corner++) {
            if (((corner & 1) && nfx <= lfx) || ((corner & 2) && nfz <= lfz)) continue;
            int32_t ox = tx - ((corner & 1) ? nfx - lfx : 0);
            int32_t oz = tz - ((corner & 2) ? nfz - lfz : 0);
            int32_t sx = ox * 16 + nfx * 8, sy = oz * 16 + nfz * 8;
            if (!Units_IsBuildSiteClearWithout(def, sx, sy, h)) continue;
            *x = sx;
            *y = sy;
            return 1;
        }
        return 0;
    }
    return 0;
}

static int ai_upg_bad(const AiUpgrade *g, int32_t x, int32_t y) {
    for (int k = 0; k < AI_UPG_BAD; k++)
        if (g->bad_x[k] == x && g->bad_y[k] == y) return 1;
    return 0;
}

static void ai_upg_mark_bad(AiUpgrade *g) {
    int k = (int)((uint32_t)g->bad_next % AI_UPG_BAD);
    g->bad_x[k] = g->x;
    g->bad_y[k] = g->y;
    g->bad_next = (k + 1) % AI_UPG_BAD;
}

/* To where the builder's route to the new site ends. */
static void ai_upg_walk(int b, const AiUpgrade *g) {
    Units_CommandMoveUnit(b, g->walk_x, g->walk_y);
}

/* At the end of its route, or within its working distance of the site. */
static int ai_upg_there(const Unit *b, const AiUpgrade *g) {
    const UnitDef *bd = Units_GetDef(b->def_idx), *nd = Units_GetDef(g->def);
    int32_t reach = bd && bd->build_distance > 0 ? bd->build_distance : 32;
    int fp = nd ? (nd->footprint_x > nd->footprint_z ? nd->footprint_x : nd->footprint_z) : 2;
    return ai_within(b->world_x, b->world_y, g->walk_x, g->walk_y, 48) ||
           ai_within(b->world_x, b->world_y, g->x, g->y, fp * 8 + reach + 24);
}

static void ai_upg_end(int p, int kind) {
    if (kind >= 0) g_ai_counts[p][kind]++;
    AiUpgrade *g = &g_ai_upg[p];
    g->stage = AI_UPG_NONE;
    g->lode = g->builder = -1;
    g->lode_id = g->builder_id = 0;
}

/* The seat's unit still in the slot it was recorded at, or NULL. */
static const Unit *ai_upg_unit(const Unit *units, int unit_count, int p, int h, int32_t id) {
    if (h < 0 || h >= unit_count) return NULL;
    const Unit *u = &units[h];
    return u->alive == UNIT_ALIVE_ACTIVE && u->player_id == p &&
           (int32_t)u->stable_id == id ? u : NULL;
}

/* The new building on the pad, standing or going up, or -1. */
static int ai_upg_frame(const Unit *units, int unit_count, int p, const AiUpgrade *g) {
    for (int i = 0; i < unit_count; i++)
        if (units[i].alive == UNIT_ALIVE_ACTIVE && units[i].player_id == p &&
            (int)units[i].def_idx == g->def &&
            ai_within(units[i].world_x, units[i].world_y, g->x, g->y, 16)) return i;
    return -1;
}

static void ai_upg_advance(const Unit *units, int unit_count, int p, int now) {
    AiUpgrade *g = &g_ai_upg[p];
    const Unit *b = ai_upg_unit(units, unit_count, p, g->builder, g->builder_id);
    const Unit *l = ai_upg_unit(units, unit_count, p, g->lode, g->lode_id);
    if (!b) {
        if (l && Units_SelfDestructing(g->lode)) {
            int h = g->lode;
            Units_ToggleSelfDestruct(&h, 1);
        }
        ai_upg_end(p, TAK_AI_COUNT_UPGRADERS_LOST);
        return;
    }
    if (g->stage == AI_UPG_WALK) {
        /* Nothing is lost yet: a pad gone or under threat is left, and one
         * the builder does not get to is not tried again. */
        if (!l || AI_Influence_At(p, AI_INF_THREAT, g->x, g->y) > 0 ||
            now - g->tick > AI_UPG_WALK_TICKS) {
            if (l && now - g->tick > AI_UPG_WALK_TICKS) ai_upg_mark_bad(g);
            ai_upg_end(p, TAK_AI_COUNT_UPGRADES_DROPPED);
            return;
        }
        if (!ai_upg_there(b, g)) {
            if (b->cmd_kind == UNIT_CMD_NONE) ai_upg_walk(g->builder, g);
            return;
        }
        if (!ai_upg_remove(units, unit_count, p, g->lode, g->def)) {
            ai_upg_end(p, TAK_AI_COUNT_UPGRADES_DROPPED);
            return;
        }
        g->stage = AI_UPG_REMOVE;
        g->tick = now;
        return;
    }
    if (g->stage == AI_UPG_REMOVE) {
        if (l) {
            if (now - g->tick <= AI_UPG_REMOVE_TICKS) return;
            if (Units_SelfDestructing(g->lode)) {
                int h = g->lode;
                Units_ToggleSelfDestruct(&h, 1);
            }
            ai_upg_end(p, TAK_AI_COUNT_UPGRADES_DROPPED);
            return;
        }
        g->stage = AI_UPG_BUILD;
        g->tick = now;
    }
    int frame = ai_upg_frame(units, unit_count, p, g);
    if (frame >= 0 && !units[frame].under_construction) {
        ai_upg_end(p, TAK_AI_COUNT_UPGRADES);
        return;
    }
    if (b->cmd_kind == UNIT_CMD_BUILD || frame >= 0) g->tick = now;
    if (b->cmd_kind == UNIT_CMD_BUILD) return;
    if (frame >= 0) {
        Units_OrderRepair(g->builder, frame);
        return;
    }
    /* A pad the new building will not go on is not tried again. */
    if (now - g->tick > AI_UPG_SITE_TICKS) {
        ai_upg_mark_bad(g);
        ai_upg_end(p, TAK_AI_COUNT_UPGRADES_DROPPED);
        return;
    }
    ai_begin_building(g->builder, g->def, g->x, g->y);
}

/* The basic lodestone nearest home, under no threat, that a free tier II
 * builder could raise better on, and the builder nearest it. */
static void ai_upg_start(const GameWorld *world, const Unit *units, int unit_count,
                         int p, int now) {
    const AiPlayer *ap = &g_ai_players[p];
    AiUpgrade *g = &g_ai_upg[p];
    /* The least a home lodestone earns: a builder must beat it. */
    float least = -1.0f;
    for (int i = 0; i < unit_count; i++) {
        const Unit *l = &units[i];
        const UnitDef *ld = Units_GetDef(l->def_idx);
        if (l->alive != UNIT_ALIVE_ACTIVE || l->player_id != p || !ld || !ld->yardmap_sacred ||
            l->under_construction || !(ld->mogrium_income_per_sec > 0.0f)) continue;
        if (!ai_within(l->world_x, l->world_y, ap->base_x, ap->base_y, AI_BASE_RADIUS)) continue;
        if (least < 0.0f || ld->mogrium_income_per_sec < least) least = ld->mogrium_income_per_sec;
    }
    if (least < 0.0f) return;
    int builders[AI_PAD_KEEPERS], makes[AI_PAD_KEEPERS], nb = 0;
    for (int i = 0; i < unit_count && nb < AI_PAD_KEEPERS; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p || ai_held(world, i)) continue;
        const UnitDef *d = Units_GetDef(u->def_idx);
        if (!d || !(d->cap_flags & UNIT_CAP_BUILDER) || d->max_velocity <= 0.0f ||
            d->commander || ai_unit_is_monarch(d) || !ai_builder_free(u, d)) continue;
        if (ai_in_ferry(p, i) || ai_riding(p, i)) continue;
        int def = ai_upg_def_of(units, unit_count, p, (int)u->def_idx);
        if (def < 0 || !(Units_GetDef(def)->mogrium_income_per_sec > least)) continue;
        builders[nb] = i;
        makes[nb++] = def;
    }
    if (nb == 0) return;
    int best_l = -1, best_b = -1;
    int64_t best_home = INT64_MAX;
    int32_t best_x = 0, best_y = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *l = &units[i];
        if (l->alive != UNIT_ALIVE_ACTIVE || l->player_id != p || Units_SelfDestructing(i)) continue;
        const UnitDef *ld = Units_GetDef(l->def_idx);
        if (!ld || !ld->yardmap_sacred) continue;
        if (!ai_within(l->world_x, l->world_y, ap->base_x, ap->base_y, AI_BASE_RADIUS)) continue;
        int64_t hx = (int64_t)l->world_x - ap->base_x, hy = (int64_t)l->world_y - ap->base_y;
        if (hx * hx + hy * hy >= best_home) continue;
        if (AI_Influence_At(p, AI_INF_THREAT, l->world_x, l->world_y) > 0) continue;
        int pick = -1;
        int64_t pick_d2 = INT64_MAX;
        int32_t sx = 0, sy = 0;
        for (int k = 0; k < nb; k++) {
            if (!ai_upg_basic(l, p, Units_GetDef(makes[k]))) continue;
            int32_t kx, ky;
            if (!ai_upg_site(world, units, i, makes[k], &kx, &ky) || ai_upg_bad(g, kx, ky))
                continue;
            const Unit *b = &units[builders[k]];
            int64_t dx = (int64_t)b->world_x - kx, dy = (int64_t)b->world_y - ky;
            if (dx * dx + dy * dy >= pick_d2) continue;
            const UnitDef *bd = Units_GetDef(b->def_idx);
            const MoveClassDef *mc = bd->movement_class[0]
                ? TAK_MoveInfo_Find(&world->moveinfo, bd->movement_class) : NULL;
            if (!bd->can_fly && !ai_walks_to(world, mc, bd->max_slope, builders[k],
                                             b->world_x, b->world_y, kx, ky)) continue;
            pick = k;
            pick_d2 = dx * dx + dy * dy;
            sx = kx;
            sy = ky;
        }
        if (pick < 0) continue;
        best_home = hx * hx + hy * hy;
        best_l = i;
        best_b = pick;
        best_x = sx;
        best_y = sy;
    }
    if (best_l < 0) return;
    /* A route to the site, or the pad is passed over from now on. */
    int32_t ex, ey;
    g->x = best_x;
    g->y = best_y;
    if (!ai_site_route_end(units, builders[best_b], makes[best_b], best_x, best_y, &ex, &ey)) {
        ai_upg_mark_bad(g);
        return;
    }
    /* A flyer goes straight over the pad. */
    if (Units_GetDef(units[builders[best_b]].def_idx)->can_fly) {
        ex = best_x;
        ey = best_y;
    }
    g->walk_x = ex;
    g->walk_y = ey;
    g->stage = AI_UPG_WALK;
    g->tick = now;
    g->lode = best_l;
    g->lode_id = (int32_t)units[best_l].stable_id;
    g->builder = builders[best_b];
    g->builder_id = (int32_t)units[builders[best_b]].stable_id;
    g->def = makes[best_b];
    g->x = best_x;
    g->y = best_y;
    if (ai_trace())
        fprintf(stderr, "AI %d: %s takes lodestone %d at (%d,%d) up to %s\n", p,
                Units_GetDef(units[g->builder].def_idx)->unitname, g->lode, g->x, g->y,
                Units_GetDef(g->def)->unitname);
    ai_upg_walk(g->builder, g);
}

static void ai_upgrade_step(const GameWorld *world, const Unit *units, int unit_count,
                            int p, int now, int free_pads) {
    /* Without the tactic the seat keeps no readings, so its state is the
     * same as a build's without it. */
    int on = !(g_ai_tactics_off[p] & TAK_AI_TACTIC_UPGRADE) && !ai_on_mission(world);
    if (on) ai_upg_sample(world, units, unit_count, p, now);
    if (g_ai_upg[p].stage != AI_UPG_NONE) {
        ai_upg_advance(units, unit_count, p, now);
        return;
    }
    /* A pad it can take is more mana for less than an upgrade. */
    if (!on || free_pads > 0 || !g_ai_players[p].base_known ||
        !ai_upg_calm(world, units, unit_count, p, now))
        return;
    ai_upg_start(world, units, unit_count, p, now);
}

static void ai_tick_player(const GameWorld *world, const Unit *units,
                           int unit_count, int p, int now) {
    double ai_t = g_ai_prof_on ? ai_now_ms() : 0.0;
    g_ai_think_serial++;
    g_ai_census.live = 1;
    g_ai_census.units = units;
    g_ai_census.p = p;
    g_ai_census.base = unit_count;
    g_ai_census.n = -1;
    AiPlayer *ap = &g_ai_players[p];
    ai_update_threat(world, units, unit_count, p, now);
    if (ap->freeze_pending) {
        /* 30 + three rand(300) draws at 30 Hz, doubled for 60 Hz
         * (legacy:15092-15094). */
        int r = (int)ai_rand(300);
        r += (int)ai_rand(300);
        r += (int)ai_rand(300);
        ap->build_freeze_until = now + 2 * (30 + r);
        ap->freeze_pending = 0;
    }
    ai_update_wave_target(world, units, unit_count, p);
    ai_find_fires(world, p);
    int allied = 0;
    const AiPlayer *threat = ai_effective_threat(world, p, &allied);

    AI_MARK(1);
    AiPlanState ps;
    AiPlanCosts pc;
    ai_plan_read(world, units, unit_count, p, now, &ps, &pc);
    ai_upgrade_step(world, units, unit_count, p, now, ps.free_sites);
    AI_MARK(2);
    AiGoal army_goal = AI_GOAL_NONE;
    AiAction army_action = AI_Plan_NextAction(&ps, &pc, AI_ACTOR_ARMY, &army_goal);
    AiWaveState ws;
    AiWaveRead wr;
    AiWavePlan wplan;
    int stray = (g_ai_tactics_off[p] & TAK_AI_TACTIC_NAVAL)
              ? -1 : ai_ferry_stray(units, unit_count, p);
    if (ps.cut_off || ai_ferries_under_way(p) > 0 || stray >= 0)
        ai_guard_build(world, units, unit_count, p);
    ai_ferry_update(world, units, unit_count, p, now);
    if (stray >= 0 && ai_wave_due(world, p, now, AI_WAVE_PATIENCE))
        ai_ferry_set_down(world, units, unit_count, p, stray);
    /* A wait between crossings is still a wait for a boat, never a march
     * at the sea. */
    int ferrying = ps.cut_off && g_ai_ferry_coming[p];
    int forming = ai_groups_update(world, units, unit_count, p, now, ferrying);
    ai_read_wave(world, units, unit_count, p, now, forming, &ws, &wr);
    /* Cut off by water, the wave waits for a transport and goes aboard
     * one that is free (A-013). */
    g_ai_ferry_aim[p].handle = -1;
    AiWaveState air;
    int air_n = 0;
    memset(&air, 0, sizeof(air));
    if (ps.cut_off) {
        ws.cut_off = 1;
        ai_ferry_aim(world, units, unit_count, p);
        int walkers = 0, home = 0;
        for (int i = 0; i < unit_count; i++) {
            const Unit *u = &units[i];
            if (u->alive != UNIT_ALIVE_ACTIVE || u->player_id != p || u->under_construction)
                continue;
            const UnitDef *d = Units_GetDef(u->def_idx);
            if (!ai_def_is_mobile_combat(d) || d->can_fly || ai_def_is_ship(d)) continue;
            walkers++;
            /* At home, or walking back there from a crossing called off. */
            home += ai_at_stage(ap, u) ||
                    (u->cmd_kind == UNIT_CMD_MOVE && ap->base_known &&
                     ai_within(u->cmd_x, u->cmd_y, ap->base_x, ap->base_y, AI_DEFEND_RADIUS));
        }
        int t = ai_waves_under_way(p) < ai_ferries_wanted(p, home) &&
                ai_ferries_under_way(p) < AI_FERRIES &&
                now >= g_ai_ferry[p][0].cooldown_until
              ? ai_ferry_transport(world, units, unit_count, p) : -1;
        ws.ferry_ready = t >= 0;
        ws.ferry_coming = ws.ferry_ready || g_ai_ferry_coming[p];
        if (home < 1) home = 1;
        if (walkers == 0) ws.ferry_coming = 0;
        if (ws.ferry_coming) {
            /* The walkers wait for a full hold or a launch's worth, of
             * those at home, and weigh what one hold carries against the
             * arms round where it goes. */
            air = ws;
            air.cut_off = air.ferry_ready = air.ferry_coming = 0;
            air.massed = 0;
            air.wave_value = 0;
            ws.hold = t >= 0 ? Units_GetDef(units[t].def_idx)->transport_capacity : ws.launch;
            if (ws.hold > home) ws.hold = home;
            if (ws.launch > home) ws.launch = home;
            ws.massed = 0;
            ws.wave_value = 0;
            ws.enemy_at_target = g_ai_ferry_aim[p].guard;
            for (int i = 0; forming >= 0 && i < unit_count && i < AI_MEMBER_CAP; i++) {
                const Unit *u = &units[i];
                const UnitDef *d = Units_GetDef(u->def_idx);
                if (g_ai_member[i] != forming + 1 || u->player_id != p || !d) continue;
                if (u->alive != UNIT_ALIVE_ACTIVE || u->cmd_kind != UNIT_CMD_NONE) continue;
                if (ai_def_is_ship(d) || !ai_at_stage(ap, u)) continue;
                if (d->can_fly) {
                    air.massed++;
                    air.wave_value += AI_UnitCombatValue(d);
                    air_n++;
                } else if (ws.massed++ < ws.hold) {
                    ws.wave_value += AI_UnitCombatValue(d);
                }
            }
        }
    }
    if (g_ai_tactics_off[p] & TAK_AI_TACTIC_STRENGTH) {
        ws.wave_value = ws.enemy_at_target = 0;
        ws.siege_due = 0;
        air.wave_value = air.enemy_at_target = 0;
        air.siege_due = 0;
    }
    if (g_ai_tactics_off[p] & TAK_AI_TACTIC_RAID) ws.raid_known = 0;
    AI_Htn_Plan(&ws, &wplan);
    g_ai_wave_reason[p] = wplan.reason;

    /* What the forming group's plan does to the groups. A strike sends
     * it out under the seat's target. A raid splits the raiders off as
     * a raid group of their own, which needs a slot to be in. */
    if (forming >= 0 && ws.massed >= ws.launch &&
        wplan.steps[0] != AI_TASK_STRIKE)
        g_ai_counts[p][TAK_AI_COUNT_HELD]++;
    int plan_strikes = 0, plan_raids = 0, plan_ferries = 0;
    for (int k = 0; k < wplan.step_count; k++) {
        if (wplan.steps[k] == AI_TASK_STRIKE) plan_strikes = 1;
        if (wplan.steps[k] == AI_TASK_RAID) plan_raids = 1;
        if (wplan.steps[k] == AI_TASK_FERRY && forming >= 0) {
            plan_ferries = 1;
            ai_ferry_launch(world, units, unit_count, p, forming, now);
        }
    }
    /* While the walkers wait for a boat, the flyers gathered with them
     * strike on their own strength as a group of their own. */
    if (forming >= 0 && air_n > 0 && !plan_ferries && ap->target_handle >= 0) {
        AiWavePlan aplan;
        AI_Htn_Plan(&air, &aplan);
        int slot = aplan.steps[0] == AI_TASK_STRIKE ? ai_group_free_slot(p) : -1;
        if (slot >= 0) {
            AiGroup *g = &g_ai_groups[p][slot];
            memset(g, 0, sizeof(*g));
            g->mode = AI_GROUP_MARCHING;
            g->kind = AI_GROUP_ATTACK;
            g->launch = air_n;
            g->target_player = ap->target_player;
            g->target_handle = ap->target_handle;
            g->target_stable_id = ap->target_stable_id;
            g->target_x = ap->target_x;
            g->target_y = ap->target_y;
            g->formed_tick = now;
            g_ai_counts[p][TAK_AI_COUNT_STRIKES]++;
            for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++) {
                const Unit *u = &units[i];
                const UnitDef *d = Units_GetDef(u->def_idx);
                if (g_ai_member[i] != forming + 1 || u->player_id != p || !d || !d->can_fly)
                    continue;
                if (u->alive != UNIT_ALIVE_ACTIVE || u->cmd_kind != UNIT_CMD_NONE ||
                    !ai_at_stage(ap, u)) continue;
                g_ai_member[i] = (uint8_t)(slot + 1);
                ai_commit(units, i);
            }
        }
    }
    if (forming >= 0 && plan_strikes && ap->target_handle >= 0) {
        AiGroup *g = &g_ai_groups[p][forming];
        int n = 0;
        for (int i = 0; i < unit_count && i < AI_MEMBER_CAP; i++)
            if (units[i].player_id == p && g_ai_member[i] == forming + 1) {
                ai_commit(units, i);
                n++;
            }
        g->mode = AI_GROUP_MARCHING;
        g->launch = n;
        g_ai_counts[p][TAK_AI_COUNT_STRIKES]++;
        g->target_player = ap->target_player;
        g->target_handle = ap->target_handle;
        g->target_stable_id = ap->target_stable_id;
        g->target_x = ap->target_x;
        g->target_y = ap->target_y;
    } else if (forming >= 0 && plan_raids) {
        int slot = ai_group_free_slot(p);
        if (slot >= 0) {
            AiGroup *g = &g_ai_groups[p][slot];
            memset(g, 0, sizeof(*g));
            g->mode = AI_GROUP_MARCHING;
            g->kind = AI_GROUP_RAID;
            g_ai_counts[p][TAK_AI_COUNT_RAIDS]++;
            g->launch = wr.raider_count;
            g->target_player = ap->target_player;
            g->target_handle = -1;
            g->target_x = wr.raid_x;
            g->target_y = wr.raid_y;
            g->formed_tick = now;
            for (int k = 0; k < wr.raider_count; k++) {
                g_ai_member[wr.raiders[k]] = (uint8_t)(slot + 1);
                ai_commit(units, wr.raiders[k]);
            }
        }
    }

    AI_MARK(3);
    /* Each group out in the field, and the loose fighters as one more,
     * is asked whether it breaks off. A group that does is spent: its
     * members are loose and come home. */
    int loose_broke = 0;
    for (int s = -1; s < AI_GROUPS; s++) {
        if (s >= 0 && g_ai_groups[p][s].mode != AI_GROUP_MARCHING &&
            g_ai_groups[p][s].mode != AI_GROUP_HOLDING) continue;
        if (g_ai_tactics_off[p] & TAK_AI_TACTIC_BREAK_OFF) break;
        AiWaveState fs;
        AiWavePlan fplan;
        memset(&fs, 0, sizeof(fs));
        fs.target_known = 1;
        fs.siege_due = ws.siege_due;
        ai_read_field(units, unit_count, p, s, &fs);
        AI_Htn_Plan(&fs, &fplan);
        if (fplan.steps[0] != AI_TASK_FALL_BACK) continue;
        g_ai_wave_reason[p] = fplan.reason;
        loose_broke = 1;
        g_ai_counts[p][TAK_AI_COUNT_BREAK_OFFS]++;
        if (ai_trace()) {
            fprintf(stderr, "AI %d: group %d breaks off, %d in the field worth "
                    "%d against %d\n", p,
                    s >= 0 ? ai_group_name(&g_ai_groups[p][s], s) : 0,
                    fs.field, fs.field_value, fs.field_threat);
        }
        if (s >= 0) ai_group_disband(units, unit_count, p, s);
    }
    if (ai_trace()) {
        fprintf(stderr, "AI %d: mana %d%% eff %d%% stall %d lode %d/%d fac %d "
                "builders %d+%d want %d army %d/%d "
                "threat %d exposure %d sites %d -> army goal %d act %d\n",
                p, ps.mana_pct, ps.build_eff, ps.stalling, ps.lodestones, ps.lode_target,
                ps.factories, ps.builders, ps.builders_pending, ps.builder_want,
                ps.army, ps.army_home, ps.threat_home,
                ps.exposure, ps.site_near, (int)army_goal, (int)army_action);
        fprintf(stderr, "AI %d: wave %d/%d massed of %d, value %d against %d, "
                "field %d value %d against %d -> %s (%s)\n",
                p, ws.massed, ws.launch, ws.members, ws.wave_value,
                ws.enemy_at_target, ws.field, ws.field_value, ws.field_threat,
                AI_Htn_TaskName(wplan.steps[0]), wplan.reason);
        for (int g = 0; g < AI_GROUPS; g++) {
            const AiGroup *gr = &g_ai_groups[p][g];
            if (gr->mode == AI_GROUP_FREE || g_ai_group_n[g] <= 0) continue;
            fprintf(stderr, "AI %d: group %d mode %d kind %d with %d worth %d at "
                    "(%d,%d) for (%d,%d) target %d threat %d\n", p,
                    ai_group_name(gr, g), gr->mode, gr->kind, g_ai_group_n[g],
                    g_ai_group_value[g], (int)(g_ai_group_sx[g] / g_ai_group_n[g]),
                    (int)(g_ai_group_sy[g] / g_ai_group_n[g]), gr->target_x,
                    gr->target_y, gr->target_handle, ap->threat_tick >= 0);
        }
        if (ws.raid_known)
            fprintf(stderr, "AI %d: soft corner at (%d,%d), weakness %d\n", p,
                    wr.raid_x, wr.raid_y,
                    AI_Influence_Weakness(p, wr.raid_x, wr.raid_y));
    }

    AiFleetRead fleet;
    AiTask fleet_task = ai_fleet_read(world, units, unit_count, p, &fleet);
    AI_MARK(4);
    int ai_cat = 5;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if (u->player_id != p || ai_held(world, i)) continue;
        const UnitDef *def = Units_GetDef(u->def_idx);
        if (!ai_unit_can_fight_or_move(u, def)) continue;
        ai_pick_arms(world, units, unit_count, i, p, def);
        /* A transport carrying a wave is its ferry's (A-013), and a builder
         * riding is its ride's (A-016). */
        if (ai_in_ferry(p, i) || ai_riding(p, i) || ai_upgrading(p, i)) continue;
        AI_MARK(ai_cat);
        ai_cat = (def->cap_flags & UNIT_CAP_BUILDER) ? 5 : 6;
        if (ai_step_out_of_fire(world, units, unit_count, i, def, p)) continue;
        int kept = ai_monarch_kept(world, p, def);
        int keep = kept ? ai_monarch_keep_home(world, units, unit_count, i, p, def)
                        : AI_KEEP_FREE;
        if (keep == AI_KEEP_TOOK) continue;
        if ((def->cap_flags & UNIT_CAP_BUILDER) && def->max_velocity > 0.0f &&
            ai_builder_retreats(units, i, p, def)) {
            continue;
        }
        if (u->cmd_kind == UNIT_CMD_BUILD ||
            u->cmd_kind == UNIT_CMD_REPAIR ||
            u->cmd_kind == UNIT_CMD_RECLAIM ||
            u->cmd_kind == UNIT_CMD_LOAD ||
            u->cmd_kind == UNIT_CMD_UNLOAD ||
            u->cmd_kind == UNIT_CMD_BOARD) {
            continue;
        }
        if (def->cap_flags & UNIT_CAP_BUILDER) {
            /* Builder think: build first, fight only when idle with
             * nothing to build (legacy:17270). Never sent on waves.
             * What to build is the planner's first step for this
             * actor class (A-003). */
            AiActorClass cls = def->max_velocity > 0.0f ? AI_ACTOR_BUILDER
                                                        : AI_ACTOR_FACTORY;
            if (!ai_build_frozen(ap, def, now) && ai_builder_free(u, def)) {
                AiGoal goal = AI_GOAL_NONE;
                AiAction act = AI_ACT_NONE;
                /* A walking producer trains first, as every builder did
                 * before the planner, and builds when there is nothing
                 * to train (Zhon has no other producer). */
                /* Only a maker of a transport trains one, and only a
                 * builder of a yard puts one up (A-013). */
                AiPlanCosts own = pc;
                int ferry_maker = ai_naval_is((int)u->def_idx, AI_NAVAL_MAKER);
                if (!ferry_maker) own.allowed[AI_ACT_TRAIN_TRANSPORT] = 0;
                if (!ai_naval_is((int)u->def_idx, AI_NAVAL_WARSHIP_MAKER))
                    own.allowed[AI_ACT_TRAIN_WARSHIP] = 0;
                /* A cut off seat's yard trains only what the sea calls for,
                 * and the rest of the mana goes to the army (A-015). */
                if (ps.cut_off && !(g_ai_tactics_off[p] & TAK_AI_TACTIC_FLEET) &&
                    ai_naval_is((int)u->def_idx, AI_NAVAL_SHIPS_ONLY))
                    own.allowed[AI_ACT_TRAIN] = 0;
                if (!(g_ai_tactics_off[p] & TAK_AI_TACTIC_LANDING)) {
                    /* Under A-019 the walkers that take the seat's nearest step. */
                    int depth = 2;
                    if (own.allowed[AI_ACT_BUILD_YARD] &&
                        (ai_sea_step_of(units, unit_count, p, (int)u->def_idx, &depth) < 0 ||
                         depth != g_ai_sea_depth[p]))
                        own.allowed[AI_ACT_BUILD_YARD] = 0;
                } else if (!ai_naval_is((int)u->def_idx, AI_NAVAL_YARD_BUILDER)) {
                    own.allowed[AI_ACT_BUILD_YARD] = 0;
                }
                AiAction fact = AI_ACT_NONE;
                if (cls == AI_ACTOR_BUILDER &&
                    ai_def_is_mobile_producer((int)u->def_idx))
                    fact = AI_Plan_NextAction(&ps, &own, AI_ACTOR_FACTORY, &goal);
                if ((fact == AI_ACT_TRAIN || fact == AI_ACT_TRAIN_TRANSPORT ||
                     fact == AI_ACT_TRAIN_WARSHIP) &&
                    ai_execute_build(world, units, unit_count, i, def, fact)) {
                    act = fact;
                } else {
                    goal = AI_GOAL_NONE;
                    if (!(def->cap_flags & UNIT_CAP_RECLAIM)) own.allowed[AI_ACT_SWEEP] = 0;
                    /* A yard's builder plans on through the training that
                     * yard will do, which only ever comes second for it. */
                    if (cls == AI_ACTOR_BUILDER)
                        own.allowed[AI_ACT_TRAIN_TRANSPORT] = pc.allowed[AI_ACT_TRAIN_TRANSPORT];
                    act = AI_Plan_NextAction(&ps, &own, cls, &goal);
                    /* A kept monarch sites on its ground, or at the heart of
                     * home in danger, and plans past a step with no site there. */
                    if (kept) g_ai_site_kept = p;
                    g_ai_site_reach = keep == AI_KEEP_HEART ? AI_MONARCH_CORE_PX
                                                            : AI_MONARCH_BUILD_PX;
                    for (int tries = 0; act != AI_ACT_NONE; tries++) {
                        if (ai_execute_build(world, units, unit_count, i, def, act)) break;
                        if (!kept || tries >= 2) { act = AI_ACT_NONE; break; }
                        own.allowed[act] = 0;
                        goal = AI_GOAL_NONE;
                        act = AI_Plan_NextAction(&ps, &own, cls, &goal);
                    }
                    g_ai_site_kept = 0;
                    g_ai_site_reach = AI_MONARCH_BUILD_PX;
                }
                if (act != AI_ACT_NONE) {
                    if (ai_trace()) {
                        fprintf(stderr, "AI %d: %s does action %d for goal %d\n",
                                p, def->unitname, (int)act, (int)goal);
                    }
                    ai_plan_note(&ps, &pc, act);
                    if (act == AI_ACT_BUILD_LODESTONE && def->max_velocity > 0.0f)
                        ai_escort(units, unit_count, p, g_ai_pad_taker >= 0 ? g_ai_pad_taker : i,
                                  forming, now);
                    continue;
                }
            }
            /* Past its ground with nothing to build there, it goes home. */
            if (keep == AI_KEEP_BUILD_OR_HOME && u->cmd_kind != UNIT_CMD_BUILD) {
                ai_monarch_send_home(units, i, p);
                continue;
            }
            if (def->num_weapons > 0 && def->max_velocity > 0.0f &&
                u->cmd_kind == UNIT_CMD_NONE) {
                g_ai_kept_heart = keep == AI_KEEP_HEART;
                ai_engage_nearby(world, units, unit_count, i, def);
                g_ai_kept_heart = 0;
            }
            if (cls == AI_ACTOR_BUILDER && u->cmd_kind == UNIT_CMD_NONE) {
                /* A cut off seat's builder at sea stays off the narrows. */
                if (ai_def_is_ship(def)) {
                    if (ps.cut_off && !ai_ship_settled(world, units, unit_count, p, i))
                        ai_ship_to_berth(world, units, unit_count, p, i, -1);
                /* One on land in a crowd walks off to a spot round home,
                 * where the original's walks whenever it is idle (A-014). */
                } else if (!def->can_fly && ap->base_known && ai_at_stage(ap, u) &&
                           !(g_ai_tactics_off[p] & TAK_AI_TACTIC_SPACING) &&
                           ai_unit_crowded(units, unit_count, i, p)) {
                    int32_t hx = u->world_x, hy = u->world_y;
                    ai_home_spot(world, units, i, p, &hx, &hy);
                    if (hx != u->world_x || hy != u->world_y) Units_CommandMoveUnit(i, hx, hy);
                }
            }
            continue;
        }
        /* A cut off seat keeps its transports for the next crossing: back
         * home when the last is over, whatever else is on (A-013). */
        if (ai_transport_kept(p, i, u)) {
            ai_transport_home(world, units, unit_count, i, p, def);
            continue;
        }
        /* And its other warships fight at sea together (A-015). */
        if (ai_ship_in_fleet(p, i, u)) {
            ai_fleet_step(world, units, unit_count, i, p, def, fleet_task, &fleet);
            continue;
        }
        if (!ai_def_is_combat_unit(def)) continue;
        /* A target gone where this walker cannot get at it is given up. */
        if (u->cmd_kind == UNIT_CMD_ATTACK && u->target >= 0 && u->target < unit_count &&
            !ai_walker_reaches(world, units, i, def, &units[u->target]))
            Units_OrderStop(i);
        if (threat && ai_defend(world, units, unit_count, i, p,
                                threat, allied)) {
            continue;
        }
        /* A fighter in the field and in no group comes home to be
         * gathered again when it is hurt, when the loose have broken
         * off, or when it has nothing to do there. One that is fit and
         * in a fight it is not losing is left to it. */
        int slot = ai_member_slot(units, i, p);
        int at_stage = ai_at_stage(ap, u);
        if (slot < 0 && !at_stage &&
            (loose_broke || ai_unit_hurt(u) || u->cmd_kind == UNIT_CMD_NONE)) {
            /* Under A-012 one fit and idle joins a group out in the
             * field near it rather than walk home. */
            int s = -1;
            if (!loose_broke && !ai_unit_hurt(u) && !(g_ai_tactics_off[p] & TAK_AI_TACTIC_HOLD))
                s = ai_nearest_field_group(p, u->world_x, u->world_y, AI_REGROUP_PX);
            if (s < 0) {
                ai_fall_back(units, i, p);
                continue;
            }
            g_ai_member[i] = (uint8_t)(s + 1);
            g_ai_counts[p][TAK_AI_COUNT_REGROUPED]++;
            slot = s;
        }
        if (u->cmd_kind == UNIT_CMD_ATTACK) continue;
        /* One ahead of its group stands after it (A-010). */
        if (ai_engage_nearby(world, units, unit_count, i, def)) continue;
        if (ai_squad_step(units, unit_count, i, p, slot)) continue;
        if (u->cmd_kind != UNIT_CMD_NONE) continue;
        /* A cut off seat's other idle ship stays off the narrows and its
         * yards, unless its group has sent it. */
        if (ps.cut_off && ai_def_is_ship(def) &&
            (slot < 0 || g_ai_groups[p][slot].mode == AI_GROUP_FORMING) &&
            !ai_ship_settled(world, units, unit_count, p, i)) {
            ai_ship_to_berth(world, units, unit_count, p, i, -1);
            continue;
        }
        /* Defence plans hold the units at home instead of a wave. */
        if (army_action == AI_ACT_HOLD && ap->base_known &&
            ai_within(u->world_x, u->world_y, ap->base_x, ap->base_y,
                      AI_DEFEND_RADIUS)) {
            continue;
        }
        if (slot < 0) continue;
        const AiGroup *g = &g_ai_groups[p][slot];
        if (g->mode == AI_GROUP_FORMING) {
            /* The attack goal decomposed: a member scouts or waits at
             * the staging point for the group (A-006). */
            AiTask task = AI_Htn_MemberTaskIn(&wplan,
                                              ai_wave_role(&wr, &wplan, i),
                                              at_stage);
            if (task == AI_TASK_SCOUT)
                ai_dispatch_wave(world, units, unit_count, i, p, def);
        } else if (g->kind == AI_GROUP_RAID) {
            /* A raider with nothing left to do where it was sent has
             * raided, and is loose. */
            if (ai_within(u->world_x, u->world_y, g->target_x, g->target_y, 96))
                g_ai_member[i] = 0;
            else
                ai_raid_at(units, i, p, def, g->target_player, g->target_x,
                           g->target_y);
        } else if (g->kind == AI_GROUP_FERRY) {
            /* Waiting to board or set down to wait for the rest: its
             * ferry moves it (A-013). */
        } else if (g->kind == AI_GROUP_ESCORT || g->mode == AI_GROUP_HOLDING) {
            /* It covers its builder's pad or holds the ground it won:
             * one idle away from the point walks back to it. */
            if (!ai_within(u->world_x, u->world_y, g->target_x, g->target_y,
                           AI_HOLD_PX) &&
                ai_unit_ground_reaches(u, def, g->target_x, g->target_y)) {
                ai_commit(units, i);
                Units_CommandMoveUnit(i, g->target_x, g->target_y);
            }
        } else {
            /* A member with nothing to do goes on at the group's
             * target, wherever it stands. */
            ai_dispatch_at(world, units, unit_count, i, p, def,
                           g->target_player, g->target_handle, g->target_x,
                           g->target_y);
        }
    }
    AI_MARK(ai_cat);
    g_ai_census.live = 0;
}

void TAK_AI_DebugSetCensus(int on) { g_ai_census.on = on ? 1 : 0; }

void TAK_AI_DebugCensusCheck(int on) {
    g_ai_census.check = on ? 1 : 0;
    g_ai_census.checks = g_ai_census.mismatches = 0;
}

int TAK_AI_DebugCensusMismatches(int *checks) {
    if (checks) *checks = g_ai_census.checks;
    return g_ai_census.mismatches;
}

static int g_ai_stagger = 1;
void TAK_AI_DebugSetStagger(int on) { g_ai_stagger = on ? 1 : 0; }
static uint32_t g_ai_thinks[TAK_MAX_PLAYERS + 1];
uint32_t TAK_AI_DebugThinks(int player_id) {
    return player_id >= 1 && player_id <= TAK_MAX_PLAYERS ? g_ai_thinks[player_id] : 0;
}

/* The tick in each second a seat thinks on. The first computer seat
 * keeps tick 0 and the rest spread evenly over the second, so seven
 * seats no longer land on one frame. The original spreads its work
 * the same way, a slice of every player's units each tick
 * (legacy:18938). */
static int ai_seat_phase(const GameWorld *world, int p) {
    if (!g_ai_stagger) return 0;
    int before = 0, seats = 0;
    for (int q = 1; q <= TAK_MAX_PLAYERS; q++) {
        if (!ai_seat_plays(world, q)) continue;
        if (q < p) before++;
        seats++;
    }
    return seats > 0 ? before * 60 / seats : 0;
}

void TAK_AI_TickSkirmish(GameWorld *world) {
    if (!world || !world->loaded || world->skirmish_game_over) return;

    /* A new match resets through TAK_AI_BeginMatch. Guessing one from a
     * tick count that stopped climbing threw the session seed away. */
    int now = ai_clock(world);
    g_ai_last_tick = now;

    /* Re-plan at a low cadence. Unit locomotion and combat remain in
     * Units_TickEngines; the AI just issues player-equivalent orders.
     * The shared maps refresh once a second, each seat on its phase. */
    int shared = (now % 60) == 0;
    int due = 0;
    for (int p = 1; p <= TAK_MAX_PLAYERS && !due; p++)
        if (ai_seat_plays(world, p) && (now % 60) == ai_seat_phase(world, p)) due = 1;
    if (!shared && !due) return;
    ai_profile_load();

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    if (!units || unit_count <= 0) return;

    /* The bases and the influence map are worked out from the world and
     * never saved, so they are rebuilt on every tick a seat thinks: a
     * seat on tick 30 reads maps of its own tick, the same after a load
     * as in a battle that ran straight through. */
    double ai_t = g_ai_prof_on ? ai_now_ms() : 0.0;
    ai_update_bases(world, units, unit_count);
    AI_Influence_Refresh(world);
    AI_MARK(0);
    if (shared) {
        /* Other seats keep no maps, only the hits on their bases. */
        for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
            if (!ai_valid_player(world, p) || g_ai_players[p].active) continue;
            ai_promote_threat(world, units, unit_count, p, now);
        }
    }
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (!ai_seat_plays(world, p)) continue;
        if ((now % 60) != ai_seat_phase(world, p)) continue;
        g_ai_thinks[p]++;
        ai_tick_player(world, units, unit_count, p, now);
    }
}
