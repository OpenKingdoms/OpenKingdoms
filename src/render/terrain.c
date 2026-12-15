/*
 * terrain.c -- TAK terrain renderer (Phase B2).
 *
 * Draws the map as a grid of 64x64-pixel "blocks". Each block picks
 * a 64x64 sub-region out of a 512x512 chunk texture (the JPG files
 * in terrain.hpi). See docs/TERRAIN_GUIDE.md + the legacy
 * UnitManager_UpdateAll for the empirical basis of this layout.
 *
 * Graphics design:
 *   - Chunk textures are deduplicated. A map like Ground War has 6400
 *     blocks but only ~100 unique chunks; we upload each JPG once.
 *   - Per-block entries store a 16-bit chunk_idx into the dedup table,
 *     keeping the array at 4 bytes/block (cache-friendly).
 *   - Textures use SDL_TEXTUREACCESS_STATIC (upload once, sample many).
 *   - Per-frame render loop culls to the visible block rectangle and
 *     issues one SDL_RenderCopy per block. ~500 draw calls on a 1080p
 *     viewport — well within GPU budget. No CPU-side blitting.
 *   - Chunk loading is budgeted across Loading_Tick frames so the
 *     progress bar stays smooth on big maps.
 */

#include "tak_terrain.h"
#include "tak_rules.h"
#include "tak_gpu.h"
#include "tak_types.h"
#include "tak_hpi.h"
#include "tak_jpg.h"
#include "tak_memory.h"
#include "tak_world.h"
#include "tak_features.h"
#include "tak_trig.h"

#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── chunk-id dedup helpers ──────────────────────────────────────────
 *
 * Build a sorted unique chunk_id array via qsort. O(N log N) where N
 * is total blocks (~6400 for GW, ~74000 for CASTLE). Runs once at
 * init, not in any hot path. */

static int uint32_cmp(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/* Binary-search the sorted chunks[] table. Returns index or -1. */
static int find_chunk_idx(const TerrainChunkEntry *chunks, int n,
                           uint32_t chunk_id) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if      (chunks[mid].chunk_id < chunk_id) lo = mid + 1;
        else if (chunks[mid].chunk_id > chunk_id) hi = mid;
        else return mid;
    }
    return -1;
}

/* ── Init / Free ─────────────────────────────────────────────────── */

TerrainGrid *TerrainGrid_Init(const TNTFile *tnt) {
    if (!tnt || !tnt->block_chunk_ids || !tnt->block_tex_x || !tnt->block_tex_y)
        return NULL;
    if (tnt->blocks_w <= 0 || tnt->blocks_h <= 0) return NULL;

    TerrainGrid *g = (TerrainGrid *)tak_malloc(sizeof(TerrainGrid));
    if (!g) return NULL;
    memset(g, 0, sizeof(*g));
    g->blocks_w = tnt->blocks_w;
    g->blocks_h = tnt->blocks_h;

    size_t n = (size_t)g->blocks_w * (size_t)g->blocks_h;
    g->blocks = (TerrainBlock *)tak_malloc(n * sizeof(TerrainBlock));
    if (!g->blocks) { tak_free(g); return NULL; }

    /* Build sorted unique chunk_id list. Temporary scratch, freed
     * after we compress it into g->chunks[]. */
    uint32_t *scratch = (uint32_t *)tak_malloc(n * sizeof(uint32_t));
    if (!scratch) { tak_free(g->blocks); tak_free(g); return NULL; }
    memcpy(scratch, tnt->block_chunk_ids, n * sizeof(uint32_t));
    qsort(scratch, n, sizeof(uint32_t), uint32_cmp);

    /* Compact: write one entry per distinct chunk_id. */
    size_t uniq = 0;
    for (size_t i = 0; i < n; i++) {
        if (uniq == 0 || scratch[i] != scratch[uniq - 1]) {
            scratch[uniq++] = scratch[i];
        }
    }

    g->chunk_count = (int)uniq;
    g->chunks = (TerrainChunkEntry *)tak_malloc(uniq * sizeof(TerrainChunkEntry));
    if (!g->chunks) {
        tak_free(scratch); tak_free(g->blocks); tak_free(g);
        return NULL;
    }
    for (size_t i = 0; i < uniq; i++) {
        g->chunks[i].chunk_id = scratch[i];
        g->chunks[i].tex_w    = 0;
        g->chunks[i].tex_h    = 0;
        g->chunks[i].tex      = NULL;
    }
    tak_free(scratch);

    /* Diagnostic: report max tex_x/tex_y so anomalous maps (values
     * beyond what a typical chunk contains) show up in the log. The
     * renderer itself always samples 32-px sub-blocks per the
     * decomp invariant; these values are informational only. */
    uint8_t max_tx = 0, max_ty = 0;
    for (size_t i = 0; i < n; i++) {
        if (tnt->block_tex_x[i] > max_tx) max_tx = tnt->block_tex_x[i];
        if (tnt->block_tex_y[i] > max_ty) max_ty = tnt->block_tex_y[i];
    }

    /* Pre-resolve every block's chunk_idx. After this pass the render
     * loop never needs to hash/search — just g->chunks[block.chunk_idx]. */
    if (uniq > 0xFFFF) {
        /* Paranoia: chunk_idx is uint16. Max practical map is CASTLE
         * with ~1156 unique chunks; anything over 65535 means either
         * a corrupt TNT or a map format we don't support. */
        fprintf(stderr, "TerrainGrid_Init: %zu distinct chunks exceeds uint16\n", uniq);
        tak_free(g->chunks); tak_free(g->blocks); tak_free(g);
        return NULL;
    }
    for (size_t i = 0; i < n; i++) {
        int idx = find_chunk_idx(g->chunks, g->chunk_count,
                                  tnt->block_chunk_ids[i]);
        g->blocks[i].chunk_idx = (uint16_t)(idx >= 0 ? idx : 0);
        g->blocks[i].tex_x     = tnt->block_tex_x[i];
        g->blocks[i].tex_y     = tnt->block_tex_y[i];
    }

    fprintf(stderr, "TerrainGrid_Init: %d x %d blocks, %d unique chunks, "
                    "max tex=(%u,%u)\n",
            g->blocks_w, g->blocks_h, g->chunk_count,
            (unsigned)max_tx, (unsigned)max_ty);
    return g;
}

