#ifndef TAK_PATROL_LEG_H
#define TAK_PATROL_LEG_H

/* Where a walker's or a ship's patrol leg ends.
 *
 * The original plans a patrol leg as a move to within 4 px of its point
 * (legacy:10664-10674). When the search cannot get there, a point with a
 * building on it, the reach grows by the unit's footprint width times
 * 32 px and the search runs again, until it can (legacy:10832-10839).
 * Integer only, like every lockstep module. */

#include <stdint.h>

struct GameWorld;

#define TAK_PATROL_REACH_PX 4

typedef struct TAK_PatrolLegEnd {
    int32_t x, y;     /* where the leg heads: the point, or short of a building */
    int32_t reach;    /* px from the point that counts as there */
    int     built;    /* 1 when a building under the point widened the reach */
} TAK_PatrolLegEnd;

/* For a body of fx by fz 16 px tiles of `player` on its leg from (ax, ay)
 * to (px, py). With nothing built under the body at the point the leg ends
 * at the point. Otherwise the reach grows until the body fits on the
 * straight way back toward (ax, ay), and the leg ends there. Fixed for the
 * leg, so the goal does not drift as the unit moves. */
void TAK_PatrolLegEnd_At(const struct GameWorld *w, int player, int fx, int fz,
                         int32_t ax, int32_t ay, int32_t px, int32_t py,
                         TAK_PatrolLegEnd *out);

#endif /* TAK_PATROL_LEG_H */
