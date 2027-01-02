/*
 * gibs.c -- thrown pieces and blood, see tak_gibs.h.
 */

#include "tak_gibs.h"
#include "tak_fog.h"
#include "tak_terrain.h"
#include "tak_trig.h"
#include "tak_world.h"

#include <math.h>
#include <string.h>

/* The oldest of each gives way when the store is full. 32768 stains
 * outlast some 130 swordsmen blown apart. */
#define GIB_PIECES_MAX   256
#define GIB_SPECKS_MAX  8192
#define GIB_STAINS_MAX 32768
#define GIB_SPECKS_LEAST  10
#define GIB_SPECKS_SPAN    5

static GibPiece g_pieces[GIB_PIECES_MAX];
static GibSpeck g_specks[GIB_SPECKS_MAX];
static GibStain g_stains[GIB_STAINS_MAX];
static int      g_piece_next, g_speck_next, g_stain_next;

void Gibs_Clear(void) {
    memset(g_pieces, 0, sizeof g_pieces);
    memset(g_specks, 0, sizeof g_specks);
    memset(g_stains, 0, sizeof g_stains);
    g_piece_next = g_speck_next = g_stain_next = 0;
}

/* A way round at random and its cos and sin. */
static void gib_way(GibRand rnd, float *c, float *s) {
    const float ang = (float)rnd(65536) * (6.2831853f / 65536.0f);
    *c = tak_cosf(ang);
    *s = tak_sinf(ang);
}

void Gibs_Throw(int def_idx, int color_idx, int node, const float rot[9],
                float heading, float x, float y, float h, GibRand rnd) {
    GibPiece *t = &g_pieces[g_piece_next];
    g_piece_next = (g_piece_next + 1) % GIB_PIECES_MAX;
    memset(t, 0, sizeof *t);
    t->alive = 1;
    t->def_idx = (int16_t)def_idx;
    t->color_idx = (uint8_t)color_idx;
    t->node = (int16_t)node;
    memcpy(t->rot, rot, sizeof t->rot);
    t->x = x;
    t->y = y;
    t->h = h;
    /* Out 16 to 32 and up 32 to 64 sixty-fourths of a px a tick: from the
     * ground the last is down some 37 frames after the hit. */
    float c, s;
    gib_way(rnd, &c, &s);
    const float out = (float)(16 + rnd(17)) / 64.0f;
    t->vx = c * out;
    t->vy = s * out;
    t->vh = (float)(32 + rnd(33)) / 64.0f;
    t->heading = heading;
    t->spin_pitch = (float)(rnd(41) - 20) / 100.0f;
    t->spin_roll = (float)(rnd(41) - 20) / 100.0f;
}

void Gibs_Bleed(float x, float y, float h, const uint8_t rgb[3][3], GibRand rnd) {
    const int n = GIB_SPECKS_LEAST + rnd(GIB_SPECKS_SPAN);
    for (int k = 0; k < n; k++) {
        GibSpeck *s = &g_specks[g_speck_next];
        g_speck_next = (g_speck_next + 1) % GIB_SPECKS_MAX;
        const uint8_t *c = rgb[rnd(3)];
        s->alive = 1;
        s->argb = 0xff000000u | ((uint32_t)c[0] << 16) | ((uint32_t)c[1] << 8) | c[2];
        s->x = x;
        s->y = y;
        s->h = h;
        /* Out up to 42 and up 12 to 24 sixty-fourths of a px a tick. */
        float wc, ws;
        gib_way(rnd, &wc, &ws);
        const float out = (float)rnd(43) / 64.0f;
        s->vx = wc * out;
        s->vy = ws * out;
        s->vh = (float)(12 + rnd(13)) / 64.0f;
    }
}

/* The ground or the sea over it: where a piece and a speck come down. */
static int32_t gib_ground(const struct GameWorld *w, int32_t x, int32_t y) {
    const int32_t g = Terrain_SampleHeight(w, x, y);
    return w->water_height > g ? w->water_height : g;
}

void Gibs_Tick(const struct GameWorld *w, float fall) {
    for (int i = 0; i < GIB_PIECES_MAX; i++) {
        GibPiece *t = &g_pieces[i];
        if (!t->alive) continue;
        t->x += t->vx;
        t->y += t->vy;
        t->h += t->vh;
        t->vh -= fall;
        t->pitch += t->spin_pitch;
        t->roll += t->spin_roll;
        if (!w || (t->vh < 0.0f && t->h <= (float)gib_ground(w, (int32_t)t->x, (int32_t)t->y)))
            t->alive = 0;
    }
    for (int i = 0; i < GIB_SPECKS_MAX; i++) {
        GibSpeck *s = &g_specks[i];
        if (!s->alive) continue;
        s->x += s->vx;
        s->y += s->vy;
        s->h += s->vh;
        s->vh -= fall;
        if (!w) { s->alive = 0; continue; }
        const int32_t x = (int32_t)floorf(s->x), y = (int32_t)floorf(s->y);
        const int32_t ground = gib_ground(w, x, y);
        if (s->vh < 0.0f && s->h <= (float)ground) {
            GibStain *st = &g_stains[g_stain_next];
            g_stain_next = (g_stain_next + 1) % GIB_STAINS_MAX;
            st->world_x = x;
            st->world_y = y;
            st->height = ground;
            st->argb = s->argb;
            s->alive = 0;
        }
    }
}

const GibPiece *Gibs_Pieces(int *out_count) {
    if (out_count) *out_count = GIB_PIECES_MAX;
    return g_pieces;
}

const GibSpeck *Gibs_Specks(int *out_count) {
    if (out_count) *out_count = GIB_SPECKS_MAX;
    return g_specks;
}

const GibStain *Gibs_Stains(int *out_count, int *out_next) {
    if (out_count) *out_count = GIB_STAINS_MAX;
    if (out_next) *out_next = g_stain_next;
    return g_stains;
}

/* By the fog row a feature at the stain's height takes. */
int Gibs_StainShows(const struct GameWorld *w, const GibStain *s) {
    return w && s && s->argb &&
           Fog_ShowsFeatureAt(w, 0, s->world_x - 8, s->world_y - 8, 1, 1, s->height);
}

int Gibs_ParseColor(const char *text, uint8_t rgb[3]) {
    if (!text) return 0;
    const char *p = text;
    for (int k = 0; k < 3; k++) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (*p < '0' || *p > '9') return 0;
        int v = 0;
        while (*p >= '0' && *p <= '9') {
            if (v < 100000) v = v * 10 + (*p - '0');
            p++;
        }
        rgb[k] = (uint8_t)(v > 255 ? 255 : v);
    }
    return 1;
}