void TerrainGrid_Free(TerrainGrid *grid, TAK_Platform *plat) {
    if (!grid) return;
    if (grid->chunks) {
        for (int i = 0; i < grid->chunk_count; i++) {
            if (grid->chunks[i].tex) {
                GPU_FreeTexture(plat, grid->chunks[i].tex);
                grid->chunks[i].tex = NULL;
            }
        }
        tak_free(grid->chunks);
    }
    if (grid->blocks) tak_free(grid->blocks);
    tak_free(grid);
}

/* ── Per-chunk load ─────────────────────────────────────────────── */

int TerrainGrid_LoadChunk(TerrainGrid *grid, int chunk_idx, TAK_Platform *plat) {
    if (!grid || !plat || !grid->chunks) return -1;
    if (chunk_idx < 0 || chunk_idx >= grid->chunk_count) return -1;
    TerrainChunkEntry *e = &grid->chunks[chunk_idx];
    if (e->tex) return 0;  /* idempotent */

    char path[64];
    snprintf(path, sizeof(path), "terrain/%08x.jpg", e->chunk_id);

    void    *jpg_bytes = NULL;
    uint32_t jpg_size  = 0;
    if (VFS_ReadFile(path, &jpg_bytes, &jpg_size) != 0) {
        fprintf(stderr, "Terrain: VFS_ReadFile failed for %s\n", path);
        return -1;
    }

    uint32_t *pixels = NULL;
    int w = 0, h = 0;
    int rc = JPG_DecodeRGBA((const uint8_t *)jpg_bytes, (size_t)jpg_size,
                             &pixels, &w, &h);
    tak_free(jpg_bytes);
    if (rc != 0 || !pixels) {
        fprintf(stderr, "Terrain: JPG_DecodeRGBA failed for %s\n", path);
        return -1;
    }

    e->tex = GPU_UploadRGBA(plat, pixels, w, h);
    tak_free(pixels);
    if (!e->tex) {
        fprintf(stderr, "Terrain: GPU_UploadRGBA failed for %s\n", path);
        return -1;
    }
    e->tex_w = w;
    e->tex_h = h;
    /* Log any non-standard chunk size. Most maps use 512×512 chunks
     * uniformly; seeing 256 or 1024 means this map mixes sizes and
     * the invariant sub-block render is doing heavy lifting. */
    if (w != 512 || h != 512) {
        fprintf(stderr, "Terrain: chunk %08x is %dx%d (non-standard)\n",
                e->chunk_id, w, h);
    }
    return 0;
}

/* ── Per-frame render ───────────────────────────────────────────── */

/* Per the legacy engine (section_w >> 5 logic), a chunk is always
 * divided into 32-pixel sub-blocks regardless of chunk size. A 256×256
 * chunk has 8×8 sub-blocks, a 512×512 chunk has 16×16, a 1024×1024
 * chunk has 32×32. Block-to-chunk sampling is always at this 32-px
 * granularity, and tex_x / tex_y directly index into it:
 *     src = (tex_x * 32, tex_y * 32, 32, 32)
 * This invariant is map-independent — works for any shipped map and
 * any mix of chunk sizes on a single map. */
