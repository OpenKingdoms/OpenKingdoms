#include "tak_fog.h"
#include "tak_world.h"
#include "tak_terrain.h"
#include "tak_unit.h"
#include "tak_memory.h"
#include "tak_rules.h"
#include <SDL.h>
#include "tak_trig.h"
#include <stdlib.h>
#include <string.h>

/* Source-truth anchors in the legacy reference:
 *   131932  GameSession_SetFogOfWar stores the session LOS toggle.
 *   167323  LOS_UpdateArea, the stamp: one unit's sight written into
 *           a player's sight map and the explored bitmask.
 *   167440/167539  the per-unit recheck, which re-stamps once the
 *           unit changes fog cell or its eye height moves past 5.
 *   206481-206492  the per-player sweep that drives that recheck.
 *   167179  LOS_UpdateAll rebuilds every entry from nothing.
 *   130167-130436  Fog_DrawOverlay — the legacy overlay algorithm the
 *                  renderer below reproduces (see docs/notes/
 *                  2026-09-04-rendering-visuals.md, Fog of war overlay).
 * This module keeps the same model: line-of-sight is session-configured,
 * recomputed from live units, and consumed by world + minimap rendering.
 *
 * Legacy fog cells are 32 px — half map-cell resolution, the same grid
 * as the 32px graphic tiles (:130169). */
#define FOG_CELL_PX TAK_FOG_CELL_PX

static int fog_idx(const GameWorld *w, int x, int y) {
    return y * w->fog_w + x;
}

/* The battle's sight rule, asked here and nowhere else. Classic is the
 * original's: the grid runs in picture rows and the ground under a cell
 * is the projected record. True 3D sight (D-061) runs in map rows. */
typedef enum FogRule { FOG_CLASSIC = 0, FOG_TRUE_3D = 1 } FogRule;

static FogRule fog_rule(const GameWorld *w) {
    return (w && TAK_Rules_On(&w->cfg, TAK_ENH_TRUE_3D_SIGHT)) ? FOG_TRUE_3D
                                                               : FOG_CLASSIC;
}

/* Floor division, as the original's arithmetic shifts are. */
static int32_t fog_floor_div(int32_t v, int32_t d) {
    int32_t q = v / d;
    return (v % d != 0 && v < 0) ? q - 1 : q;
}

/* The grid row coordinate of a point of the map at height h: the picture
 * row z - h/2 (legacy:206797-206895, legacy:208685), or the map row. */
static int32_t fog_plane_y(FogRule rule, int32_t z, int32_t h) {
    return rule == FOG_CLASSIC ? z - fog_floor_div(h, 2) : z;
}

/* Per-unit reveal cache (see Fog_Update). Keyed by unit handle; a
 * reused handle recomputes on the position test. */
#define FOG_CACHE_MAX TAK_MAX_UNITS
typedef struct FogUnitCache {
    int32_t  x, y;
    int32_t *cells;
    int32_t  cap;
    int32_t  n;
    int32_t  eye;
    int16_t  tall;
    int16_t  sight;
    int8_t   valid;
} FogUnitCache;
static FogUnitCache g_fog_cache[FOG_CACHE_MAX];

static void fog_cache_reset(void) {
    for (int i = 0; i < FOG_CACHE_MAX; i++) {
        if (g_fog_cache[i].cells) tak_free(g_fog_cache[i].cells);
    }
    memset(g_fog_cache, 0, sizeof(g_fog_cache));
}

/* The world whose layers Fog_Init built, for its +View settings. */
static const GameWorld *g_fog_world;

static uint8_t *fog_layer(GameWorld *world, int player_id) {
    if (!world || player_id < 1 || player_id > TAK_MAX_PLAYERS) return NULL;
    return world->fog_layers[player_id];
}

static const uint8_t *fog_layer_const(const GameWorld *world, int player_id) {
    if (!world || player_id < 1 || player_id > TAK_MAX_PLAYERS) return NULL;
    return world->fog_layers[player_id];
}

/* Per-corner overlay alpha, the legacy scheme (:130295-130346): opaque
 * black over unexplored, clear over visible, and 0x78 black over
 * explored ground out of sight. Only that middle level depends on Line
 * of Sight, so with it off explored ground stays clear (legacy:130175,
 * legacy:130295-130305). Off-map reads as unexplored, matching the
 * legacy edge handling. */
static uint8_t fog_corner_alpha(const GameWorld *world, const uint8_t *layer,
                                int cx, int cy, uint8_t dim) {
    if (cx < 0 || cy < 0 || cx >= world->fog_w || cy >= world->fog_h)
        return 0xFF;
    switch (layer[fog_idx(world, cx, cy)]) {
        case TAK_FOG_VISIBLE:  return 0x00;
        case TAK_FOG_EXPLORED: return world->cfg.line_of_sight ? dim : 0x00;
        default:               return 0xFF;
    }
}

/* A watcher sees the whole map. Viewer 0 has no fog layer, and every
 * query below answers visible for a player without one. */
static int g_fog_see_all;

