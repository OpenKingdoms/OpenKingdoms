#ifndef TAK_GIBS_H
#define TAK_GIBS_H

#include <stdint.h>

/* Pieces a unit's EXPLODE throws and the blood they bring. The original
 * throws them for a unit the local player sees, on the C library's
 * generator (legacy:306894-306899), so they are pictures only: never
 * saved, never hashed, and nothing here reads the simulation's
 * generator. The speeds were fitted to grabs of the original. */

struct GameWorld;
struct SDL_Renderer;

typedef struct GibPiece {
    uint8_t  alive, color_idx;
    int16_t  def_idx, node;
    float    rot[9];            /* the piece as posed when thrown */
    float    x, y, h;           /* world px */
    float    vx, vy, vh;        /* px a tick */
    float    heading, pitch, roll, spin_pitch, spin_roll;
} GibPiece;

/* A speck of blood in the air. */
typedef struct GibSpeck {
    uint8_t  alive;
    uint32_t argb;
    float    x, y, h;
    float    vx, vy, vh;
} GibSpeck;

/* Blood on the ground where a speck came down. It has no timer. */
typedef struct GibStain {
    int32_t  world_x, world_y, height;
    uint32_t argb;      /* 0 for a slot never used */
} GibStain;

/* The effects generator: a value from 0 to n - 1. */
typedef int (*GibRand)(int n);

void Gibs_Clear(void);
/* Throw piece `node` of a unit's model, posed by rot, from x, y, h: out
 * and up a way at random, turning as it falls. The oldest gives way. */
void Gibs_Throw(int def_idx, int color_idx, int node, const float rot[9],
                float heading, float x, float y, float h, GibRand rnd);
/* 10 to 14 specks from x, y, h, each in one of the three colours. */
void Gibs_Bleed(float x, float y, float h, const uint8_t rgb[3][3], GibRand rnd);
/* One tick. Each falls by `fall` more px a tick; a piece goes as it
 * reaches the ground or sea under it, and a speck stains it there. */
void Gibs_Tick(const struct GameWorld *w, float fall);

const GibPiece *Gibs_Pieces(int *out_count);
const GibSpeck *Gibs_Specks(int *out_count);
/* Every stain slot, and the slot the next takes, which holds the oldest. */
const GibStain *Gibs_Stains(int *out_count, int *out_next);
/* A stain draws on any ground once seen, under the fog too. */
int Gibs_StainShows(const struct GameWorld *w, const GibStain *s);

/* bloodcolorN's "160 35 0". 0 when the text holds no three numbers. */
int Gibs_ParseColor(const char *text, uint8_t rgb[3]);

/* The classic view: stains on the ground, and specks in the air in two
 * calls, those flying away from the viewer (front 0) under the effect
 * pictures and those toward it (front 1) over them. */
void Gibs_DrawStains(const struct GameWorld *w, struct SDL_Renderer *r, float tan_tilt);
void Gibs_DrawSpecks(const struct GameWorld *w, struct SDL_Renderer *r, float tan_tilt,
                     int front);

#endif /* TAK_GIBS_H */
