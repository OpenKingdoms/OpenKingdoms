#ifndef TAK_PATHING_H
#define TAK_PATHING_H

#include "tak_types.h"

struct GameWorld;
struct MoveClassDef;

#define TAK_PATH_MAX_WAYPOINTS 96

typedef struct TAK_Path {
    int count;
    int32_t x[TAK_PATH_MAX_WAYPOINTS];
    int32_t y[TAK_PATH_MAX_WAYPOINTS];
    /* Centre of the cell the search started from, which may differ
     * from the requested start when that stood on blocked ground. The
     * first route segment runs from here (legacy:22528-22535). */
    int32_t start_x, start_y;
} TAK_Path;

/* Deterministic terrain-grid A* over the same passability predicate used by
 * movement and build placement. World coordinates are pixels.
 *
 * player_id is the owner planning the route: structures on the unit
 * occupancy layer block, except the planner's own closed gates, which
 * it routes through and opens on arrival (legacy:21986-22032). Pass 0
 * for "no owner" (everything on the layer blocks). */
int TAK_PathPlan(const struct GameWorld *world,
                 int32_t start_x, int32_t start_y,
                 int32_t goal_x, int32_t goal_y,
                 int max_slope,
                 int player_id,
                 TAK_Path *out_path);

/* A route for one of a group sent to the same place, laid from a flow
 * field shared by the group: the ground distance from the goal to
 * every cell, over terrain and what is built, with nobody parked. The
 * route is a cheapest one over that ground. -1 when the field has no
 * route for this start, which is then a search's to answer. */
struct TAK_PathQuery;
int TAK_PathPlanFlow(const struct GameWorld *world,
                     int32_t start_x, int32_t start_y,
                     int32_t goal_x, int32_t goal_y,
                     const struct TAK_PathQuery *query,
                     TAK_Path *out_path);
/* Flow fields built since the process started, for tests. */
uint32_t TAK_PathDebugFlowBuilds(void);
/* Clock ticks spent sweeping those fields, on the TAK_PathDebugSetClock clock. */
uint64_t TAK_PathDebugFlowClock(void);
/* Cells those sweeps have settled. */
uint64_t TAK_PathDebugFlowSettled(void);
/* Sweep every field to the edge of the map at once, as it used to be,
 * so a test can hold the part swept routes against it. */
void TAK_PathDebugFlowWhole(int on);

/* Drop the per-map passability cache (call on world load/unload). The
 * cache is terrain only; occupancy is sampled live on top of it. The
 * buffers plans keep between them go with it. */
void TAK_PathCacheReset(void);
/* Cells the last TAK_PathPlanQuery opened, the measure of its work. */
int  TAK_PathLastWork(void);
/* Whether the last TAK_PathPlanQuery stopped at its cap on cells opened,
 * so any route it gave is the part it found. */
int  TAK_PathLastCapped(void);
/* A blocking feature came or went over tiles tx0..tx1 by ty0..ty1
 * (inclusive). The cached layers are patched to what a fresh build
 * would hold, which costs the area and not the map. */
void TAK_PathCacheFeatureChanged(const struct GameWorld *world,
                                 int tx0, int ty0, int tx1, int ty1);
/* Build the layers one class plans on now, ahead of the battle. A
 * footprint of 0 is the class's own. */
void TAK_PathCacheWarm(const struct GameWorld *world,
                       const struct MoveClassDef *move_class,
                       int fallback_max_slope, int fx, int fz);
/* How many cached layers of this world differ from a fresh build of
 * them, -1 when out of memory. For tests. */
int TAK_PathDebugCheckCache(const struct GameWorld *world);

int TAK_PathPlanForMoveClass(const struct GameWorld *world,
                             int32_t start_x, int32_t start_y,
                             int32_t goal_x, int32_t goal_y,
                             const struct MoveClassDef *move_class,
                             int fallback_max_slope,
                             int player_id,
                             TAK_Path *out_path);

/* A ship's hull as a search keeps clear of it: the line from a to b, in
 * px, and the reach r round it. */
typedef struct TAK_PathAvoid {
    int32_t ax, ay, bx, by, r;
} TAK_PathAvoid;
#define TAK_PATH_AVOID_MAX 32

/* Who is planning. footprint_x/z are in 16-px tiles; 0 takes the move
 * class footprint (1 without a class). self_plus1 is the planner's own
 * occupancy id so its parked footprint never blocks its own start.
 * compress keeps only the points where the route changes direction,
 * plus the last one, the way the original stores a route
 * (legacy:22488-22495). */