uint8_t Fog_OverlayAlphaAt(const GameWorld *world, int32_t world_x, int32_t world_y) {
    if (!world || world->fog_cell_px <= 0) return 0xFF;
    if (g_fog_see_all) return 0x00;
    const uint8_t *layer = world->fog_layers[Fog_Viewer()];
    if (!layer) return 0xFF;
    int cx = fog_floor_div(world_x, world->fog_cell_px);
    int cy = fog_floor_div(world_y + TAK_FOG_LIFT_PX, world->fog_cell_px);
    return fog_corner_alpha(world, layer, cx, cy, 0x78);
}

/* The original's ground record (legacy:224395-224543). Each map vertex
 * goes to the cell its picture row falls in, and its height scaled down
 * toward the row's foot to the cell before it in the column (rv, an
 * idiv). A cell's ground is a third of the way up from the lowest to the
 * highest it was given, never under the sea, and 85 where nothing fell. */
static void fog_fold(uint8_t *c, int v) {
    if (!c) return;
    if (v > c[0]) c[0] = (uint8_t)v;
    if (v < c[1]) c[1] = (uint8_t)v;
}

static void fog_ground_classic(GameWorld *world, int16_t *g, size_t n) {
    uint8_t *rec = (uint8_t *)tak_malloc(n * 2);
    if (!rec) { for (size_t i = 0; i < n; i++) g[i] = 0; return; }
    for (size_t i = 0; i < n; i++) { rec[2 * i] = 0; rec[2 * i + 1] = 0xff; }
    const int fw = world->fog_w, fh = world->fog_h;
    const int mw = world->map_pixels_w / 16, mh = world->map_pixels_h / 16;
    for (int c = 0; c < mw; c++) {
        const int fa = c > 0 ? (c - 1) >> 1 : -1, fb = c >> 1;
        uint8_t *a = NULL, *b = NULL;
        for (int j = 0; j < mh; j++) {
            int h = Terrain_SampleHeight(world, c * 16, j * 16);
            if (h < 0) h = 0;
            if (h > 255) h = 255;
            const int32_t sy = j * 16 - (h >> 1);
            const int32_t r = fog_floor_div(sy, 32);
            if (r >= 0) {
                const int rv = ((r * 32 + 31) * h) / (sy + 31);
                fog_fold(a, rv);
                fog_fold(b, rv);
                a = (fa >= 0 && fa < fw && r < fh) ? &rec[2 * fog_idx(world, fa, r)] : NULL;
                fog_fold(a, rv);
                b = (fa == fb || fb >= fw || r >= fh) ? NULL : &rec[2 * fog_idx(world, fb, r)];
                fog_fold(b, rv);
            }
            fog_fold(a, h);
            fog_fold(b, h);
        }
    }
    int sea = world->water_height < 0 ? 0 : world->water_height > 255 ? 255
            : world->water_height;
    for (size_t i = 0; i < n; i++) {
        int hi = rec[2 * i], lo = rec[2 * i + 1];
        int b0 = (lo + 2 * hi) / 3, b1 = (hi + 2 * lo) / 3;
        if (b0 < sea) b0 = sea;
        if (b1 < sea) b1 = sea;
        g[i] = (int16_t)(b0 < b1 ? b0 : b1);
    }
    tak_free(rec);
}

/* True 3D sight's ground: the lowest inside each map cell, read every
 * 8 px, with open water at its surface. Ours (D-061). */
static void fog_ground_flat(GameWorld *world, int16_t *g, size_t n) {
    for (size_t i = 0; i < n; i++) g[i] = 0x7fff;
    for (int32_t y = 4; y < world->map_pixels_h; y += 8) {
        for (int32_t x = 4; x < world->map_pixels_w; x += 8) {
            int h = Terrain_SampleHeight(world, x, y);
            if (h < world->water_height) h = world->water_height;
            int16_t *c = &g[fog_idx(world, x / FOG_CELL_PX, y / FOG_CELL_PX)];
            if (h < *c) *c = (int16_t)h;
        }
    }
    for (size_t i = 0; i < n; i++)
        if (g[i] == 0x7fff) g[i] = 0;   /* a sliver of a cell with no sample */
}

static void fog_build_ground(GameWorld *world) {
    size_t n = (size_t)world->fog_w * (size_t)world->fog_h;
    world->fog_ground = (int16_t *)tak_malloc(n * sizeof(int16_t));
    if (!world->fog_ground) return;
    if (fog_rule(world) == FOG_CLASSIC) fog_ground_classic(world, world->fog_ground, n);
    else fog_ground_flat(world, world->fog_ground, n);
}

int Fog_Init(GameWorld *world) {
    if (!world || world->map_pixels_w <= 0 || world->map_pixels_h <= 0)
        return -1;
    Fog_Free(world);
    world->fog_cell_px = FOG_CELL_PX;
    world->fog_w = (world->map_pixels_w + FOG_CELL_PX - 1) / FOG_CELL_PX;
    world->fog_h = (world->map_pixels_h + FOG_CELL_PX - 1) / FOG_CELL_PX;
    size_t n = (size_t)world->fog_w * (size_t)world->fog_h;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        world->fog_layers[p] = (uint8_t *)tak_malloc(n);
        if (!world->fog_layers[p]) {
            Fog_Free(world);
            return -1;
        }
        memset(world->fog_layers[p],
               world->cfg.map_revealed ? TAK_FOG_EXPLORED : TAK_FOG_UNEXPLORED,
               n);
    }
    world->fog_state = world->fog_layers[1];
    fog_cache_reset();
    g_fog_world = world;
    return 0;
}