#define TAK_SUB_CHUNK_PX   32
#define TAK_BLOCK_MAP_PX   32   /* 2 tiles × 16 px/tile */

#define TAK_TILE_WORLD_PX  16

int Terrain_SampleHeight(const struct GameWorld *world,
                         int32_t world_x, int32_t world_y) {
    if (!world) return 0;
    const TNTFile *t = &world->tnt;
    if (!t->heightmap || t->height_w <= 1 || t->height_h <= 1) return 0;
    if (world_x < 0) world_x = 0;
    if (world_y < 0) world_y = 0;
    int max_x = (t->height_w - 1) * TAK_TILE_WORLD_PX - 1;
    int max_y = (t->height_h - 1) * TAK_TILE_WORLD_PX - 1;
    if (world_x > max_x) world_x = max_x;
    if (world_y > max_y) world_y = max_y;

    int tx = (int)(world_x / TAK_TILE_WORLD_PX);
    int tz = (int)(world_y / TAK_TILE_WORLD_PX);
    int fx = (int)(world_x % TAK_TILE_WORLD_PX);
    int fz = (int)(world_y % TAK_TILE_WORLD_PX);
    if (tx >= t->height_w - 1) tx = t->height_w - 2;
    if (tz >= t->height_h - 1) tz = t->height_h - 2;

    const uint8_t *hm = t->heightmap;
    int stride = t->height_w;
    /* Raw map elevation — no display bias (see tnt.c). Callers that
     * compare against sidedata waterheight use these units directly. */
    int h00 = (int)hm[tz * stride + tx];
    int h10 = (int)hm[tz * stride + tx + 1];
    int h01 = (int)hm[(tz + 1) * stride + tx];
    int h11 = (int)hm[(tz + 1) * stride + tx + 1];
    int hx0 = h00 + ((h10 - h00) * fx) / TAK_TILE_WORLD_PX;
    int hx1 = h01 + ((h11 - h01) * fx) / TAK_TILE_WORLD_PX;
    return hx0 + ((hx1 - hx0) * fz) / TAK_TILE_WORLD_PX;
}


/* A cell's height byte, the one its top edge draws lifted by. */
static int border_cell_height(const TNTFile *t, int cx, int cz) {
    if (!t->heightmap || cx >= t->height_w || cz >= t->height_h) return 0;
    return t->heightmap[(size_t)cz * (size_t)t->height_w + (size_t)cx];
}

/* Where a row's top edge draws down the screen, the cell's height lifting
 * it by half (legacy:224680, legacy:224700). */
static int border_row_top(const TNTFile *t, int cx, int cz) {
    return cz * 16 - (border_cell_height(t, cx, cz) >> 1);
}

void Terrain_BorderRows(const struct GameWorld *world, int cx, int *top, int *end) {
    *top = *end = 0;
    if (!world) return;
    const TNTFile *t = &world->tnt;
    const int wc = t->width_tiles, hc = t->height_tiles;
    if (wc <= 0 || hc <= 0 || cx < 0 || cx >= wc) return;
    if (!World_BorderClosed(world)) { *end = hc; return; }
    /* The last two columns are closed whole (legacy:224662-224673). */
    if (cx >= wc - 2) return;
    /* From the top, each row that draws above the map (legacy:224675-224692). */
    int r = 0;
    while (r < hc && border_row_top(t, cx, r) < 0) r++;
    *top = r;
    /* From the bottom, the row above each one whose top edge draws past the
     * camera's south stop (legacy:224694-224714). */
    const int play_h = hc * 16 - TAK_MAP_BORDER_SOUTH_PX;
    r = hc - 1;
    while (r > 0 && border_row_top(t, cx, r) > play_h) r--;
    *end = r < hc - 1 ? r : hc;
    if (*end < *top) *end = *top;
}

int Terrain_IsBorderCell(const struct GameWorld *world, int cx, int cz) {
    if (!world || !World_BorderClosed(world)) return 0;
    const TNTFile *t = &world->tnt;
    if (t->width_tiles <= 0 || cx < 0 || cz < 0 || cx >= t->width_tiles ||
        cz >= t->height_tiles) return 0;
    int top, end;
    Terrain_BorderRows(world, cx, &top, &end);
    /* The south run never marks the last row itself. */
    return cz < top || (cz >= end && cz < t->height_tiles - 1) ||
           cx >= t->width_tiles - 2;
}

/* A cell the map itself marks impassable (0xFFFC in the feature layer)
 * blocks every mover like a blocking feature (legacy:225023, :219659), and
 * so does the border the original closes after loading (legacy:224660-224714). */
