/*
 * gibs_draw.c -- the classic view's blood, a pixel a speck, see tak_gibs.h.
 */

#include "tak_gibs.h"
#include "tak_fog.h"
#include "tak_world.h"

#include "SDL.h"
#include <math.h>

/* Points draw in the order given, so the last on a pixel shows, and a run
 * of one colour goes out together. */
#define BLOOD_RUN_MAX 256
static SDL_Point g_run[BLOOD_RUN_MAX];
static int       g_run_n;
static uint32_t  g_run_argb;

static void run_flush(SDL_Renderer *r) {
    if (!g_run_n) return;
    SDL_SetRenderDrawColor(r, (Uint8)(g_run_argb >> 16), (Uint8)(g_run_argb >> 8),
                           (Uint8)g_run_argb, 255);
    SDL_RenderDrawPoints(r, g_run, g_run_n);
    g_run_n = 0;
}

static int on_screen(const struct GameWorld *w, float tan_tilt, int32_t x, int32_t y,
                     int32_t height, SDL_Point *out) {
    out->x = x - w->cam_x;
    out->y = y - w->cam_y - (int)((float)height * tan_tilt);
    return out->x >= -2 && out->y >= -2 && out->x <= w->viewport_w + 2 &&
           out->y <= w->viewport_h + 2;
}

static void point(const struct GameWorld *w, SDL_Renderer *r, float tan_tilt, int32_t x,
                  int32_t y, int32_t height, uint32_t argb) {
    SDL_Point p;
    if (!on_screen(w, tan_tilt, x, y, height, &p)) return;
    if (argb != g_run_argb || g_run_n == BLOOD_RUN_MAX) run_flush(r);
    g_run_argb = argb;
    g_run[g_run_n++] = p;
}

/* The stains in view, gathered by colour. More colours in view than this
 * at once draw point by point, under the rest. */
#define STAIN_COLOURS_MAX 64
#define STAINS_SEEN_MAX 32768
static SDL_Point g_seen[STAINS_SEEN_MAX];
static SDL_Point g_sorted[STAINS_SEEN_MAX];
static uint8_t   g_colour_of[STAINS_SEEN_MAX];

/* Each colour goes out in one call, the colours in the order of their
 * values, so the colour on a shared pixel is the same wherever the view is. */
void Gibs_DrawStains(const struct GameWorld *w, SDL_Renderer *r, float tan_tilt) {
    if (!w || !r) return;
    int n = 0;
    const GibStain *st = Gibs_Stains(&n, NULL);
    uint32_t argb[STAIN_COLOURS_MAX];
    int count[STAIN_COLOURS_MAX], start[STAIN_COLOURS_MAX], order[STAIN_COLOURS_MAX];
    int colours = 0, seen = 0, last = 0;
    for (int i = 0; i < n && seen < STAINS_SEEN_MAX; i++) {
        const GibStain *s = &st[i];
        SDL_Point p;
        if (!s->argb || !on_screen(w, tan_tilt, s->world_x, s->world_y, s->height, &p) ||
            !Gibs_StainShows(w, s)) continue;
        int k = last;
        if (!colours || argb[k] != s->argb)
            for (k = 0; k < colours && argb[k] != s->argb; k++) {}
        if (k == colours) {
            if (colours == STAIN_COLOURS_MAX) {
                point(w, r, tan_tilt, s->world_x, s->world_y, s->height, s->argb);
                continue;
            }
            argb[colours] = s->argb;
            count[colours++] = 0;
        }
        last = k;
        count[k]++;
        g_colour_of[seen] = (uint8_t)k;
        g_seen[seen++] = p;
    }
    run_flush(r);
    for (int k = 0; k < colours; k++) {
        int at = k;
        for (; at > 0 && argb[order[at - 1]] > argb[k]; at--) order[at] = order[at - 1];
        order[at] = k;
    }
    for (int k = 0, sum = 0; k < colours; k++) {
        start[order[k]] = sum;
        sum += count[order[k]];
    }
    for (int i = 0; i < seen; i++) g_sorted[start[g_colour_of[i]]++] = g_seen[i];
    for (int k = 0; k < colours; k++) {
        const int c = order[k];
        SDL_SetRenderDrawColor(r, (Uint8)(argb[c] >> 16), (Uint8)(argb[c] >> 8),
                               (Uint8)argb[c], 255);
        SDL_RenderDrawPoints(r, g_sorted + start[c] - count[c], count[c]);
    }
}

/* The effect pictures carry no depth of their own, so a speck thrown
 * toward the viewer, south of the body, goes over them. */
void Gibs_DrawSpecks(const struct GameWorld *w, SDL_Renderer *r, float tan_tilt, int front) {
    if (!w || !r) return;
    int n = 0;
    const GibSpeck *sp = Gibs_Specks(&n);
    for (int i = 0; i < n; i++) {
        const GibSpeck *s = &sp[i];
        const int32_t x = (int32_t)floorf(s->x), y = (int32_t)floorf(s->y),
                      h = (int32_t)floorf(s->h);
        if (s->alive && (s->vy >= 0.0f) == (front != 0) && Fog_ShowsPoint(w, x, y, h))
            point(w, r, tan_tilt, x, y, h, s->argb);
    }
    run_flush(r);
}