void Fog_Free(GameWorld *world) {
    if (!world) return;
    fog_cache_reset();
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (world->fog_layers[p]) tak_free(world->fog_layers[p]);
        world->fog_layers[p] = NULL;
    }
    world->fog_state = NULL;
    if (world->fog_ground) tak_free(world->fog_ground);
    world->fog_ground = NULL;
    world->fog_w = world->fog_h = world->fog_cell_px = 0;
    if (g_fog_world == world) g_fog_world = NULL;
}

/* LOS_UpdateArea's cell test (legacy:167323, legacy:167401-167423): the nine
 * always, else reach = sight * up / tall, and no further than `most` whole cells.
 * The original compares in floats, which differs from this only on an exact tie. */
static int fog_cell_lit(int dx, int dy, int sight, int32_t up, int32_t tall, int most) {
    int d2 = dx * dx + dy * dy;
    if (d2 < 3) return 1;
    if (up <= 0 || d2 > most * most) return 0;
    int64_t reach = (int64_t)sight * up;
    return (int64_t)d2 * (FOG_CELL_PX * FOG_CELL_PX) * tall * tall <= reach * reach;
}

/* The original gives a unit's sight to an ally's map at the moment it
 * stamps, so one map per player feeds targeting, the minimap and the
 * fog overlay alike (legacy:167261-167267). A pair shares only when
 * both seats are human and carry the same team number, and a computer
 * seat shares with nobody (legacy:206336-206351, and the dialog greys
 * its checkbox for one, legacy:155733-155737).
 *
 * The original merges into whichever human sits at the machine, which
 * would give each peer a different map for the same player. This rule
 * reads only replicated setup, so every peer agrees, and each player
 * still sees exactly what the original showed them. */
int Fog_SharesSight(const GameWorld *world, int viewer, int owner) {
    if (viewer == owner) return 1;
    if (!world) return 0;
    if (viewer < 1 || viewer > TAK_MAX_PLAYERS) return 0;
    if (owner < 1 || owner > TAK_MAX_PLAYERS) return 0;
    const PlayerSlot *a = &world->cfg.players[viewer - 1];
    const PlayerSlot *b = &world->cfg.players[owner - 1];
    if (a->kind == TAK_SLOT_CLOSED || b->kind == TAK_SLOT_CLOSED) return 0;
    if (a->kind == TAK_SLOT_AI || b->kind == TAK_SLOT_AI) return 0;
    if (a->team <= 0 || b->team <= 0) return 0;
    return a->team == b->team;
}

/* sightdistancejam, a tag of our own for mods: ground within an enemy
 * jammer's radius goes back under fog for this seat. The nine cells
 * round each of its own eyes stay lit, as the stamp lights them
 * whatever the radius (legacy:167402). */
static void fog_jam(GameWorld *world, uint8_t *layer, int player_id,
                    const Unit *units, int unit_count) {
    int jammed = 0;
    for (int i = 0; i < unit_count; i++) {
        const Unit *j = &units[i];
        const UnitDef *d = Units_GetDef((int)j->def_idx);
        if (!d || d->sight_jam_distance <= 0 || !Unit_JamsNow(j, d) ||
            !Units_PlayersAreEnemies(player_id, (int)j->player_id)) continue;
        int r = d->sight_jam_distance;
        int cx0 = j->world_x / FOG_CELL_PX, cy0 = j->world_y / FOG_CELL_PX;
        int reach = r / FOG_CELL_PX + 1;
        for (int fy = cy0 - reach; fy <= cy0 + reach; fy++) {
            if (fy < 0 || fy >= world->fog_h) continue;
            for (int fx = cx0 - reach; fx <= cx0 + reach; fx++) {
                if (fx < 0 || fx >= world->fog_w) continue;
                int dx = fx - cx0, dy = fy - cy0;
                if ((int64_t)(dx * dx + dy * dy) * (FOG_CELL_PX * FOG_CELL_PX) >
                    (int64_t)r * r) continue;
                uint8_t *c = &layer[fog_idx(world, fx, fy)];
                if (*c == TAK_FOG_VISIBLE) *c = TAK_FOG_EXPLORED;
            }
        }
        jammed = 1;
    }
    if (!jammed) return;
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        if ((u->alive != UNIT_ALIVE_ACTIVE && u->alive != UNIT_ALIVE_TRANSPORTED) ||
            u->under_construction || !u->fog_lit ||
            !Fog_SharesSight(world, player_id, (int)u->player_id)) continue;
        int cx0 = u->fog_x / FOG_CELL_PX, cy0 = u->fog_y / FOG_CELL_PX;
        /* What the stamp lit of the nine: the own cell alone for a sight
         * under 16 by the original's rule (legacy:167375-167376). */
        int r = (fog_rule(world) == FOG_CLASSIC && 2 * u->fog_sight / FOG_CELL_PX == 0) ? 0 : 1;
        for (int fy = cy0 - r; fy <= cy0 + r; fy++)
            for (int fx = cx0 - r; fx <= cx0 + r; fx++)
                if (fx >= 0 && fy >= 0 && fx < world->fog_w && fy < world->fog_h)
                    layer[fog_idx(world, fx, fy)] = TAK_FOG_VISIBLE;
    }
}