static int map_marks_impassable(const struct GameWorld *world,
                                int32_t world_x, int32_t world_y) {
    const TNTFile *t = &world->tnt;
    if (world_x < 0 || world_y < 0) return 0;
    int cx = (int)(world_x / 16), cz = (int)(world_y / 16);
    if (cx >= t->width_tiles || cz >= t->height_tiles) return 0;
    /* Only the edge cells can be border, the rest skip the walk. */
    if (cx >= t->width_tiles - 2 || cz < 8 || cz >= t->height_tiles - 10) {
        if (Terrain_IsBorderCell(world, cx, cz)) return 1;
    }
    if (!t->feature_layer) return 0;
    return t->feature_layer[cz * t->width_tiles + cx] == TNT_CELL_IMPASSABLE;
}

int Terrain_SlopeAllows(const struct GameWorld *world,
                        int32_t world_x, int32_t world_y,
                        int max_slope) {
    if (!world) return 0;
    if (world_x < 0 || world_y < 0 ||
        world_x >= world->map_pixels_w || world_y >= world->map_pixels_h)
        return 0;
    if (max_slope <= 0) max_slope = 12;

    /* Per-cell corner-delta slope test: the cell containing the point
     * is impassable when its four corner heights span more than
     * max_slope. Mirrors the legacy per-cell validity check
     * (legacy:219149-219165, corner extrema vs maxslope) —
     * the previous bilinear centre-vs-neighbour comparison under-
     * rejected saddle cells whose corners disagree. */
    const TNTFile *t = &world->tnt;
    if (t->heightmap && t->height_w > 1 && t->height_h > 1) {
        int tx = (int)(world_x / 16);
        int tz = (int)(world_y / 16);
        if (tx >= t->height_w - 1) tx = t->height_w - 2;
        if (tz >= t->height_h - 1) tz = t->height_h - 2;
        const uint8_t *hm = t->heightmap;
        int stride = t->height_w;
        int h00 = hm[tz * stride + tx];
        int h10 = hm[tz * stride + tx + 1];
        int h01 = hm[(tz + 1) * stride + tx];
        int h11 = hm[(tz + 1) * stride + tx + 1];
        int hmin = h00, hmax = h00;
        if (h10 < hmin) hmin = h10;
        if (h10 > hmax) hmax = h10;
        if (h01 < hmin) hmin = h01;
        if (h01 > hmax) hmax = h01;
        if (h11 < hmin) hmin = h11;
        if (h11 > hmax) hmax = h11;
        if (hmax - hmin > max_slope) return 0;
    }
    return 1;
}

static uint64_t g_feature_tests;
uint64_t Terrain_DebugFeatureTests(void) { return g_feature_tests; }

/* The blocking features of one area, a byte per 16 px tile. */
#define BLOCK_SCOPE_MAX_TILES 160
static struct {
    const struct GameWorld *world;
    int     tx0, tz0, tw, th;
    uint8_t blocked[BLOCK_SCOPE_MAX_TILES * BLOCK_SCOPE_MAX_TILES];
} g_block_scope;

void Terrain_BlockingBegin(const struct GameWorld *world,
                           int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    g_block_scope.world = NULL;
    if (!world || x1 < x0 || y1 < y0) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    int tx0 = (int)(x0 / 16), tz0 = (int)(y0 / 16);
    int tw = (int)(x1 / 16) - tx0 + 1, th = (int)(y1 / 16) - tz0 + 1;
    if (tw > BLOCK_SCOPE_MAX_TILES) tw = BLOCK_SCOPE_MAX_TILES;
    if (th > BLOCK_SCOPE_MAX_TILES) th = BLOCK_SCOPE_MAX_TILES;
    if (tw <= 0 || th <= 0) return;
    memset(g_block_scope.blocked, 0, (size_t)tw * (size_t)th);
    if (world->features) {
        g_feature_tests += (uint64_t)world->feature_count;
        for (int i = 0; i < world->feature_count; i++) {
            if (!Features_InstanceBlocks(world, i)) continue;
            int fp_x, fp_z;
            Features_InstanceFootprint(world, i, &fp_x, &fp_z);
            int fx0 = (int)world->features[i].tile_x - tx0;
            int fz0 = (int)world->features[i].tile_z - tz0;
            for (int z = fz0 < 0 ? 0 : fz0; z < fz0 + fp_z && z < th; z++)
                for (int x = fx0 < 0 ? 0 : fx0; x < fx0 + fp_x && x < tw; x++)
                    g_block_scope.blocked[z * tw + x] = 1;
        }
    }
    g_block_scope.tx0 = tx0;
    g_block_scope.tz0 = tz0;
    g_block_scope.tw = tw;
    g_block_scope.th = th;
    g_block_scope.world = world;
}

void Terrain_BlockingEnd(void) { g_block_scope.world = NULL; }

/* The blocking features of the whole map, a byte per 16 px tile. Derived
 * from the list, so neither saved nor hashed. */
