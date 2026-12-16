#include "tak_view_shake.h"

static struct {
    int      magnitude;
    int      frames;        /* the length it was started with */
    int      left;
    uint32_t rng;
    int32_t  dx, dy;        /* the step on show */
    int      shown;         /* this tick made a step, so the draw shows it */
} sh;

/* The original draws from the C library's generator, 15 bits a draw.
 * This is a generator of its own, so a shake never moves the
 * simulation's or anybody else's. */
static int shake_rand15(void) {
    sh.rng = sh.rng * 1103515245u + 12345u;
    return (int)((sh.rng >> 16) & 0x7fff);
}

void ViewShake_Reset(void) {
    sh.magnitude = sh.frames = sh.left = 0;
    sh.dx = sh.dy = 0;
    sh.shown = 0;
    sh.rng = 0x5eed1234u;
}

int ViewShake_Active(void) { return sh.left > 0; }

static int g_no_shake;

void ViewShake_SetNoShake(int on) { g_no_shake = on ? 1 : 0; }
int  ViewShake_NoShake(void) { return g_no_shake; }

void ViewShake_Start(int magnitude, int ticks) {
    /* +NoShake starts no shake at all (legacy:120457). */
    if (g_no_shake) return;
    if (magnitude <= 0 || ticks <= 0) return;
    if (sh.left <= 0) {
        sh.magnitude = magnitude;
        sh.frames = ticks;
    } else {
        sh.frames = (sh.frames + ticks) / 2;
        sh.magnitude += magnitude;
    }
    sh.left = sh.frames;
}

void ViewShake_Step(int32_t *out_dx, int32_t *out_dy) {
    if (sh.left > 0 && sh.frames > 0) {
        /* The box is the magnitude scaled by what is left, and the
         * step is a draw across it centred on nought, a new one each
         * of the original's frames, two ticks. */
        if (((sh.frames - sh.left) & 1) == 0) {
            int box = sh.magnitude * sh.left / sh.frames;
            sh.dx = (int32_t)((int64_t)shake_rand15() * box / 0x8000) - box / 2;
            sh.dy = (int32_t)((int64_t)shake_rand15() * box / 0x8000) - box / 2;
        }
        sh.left--;
        sh.shown = 1;
    } else {
        sh.dx = sh.dy = 0;
        sh.shown = 0;
    }
    ViewShake_Offset(out_dx, out_dy);
}

void ViewShake_Offset(int32_t *out_dx, int32_t *out_dy) {
    /* The tick that uses a shake's last step up still shows it. */
    if (out_dx) *out_dx = sh.shown ? sh.dx : 0;
    if (out_dy) *out_dy = sh.shown ? sh.dy : 0;
}