void Fog_Update(GameWorld *world, int player_id) {
    uint8_t *layer = fog_layer(world, player_id);
    if (!world || !layer || world->fog_w <= 0 || world->fog_h <= 0)
        return;
    size_t n = (size_t)world->fog_w * (size_t)world->fog_h;
    const FogRule rule = fog_rule(world);
    /* Built at the first stamp, once the map stands as it will and a
     * save has brought its rule. */
    if (!world->fog_ground) {
        fog_build_ground(world);
        /* Cells cached over the flat fallback no longer hold. */
        if (world->fog_ground) fog_cache_reset();
    }
    /* The explored map grows in both modes (legacy:167404-167409). Line
     * of Sight off only fills the sight map, which is what
     * Fog_IsVisibleForPlayer answers (legacy:167211-167219). */
    for (size_t i = 0; i < n; i++) {
        if (layer[i] == TAK_FOG_VISIBLE)
            layer[i] = TAK_FOG_EXPLORED;
        else if (world->cfg.map_revealed &&
                 layer[i] == TAK_FOG_UNEXPLORED)
            layer[i] = TAK_FOG_EXPLORED;
    }

    int unit_count = 0;
    const Unit *units = Units_GetActive(&unit_count);
    for (int i = 0; i < unit_count; i++) {
        const Unit *u = &units[i];
        /* A rider still sees, from where its transport is (legacy:206485-206491). */
        if (u->alive != UNIT_ALIVE_ACTIVE && u->alive != UNIT_ALIVE_TRANSPORTED)
            continue;
        if (!Fog_SharesSight(world, player_id, (int)u->player_id))
            continue;
        /* A nanoframe grants no vision — sight arrives with the
         * finished building, not the moment construction starts. */
        if (u->under_construction) continue;
        const UnitDef *def = Units_GetDef((int)u->def_idx);
        /* Read raw, 0 when the FBI has none (legacy:162920-162921). */
        int sight = (def && def->sight_distance > 0) ? def->sight_distance : 0;
        if (sight > 0x7fff) sight = 0x7fff;

        /* The anchor moves only when the unit enters a new fog cell, as
         * the original's does (legacy:167450-167454). It decides which
         * ground the unit lights up, so it lives on the unit and travels
         * in a save. g_fog_cache below is the cache proper: the cell
         * list, a function of the anchor and the eye, which can be
         * thrown away and built again at any time. */
        int32_t ax = u->world_x, ay = u->world_y;
        Units_FogAnchor(i, sight, &ax, &ay);
        /* Read fresh, where the original waits for a move past 5
         * (legacy:167455-167456, D-014). */
        int32_t y16 = 0, top16 = 0;
        Units_FogBody(i, &y16, &top16);
        int32_t eye, tall;
        if (rule == FOG_CLASSIC) {
            /* The base no lower than the sea plus one, and the type's
             * height as a byte (legacy:167547-167550, legacy:167259,
             * legacy:167449). */
            int32_t floor16 = (int32_t)(world->water_height + 1) * 65536;
            if (y16 < floor16) y16 = floor16;
            tall = (top16 >> 16) & 0xff;
            eye = fog_floor_div(y16, 65536) + tall;
        } else {
            int32_t base = fog_floor_div(y16, 65536);
            if (base < world->water_height) base = world->water_height;
            tall = fog_floor_div(top16, 65536);
            if (tall < 1) tall = 1;
            if (tall > 0x7fff) tall = 0x7fff;
            eye = base + tall;
        }
        /* Twice sightdistance in whole cells (legacy:167375-167376). */
        int most = 2 * sight / FOG_CELL_PX;

        FogUnitCache *c = (i < FOG_CACHE_MAX) ? &g_fog_cache[i] : NULL;
        if (c && c->valid && c->sight == (int16_t)sight && c->x == ax &&
            c->y == ay && c->eye == eye && c->tall == (int16_t)tall) {
            for (int k = 0; k < c->n; k++) layer[c->cells[k]] = TAK_FOG_VISIBLE;
            continue;
        }

        /* The unit's own map cell is where the original measures from,
         * unprojected whatever the grid's rows (legacy:167450-167453), and
         * a unit off the grid stamps nothing (legacy:167464). Its box is
         * exactly the cap. True 3D sight keeps the nine for any sight. */
        int cx0 = ax / FOG_CELL_PX;
        int cy0 = ay / FOG_CELL_PX;
        if (rule == FOG_CLASSIC &&
            (cx0 < 0 || cy0 < 0 || cx0 >= world->map_pixels_w / 32 ||
             cy0 >= world->map_pixels_h / 32))
            continue;
        int reach = (rule == FOG_CLASSIC || most > 0) ? most : 1;
        int min_x = cx0 - reach;
        int max_x = cx0 + reach;
        int min_y = cy0 - reach;
        int max_y = cy0 + reach;
        if (min_x < 0) min_x = 0;
        if (min_y < 0) min_y = 0;
        if (max_x >= world->fog_w) max_x = world->fog_w - 1;
        if (max_y >= world->fog_h) max_y = world->fog_h - 1;
        if (min_x > max_x || min_y > max_y) continue;
        int cn = 0;
        if (c) {
            int span_x = max_x - min_x + 1;
            int span_y = max_y - min_y + 1;
            int need = span_x * span_y;
            if (need > c->cap) {
                tak_free(c->cells);
                c->cells = (int32_t *)tak_malloc((size_t)need * sizeof(int32_t));
                c->cap = c->cells ? need : 0;
            }
        }
        for (int fy = min_y; fy <= max_y; fy++) {
            for (int fx = min_x; fx <= max_x; fx++) {
                int idx = fog_idx(world, fx, fy);
                int32_t up = world->fog_ground ? eye - world->fog_ground[idx] : tall;
                if (!fog_cell_lit(fx - cx0, fy - cy0, sight, up, tall, most)) continue;
                layer[idx] = TAK_FOG_VISIBLE;
                if (c && c->cells && cn < c->cap) c->cells[cn++] = idx;
            }
        }
        if (c && c->cells) {
            c->valid = 1;
            c->x = ax;
            c->y = ay;
            c->sight = (int16_t)sight;
            c->eye = eye;
            c->tall = (int16_t)tall;
            c->n = cn;
        }
    }
    fog_jam(world, layer, player_id, units, unit_count);
}

