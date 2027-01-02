#ifndef TAK_TRIG_H
#define TAK_TRIG_H

#include <stdint.h>

/* The simulation's own trigonometry.
 *
 * Lockstep needs every machine to reach the same state from the same
 * orders. IEEE 754 pins + - * / and sqrt to one answer, so those agree
 * everywhere, but it says nothing about a sine. Each platform's libm
 * rounds its own way and the difference survives into a different cell
 * after enough ticks. See docs/notes/2026-09-04-multiplayer-hapinet.md,
 * Which builds may share a room.
 *
 * These are built from pinned double constants and the four pinned
 * operations alone, so the answer is the same on every platform by
 * construction. Anything that writes simulation state calls these.
 * Drawing may call libm.
 *
 * The answer is the correctly rounded float for any angle under about
 * 8e6, and within a few last places past that, so gameplay is
 * unchanged. An angle of 1e8 or more is refused rather than guessed. */

float tak_sinf(float x);
float tak_cosf(float x);
float tak_tanf(float x);
float tak_atanf(float x);
float tak_atan2f(float y, float x);

/* The original's fixed-point sine and cosine of a 65536-a-turn angle
 * times v, from its quarter-turn table of 129 steps of 1/8192
 * (legacy:254683-254701). Integer only. */
int32_t tak_fixed_sin_mul(uint16_t a, int32_t v);
int32_t tak_fixed_cos_mul(uint16_t a, int32_t v);

/* Bit-pattern hash of a fixed workload, for the cross-platform gate. */
uint32_t tak_trig_probe(void);

#endif /* TAK_TRIG_H */