static struct {
    const struct GameWorld *world;
    const void *src;
    int      count, remastered, map_w, map_h;
    int      tw, th;
    size_t   cap;
    uint8_t *blocked;
    int      no_memory;   /* the loop answers until the grid is dropped */
} g_walk;

/* Tiles [x0, x1) by [z0, z1) of the grid take again from the list. */
static void walk_stamp(const struct GameWorld *world, int x0, int z0, int x1, int z1) {
    for (int z = z0; z < z1; z++)
        memset(&g_walk.blocked[(size_t)z * g_walk.tw + x0], 0, (size_t)(x1 - x0));
    g_feature_tests += (uint64_t)world->feature_count;
    for (int i = 0; i < world->feature_count; i++) {
        if (!Features_InstanceBlocks(world, i)) continue;
        int fp_x, fp_z;
        Features_InstanceFootprint(world, i, &fp_x, &fp_z);
        int fx0 = (int)world->features[i].tile_x;
        int fz0 = (int)world->features[i].tile_z;
        int ax = fx0 > x0 ? fx0 : x0, bx = fx0 + fp_x < x1 ? fx0 + fp_x : x1;
        int az = fz0 > z0 ? fz0 : z0, bz = fz0 + fp_z < z1 ? fz0 + fp_z : z1;
        for (int z = az; z < bz; z++)
            for (int x = ax; x < bx; x++)
                g_walk.blocked[(size_t)z * g_walk.tw + x] = 1;
    }
}

static int walk_keyed(const struct GameWorld *world) {
    return g_walk.world == world &&
           g_walk.remastered == TAK_Rules_On(&world->cfg, TAK_ENH_REMASTERED) &&
           g_walk.map_w == world->map_pixels_w && g_walk.map_h == world->map_pixels_h;
}

static int walk_ready(const struct GameWorld *world) {
    if (walk_keyed(world) && g_walk.src == (const void *)world->features &&
        g_walk.count == world->feature_count)
        return 1;
    g_walk.world = NULL;
    if (g_walk.no_memory) return 0;
    int tw = (world->map_pixels_w + 15) / 16, th = (world->map_pixels_h + 15) / 16;
    if (tw <= 0 || th <= 0) return 0;
    size_t n = (size_t)tw * (size_t)th;
    if (n > g_walk.cap) {
        tak_free(g_walk.blocked);
        g_walk.blocked = (uint8_t *)tak_malloc(n);
        g_walk.cap = g_walk.blocked ? n : 0;
        g_walk.no_memory = !g_walk.blocked;
        if (!g_walk.blocked) return 0;
    }
    g_walk.tw = tw;
    g_walk.th = th;
    walk_stamp(world, 0, 0, tw, th);
    g_walk.src = world->features;
    g_walk.count = world->feature_count;
    g_walk.remastered = TAK_Rules_On(&world->cfg, TAK_ENH_REMASTERED);
    g_walk.map_w = world->map_pixels_w;
    g_walk.map_h = world->map_pixels_h;
    g_walk.world = world;
    return 1;
}

void Terrain_FeaturesChanged(const struct GameWorld *world,
                             const void *was_src, int was_count,
                             int tx0, int tz0, int tx1, int tz1) {
    if (!world || g_walk.world != world) return;
    /* Patched only from the very list it was stamped from. */
    if (!walk_keyed(world) || g_walk.src != was_src || g_walk.count != was_count) {
        g_walk.world = NULL;
        return;
    }
    g_walk.src = world->features;
    g_walk.count = world->feature_count;
    if (tx0 < 0) tx0 = 0;
    if (tz0 < 0) tz0 = 0;
    if (tx1 >= g_walk.tw) tx1 = g_walk.tw - 1;
    if (tz1 >= g_walk.th) tz1 = g_walk.th - 1;
    if (tx0 <= tx1 && tz0 <= tz1) walk_stamp(world, tx0, tz0, tx1 + 1, tz1 + 1);
}

void Terrain_FeaturesReplaced(void) {
    g_walk.world = NULL;
    tak_free(g_walk.blocked);
    g_walk.blocked = NULL;
    g_walk.cap = 0;
    g_walk.no_memory = 0;
}