int Fog_StateAtForPlayer(const GameWorld *world, int player_id,
                         int32_t world_x, int32_t world_y) {
    const uint8_t *layer = fog_layer_const(world, player_id);
    if (!world || !layer)
        return TAK_FOG_VISIBLE;
    int fx = fog_floor_div(world_x, FOG_CELL_PX);
    int fy = fog_floor_div(world_y, FOG_CELL_PX);
    if (fx < 0 || fy < 0 || fx >= world->fog_w || fy >= world->fog_h)
        return TAK_FOG_UNEXPLORED;
    return layer[fog_idx(world, fx, fy)];
}

/* What the simulation reads. With Line of Sight off the original fills
 * every player's sight map (legacy:167211-167219), so everything counts
 * as seen here and only the local player's drawing uses the explored
 * map. */
int Fog_IsVisibleForPlayer(const GameWorld *world, int player_id,
                           int32_t world_x, int32_t world_y) {
    if (world && !world->cfg.line_of_sight) return 1;
    return Fog_StateAtForPlayer(world, player_id, world_x, world_y) == TAK_FOG_VISIBLE;
}

/* The seat whose view the screen shows. Presentation only: the overlay,
 * the minimap and what the local player can pick read it, while the
 * simulation always names the seat it asks about. */
static int g_fog_viewer = 1;

void Fog_SetViewer(int player_id) {
    if (player_id >= 1 && player_id <= TAK_MAX_PLAYERS) g_fog_viewer = player_id;
}

void Fog_SetSeeAll(int on) { g_fog_see_all = on ? 1 : 0; }
int  Fog_SeesAll(void) { return g_fog_see_all; }

/* +View looks through another seat's sight until it is typed again. */
int Fog_Viewer(void) {
    if (g_fog_see_all) return 0;
    const GameWorld *w = g_fog_world;
    if (w && w->console.view[g_fog_viewer]) return w->console.view[g_fog_viewer];
    return g_fog_viewer;
}

/* The original's fog reset after +LOS, +Mapping and +NowISee
 * (legacy:167191-167232): every explored map starts over, all of it
 * with Mapping off and none of it with Mapping on, and each seat's
 * sight is stamped again at once. */
void Fog_Refresh(GameWorld *world) {
    if (!world || world->fog_w <= 0 || world->fog_h <= 0) return;
    size_t n = (size_t)world->fog_w * (size_t)world->fog_h;
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) {
        if (!world->fog_layers[p]) continue;
        memset(world->fog_layers[p],
               world->cfg.map_revealed ? TAK_FOG_EXPLORED : TAK_FOG_UNEXPLORED, n);
    }
    for (int p = 1; p <= TAK_MAX_PLAYERS; p++) Fog_Update(world, p);
}

int Fog_StateAt(const GameWorld *world, int32_t world_x, int32_t world_y) {
    return Fog_StateAtForPlayer(world, Fog_Viewer(), world_x, world_y);
}

int Fog_IsVisible(const GameWorld *world, int32_t world_x, int32_t world_y) {
    return Fog_IsVisibleForPlayer(world, Fog_Viewer(), world_x, world_y);
}

/* The original's one visibility test (legacy:206797), which gates
 * drawing and the candidates a side's units may take alike
 * (legacy:20536-20540). With Line of Sight on it reads the current
 * sight map (legacy:206887-206892), with it off the explored map
 * (legacy:206877-206884), which the original reads for the local
 * machine and this reads for the seat asked about. */
