#ifndef TAK_WANDER_H
#define TAK_WANDER_H

#include <stdint.h>

/* Standby_wander, the mission a unit file's defaultmissiontype gives
 * wildlife and townsfolk (legacy:13646-13794). It thinks every 2 to 31
 * frames, and on each think with no point out and no wait left it draws
 * one: on maneuver Random(leash) from where the wander began, on roam
 * Random(1600) + Random(320) from where the unit stands, at a way drawn
 * from 65536. A walk that ends drops the point and two times in three
 * waits Random(20) + 1 thinks, and a think with the point still out gives
 * it up one time in fifty. Holding position it draws no point. */

enum { WANDER_HOLD, WANDER_MANEUVER, WANDER_ROAM };
enum { WANDER_OFF, WANDER_THINK, WANDER_WAKE };

typedef struct UnitWander {
    int32_t  anchor_x, anchor_y;   /* where the wander began */
    int32_t  point_x, point_y;     /* the point it last drew */
    uint16_t next;                 /* ticks to its next call */
    uint8_t  phase;                /* WANDER_* */
    uint8_t  out;                  /* a point is out */
    uint8_t  wait;                 /* thinks to stand before the next */
    uint8_t  walking;              /* on its way to the point last tick */
} UnitWander;

/* A wander begins where the unit stands, its first think a frame on. */
void Wander_Begin(UnitWander *w, int32_t x, int32_t y);

/* One tick. walk_ended: the unit's own walk to its point arrived or
 * failed. Returns 1 with the point when the unit is to set off for it. */
int  Wander_Tick(UnitWander *w, int mode, int32_t leash, int32_t x, int32_t y,
                 int walk_ended, int32_t *out_x, int32_t *out_y);

/* A target past the leash from where a maneuver wander began drops the
 * point, and the next think draws another (legacy:13713-13720). */
void Wander_DropPoint(UnitWander *w);

#endif /* TAK_WANDER_H */
