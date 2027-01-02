#ifndef TAK_HIT_LEAN_H
#define TAK_HIT_LEAN_H

#include <stdint.h>

/* HitByWeapon, the script a hit runs so a ship or siege engine rocks.
 * The original runs it for a hit of weapon class 1 to 3 (the death
 * type) that leaves the unit standing, never for a paralyzer, with the
 * class, two turns and the damage (legacy:233771-233826). */

/* Whether a hit of this class runs it. */
int  HitLean_Runs(int cls);

/* The two turns: 400 along the way to the blow in the unit's own frame,
 * cut to 256 steps, through the original's fixed sine (legacy:233823-
 * 233826). The blow comes from (from_x, from_y), the shot where it hit
 * (legacy:245338-245341). heading is the unit's, in radians. */
void HitLean_Turns(int32_t unit_x, int32_t unit_y, float heading,
                   int32_t from_x, int32_t from_y, int32_t out[2]);

#endif /* TAK_HIT_LEAN_H */