int Fog_SeatSeesAt(const GameWorld *world, int player_id,
                   int32_t world_x, int32_t world_y) {
    int s = Fog_StateAtForPlayer(world, player_id, world_x, world_y);
    if (world && !world->cfg.line_of_sight) return s != TAK_FOG_UNEXPLORED;
    return s == TAK_FOG_VISIBLE;
}

int Fog_ShowsAt(const GameWorld *world, int32_t world_x, int32_t world_y) {
    return Fog_SeatSeesAt(world, Fog_Viewer(), world_x, world_y);
}

/* Whether the screen draws a feature at a point: never on ground not
 * yet explored, and not under the FoW when its def says nodrawundergray
 * (legacy:127367, legacy:210620-210624). */
int Fog_ShowsFeatureAt(const GameWorld *world, int no_draw_under_gray,
                       int32_t x0, int32_t z0, int fw, int fd, int32_t h) {
    const FogRule rule = fog_rule(world);
    if (Fog_StateAt(world, x0 + fw * 8, fog_plane_y(rule, z0 + fd * 8, h)) ==
        TAK_FOG_UNEXPLORED) return 0;
    if (!no_draw_under_gray) return 1;
    /* Its north west and south east corners (legacy:206744-206790). */
    return Fog_ShowsAt(world, x0, fog_plane_y(rule, z0, h)) ||
           Fog_ShowsAt(world, x0 + fw * 16, fog_plane_y(rule, z0 + fd * 16, h));
}

int Fog_StatePoint(const GameWorld *world, int player_id,
                   int32_t x, int32_t z, int32_t h) {
    return Fog_StateAtForPlayer(world, player_id, x, fog_plane_y(fog_rule(world), z, h));
}

int Fog_SeatSeesPoint(const GameWorld *world, int player_id,
                      int32_t x, int32_t z, int32_t h) {
    return Fog_SeatSeesAt(world, player_id, x, fog_plane_y(fog_rule(world), z, h));
}

int Fog_ShowsPoint(const GameWorld *world, int32_t x, int32_t z, int32_t h) {
    return Fog_SeatSeesPoint(world, Fog_Viewer(), x, z, h);
}

int Fog_ShowsGround(const GameWorld *world, int32_t x, int32_t z) {
    return Fog_ShowsPoint(world, x, z, Terrain_SampleHeight(world, x, z));
}

int Fog_GroundStateAt(const GameWorld *world, int player_id, int32_t x, int32_t z) {
    return Fog_StatePoint(world, player_id, x, z, Terrain_SampleHeight(world, x, z));
}

/* The original's reveal of a unit (legacy:206797-206895): the box's two
 * north corners at the model's top, then its two south corners at its
 * base, each on its picture row. True 3D sight (D-061) asks every map
 * cell under the box instead, so any part of it in sight shows it. */
int Fog_SeatSeesBox(const GameWorld *world, int player_id, const FogBox *b) {
    if (!b) return 0;
    if (fog_rule(world) == FOG_CLASSIC) {
        const int32_t top = fog_floor_div(b->y16 + b->top16, 65536);
        const int32_t base = fog_floor_div(b->y16, 65536);
        const int32_t pt[4][2] = {
            { b->x - b->hx, b->z - b->hz - fog_floor_div(top, 2) },
            { b->x + b->hx, b->z - b->hz - fog_floor_div(top, 2) },
            { b->x + b->hx, b->z + b->hz - fog_floor_div(base, 2) },
            { b->x - b->hx, b->z + b->hz - fog_floor_div(base, 2) },
        };
        for (int k = 0; k < 4; k++)
            if (Fog_SeatSeesAt(world, player_id, pt[k][0], pt[k][1])) return 1;
        return 0;
    }
    const int32_t x0 = fog_floor_div(b->x - b->hx, FOG_CELL_PX);
    const int32_t x1 = fog_floor_div(b->x + b->hx - (b->hx > 0), FOG_CELL_PX);
    const int32_t z0 = fog_floor_div(b->z - b->hz, FOG_CELL_PX);
    const int32_t z1 = fog_floor_div(b->z + b->hz - (b->hz > 0), FOG_CELL_PX);
    for (int32_t cz = z0; cz <= z1; cz++)
        for (int32_t cx = x0; cx <= x1; cx++)
            if (Fog_SeatSeesAt(world, player_id, cx * FOG_CELL_PX, cz * FOG_CELL_PX))
                return 1;
    return 0;
}

/* Legacy-exact fog overlay (legacy:130167-130436):
 * the quad lattice is shifted by half a fog cell so each quad's four
 * corners land on the CENTRES of the four surrounding fog cells. Each
 * corner samples its cell into one of three alpha levels (0 / 0x78 /
 * 0xFF, pure black). Quads whose corners are all visible draw
 * nothing; uniform quads are flat fills; mixed quads interpolate the
 * corner alphas across the quad (legacy Gouraud, SDL_RenderGeometry
 * here) — that interpolation is the smooth fog edge, with no per-cell
 * seams. */
