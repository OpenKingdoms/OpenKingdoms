/*
 * patrol_leg.c: where a walker's or a ship's patrol leg ends
 * (tak_patrol_leg.h).
 */

#include "tak_patrol_leg.h"

#include "tak_occupancy.h"

/* Steps of the reach tried before the search is left to find its own end. */
#define PATROL_WIDEN_MAX 32

static int32_t patrol_isqrt(int64_t v) {
    if (v <= 0) return 0;
    int64_t r = 0, bit = (int64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (int32_t)r;
}

/* Whether a body of fx by fz tiles centred at (x, y) stands on anything built. */
static int patrol_on_built(const struct GameWorld *w, int player, int fx, int fz,
                           int32_t x, int32_t y) {
    int tx0 = Occ_TileOf(x - fx * 8), ty0 = Occ_TileOf(y - fz * 8);
    for (int r = 0; r < fz; r++)
        for (int c = 0; c < fx; c++)
            if (Occ_QueryTileStatic(w, tx0 + c, ty0 + r, player) == 1) return 1;
    return 0;
}

void TAK_PatrolLegEnd_At(const struct GameWorld *w, int player, int fx, int fz,
                         int32_t ax, int32_t ay, int32_t px, int32_t py,
                         TAK_PatrolLegEnd *out) {
    out->x = px;
    out->y = py;
    out->reach = TAK_PATROL_REACH_PX;
    out->built = 0;
    if (!w || fx < 1 || fz < 1 || !patrol_on_built(w, player, fx, fz, px, py)) return;
    int64_t dx = (int64_t)ax - px, dy = (int64_t)ay - py;
    int32_t len = patrol_isqrt(dx * dx + dy * dy);
    if (len <= 0) return;
    /* The original's search walks straight at the point, stops at the
     * building and takes any place as near as that (legacy:22629-22716,
     * legacy:22198-22203). The reach grows a footprint width of 32 px at a
     * time until it takes that place in. */
    const int32_t step = fx * 32;
    for (int k = 1; k <= PATROL_WIDEN_MAX; k++) {
        int32_t reach = TAK_PATROL_REACH_PX + k * step;
        if (reach >= len) {
            out->x = ax;
            out->y = ay;
            out->reach = len;
            out->built = 1;
            return;
        }
        int32_t x = px + (int32_t)(dx * reach / len);
        int32_t y = py + (int32_t)(dy * reach / len);
        if (!patrol_on_built(w, player, fx, fz, x, y)) {
            out->x = x;
            out->y = y;
            out->reach = reach;
            out->built = 1;
            return;
        }
    }
}
