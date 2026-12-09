#ifndef TAK_FOG_H
#define TAK_FOG_H

#include "tak_types.h"

struct GameWorld;
struct TAK_Platform;

#define TAK_FOG_UNEXPLORED 0
#define TAK_FOG_EXPLORED   1
#define TAK_FOG_VISIBLE    2

/* Legacy fog cells are 32 px, half map-cell resolution and the same
 * grid as the 32 px graphic tiles (legacy:130169). The stamp and the
 * reveal anchor both measure in these cells. */
#define TAK_FOG_CELL_PX 32
/* The original's overlay starts its rows 64 px under the camera, so a
 * fog row is drawn 64 px up the picture (legacy:130176). */
#define TAK_FOG_LIFT_PX 64

int  Fog_Init(struct GameWorld *world);
void Fog_Free(struct GameWorld *world);
void Fog_Update(struct GameWorld *world, int player_id);
/* The seat the screen shows the fog for, which Fog_StateAt,
 * Fog_IsVisible and the overlay read. Presentation only. */
void Fog_SetViewer(int player_id);
/* The whole map with no fog, for a watcher. Fog_Viewer is 0 meanwhile,
 * a viewer with no layer, which every query reads as visible. */
void Fog_SetSeeAll(int on);
int  Fog_SeesAll(void);
int  Fog_Viewer(void);
/* Start every explored map over from the Mapping option and stamp each
 * seat's sight again, as the original does when a console command
 * turns Line of Sight or Mapping. */
void Fog_Refresh(struct GameWorld *world);
/* True when a unit owned by owner reveals ground for viewer. */
int  Fog_SharesSight(const struct GameWorld *world, int viewer, int owner);
/* The queries below that take (world_x, world_y) read the fog grid at
 * that point of its own plane: map x, and with the original's rule the
 * picture row z - h/2, with true 3D sight the map row. The Point, Ground
 * and Box queries take a point of the map with its height and place it
 * on the grid by the battle's rule. */
int  Fog_StateAtForPlayer(const struct GameWorld *world, int player_id,
                          int32_t world_x, int32_t world_y);
int  Fog_IsVisibleForPlayer(const struct GameWorld *world, int player_id,
                            int32_t world_x, int32_t world_y);
int  Fog_StateAt(const struct GameWorld *world, int32_t world_x, int32_t world_y);
int  Fog_IsVisible(const struct GameWorld *world, int32_t world_x, int32_t world_y);
/* What a seat sees at a point, the original's one visibility test:
 * current sight with Line of Sight on, explored ground with it off.
 * Its screen reads it in both modes, its units with Line of Sight on. */
int  Fog_SeatSeesAt(const struct GameWorld *world, int player_id,
                    int32_t world_x, int32_t world_y);
/* Fog_SeatSeesAt for the seat the screen shows. */
int  Fog_ShowsAt(const struct GameWorld *world, int32_t world_x, int32_t world_y);
/* Whether the screen draws a feature whose footprint, fw by fd map
 * cells, starts at (x0, z0) on ground h: never on unexplored ground, and
 * only in sight when its def says nodrawundergray. */
int  Fog_ShowsFeatureAt(const struct GameWorld *world, int no_draw_under_gray,
                       int32_t x0, int32_t z0, int fw, int fd, int32_t h);

/* A point of the map at height h, in whole px, placed on the grid. */
int  Fog_StatePoint(const struct GameWorld *world, int player_id,
                    int32_t x, int32_t z, int32_t h);
int  Fog_SeatSeesPoint(const struct GameWorld *world, int player_id,
                       int32_t x, int32_t z, int32_t h);
/* Fog_SeatSeesPoint for the seat the screen shows. */
int  Fog_ShowsPoint(const struct GameWorld *world, int32_t x, int32_t z, int32_t h);
/* The ground at (x, z), at its height. */
int  Fog_ShowsGround(const struct GameWorld *world, int32_t x, int32_t z);
int  Fog_GroundStateAt(const struct GameWorld *world, int player_id,
                       int32_t x, int32_t z);
/* A unit's box: its centre, half widths over x and z, its base and its
 * model's top over the base in 16.16. */
typedef struct FogBox {
    int32_t x, z, hx, hz;
    int32_t y16, top16;
} FogBox;
/* Whether a seat sees a unit with this box, by the original's four corner
 * test or, with true 3D sight, any cell under the box. */
int  Fog_SeatSeesBox(const struct GameWorld *world, int player_id, const FogBox *b);
void Fog_RenderOverlay(const struct GameWorld *world, struct TAK_Platform *plat);
/* The overlay's black over ground never seen, alone, for the mist. */
void Fog_RenderShroud(const struct GameWorld *world, struct TAK_Platform *plat);
/* The black the classic overlay lays on a point of the picture, which
 * is the fog cell TAK_FOG_LIFT_PX south of it, for the local viewer:
 * 0 clear, 0x78 dimmed, 0xFF black. */
uint8_t Fog_OverlayAlphaAt(const struct GameWorld *world, int32_t world_x, int32_t world_y);
/* Draws the overlay has taken since the process began, for a test. */
uint32_t Fog_DebugOverlayDraws(void);
/* The haze a sight jammer lays on its ground, for every viewer it does
 * not jam (D-045). Fog_JamHazes lists those the seat the screen shows
 * sees, none with Line of Sight off. Fog_HazeAlpha is how thick it lies
 * at a fraction of its radius, 0 to 1. */
typedef struct FogHaze { int32_t x, y, radius; } FogHaze;
#define FOG_HAZE_MAX 256
#define FOG_HAZE_R 196
#define FOG_HAZE_G 208
#define FOG_HAZE_B 240
#define FOG_HAZE_RIM_IN 0.84f
#define FOG_HAZE_RIM_PEAK 0.94f
int   Fog_JamHazes(const struct GameWorld *world, FogHaze *out, int max);
float Fog_HazeAlpha(float t);
void  Fog_RenderJamHaze(const struct GameWorld *world, struct TAK_Platform *plat);

#endif