/* The overlay's quads, gathered for one draw. A flat quad is four
 * corners of one alpha, which blends as the fill it used to be. */
static uint32_t    g_ov_draws;
uint32_t Fog_DebugOverlayDraws(void) { return g_ov_draws; }
static SDL_Vertex *g_ov_v;
static int        *g_ov_i;
static int         g_ov_cap;

static int overlay_room(int quads) {
    if (quads <= g_ov_cap) return 1;
    int cap = g_ov_cap ? g_ov_cap : 1024;
    while (cap < quads) cap *= 2;
    SDL_Vertex *v = (SDL_Vertex *)tak_realloc(g_ov_v, (size_t)cap * 4 * sizeof(SDL_Vertex));
    if (!v) return 0;
    g_ov_v = v;
    int *ix = (int *)tak_realloc(g_ov_i, (size_t)cap * 6 * sizeof(int));
    if (!ix) return 0;
    g_ov_i = ix;
    g_ov_cap = cap;
    return 1;
}

/* dim is the alpha over explored ground out of sight: the original's
 * 0x78, or 0 under the mist, which leaves the black alone. */
static void overlay_draw(const GameWorld *world, TAK_Platform *plat, uint8_t dim) {
    const uint8_t *layer = fog_layer_const(world, Fog_Viewer());
    if (!world || !plat || !plat->renderer || !layer) return;
    SDL_Renderer *r = plat->renderer;
    SDL_BlendMode prev;
    SDL_GetRenderDrawBlendMode(r, &prev);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);

    const int cell = FOG_CELL_PX;
    const int half = cell / 2;
    /* Every row is drawn TAK_FOG_LIFT_PX up the picture. */
    const int top = world->cam_y + TAK_FOG_LIFT_PX;
    /* Cell-index range whose half-shifted quads can touch the
     * viewport (extra ±1 covers truncation toward zero). */
    int c0x = (world->cam_x - half) / cell - 1;
    int c0y = (top - half) / cell - 1;
    int c1x = (world->cam_x + world->viewport_w + half) / cell + 1;
    int c1y = (top + world->viewport_h + half) / cell + 1;
    if (!overlay_room((c1x - c0x + 1) * (c1y - c0y + 1))) {
        SDL_SetRenderDrawBlendMode(r, prev);
        return;
    }
    int quads = 0;

    for (int cy = c0y; cy <= c1y; cy++) {
        for (int cx = c0x; cx <= c1x; cx++) {
            uint8_t a00 = fog_corner_alpha(world, layer, cx,     cy,     dim);
            uint8_t a10 = fog_corner_alpha(world, layer, cx + 1, cy,     dim);
            uint8_t a11 = fog_corner_alpha(world, layer, cx + 1, cy + 1, dim);
            uint8_t a01 = fog_corner_alpha(world, layer, cx,     cy + 1, dim);
            if ((a00 | a10 | a11 | a01) == 0) continue;   /* all clear */

            int sx = cx * cell + half - world->cam_x;
            int sy = cy * cell + half - top;
            SDL_Vertex *v = &g_ov_v[quads * 4];
            const float fx0 = (float)sx, fy0 = (float)sy;
            const float fx1 = (float)(sx + cell), fy1 = (float)(sy + cell);
            v[0].position.x = fx0; v[0].position.y = fy0;
            v[1].position.x = fx1; v[1].position.y = fy0;
            v[2].position.x = fx1; v[2].position.y = fy1;
            v[3].position.x = fx0; v[3].position.y = fy1;
            for (int k = 0; k < 4; k++) {
                v[k].color.r = 0; v[k].color.g = 0; v[k].color.b = 0;
                v[k].tex_coord.x = 0.0f; v[k].tex_coord.y = 0.0f;
            }
            v[0].color.a = a00;
            v[1].color.a = a10;
            v[2].color.a = a11;
            v[3].color.a = a01;
            int *ix = &g_ov_i[quads * 6];
            int b = quads * 4;
            ix[0] = b; ix[1] = b + 1; ix[2] = b + 2;
            ix[3] = b; ix[4] = b + 2; ix[5] = b + 3;
            quads++;
        }
    }
    if (quads > 0) {
        SDL_RenderGeometry(r, NULL, g_ov_v, quads * 4, g_ov_i, quads * 6);
        g_ov_draws++;
    }
    SDL_SetRenderDrawBlendMode(r, prev);
}

void Fog_RenderOverlay(const GameWorld *world, TAK_Platform *plat) {
    overlay_draw(world, plat, 0x78);
}

void Fog_RenderShroud(const GameWorld *world, TAK_Platform *plat) {
    overlay_draw(world, plat, 0);
}

/* Ours, for mods (D-045): whoever a sight jammer does not jam sees a haze
 * on its ground, so it reads as a mechanic and not as a fog bug. Whoever
 * it jams sees the fog alone. */