typedef struct TAK_PathQuery {
    const struct MoveClassDef *move_class;
    int fallback_max_slope;
    int player_id;
    int self_plus1;
    int footprint_x;
    int footprint_z;
    int compress;
    /* 1 when the goal is a unit's position: whoever is parked on the
     * goal cell (the target itself) does not shift the goal, so an
     * attacker walks up to contact. */
    int goal_is_unit;
    /* Over 0 for a meeting: no cell over meet_px from (meet_x, meet_y) is
     * opened and the route ends at the reached cell nearest the goal, or at
     * its start if none is nearer. A walk out of closed ground is not held. */
    int meet_px;
    int32_t meet_x, meet_y;
    /* Hulls a ship's search keeps its centre off (M-012): no placement
     * comes nearer than r to the line from a to b, a leg between two may.
     * The start, and a goal that is a unit, are never shut in by one. */
    int avoid_n;
    const struct TAK_PathAvoid *avoid;
} TAK_PathQuery;

/* Footprint-aware plan. A cell is open when the largest square
 * footprint that fits at it (the clearance map) covers this unit's
 * footprint, and no structure or parked unit other than self stands on
 * the footprint tiles. */
int TAK_PathPlanQuery(const struct GameWorld *world,
                      int32_t start_x, int32_t start_y,
                      int32_t goal_x, int32_t goal_y,
                      const TAK_PathQuery *query,
                      TAK_Path *out_path);

/* Whether the query's body can go from a to b in one straight line: on
 * ground its class crosses at every pixel, over nothing the search goes
 * round. A unit on the move and the owner's own gate do not shut it. */
int TAK_PathLineClear(const struct GameWorld *world,
                      int32_t ax, int32_t ay, int32_t bx, int32_t by,
                      const TAK_PathQuery *query);

/* Clearance at a 16-px tile for a move class: the side of the largest
 * square of tiles with this tile at its top left that the class can
 * cross and no structure stands on. 0 when the tile itself is blocked. */
int TAK_PathClearanceAt(const struct GameWorld *world,
                        const struct MoveClassDef *move_class,
                        int fallback_max_slope,
                        int tile_x, int tile_y);

/* How many tiles of a body fx by fz, top left at tile (tx0, ty0), stand
 * on ground the route search refuses this class. 0 is wholly on it. */
int TAK_PathBodyBad(const struct GameWorld *world,
                    const struct MoveClassDef *move_class,
                    int fallback_max_slope, int fx, int fz,
                    int tx0, int ty0);

/* Whether two points stand on ground this move class can walk
 * between: 1 when they do, and 1 when either end is not on ground
 * the class can stand on at all, which is an unknown rather than a
 * no. 0 only when the two are provably separate, an island and a
 * mainland. Terrain only, so a structure or a parked unit never
 * divides the map. Answered from a cached label per path cell, so
 * it costs two array reads once the layer is built. */
int TAK_PathGroundConnected(const struct GameWorld *world,
                            const struct MoveClassDef *move_class,
                            int fallback_max_slope,
                            int32_t ax, int32_t ay,
                            int32_t bx, int32_t by);

/* Debug view of the two cached structures a plan judges ground with,
 * for the path cell at (cell_x, cell_y): whether the per cell
 * passability bitmap holds it open to this class, and whether the
 * clearance map does. The bitmap is terrain, the clearance map is
 * that same terrain plus what is built on it, so on ground with
 * nothing built the two must answer alike. Live occupancy is not
 * part of either. Returns 0 when the cell is off the map. */
int TAK_PathDebugCellOpen(const struct GameWorld *world,
                          const struct MoveClassDef *move_class,
                          int fallback_max_slope,
                          int cell_x, int cell_y,
                          int *bitmap_open, int *clearance_open);

/* Probe counters. Cumulative since the process started and never
 * reset: a caller takes two readings and subtracts. The clock hook
 * lets a probe time cache rebuilds without this module reading a
 * clock of its own. Nothing here feeds back into a plan. */
typedef struct TAK_PathDebugCounters {
    uint32_t plans;           /* searches run */
    uint64_t work;            /* nodes expanded by those searches */
    uint32_t rebuilds;        /* passability and clearance builds */
    uint64_t rebuild_clock;   /* clock ticks spent in them */
    uint32_t cache_bytes;     /* bytes held by the per-layer caches */
    uint32_t plan_bytes;      /* bytes held by the buffers plans share */
} TAK_PathDebugCounters;

void TAK_PathDebugGetCounters(TAK_PathDebugCounters *out);
void TAK_PathDebugSetClock(uint64_t (*now)(void));

/* Drop the cached layers every n searches, so a test can run the
 * same battle against cold caches. 0 turns it off. Cache warmth
 * must never reach the simulation, and this is how that is
 * checked. */
void TAK_PathDebugResetEvery(int plans);

/* Turn the long route distance field off, so a test can measure the
 * plain straight line search beside it. On by default. It picks a
 * different one of several equally cheap routes, so nothing but a
 * test may touch it. */
void TAK_PathDebugUseDistanceField(int on);

#endif /* TAK_PATHING_H */