int Terrain_IsWalkable(const struct GameWorld *world,
                       int32_t world_x, int32_t world_y,
                       int max_slope) {
    if (!Terrain_SlopeAllows(world, world_x, world_y, max_slope)) return 0;
    if (map_marks_impassable(world, world_x, world_y)) return 0;

    /* Past the slope test the point is on the map, so a tile index is
     * a plain division. */
    if (g_block_scope.world == world) {
        int tx = (int)(world_x / 16) - g_block_scope.tx0;
        int tz = (int)(world_y / 16) - g_block_scope.tz0;
        if (tx >= 0 && tz >= 0 && tx < g_block_scope.tw && tz < g_block_scope.th)
            return !g_block_scope.blocked[tz * g_block_scope.tw + tx];
    }
    if (world->features && world->feature_count > 0 && walk_ready(world))
        return !g_walk.blocked[(size_t)(world_y / 16) * (size_t)g_walk.tw +
                               (size_t)(world_x / 16)];
    if (world->features && world->feature_count > 0) {
        g_feature_tests += (uint64_t)world->feature_count;
        for (int i = 0; i < world->feature_count; i++) {
            if (!Features_InstanceBlocks(world, i)) continue;
            int fp_x, fp_z;
            Features_InstanceFootprint(world, i, &fp_x, &fp_z);
            int32_t x0 = (int32_t)world->features[i].tile_x * 16;
            int32_t y0 = (int32_t)world->features[i].tile_z * 16;
            int32_t x1 = x0 + fp_x * 16;
            int32_t y1 = y0 + fp_z * 16;
            if (world_x >= x0 && world_x < x1 && world_y >= y0 && world_y < y1)
                return 0;
        }
    }
    return 1;
}

void Terrain_WalkableTiles(const struct GameWorld *world, int max_slope,
                           uint8_t *out, int tw, int th) {
    Terrain_WalkableTilesRect(world, max_slope, out, tw, th, 0, 0, tw - 1, th - 1);
}

void Terrain_WalkableTilesRect(const struct GameWorld *world, int max_slope,
                               uint8_t *out, int tw, int th,
                               int x0, int y0, int x1, int y1) {
    if (!world || !out || tw <= 0 || th <= 0) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= tw) x1 = tw - 1;
    if (y1 >= th) y1 = th - 1;
    if (x0 > x1 || y0 > y1) return;
    for (int ty = y0; ty <= y1; ty++) {
        for (int tx = x0; tx <= x1; tx++) {
            int32_t x = tx * 16 + 8, y = ty * 16 + 8;
            out[ty * tw + tx] = (uint8_t)(
                Terrain_SlopeAllows(world, x, y, max_slope) &&
                !map_marks_impassable(world, x, y));
        }
    }
    if (!world->features) return;
    for (int i = 0; i < world->feature_count; i++) {
        g_feature_tests++;
        if (!Features_InstanceBlocks(world, i)) continue;
        int fp_x, fp_z;
        Features_InstanceFootprint(world, i, &fp_x, &fp_z);
        int fx0 = (int)world->features[i].tile_x;
        int fy0 = (int)world->features[i].tile_z;
        int ty0 = fy0 > y0 ? fy0 : y0, tx0 = fx0 > x0 ? fx0 : x0;
        for (int ty = ty0; ty < fy0 + fp_z && ty <= y1; ty++) {
            for (int tx = tx0; tx < fx0 + fp_x && tx <= x1; tx++) {
                out[ty * tw + tx] = 0;
            }
        }
    }
}

/* ── Water ─────────────────────────────────────────────────────────
 *
 * A tile with a corner under the sea draws at 0.75, then again tinted by
 * a grey per corner and added (docs/notes/2026-09-04-rendering-visuals.md,
 * "Terrain and water", legacy:225818). The grey's shape is fitted to grabs
 * of the original: a rate of 0.12 to 0.2 Hz and its third harmonic, both
 * scaled by depth over the sea level, on render time. */
#define WATER_BASE_GREY   0xC0
#define WATER_SHORE_GREY  60.0
#define WATER_AMPLITUDE   11.5
#define WATER_MEAN_DROP   0.4         /* deep water averages darker, per unit of d */
#define WATER_RATE_LO     0.122
#define WATER_RATE_SPAN   0.077
#define WATER_FUND_LO     0.8
#define WATER_FUND_SPAN   2.34
#define WATER_MAX_QUADS   4096        /* a run's indices stay within uint16 */

static uint32_t water_hash(uint32_t x, uint32_t z, uint32_t salt) {
    uint32_t h = x * 0x8DA6B343u ^ z * 0xD8163841u ^ salt * 0xCB1AB31Fu;
    h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
    return h;
}

static double water_unit(uint32_t x, uint32_t z, uint32_t salt) {
    return (double)(water_hash(x, z, salt) >> 8) / (double)(1u << 24);
}

/* A corner's depth below the sea, 0 at or above it. Corners are every
 * other height cell, the edge row and column repeated. */
static int water_depth(const struct GameWorld *world, int cx, int cz) {
    const TNTFile *t = &world->tnt;
    if (!t->heightmap || t->height_w <= 0 || t->height_h <= 0) return 0;
    if (cx >= t->height_w) cx = t->height_w - 1;
    if (cz >= t->height_h) cz = t->height_h - 1;
    int d = world->water_height - t->heightmap[(size_t)cz * t->height_w + cx];
    return d > 0 ? d : 0;
}

