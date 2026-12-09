#ifndef TAK_AI_H
#define TAK_AI_H

#include <stdint.h>

typedef struct GameWorld GameWorld;

int TAK_AI_ClampDifficulty(int difficulty);
int TAK_AI_PursuitRadius(int sight_distance, int weapon_range, int difficulty);
void TAK_AI_TickSkirmish(GameWorld *world);
/* Force profile re-read on next tick (tests / map change). */
void TAK_AI_ResetProfile(void);

/* units.c reports an enemy hit; the AI answers it on its next tick. */
void TAK_AI_NotifyDamage(int victim_handle, int shooter_handle);

/* units.c reports a unit whose mover gave its order up, before the
 * order is cleared. An AI seat remembers the site of a build order
 * that ended this way and sites nothing there for a while. */
void TAK_AI_NotifyGiveUp(int handle);

/* Test observability. Orders issued by an AI player since the match
 * began: attack orders, plus marches unless attacks_only; the count
 * of base-defence orders; the enemy its waves currently go for. */
int  TAK_AI_DebugHostileOrders(int from_player, int to_player,
                               int attacks_only);
int  TAK_AI_DebugDefenceOrders(int player_id);
int  TAK_AI_DebugAttackPlayer(int player_id);
int  TAK_AI_DebugWaveTarget(int player_id);   /* unit handle, -1 none */
/* 0 when the seat found no land route to its wave target. */
int  TAK_AI_DebugWaveTargetReachable(int player_id);
/* Point a seat's wave at a unit, for a test that needs to know which. */
void TAK_AI_DebugSetWaveTarget(int player_id, int handle);
/* The group a unit is in, by the original's numbering: odd from 21 for
 * an attack group, odd from 51 for a raid group, 0 for none. And a
 * group's mode, 1 forming, 2 marching, 0 when there is no such group. */
int  TAK_AI_DebugGroupOf(int handle);
int  TAK_AI_DebugGroupMode(int player_id, int group_name);
/* What a seat's army has done this match, for a measuring run. Counted
 * and never read by the AI, so it is in neither the hash nor a save. */
enum {
    TAK_AI_COUNT_STRIKES = 0, TAK_AI_COUNT_BREAK_OFFS, TAK_AI_COUNT_RAIDS,
    TAK_AI_COUNT_EJECTED, TAK_AI_COUNT_SPENT, TAK_AI_COUNT_BUILDER_RETREATS,
    TAK_AI_COUNT_HELD, TAK_AI_COUNT_STRAGGLERS, TAK_AI_COUNT_REINFORCED,
    TAK_AI_COUNT_SQUAD_WAITS, TAK_AI_COUNT_SWEEPS, TAK_AI_COUNT_FIRE_STEPS,
    TAK_AI_COUNT_ESCORTS, TAK_AI_COUNT_PRESSED, TAK_AI_COUNT_HOLDS,
    TAK_AI_COUNT_REGROUPED, TAK_AI_COUNT_FERRIES, TAK_AI_COUNT_LANDINGS,
    TAK_AI_COUNT_RIDES, TAK_AI_COUNT_ASHORE, TAK_AI_COUNT_MONARCH_HOME,
    TAK_AI_COUNT_ARMED_SECONDARY, TAK_AI_COUNT_ARMED_SPECIAL,
    TAK_AI_COUNT_FERRIES_SUNK, TAK_AI_COUNT_UPGRADES, TAK_AI_COUNT_UPGRADES_DROPPED,
    TAK_AI_COUNT_UPGRADERS_LOST, TAK_AI_COUNT_KINDS
};
int  TAK_AI_DebugCount(int player_id, int kind);
/* Where a seat's ferry stands: 0 none, 1 gathering at the shore, 2
 * loading, 3 sailing, 4 setting down. And the tick the seat's first
 * wave went ashore over water, -1 before it has. */
int  TAK_AI_DebugFerryStage(int player_id);
int  TAK_AI_DebugFirstLanding(int player_id);
/* The unit a seat cut off by water would ferry a wave to, -1 when not. */
int  TAK_AI_DebugFerryAim(int player_id);
/* Where the seat's first ferry under way sets its wave down, 0 for none. */
int  TAK_AI_DebugFerryLanding(int player_id, int32_t *x, int32_t *y);
/* Whether a walker stands on ground that walks to (ex, ey) and not to
 * (hx, hy), its own class asked: over the water from home. */
int  TAK_AI_DebugOverWater(int handle, int32_t hx, int32_t hy, int32_t ex, int32_t ey);
/* The method the seat's army was last planned by, "" before any. */
const char *TAK_AI_DebugWaveReason(int player_id);
/* Which of the army's behaviours of A-007 a seat uses, for measuring
 * one against another. None of them is the wave of A-006 alone. Every
 * seat has all of them after TAK_AI_BeginMatch. */
