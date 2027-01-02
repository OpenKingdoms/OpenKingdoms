#ifndef TAK_QUAKE_H
#define TAK_QUAKE_H

#include <stdint.h>

#include "tak_unit.h"

/* An earthquake, a Remote Effect weapon of subtype earthquake
 * (legacy:249847-249856). Where its shot lands it lays its rings and
 * harms nothing (legacy:248408). Then it goes off every shakeduration,
 * counted in the original's frames, while builduptime and decaytime last
 * (legacy:248404-248418, legacy:248492-248503). The shot keeps its
 * spacing, length and shake in its wander fields, which a shot that does
 * not wander leaves unused, so a save carries them. */

enum { QUAKE_WAIT, QUAKE_BLAST, QUAKE_DONE };

/* Ticks between blasts, 0 for a weapon that is no earthquake. */
int  Quake_Period(const UnitWeapon *wp);
/* A shot an earthquake fires: marked, with what it goes by. */
void Quake_Arm(Projectile *p, const UnitWeapon *wp);
/* The shot has landed: q is the earthquake from `tick` on, unseen and still. */
void Quake_Land(Projectile *q, uint32_t tick);
/* What the earthquake does on `tick`. */
int  Quake_Step(const Projectile *q, uint32_t tick);

#endif /* TAK_QUAKE_H */