static uint8_t water_grey(const struct GameWorld *world, int cx, int cz, double seconds) {
    int depth = water_depth(world, cx, cz);
    if (depth <= 0) return (uint8_t)WATER_SHORE_GREY;
    const double two_pi = 6.283185307179586;
    double d     = WATER_AMPLITUDE * depth / world->water_height;
    double rate  = WATER_RATE_LO + WATER_RATE_SPAN * water_unit(cx, cz, 1);
    double fund  = WATER_FUND_LO + WATER_FUND_SPAN * water_unit(cx, cz, 2);
    double turns = rate * seconds;
    double p     = two_pi * (turns - floor(turns));
    double c = WATER_SHORE_GREY - WATER_MEAN_DROP * d
             + d * (fund * tak_sinf((float)(p + two_pi * water_unit(cx, cz, 3)))
                    + tak_sinf((float)(3.0 * p + two_pi * water_unit(cx, cz, 4))));
    return (uint8_t)(c < 0.0 ? 0.0 : c > 255.0 ? 255.0 : c + 0.5);
}

typedef struct WaterQuad { int chunk_idx, bx, by; } WaterQuad;

static int water_quad_cmp(const void *a, const void *b) {
    const WaterQuad *qa = (const WaterQuad *)a, *qb = (const WaterQuad *)b;
    return qa->chunk_idx - qb->chunk_idx;
}

#define WATER_MAX_VISIBLE 16384       /* a 4K window shows about 8300 tiles */
static WaterQuad  g_water_quads[WATER_MAX_VISIBLE];
static float      g_water_xy[WATER_MAX_QUADS * 8];
static float      g_water_uv[WATER_MAX_QUADS * 8];
static uint32_t   g_water_base[WATER_MAX_QUADS * 4];
static uint32_t   g_water_grey[WATER_MAX_QUADS * 4];
static uint16_t   g_water_idx[WATER_MAX_QUADS * 6];

static uint32_t water_rgba(uint8_t v) {
    SDL_Color c = { v, v, v, 255 };
    uint32_t out;
    memcpy(&out, &c, sizeof out);
    return out;
}

/* Draws one chunk's run of water tiles: the base pass, then the tinted
 * pass added over it. */
static void water_draw_run(const struct GameWorld *world, TAK_Platform *plat,
                           const WaterQuad *q, int n, double seconds) {
    const TerrainChunkEntry *ce = &world->grid->chunks[q[0].chunk_idx];
    const uint32_t base = water_rgba(WATER_BASE_GREY);
    for (int i = 0; i < n; i++) {
        const TerrainBlock *b = &world->grid->blocks[q[i].by * world->grid->blocks_w + q[i].bx];
        float x0 = (float)(q[i].bx * TAK_BLOCK_MAP_PX - world->cam_x);
        float y0 = (float)(q[i].by * TAK_BLOCK_MAP_PX - world->cam_y);
        float x1 = x0 + TAK_BLOCK_MAP_PX, y1 = y0 + TAK_BLOCK_MAP_PX;
        float u0 = (float)(b->tex_x * TAK_SUB_CHUNK_PX) / (float)ce->tex_w;
        float v0 = (float)(b->tex_y * TAK_SUB_CHUNK_PX) / (float)ce->tex_h;
        float u1 = u0 + (float)TAK_SUB_CHUNK_PX / (float)ce->tex_w;
        float v1 = v0 + (float)TAK_SUB_CHUNK_PX / (float)ce->tex_h;
        const float xy[8] = { x0, y0, x1, y0, x1, y1, x0, y1 };
        const float uv[8] = { u0, v0, u1, v0, u1, v1, u0, v1 };
        memcpy(&g_water_xy[i * 8], xy, sizeof xy);
        memcpy(&g_water_uv[i * 8], uv, sizeof uv);
        int cx = q[i].bx * 2, cz = q[i].by * 2;
        g_water_grey[i * 4 + 0] = water_rgba(water_grey(world, cx,     cz,     seconds));
        g_water_grey[i * 4 + 1] = water_rgba(water_grey(world, cx + 2, cz,     seconds));
        g_water_grey[i * 4 + 2] = water_rgba(water_grey(world, cx + 2, cz + 2, seconds));
        g_water_grey[i * 4 + 3] = water_rgba(water_grey(world, cx,     cz + 2, seconds));
        for (int k = 0; k < 4; k++) g_water_base[i * 4 + k] = base;
        const uint16_t v = (uint16_t)(i * 4);
        const uint16_t idx[6] = { v, (uint16_t)(v + 1), (uint16_t)(v + 2),
                                  v, (uint16_t)(v + 2), (uint16_t)(v + 3) };
        memcpy(&g_water_idx[i * 6], idx, sizeof idx);
    }
    GPU_Texture *tex = ce->tex;
    GPU_DrawGeometryRaw(plat, tex, g_water_xy, g_water_base, g_water_uv, n * 4, g_water_idx, n * 6);
    GPU_SetTextureBlend(tex, GPU_BLEND_ADD);
    GPU_DrawGeometryRaw(plat, tex, g_water_xy, g_water_grey, g_water_uv, n * 4, g_water_idx, n * 6);
    GPU_SetTextureBlend(tex, GPU_BLEND_NONE);
}