#define TAK_AI_TACTIC_STRENGTH  1   /* weigh strength before striking */
#define TAK_AI_TACTIC_BREAK_OFF 2   /* outmatched members come home */
#define TAK_AI_TACTIC_RAID      4   /* raid while gathering */
#define TAK_AI_TACTIC_SQUAD     8   /* march in step (A-010) */
#define TAK_AI_TACTIC_SWEEP     16  /* sweep the rubble a unit is stuck at (A-011) */
#define TAK_AI_TACTIC_FIRE      32  /* step out of a fire that hurts (A-011) */
#define TAK_AI_TACTIC_MIX       64  /* unused: weights are the original's (A-012) */
#define TAK_AI_TACTIC_EXPAND    128 /* settle every free pad, escorted (A-012) */
#define TAK_AI_TACTIC_HOLD      256 /* press on or hold the ground (A-012) */
#define TAK_AI_TACTIC_NAVAL     512 /* carry the army over water (A-013) */
#define TAK_AI_TACTIC_SPACING   1024 /* the original's build grid (A-014) */
#define TAK_AI_TACTIC_CONVOY    2048 /* more than one ferry at a time (A-013) */
#define TAK_AI_TACTIC_FLEET     4096 /* warships a cut off seat needs, at sea (A-015) */
#define TAK_AI_TACTIC_RIDE      8192 /* a builder rides to a hard pad (A-016) */
#define TAK_AI_TACTIC_MONARCH   16384 /* a monarch the game rides on keeps home (A-017) */
#define TAK_AI_TACTIC_WEAPONS   32768 /* the original's choice of attack (legacy:19008) */
#define TAK_AI_TACTIC_LANDING   65536 /* a crossing that lands in force (A-019) */
#define TAK_AI_TACTIC_UPGRADE   131072 /* a better lodestone on a home pad (A-020) */
#define TAK_AI_TACTIC_ALL       262143
void TAK_AI_DebugSetTactics(int player_id, int mask);
/* The attack choice a computer's unit makes, run for one unit whatever
 * seat owns it, for a measuring run. */
void TAK_AI_DebugPickArms(int handle);
/* Where a seat's lodestone upgrade stands (A-020): 0 none, 1 its builder
 * walking to the pad, 2 the old lodestone going, 3 the new one going up. */
int  TAK_AI_DebugUpgradeStage(int player_id);
/* The bytes of the state before the upgrade's part, which an older
 * build never wrote. */
unsigned int TAK_AI_DebugStateBytesBeforeUpgrade(void);
/* Ferries under way for a seat, and the bytes of the state before the
 * part a build with one ferry a seat never wrote. */
int  TAK_AI_DebugFerries(int player_id);
unsigned int TAK_AI_DebugStateBytesBeforeSea(void);
/* A seat's build grid in cells, or a floating type's (A-014). */
void TAK_AI_DebugBuildGrid(int player_id, int floats, int *pitch_x, int *pitch_y,
                           int *shift_x, int *shift_y, int *margin);
/* Every computer seat thinks on the same tick of the second, as
 * before the seats were spread, for tests written against that. */
void TAK_AI_DebugSetStagger(int on);
/* The seat's per-think census of its units by type. Off, every count
 * scans the units as it did before the census. The check recounts
 * each answer by the scan and counts the ones that differ. */
void TAK_AI_DebugSetCensus(int on);
void TAK_AI_DebugCensusCheck(int on);
int  TAK_AI_DebugCensusMismatches(int *checks);
/* How often a seat has thought since the process began. */
uint32_t TAK_AI_DebugThinks(int player_id);
/* Whether the seat's wave patience runs out on this tick. */
struct GameWorld;
int TAK_AI_DebugPatienceDue(const struct GameWorld *world, int player_id, int now);
/* Build sites the seat gave up on and still remembers. */
int  TAK_AI_DebugFailedSites(int player_id);
/* The site search a builder runs for a structure, as a test sees it.
 * 1 and the site when one is found. */
int  TAK_AI_DebugFindSite(int actor_idx, int build_def, int32_t *x, int32_t *y);
/* Whether the AI counts this def as a production structure, so a
 * census reports what the AI itself sees. */
int  TAK_AI_DebugIsProductionStructure(int def_idx);
/* Test seam: a profile limit or weight for one definition, and the
 * weight a seat draws a definition by. */
void TAK_AI_DebugSetLimit(int def_idx, int limit);
void TAK_AI_DebugSetWeight(int def_idx, float weight);
float TAK_AI_DebugWeightOf(int player_id, int def_idx);

/* A unit slot about to take a new unit: drop any wave target or threat
 * that still names it. Units_Spawn calls this. */
void TAK_AI_ForgetUnit(int handle);

/* Start a match: clear what the last one left and derive the AI's own
 * stream from the session seed. Seed 0 gives the stream every match
 * used before there was a seed. World_BeginLoad calls this. */
void TAK_AI_BeginMatch(uint32_t seed);

/* The old name for the AI's share of the simulation hash, seeded the
 * way a caller with nothing to carry seeds it. The movement tests read
 * it and docs/MULTIPLAYER.md names it. The companion to
 * Units_DebugStateHash. */
unsigned int TAK_AI_DebugStateHash(void);

/* ── The AI in a save ────────────────────────────────────────────
 *
 * Every field TAK_SimHash_AI covers lives as a file static in
 * src/game/ai.c, so the save asks this module for its own bytes
 * rather than reaching across. The bytes go out at explicit widths in
 * a fixed order, so a save written by one build opens on another.
 *
 * The influence maps are not here. They are rebuilt on the AI's next
 * think and are not in the hash. */

/* How many bytes TAK_AI_SaveState writes. Constant for a build. */
unsigned int TAK_AI_StateBytes(void);

/* Serialise into `out`, which must hold TAK_AI_StateBytes(). */
void TAK_AI_SaveState(unsigned char *out);

/* Read back. Returns 0, or -1 when `len` is short. A payload longer
 * than this build writes is read to its prefix and the rest stepped
 * over, which is what lets a field be appended without a schema bump.
 * The failed build sites were appended that way, so a save from before
 * them loads with none remembered.
 * The AI generator comes back with it: the seed is the same every
 * match, so reseeding would put a loaded battle back at the start of
 * the sequence. */
int TAK_AI_LoadState(const unsigned char *in, unsigned int len);

#endif /* TAK_AI_H */
