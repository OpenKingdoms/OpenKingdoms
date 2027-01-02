/*
 * hit_lean.c -- HitByWeapon's arguments, see tak_hit_lean.h.
 */

#include "tak_hit_lean.h"
#include "tak_trig.h"

#include <math.h>

int HitLean_Runs(int cls) { return cls >= 1 && cls <= 3; }

void HitLean_Turns(int32_t unit_x, int32_t unit_y, float heading,
                   int32_t from_x, int32_t from_y, int32_t out[2]) {
    /* The original's angles: the arc tangent of dx over dz from the south,
     * and a heading that turns the other way to ours (legacy:183366). */
    const float turn = 65536.0f / 6.2831853f;
    const int32_t way = (int32_t)floorf(
        tak_atan2f((float)((int64_t)from_x - unit_x), (float)((int64_t)from_y - unit_y)) * turn +
        0.5f);
    const int32_t hdg = (int16_t)(uint16_t)(int32_t)(-heading * turn);
    const uint16_t b = (uint16_t)((uint32_t)(way - hdg) & 0xff00u);
    out[0] = tak_fixed_cos_mul(b, 400);
    out[1] = tak_fixed_sin_mul(b, 400);
}