/* The original's software path draws no water pass, so neither does the
 * software renderer. */
static int water_drawn(const struct GameWorld *world, TAK_Platform *plat) {
    SDL_RendererInfo info;
    if (world->water_height <= 0 || !world->tnt.heightmap) return 0;
    if (SDL_GetRendererInfo(plat->renderer, &info) != 0) return 0;
    return (info.flags & SDL_RENDERER_SOFTWARE) == 0;
}

static int water_block(const struct GameWorld *world, int bx, int by) {
    int cx = bx * 2, cz = by * 2;
    return water_depth(world, cx, cz) > 0 || water_depth(world, cx + 2, cz) > 0 ||
           water_depth(world, cx, cz + 2) > 0 || water_depth(world, cx + 2, cz + 2) > 0;
}

void Terrain_Render(const struct GameWorld *world, TAK_Platform *plat, uint32_t clock_ms) {
    if (!world || !plat) return;
    const TerrainGrid *g = world->grid;
    if (!g || !g->blocks || !g->chunks) return;
    const int water = water_drawn(world, plat);
    int water_n = 0;

    const int32_t cam_x      = world->cam_x;
    const int32_t cam_y      = world->cam_y;
    const int     viewport_w = world->viewport_w;
    const int     viewport_h = world->viewport_h;
    const int     blocks_w   = g->blocks_w;
    const int     blocks_h   = g->blocks_h;

    /* Viewport culling in block coords. */
    int first_bx = (int)(cam_x / TAK_BLOCK_MAP_PX);
    int first_by = (int)(cam_y / TAK_BLOCK_MAP_PX);
    int last_bx  = (int)((cam_x + viewport_w - 1) / TAK_BLOCK_MAP_PX);
    int last_by  = (int)((cam_y + viewport_h - 1) / TAK_BLOCK_MAP_PX);
    if (first_bx < 0)          first_bx = 0;
    if (first_by < 0)          first_by = 0;
    if (last_bx  >= blocks_w)  last_bx  = blocks_w - 1;
    if (last_by  >= blocks_h)  last_by  = blocks_h - 1;

    for (int by = first_by; by <= last_by; by++) {
        for (int bx = first_bx; bx <= last_bx; bx++) {
            const TerrainBlock *b = &g->blocks[by * blocks_w + bx];
            const TerrainChunkEntry *ce = &g->chunks[b->chunk_idx];
            if (!ce->tex) continue;

            int sx = b->tex_x * TAK_SUB_CHUNK_PX;
            int sy = b->tex_y * TAK_SUB_CHUNK_PX;

            /* Out-of-bounds guard: if the TNT's tex_x overflows this
             * specific chunk's texture (e.g. 256×256 chunk with a
             * block using tex_x=8), skip rather than sample garbage.
             * In practice this never fires on shipped maps. */
            if (sx + TAK_SUB_CHUNK_PX > ce->tex_w) continue;
            if (sy + TAK_SUB_CHUNK_PX > ce->tex_h) continue;

            if (water && water_n < WATER_MAX_VISIBLE && water_block(world, bx, by)) {
                g_water_quads[water_n++] = (WaterQuad){ b->chunk_idx, bx, by };
                continue;
            }

            SDL_Rect src = { sx, sy, TAK_SUB_CHUNK_PX, TAK_SUB_CHUNK_PX };
            SDL_Rect dst = {
                bx * TAK_BLOCK_MAP_PX - (int)cam_x,
                by * TAK_BLOCK_MAP_PX - (int)cam_y,
                TAK_BLOCK_MAP_PX,
                TAK_BLOCK_MAP_PX,
            };
            GPU_DrawToWindow(plat, ce->tex, &src, &dst);
        }
    }
    if (water_n == 0) return;
    qsort(g_water_quads, (size_t)water_n, sizeof *g_water_quads, water_quad_cmp);
    const double seconds = clock_ms / 1000.0;
    for (int i = 0; i < water_n;) {
        int n = 1;
        while (i + n < water_n && n < WATER_MAX_QUADS &&
               g_water_quads[i + n].chunk_idx == g_water_quads[i].chunk_idx) n++;
        water_draw_run(world, plat, &g_water_quads[i], n, seconds);
        i += n;
    }
}
