/*
 * wander.c -- Standby_wander, see tak_wander.h.
 */

#include "tak_wander.h"
#include "tak_sim_rand.h"
#include "tak_trig.h"

#include <string.h>

void Wander_Begin(UnitWander *w, int32_t x, int32_t y) {
    memset(w, 0, sizeof *w);
    w->anchor_x = x;
    w->anchor_y = y;
    w->phase = WANDER_THINK;
    w->next = 2;
}

void Wander_DropPoint(UnitWander *w) {
    w->out = 0;
    w->wait = 0;
}

/* A point r px from (cx, cy) the way a, as the original lays it: minus
 * its fixed sine and cosine, in 16.16, floored to a whole px. */
static void wander_point(int32_t cx, int32_t cy, int32_t r, uint32_t a,
                         int32_t *x, int32_t *y) {
    const int64_t fx = ((int64_t)cx << 16) - tak_fixed_sin_mul((uint16_t)a, r << 16);
    const int64_t fy = ((int64_t)cy << 16) - tak_fixed_cos_mul((uint16_t)a, r << 16);
    *x = (int32_t)(fx >> 16);
    *y = (int32_t)(fy >> 16);
}

int Wander_Tick(UnitWander *w, int mode, int32_t leash, int32_t x, int32_t y,
                int walk_ended, int32_t *out_x, int32_t *out_y) {
    if (w->phase == WANDER_OFF) return 0;
    const int woken = walk_ended && w->phase == WANDER_WAKE;
    if (!woken && w->next > 1) {
        w->next--;
        return 0;
    }
    if (w->phase == WANDER_WAKE) {
        /* legacy:13683-13699 */
        if (woken) {
            w->out = 0;
            w->wait = World_Rand(3) != 0 ? (uint8_t)(World_Rand(20) + 1) : 0;
        } else if (World_Rand(50) == 0) {
            Wander_DropPoint(w);
        }
        w->phase = WANDER_THINK;
        w->next = 2;
        return 0;
    }
    /* A think (legacy:13761-13794). */
    int picked = 0;
    if (mode != WANDER_HOLD && !w->out) {
        if (w->wait) {
            w->wait--;
        } else if (mode == WANDER_MANEUVER) {
            const int32_t r = (int32_t)World_Rand(leash > 0 ? (uint32_t)leash : 0u);
            wander_point(w->anchor_x, w->anchor_y, r, World_Rand(0x10000), &w->point_x,
                         &w->point_y);
            picked = 1;
        } else {
            int32_t r = (int32_t)World_Rand(1600);
            r += (int32_t)World_Rand(320);
            wander_point(x, y, r, World_Rand(0x10000), &w->point_x, &w->point_y);
            picked = 1;
        }
    }
    if (picked) {
        w->out = 1;
        *out_x = w->point_x;
        *out_y = w->point_y;
    }
    w->phase = WANDER_WAKE;
    w->next = (uint16_t)((World_Rand(30) + 2) * 2);
    return picked;
}
