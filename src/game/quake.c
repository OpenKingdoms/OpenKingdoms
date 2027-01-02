/*
 * quake.c -- an earthquake's blasts, see tak_quake.h.
 */

#include "tak_quake.h"
#include "tak_util.h"

/* The original's times are whole frames, trunc(seconds * 30). */
static int quake_frames_to_ticks(float sec) {
    return sec > 0.0f ? 2 * (int)(sec * 30.0f) : 0;
}

int Quake_Period(const UnitWeapon *wp) {
    if (!wp || tak_stricmp(wp->type, "Remote Effect") != 0 ||
        tak_stricmp(wp->subtype, "earthquake") != 0)
        return 0;
    return quake_frames_to_ticks(wp->shake_duration);
}

void Quake_Arm(Projectile *p, const UnitWeapon *wp) {
    const int every = Quake_Period(wp);
    if (!p || every <= 0) return;
    p->blast_flags |= UNIT_BLAST_QUAKE_SHOT;
    p->wander_every = every;
    /* Whole frames of each, as the period. */
    const int32_t lasts = (wp->buildup_ticks & ~1) + (wp->decay_ticks & ~1);
    /* Held under the 16 bit tick count it is measured by. */
    p->wander_left = lasts > 0xFFFF ? 0xFFFF : lasts;
    p->wander_turn = wp->shake_magnitude;
}

void Quake_Land(Projectile *q, uint32_t tick) {
    q->blast_flags = (uint8_t)((q->blast_flags & ~UNIT_BLAST_QUAKE_SHOT) | UNIT_BLAST_QUAKE);
    q->hidden = 1;
    q->speed_ppt = 0.0f;
    q->vel_up_ppt = 0.0f;
    q->gravity_ppt2 = 0.0f;
    q->target = -1;
    q->age_ticks = (uint16_t)tick;   /* the tick it landed */
}

int Quake_Step(const Projectile *q, uint32_t tick) {
    const int every = q->wander_every;
    const int t = (uint16_t)(tick - q->age_ticks);
    if (every <= 0 || t >= q->wander_left) return QUAKE_DONE;
    return t != 0 && t % every == 0 ? QUAKE_BLAST : QUAKE_WAIT;
}