int Fog_JamHazes(const GameWorld *world, FogHaze *out, int max) {
    if (!world || !world->cfg.line_of_sight) return 0;
    int viewer = Fog_Viewer(), n = 0, count = 0;
    const Unit *units = Units_GetActive(&count);
    for (int i = 0; i < count && n < max; i++) {
        const Unit *j = &units[i];
        const UnitDef *d = Units_GetDef((int)j->def_idx);
        if (!d || d->sight_jam_distance <= 0 || !Unit_JamsNow(j, d)) continue;
        if (viewer > 0 && Units_PlayersAreEnemies(viewer, (int)j->player_id))
            continue;
        out[n].x = j->world_x;
        out[n].y = j->world_y;
        out[n].radius = d->sight_jam_distance;
        n++;
    }
    return n;
}

/* Thin over the ground, thicker at the rim so the edge reads. */
float Fog_HazeAlpha(float t) {
    if (t >= 1.0f) return 0.0f;
    if (t >= FOG_HAZE_RIM_PEAK)
        return 0.34f * (1.0f - t) / (1.0f - FOG_HAZE_RIM_PEAK);
    if (t >= FOG_HAZE_RIM_IN)
        return 0.16f + 0.18f * (t - FOG_HAZE_RIM_IN) / (FOG_HAZE_RIM_PEAK - FOG_HAZE_RIM_IN);
    return 0.16f;
}

#define FOG_HAZE_SEGS 64
#define FOG_HAZE_RINGS 3

void Fog_RenderJamHaze(const GameWorld *world, TAK_Platform *plat) {
    if (!world || !plat || !plat->renderer) return;
    FogHaze hz[FOG_HAZE_MAX];
    int n = Fog_JamHazes(world, hz, FOG_HAZE_MAX);
    if (n <= 0) return;
    static const float rings[FOG_HAZE_RINGS] = { FOG_HAZE_RIM_IN, FOG_HAZE_RIM_PEAK, 1.0f };
    /* A centre and the rings. The overlay's buffers count in quads, four
     * verts and six indices each. */
    int verts = 1 + FOG_HAZE_SEGS * FOG_HAZE_RINGS;
    int tris = FOG_HAZE_SEGS * (2 * FOG_HAZE_RINGS - 1);
    if (!overlay_room(verts / 4 + tris / 2 + 1)) return;
    SDL_Renderer *r = plat->renderer;
    SDL_BlendMode prev;
    SDL_GetRenderDrawBlendMode(r, &prev);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    const SDL_Color tint = { FOG_HAZE_R, FOG_HAZE_G, FOG_HAZE_B, 0 };
    for (int h = 0; h < n; h++) {
        float cx = (float)(hz[h].x - world->cam_x);
        float cy = (float)(hz[h].y - world->cam_y - TAK_FOG_LIFT_PX);
        float rad = (float)hz[h].radius;
        if (cx + rad < 0.0f || cy + rad < 0.0f ||
            cx - rad > (float)world->viewport_w ||
            cy - rad > (float)world->viewport_h) continue;
        SDL_Vertex *c = &g_ov_v[0];
        c->position.x = cx;
        c->position.y = cy;
        c->color = tint;
        c->color.a = (Uint8)(Fog_HazeAlpha(0.0f) * 255.0f);
        c->tex_coord.x = 0.0f;
        c->tex_coord.y = 0.0f;
        for (int k = 0; k < FOG_HAZE_RINGS; k++) {
            for (int s = 0; s < FOG_HAZE_SEGS; s++) {
                float ang = (float)s / (float)FOG_HAZE_SEGS * 6.2831853f;
                SDL_Vertex *v = &g_ov_v[1 + k * FOG_HAZE_SEGS + s];
                v->position.x = cx + tak_cosf(ang) * rad * rings[k];
                v->position.y = cy + tak_sinf(ang) * rad * rings[k];
                v->color = tint;
                v->color.a = (Uint8)(Fog_HazeAlpha(rings[k]) * 255.0f);
                v->tex_coord.x = 0.0f;
                v->tex_coord.y = 0.0f;
            }
        }
        int ni = 0;
        for (int s = 0; s < FOG_HAZE_SEGS; s++) {
            g_ov_i[ni++] = 0;
            g_ov_i[ni++] = 1 + s;
            g_ov_i[ni++] = 1 + (s + 1) % FOG_HAZE_SEGS;
        }
        for (int k = 0; k + 1 < FOG_HAZE_RINGS; k++) {
            for (int s = 0; s < FOG_HAZE_SEGS; s++) {
                int s1 = (s + 1) % FOG_HAZE_SEGS;
                int a0 = 1 + k * FOG_HAZE_SEGS + s, a1 = 1 + k * FOG_HAZE_SEGS + s1;
                int b0 = a0 + FOG_HAZE_SEGS, b1 = a1 + FOG_HAZE_SEGS;
                g_ov_i[ni++] = a0; g_ov_i[ni++] = b0; g_ov_i[ni++] = b1;
                g_ov_i[ni++] = a0; g_ov_i[ni++] = b1; g_ov_i[ni++] = a1;
            }
        }
        SDL_RenderGeometry(r, NULL, g_ov_v, verts, g_ov_i, ni);
    }
    SDL_SetRenderDrawBlendMode(r, prev);
}
