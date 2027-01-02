/*
 * view3d.c -- the 3D view, see tak_view3d.h.
 *
 * Terrain is a mesh at the heightmap's resolution, chunked the way the
 * classic renderer chunks its textures so every block samples the same
 * 32 pixel square of the same chunk image. Units and model features
 * come from the model store and are posed by the same piece state the
 * classic view poses them by. Sprite features stand up as billboards.
 * Water is a translucent plane at the map's water line. The camera is
 * tak_camera3d.h and every GL call is behind tak_gl3d.h.
 */

#include "tak_view3d.h"
#include "tak_settings.h"
#include "tak_gl3d.h"
#include "tak_model_store.h"
#include "tak_obj3d.h"
#include "tak_camera3d.h"
#include "tak_world.h"
#include "tak_terrain.h"
#include "tak_unit.h"
#include "tak_hud.h"
#include "tak_keybinds.h"
#include "tak_features.h"
#include "tak_fog.h"
#include "tak_fog_mist.h"
#include "tak_sides.h"
#include "tak_hpi.h"
#include "tak_jpg.h"
#include "tak_memory.h"
#include "tak_util.h"

#include <SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define V3_PI 3.14159265358979323846f

/* Block and tile geometry, the same numbers terrain.c draws by. */
#define V3_BLOCK_PX     32
#define V3_TILE_PX      16
#define V3_SUB_CHUNK_PX 32

/* Blocks per terrain mesh: nine vertices each under a 16 bit index. */
#define V3_BLOCKS_PER_MESH 7000
#define V3_REGION_BLOCKS   16
#define V3_MAX_MESHES      64

/* A sprite's pixel height stands up this much taller than it is wide,
 * since the classic view drew it foreshortened by the tilt. */
#define V3_SPRITE_RISE 1.6f

#define V3_FOG_REFRESH_FRAMES 6
#define V3_FPS_WINDOW 300

typedef struct TerrainSeg {
    int   mesh;
    int   first_index;
    int   index_count;
    int   chunk;
    float centre[3];
    float radius;
} TerrainSeg;

typedef struct SpriteTex {
    const FeatureDef *fd;
    GL3D_Texture *tex;
    int w, h, off_x, off_y;
} SpriteTex;

typedef struct BlockRef {
    int chunk, region, bx, by;
} BlockRef;

static struct {
    int ready;
    int inited_gl;
    TAK_Platform *plat;
    Camera3D cam;
    int32_t synced_cam_x, synced_cam_y;
    SDL_Rect viewport;
    float light[3];

    /* Terrain, built for one world's grid. */
    const GameWorld *built_for;
    const TerrainGrid *built_grid;
    int built_models;   /* the game folder's models were on */
    GL3D_Mesh *meshes[V3_MAX_MESHES];
    int mesh_count;
    TerrainSeg *segs;
    int seg_count;
    GL3D_Texture **chunk_tex;
    int chunk_count;
    float map_w, map_h;
    /* The play area the camera keeps to, the map less its border, and each
     * column's open rows, top to end less one. */
    float play_w, play_h;
    int16_t *col_top, *col_end;
    int cols, rows;

    /* Fog lookup. */
    GL3D_Texture *fog_tex, *mist_tile;
    const TakSideInfo *mist_side;
    uint8_t *fog_bytes;
    int fog_w, fog_h;
    int fog_age;

    SpriteTex sprites[256];
    int sprite_count;

    /* Streamed geometry for water, billboards and rings. */
    float *stream_v;
    uint16_t *stream_i;
    int stream_vcap, stream_icap;

    /* Middle drag state and timing. */
    int last_mx, last_my, dragging;
    double render_ms_sum;
    int render_frames;
    double render_ms_last_avg;
    int render_frames_last;
    double window_t0;
    double fps_last;
    UnitNodeXform xforms[UNIT_MESH_MAX_NODES];
    float node_rows[UNIT_MESH_MAX_NODES * 12];
    uint8_t node_hidden[UNIT_MESH_MAX_NODES];
} v;

static View3DDrawCounts s_counts;
static void free_seq_tex(void);

/* ── Helpers ──────────────────────────────────────────────────────── */

static float ground_height(void *ctx, float x, float z) {
    const GameWorld *w = (const GameWorld *)ctx;
    return (float)Terrain_SampleHeight(w, (int32_t)x, (int32_t)z);
}

static int ensure_stream(int verts, int indices) {
    if (verts > v.stream_vcap) {
        int cap = v.stream_vcap ? v.stream_vcap : 1024;
        while (cap < verts) cap *= 2;
        float *nv = (float *)tak_malloc(sizeof(float) * 9 * (size_t)cap);
        if (!nv) return -1;
        if (v.stream_v) tak_free(v.stream_v);
        v.stream_v = nv;
        v.stream_vcap = cap;
    }
    if (indices > v.stream_icap) {
        int cap = v.stream_icap ? v.stream_icap : 2048;
        while (cap < indices) cap *= 2;
        uint16_t *ni = (uint16_t *)tak_malloc(sizeof(uint16_t) * (size_t)cap);
        if (!ni) return -1;
        if (v.stream_i) tak_free(v.stream_i);
        v.stream_i = ni;
        v.stream_icap = cap;
    }
    return 0;
}

static void put_vert(float *o, float x, float y, float z, float u, float t,
                     float r, float g, float b, float a) {
    o[0] = x; o[1] = y; o[2] = z; o[3] = u; o[4] = t;
    o[5] = r; o[6] = g; o[7] = b; o[8] = a;
}

/* Sync the classic camera to the free camera's target, so the minimap
 * and the return to the classic view both land on the same spot. */
static void write_classic_cam(GameWorld *world) {
    if (!world) return;
    int32_t cx = (int32_t)v.cam.target_x - world->viewport_w / 2;
    int32_t cy = (int32_t)v.cam.target_z - world->viewport_h / 2;
    int32_t max_x = World_CamMaxX(world);
    int32_t max_y = World_CamMaxY(world);
    if (cx < 0) cx = 0; else if (cx > max_x) cx = max_x;
    if (cy < 0) cy = 0; else if (cy > max_y) cy = max_y;
    world->cam_x = cx;
    world->cam_y = cy;
    v.synced_cam_x = cx;
    v.synced_cam_y = cy;
}

static void retarget_from_classic(const GameWorld *world, int say) {
    v.cam.target_x = (float)(world->cam_x + world->viewport_w / 2);
    v.cam.target_z = (float)(world->cam_y + world->viewport_h / 2);
    v.synced_cam_x = world->cam_x;
    v.synced_cam_y = world->cam_y;
    if (say) fprintf(stderr, "View3D: camera over (%.0f, %.0f)\n", v.cam.target_x, v.cam.target_z);
}

/* ── Terrain build ────────────────────────────────────────────────── */

static void free_terrain(void) {
    for (int i = 0; i < v.mesh_count; i++) GL3D_FreeMesh(v.meshes[i]);
    v.mesh_count = 0;
    if (v.segs) { tak_free(v.segs); v.segs = NULL; }
    v.seg_count = 0;
    if (v.chunk_tex) {
        for (int i = 0; i < v.chunk_count; i++) GL3D_FreeTexture(v.chunk_tex[i]);
        tak_free(v.chunk_tex);
        v.chunk_tex = NULL;
    }
    v.chunk_count = 0;
    tak_free(v.col_top);
    tak_free(v.col_end);
    v.col_top = v.col_end = NULL;
    v.cols = v.rows = 0;
    if (v.mist_tile) { GL3D_FreeTexture(v.mist_tile); v.mist_tile = NULL; }
    v.mist_side = NULL;
    if (v.fog_tex) { GL3D_FreeTexture(v.fog_tex); v.fog_tex = NULL; }
    if (v.fog_bytes) { tak_free(v.fog_bytes); v.fog_bytes = NULL; }
    v.fog_w = v.fog_h = 0;
    for (int i = 0; i < v.sprite_count; i++) GL3D_FreeTexture(v.sprites[i].tex);
    v.sprite_count = 0;
    free_seq_tex();
    v.built_for = NULL;
    v.built_grid = NULL;
}

static int block_cmp(const void *a, const void *b) {
    const BlockRef *x = (const BlockRef *)a, *y = (const BlockRef *)b;
    if (x->region != y->region) return x->region - y->region;
    if (x->chunk != y->chunk) return x->chunk - y->chunk;
    if (x->by != y->by) return x->by - y->by;
    return x->bx - y->bx;
}

/* The chunk images decoded again into textures of our own, with
 * mipmaps, so the classic renderer's textures are never touched. */
static void load_chunk_textures(const TerrainGrid *g) {
    v.chunk_count = g->chunk_count;
    v.chunk_tex = (GL3D_Texture **)tak_malloc(sizeof(GL3D_Texture *) * (size_t)g->chunk_count);
    if (!v.chunk_tex) { v.chunk_count = 0; return; }
    memset(v.chunk_tex, 0, sizeof(GL3D_Texture *) * (size_t)g->chunk_count);
    for (int i = 0; i < g->chunk_count; i++) {
        char path[64];
        snprintf(path, sizeof(path), "terrain/%08x.jpg", g->chunks[i].chunk_id);
        void *bytes = NULL;
        uint32_t size = 0;
        if (VFS_ReadFile(path, &bytes, &size) != 0) continue;
        uint32_t *pixels = NULL;
        int w = 0, h = 0;
        int rc = JPG_DecodeRGBA((const uint8_t *)bytes, (size_t)size, &pixels, &w, &h);
        tak_free(bytes);
        if (rc != 0 || !pixels) continue;
        v.chunk_tex[i] = GL3D_UploadTextureRGBA(pixels, w, h, 1, 1);
        tak_free(pixels);
    }
}

static float height_at_tile(const TNTFile *t, int tx, int tz) {
    if (tx < 0) tx = 0;
    if (tz < 0) tz = 0;
    if (tx > t->height_w - 1) tx = t->height_w - 1;
    if (tz > t->height_h - 1) tz = t->height_h - 1;
    return (float)t->heightmap[tz * t->height_w + tx];
}

/* A cell the view leaves undrawn: the border, and the last row it cuts off. */
static int v3_hidden(int cx, int cz) {
    if (!v.col_top || cx < 0 || cx >= v.cols) return 0;
    return cz < v.col_top[cx] || cz >= v.col_end[cx];
}

static int build_terrain(const GameWorld *world) {
    const TerrainGrid *g = world->grid;
    const TNTFile *t = &world->tnt;
    if (!g || !g->blocks || !g->chunks || !t->heightmap) return -1;
    v.map_w = (float)world->map_pixels_w;
    v.map_h = (float)world->map_pixels_h;
    v.play_w = (float)World_PlayW(world);
    v.play_h = (float)World_PlayH(world);
    v.cols = t->width_tiles;
    v.rows = t->height_tiles;
    v.col_top = (int16_t *)tak_malloc(sizeof(int16_t) * (size_t)(v.cols > 0 ? v.cols : 1));
    v.col_end = (int16_t *)tak_malloc(sizeof(int16_t) * (size_t)(v.cols > 0 ? v.cols : 1));
    if (!v.col_top || !v.col_end) return -1;
    for (int cx = 0; cx < v.cols; cx++) {
        int top = 0, end = 0;
        Terrain_BorderRows(world, cx, &top, &end);
        v.col_top[cx] = (int16_t)top;
        v.col_end[cx] = (int16_t)end;
    }
    load_chunk_textures(g);

    const int bw = g->blocks_w, bh = g->blocks_h;
    const int n = bw * bh;
    BlockRef *refs = (BlockRef *)tak_malloc(sizeof(BlockRef) * (size_t)n);
    if (!refs) return -1;
    const int regions_w = (bw + V3_REGION_BLOCKS - 1) / V3_REGION_BLOCKS;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            BlockRef *r = &refs[by * bw + bx];
            r->chunk = g->blocks[by * bw + bx].chunk_idx;
            r->region = (by / V3_REGION_BLOCKS) * regions_w + bx / V3_REGION_BLOCKS;
            r->bx = bx;
            r->by = by;
        }
    }
    qsort(refs, (size_t)n, sizeof(BlockRef), block_cmp);

    /* Worst case one segment per block, trimmed after. */
    v.segs = (TerrainSeg *)tak_malloc(sizeof(TerrainSeg) * (size_t)n);
    float *verts = (float *)tak_malloc(sizeof(float) * 8 * 9 * (size_t)V3_BLOCKS_PER_MESH);
    uint16_t *idx = (uint16_t *)tak_malloc(sizeof(uint16_t) * 24 * (size_t)V3_BLOCKS_PER_MESH);
    if (!v.segs || !verts || !idx) {
        if (verts) tak_free(verts);
        if (idx) tak_free(idx);
        tak_free(refs);
        return -1;
    }

    int mesh_blocks = 0;
    int i = 0;
    while (i < n) {
        /* One run of blocks sharing a region and a chunk. */
        int j = i;
        while (j < n && refs[j].region == refs[i].region && refs[j].chunk == refs[i].chunk) j++;
        int k = i;
        while (k < j) {
            if (mesh_blocks >= V3_BLOCKS_PER_MESH || v.mesh_count >= V3_MAX_MESHES) {
                if (v.mesh_count >= V3_MAX_MESHES) break;
                v.meshes[v.mesh_count++] = GL3D_UploadMesh(GL3D_LAYOUT_TERRAIN, verts,
                                                           mesh_blocks * 9, idx, mesh_blocks * 24);
                mesh_blocks = 0;
            }
            int room = V3_BLOCKS_PER_MESH - mesh_blocks;
            int take = j - k;
            if (take > room) take = room;
            TerrainSeg *seg = &v.segs[v.seg_count++];
            seg->mesh = v.mesh_count;
            seg->first_index = mesh_blocks * 24;
            seg->index_count = take * 24;
            seg->chunk = refs[k].chunk;
            float minx = 1e30f, minz = 1e30f, miny = 1e30f;
            float maxx = -1e30f, maxz = -1e30f, maxy = -1e30f;
            const TerrainChunkEntry *ce = &g->chunks[refs[k].chunk];
            float tex_w = ce->tex_w > 0 ? (float)ce->tex_w : 512.0f;
            float tex_h = ce->tex_h > 0 ? (float)ce->tex_h : 512.0f;
            for (int q = 0; q < take; q++) {
                const BlockRef *r = &refs[k + q];
                const TerrainBlock *b = &g->blocks[r->by * bw + r->bx];
                /* Half a texel in from the sub square's edge, so the
                 * filter never reads the neighbouring square. */
                float u0 = ((float)b->tex_x * V3_SUB_CHUNK_PX + 0.5f) / tex_w;
                float u1 = ((float)b->tex_x * V3_SUB_CHUNK_PX + V3_SUB_CHUNK_PX - 0.5f) / tex_w;
                float t0 = ((float)b->tex_y * V3_SUB_CHUNK_PX + 0.5f) / tex_h;
                float t1 = ((float)b->tex_y * V3_SUB_CHUNK_PX + V3_SUB_CHUNK_PX - 0.5f) / tex_h;
                int base = (mesh_blocks + q) * 9;
                for (int gz = 0; gz < 3; gz++) {
                    for (int gx = 0; gx < 3; gx++) {
                        int tx = r->bx * 2 + gx, tz = r->by * 2 + gz;
                        float x = (float)(tx * V3_TILE_PX);
                        float z = (float)(tz * V3_TILE_PX);
                        float y = height_at_tile(t, tx, tz);
                        float dx = (height_at_tile(t, tx + 1, tz) - height_at_tile(t, tx - 1, tz)) / (2.0f * V3_TILE_PX);
                        float dz = (height_at_tile(t, tx, tz + 1) - height_at_tile(t, tx, tz - 1)) / (2.0f * V3_TILE_PX);
                        float nx = -dx, ny = 1.0f, nz = -dz;
                        float len = sqrtf(nx * nx + ny * ny + nz * nz);
                        nx /= len; ny /= len; nz /= len;
                        float *o = verts + (size_t)(base + gz * 3 + gx) * 8;
                        o[0] = x; o[1] = y; o[2] = z;
                        o[3] = nx; o[4] = ny; o[5] = nz;
                        o[6] = u0 + (u1 - u0) * (float)gx * 0.5f;
                        o[7] = t0 + (t1 - t0) * (float)gz * 0.5f;
                        if (x < minx) minx = x; if (x > maxx) maxx = x;
                        if (y < miny) miny = y; if (y > maxy) maxy = y;
                        if (z < minz) minz = z; if (z > maxz) maxz = z;
                    }
                }
                uint16_t *o = idx + (size_t)(mesh_blocks + q) * 24;
                int w = 0;
                for (int gz = 0; gz < 2; gz++) {
                    for (int gx = 0; gx < 2; gx++) {
                        uint16_t a = (uint16_t)(base + gz * 3 + gx);
                        uint16_t bb = (uint16_t)(a + 1);
                        uint16_t c = (uint16_t)(a + 3);
                        uint16_t d = (uint16_t)(a + 4);
                        /* The border reads as past the map's edge. */
                        if (v3_hidden(r->bx * 2 + gx, r->by * 2 + gz)) bb = c = d = a;
                        o[w++] = a; o[w++] = c; o[w++] = bb;
                        o[w++] = bb; o[w++] = c; o[w++] = d;
                    }
                }
            }
            seg->centre[0] = (minx + maxx) * 0.5f;
            seg->centre[1] = (miny + maxy) * 0.5f;
            seg->centre[2] = (minz + maxz) * 0.5f;
            float ex = (maxx - minx) * 0.5f, ey = (maxy - miny) * 0.5f, ez = (maxz - minz) * 0.5f;
            seg->radius = sqrtf(ex * ex + ey * ey + ez * ez);
            mesh_blocks += take;
            k += take;
        }
        i = j;
    }
    if (mesh_blocks > 0 && v.mesh_count < V3_MAX_MESHES) {
        v.meshes[v.mesh_count++] = GL3D_UploadMesh(GL3D_LAYOUT_TERRAIN, verts,
                                                   mesh_blocks * 9, idx, mesh_blocks * 24);
    }
    tak_free(verts);
    tak_free(idx);
    tak_free(refs);

    if (world->fog_w > 0 && world->fog_h > 0) {
        v.fog_w = world->fog_w;
        v.fog_h = world->fog_h;
        v.fog_bytes = (uint8_t *)tak_malloc((size_t)v.fog_w * (size_t)v.fog_h);
        if (v.fog_bytes) {
            memset(v.fog_bytes, 255, (size_t)v.fog_w * (size_t)v.fog_h);
            v.fog_tex = GL3D_UploadTextureGrey(v.fog_bytes, v.fog_w, v.fog_h);
        }
        v.fog_age = V3_FOG_REFRESH_FRAMES;
    }
    v.built_for = world;
    v.built_grid = g;
    v.built_models = Obj3D_GameFolderModels();
    fprintf(stderr, "View3D: terrain %d blocks, %d meshes, %d runs, %d chunk textures\n",
            n, v.mesh_count, v.seg_count, v.chunk_count);
    return 0;
}

/* Only the UV offsets and blend weights animate. Upload once per side. */
static void set_mist(const GameWorld *world) {
    if (!v.fog_tex || !world->cfg.line_of_sight || !Settings_GetInt(TAK_SETTING_FOG_MIST, 1)) {
        GL3D_SetMist(NULL, NULL);
        return;
    }
    int seat = Fog_Viewer() >= 1 ? Fog_Viewer() : Units_LocalPlayer();
    const TakSideInfo *side = Sides_Get(Units_PlayerSide(seat));
    if (side != v.mist_side || !v.mist_tile) {
        if (v.mist_tile) GL3D_FreeTexture(v.mist_tile);
        v.mist_tile = NULL;
        v.mist_side = side;
        uint32_t *tile = tak_malloc(FOG_MIST_SIZE * FOG_MIST_SIZE * sizeof(*tile));
        if (tile) {
            FogMist_FillTile(tile, side ? side->name : NULL);
            v.mist_tile = GL3D_UploadTextureRGBA(tile, FOG_MIST_SIZE, FOG_MIST_SIZE, 0, 1);
            tak_free(tile);
        }
    }
    FogMistFrame frame;
    FogMist_Frame(&frame, (uint32_t)((uint64_t)Units_SimTick() * 1000u / 60u),
                  side ? side->name : NULL, side ? side->fog_rgb : NULL);
    GL3D_SetMist(v.mist_tile, &frame);
}

static void refresh_fog(const GameWorld *world) {
    if (!v.fog_tex || !v.fog_bytes) return;
    if (++v.fog_age < V3_FOG_REFRESH_FRAMES) return;
    v.fog_age = 0;
    int cell = world->fog_cell_px > 0 ? world->fog_cell_px : 16;
    /* Each texel is the ground under it, read as the simulation places a
     * point on its height, so either sight rule shows as it is. */
    for (int fy = 0; fy < v.fog_h; fy++) {
        for (int fx = 0; fx < v.fog_w; fx++) {
            int32_t wx = fx * cell + cell / 2, wy = fy * cell + cell / 2;
            int s = Fog_GroundStateAt(world, Fog_Viewer(), wx, wy);
            uint8_t b = s == TAK_FOG_UNEXPLORED ? 0
                      : (Fog_ShowsGround(world, wx, wy) ? 255 : 128);
            v.fog_bytes[fy * v.fog_w + fx] = b;
        }
    }
    GL3D_UpdateTextureGrey(v.fog_tex, v.fog_bytes, v.fog_w, v.fog_h);
}

/* ── Models ───────────────────────────────────────────────────────── */

/* The classic renderer's model to map mapping (transform_unit_verts):
 * roll about the forward axis, pitch the nose, then yaw with the
 * handedness mirror, scale to pixels, and stand at the position. */
static void model_matrix(float out[16], float x, float y, float z,
                         float heading, float pitch, float roll, float scale) {
    const float ch = cosf(heading), sh = sinf(heading);
    const float cp = cosf(pitch),   sp = sinf(pitch);
    const float cr = cosf(roll),    sr = sinf(roll);
    for (int col = 0; col < 3; col++) {
        float mx = col == 0 ? 1.0f : 0.0f;
        float my = col == 1 ? 1.0f : 0.0f;
        float mz = col == 2 ? 1.0f : 0.0f;
        float ax = cr * mx - sr * my;
        float ay = sr * mx + cr * my;
        float by = cp * ay - sp * mz;
        float bz = sp * ay + cp * mz;
        float rx = -(ch * ax + sh * bz);
        float rz = -(sh * ax - ch * bz);
        out[col * 4 + 0] = rx * scale;
        out[col * 4 + 1] = by * scale;
        out[col * 4 + 2] = rz * scale;
        out[col * 4 + 3] = 0.0f;
    }
    out[12] = x; out[13] = y; out[14] = z; out[15] = 1.0f;
}

static void pack_rows(const UnitNodeXform *xf, int n) {
    for (int i = 0; i < n; i++) {
        float *r = v.node_rows + (size_t)i * 12;
        memcpy(r, xf[i].rot, sizeof(float) * 9);
        r[9] = xf[i].trans[0]; r[10] = xf[i].trans[1]; r[11] = xf[i].trans[2];
        v.node_hidden[i] = xf[i].hidden;
    }
}

/* `pieces` is the unit's piece state, one entry for each node of the
 * shipped model, `pieces_count` long. An artist's model takes each
 * entry through the name map the store built: a node named like a
 * shipped piece moves as that piece does, and the rest stand still. */
static CobPiece s_remap[UNIT_MESH_MAX_NODES];

/* Which nodes a draw takes: all of them, all but a building's flat
 * ground pieces, or those pieces alone, lifted onto the ground. */
enum { V3_PART_ALL = 0, V3_PART_STANDING, V3_PART_GROUND };

static void draw_model_part(const GpuModel *m, const CobPiece *pieces, int pieces_count,
                            int all_pieces, float x, float y, float z, float heading,
                            float pitch, float roll, float alpha, int part, float lift);

static void draw_model_at(const GpuModel *m, const CobPiece *pieces, int pieces_count,
                          int all_pieces, float x, float y, float z, float heading,
                          float pitch, float roll, float alpha) {
    draw_model_part(m, pieces, pieces_count, all_pieces, x, y, z, heading, pitch, roll,
                    alpha, V3_PART_ALL, 0.0f);
}

/* The ground as the terrain mesh draws it: each tile split from its
 * top right corner to its bottom left. */
static float drawn_height(const TNTFile *t, float x, float z) {
    float fx = x / V3_TILE_PX, fz = z / V3_TILE_PX;
    int tx = (int)floorf(fx), tz = (int)floorf(fz);
    float u = fx - (float)tx, w = fz - (float)tz;
    if (u + w <= 1.0f) {
        float a = height_at_tile(t, tx, tz);
        return a + u * (height_at_tile(t, tx + 1, tz) - a) +
               w * (height_at_tile(t, tx, tz + 1) - a);
    }
    float d = height_at_tile(t, tx + 1, tz + 1);
    return d + (1.0f - u) * (height_at_tile(t, tx, tz + 1) - d) +
           (1.0f - w) * (height_at_tile(t, tx + 1, tz) - d);
}

/* The most the ground stands over the ground pieces, anywhere and over
 * the footprint `rect` (x0, z0, x1, z1) alone. */
typedef struct GroundOver {
    float all, in;
    float rect[4];
} GroundOver;

static void ground_over(const TNTFile *t, float x, float y, float z, GroundOver *o) {
    float d = drawn_height(t, x, z) - y;
    if (d > o->all) o->all = d;
    if (d > o->in && x >= o->rect[0] - 0.01f && x <= o->rect[2] + 0.01f &&
        z >= o->rect[1] - 0.01f && z <= o->rect[3] + 0.01f) o->in = d;
}

/* The most the drawn ground rises over a triangle. The ground is planar
 * between tile columns, rows and diagonals, so the most lies at a corner,
 * an edge's crossing of one of those lines, or a tile corner inside. The
 * footprint's edges lie on tile lines, so the same points bound it. */
static void ground_over_triangle(const TNTFile *t, const float p[3][3], GroundOver *most) {
    for (int k = 0; k < 3; k++) {
        const float *a = p[k], *b = p[(k + 1) % 3];
        ground_over(t, a[0], a[1], a[2], most);
        for (int line = 0; line < 3; line++) {
            float sa = line == 0 ? a[0] : line == 1 ? a[2] : a[0] + a[2];
            float sb = line == 0 ? b[0] : line == 1 ? b[2] : b[0] + b[2];
            if (sa == sb) continue;
            float lo = (sa < sb ? sa : sb) / V3_TILE_PX, hi = (sa < sb ? sb : sa) / V3_TILE_PX;
            for (int i = (int)ceilf(lo); i <= (int)floorf(hi); i++) {
                float f = ((float)i * V3_TILE_PX - sa) / (sb - sa);
                ground_over(t, a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f,
                            a[2] + (b[2] - a[2]) * f, most);
            }
        }
    }
    float ux = p[1][0] - p[0][0], uz = p[1][2] - p[0][2];
    float vx = p[2][0] - p[0][0], vz = p[2][2] - p[0][2];
    float det = ux * vz - uz * vx;
    if (fabsf(det) < 1e-6f) return;
    float x0 = fminf(p[0][0], fminf(p[1][0], p[2][0]));
    float x1 = fmaxf(p[0][0], fmaxf(p[1][0], p[2][0]));
    float z0 = fminf(p[0][2], fminf(p[1][2], p[2][2]));
    float z1 = fmaxf(p[0][2], fmaxf(p[1][2], p[2][2]));
    for (int tz = (int)ceilf(z0 / V3_TILE_PX); tz <= (int)floorf(z1 / V3_TILE_PX); tz++)
        for (int tx = (int)ceilf(x0 / V3_TILE_PX); tx <= (int)floorf(x1 / V3_TILE_PX); tx++) {
            float rx = (float)(tx * V3_TILE_PX) - p[0][0];
            float rz = (float)(tz * V3_TILE_PX) - p[0][2];
            float b1 = (rx * vz - rz * vx) / det, b2 = (ux * rz - uz * rx) / det;
            if (b1 < 0.0f || b2 < 0.0f || b1 + b2 > 1.0f) continue;
            float y = p[0][1] + b1 * (p[1][1] - p[0][1]) + b2 * (p[2][1] - p[0][1]);
            ground_over(t, (float)(tx * V3_TILE_PX), y, (float)(tz * V3_TILE_PX), most);
        }
}

/* Most a pad's overhang past the footprint lifts it, in map pixels.
 * Past this it meets a bank and the terrain clips it. */
#define V3_OVERHANG_LIFT 8.0f

/* How far a building's ground pieces, posed in v.xforms and placed by
 * `mat`, move up to lie on the terrain drawn under them, half a pixel
 * clear, in map pixels: exactly over the footprint `rect`, and at most
 * V3_OVERHANG_LIFT more for any overhang. Negative where it falls. */
static float ground_lift(const GameWorld *world, const GpuModel *m, const float mat[16],
                         const float rect[4]) {
    const UnitMesh *mesh = m->mesh;
    int n = mesh->node_count;
    if (n > UNIT_MESH_MAX_NODES) n = UNIT_MESH_MAX_NODES;
    GroundOver most = { -1e30f, -1e30f, { rect[0], rect[1], rect[2], rect[3] } };
    for (int t = 0; t < mesh->tri_count; t++) {
        const uint16_t *ix = &mesh->indices[3 * t];
        int node = mesh->vert_node_idx[ix[0]];
        if (node >= n || !m->flat_node[node] || v.xforms[node].hidden) continue;
        float p[3][3];
        for (int k = 0; k < 3; k++) {
            const UnitNodeXform *q = &v.xforms[mesh->vert_node_idx[ix[k]]];
            const float *l = &mesh->positions[3 * ix[k]];
            float mp[3];
            for (int r = 0; r < 3; r++)
                mp[r] = q->rot[r * 3] * l[0] + q->rot[r * 3 + 1] * l[1] +
                        q->rot[r * 3 + 2] * l[2] + q->trans[r];
            for (int r = 0; r < 3; r++)
                p[k][r] = mat[r] * mp[0] + mat[4 + r] * mp[1] + mat[8 + r] * mp[2] + mat[12 + r];
        }
        ground_over_triangle(&world->tnt, p, &most);
    }
    if (most.all < -1e29f) return 0.0f;
    float cap = (most.in > -1e29f ? most.in : 0.0f) + V3_OVERHANG_LIFT;
    return (most.all < cap ? most.all : cap) + 0.5f;
}

/* Poses the model's nodes into v.xforms from a unit's piece state. */
static void pose_model(const GpuModel *m, const CobPiece *pieces, int pieces_count,
                       int all_pieces) {
    int n = m->mesh->node_count;
    if (n > UNIT_MESH_MAX_NODES) n = UNIT_MESH_MAX_NODES;
    if (m->from_gltf && pieces) {
        if (m->piece_src_count <= 0 || pieces_count < m->piece_src_count) {
            pieces = NULL;
        } else {
            memset(s_remap, 0, sizeof(CobPiece) * (size_t)n);
            for (int j = 0; j < n; j++) {
                int src = m->piece_src[j];
                if (src >= 0 && src < pieces_count) s_remap[j] = pieces[src];
            }
            pieces = s_remap;
        }
    }
    Units_ComposeNodeXforms(m->mesh, pieces, v.xforms, !all_pieces);
}

static void draw_model_part(const GpuModel *m, const CobPiece *pieces, int pieces_count,
                            int all_pieces, float x, float y, float z, float heading,
                            float pitch, float roll, float alpha, int part, float lift) {
    int n = m->mesh->node_count;
    if (n > UNIT_MESH_MAX_NODES) n = UNIT_MESH_MAX_NODES;
    pose_model(m, pieces, pieces_count, all_pieces);
    float mat[16];
    model_matrix(mat, x, y, z, heading, pitch, roll, Units_GetTAScale());
    if (part == V3_PART_GROUND) {
        const float up = lift / Units_GetTAScale();
        for (int i = 0; i < n; i++) {
            if (m->flat_node[i]) v.xforms[i].trans[1] += up;
            else v.xforms[i].hidden = 1;
        }
    } else if (part == V3_PART_STANDING) {
        for (int i = 0; i < n; i++)
            if (m->flat_node[i]) v.xforms[i].hidden = 1;
    }
    pack_rows(v.xforms, n);
    GL3D_DrawModel(m->gl, mat, v.node_rows, v.node_hidden, n,
                   m->batches, m->batch_count, alpha);
}

/* A building's ground piece lift, worked out once from the rest pose, so
 * neither the script's pose nor when the view first draws it moves its
 * pad, and kept while the model, site, facing and heading stay. */
typedef struct GroundLiftMemo {
    const GpuModel *m;
    int     def_idx, facing;
    int32_t x, y;
    float   heading;
    float   lift;
} GroundLiftMemo;

#define V3_LIFT_SLOTS 1024
static GroundLiftMemo s_lifts[V3_LIFT_SLOTS];
static GroundLiftMemo s_ghost_lift;

static void forget_ground_lifts(void) {
    memset(s_lifts, 0, sizeof(s_lifts));
    memset(&s_ghost_lift, 0, sizeof(s_ghost_lift));
}

static float memo_ground_lift(GroundLiftMemo *memo, const GameWorld *world,
                              const GpuModel *m, int def_idx, int facing, int32_t x,
                              int32_t y, float h, float heading, float pitch, float roll) {
    if (memo->m == m && memo->def_idx == def_idx && memo->facing == facing &&
        memo->x == x && memo->y == y && memo->heading == heading) return memo->lift;
    pose_model(m, NULL, 0, 0);
    float mat[16];
    model_matrix(mat, (float)x, h, (float)y, heading, pitch, roll, Units_GetTAScale());
    int fx = 1, fz = 1;
    Units_DefFootprint(def_idx, facing, &fx, &fz);
    int tx0 = (x - fx * 8) / V3_TILE_PX, tz0 = (y - fz * 8) / V3_TILE_PX;
    const float rect[4] = {
        (float)(tx0 * V3_TILE_PX), (float)(tz0 * V3_TILE_PX),
        (float)((tx0 + fx) * V3_TILE_PX), (float)((tz0 + fz) * V3_TILE_PX),
    };
    memo->m = m;
    memo->def_idx = def_idx;
    memo->facing = facing;
    memo->x = x;
    memo->y = y;
    memo->heading = heading;
    memo->lift = ground_lift(world, m, mat, rect);
    return memo->lift;
}

static float unit_ground_lift(const GameWorld *world, int handle, const Unit *u,
                              const GpuModel *m, float h) {
    return memo_ground_lift(&s_lifts[handle % V3_LIFT_SLOTS], world, m, u->def_idx, u->facing,
                            u->world_x, u->world_y, h, u->heading, u->pitch, Units_DrawRoll(u));
}

static struct {
    int     on;
    int     def_idx, color_idx;
    int32_t x, y;
    int     valid;
    int     facing;
    float   lift;   /* the last preview's ground piece lift, for tests */
} s_ghost;

void View3D_SetBuildGhost(int def_idx, int color_idx, int32_t world_x,
                          int32_t world_y, int valid, int facing) {
    s_ghost.on = 1;
    s_ghost.facing = facing;
    s_ghost.def_idx = def_idx;
    s_ghost.color_idx = color_idx;
    s_ghost.x = world_x;
    s_ghost.y = world_y;
    s_ghost.valid = valid;
}

/* The classic preview mixes the model's colours half way to green for
 * a site that will take it and red for one that will not, at 140 of
 * 255 (legacy:184168). The same here, in the scene. */
static void draw_build_ghost(const GameWorld *world) {
    if (!s_ghost.on) return;
    s_ghost.on = 0;
    const UnitDef *def = Units_GetDef(s_ghost.def_idx);
    if (!def) return;
    const GpuModel *m = ModelStore_Get(def->objectname, s_ghost.color_idx);
    if (!m) return;
    /* The cursor's ghost follows the pointer unsnapped, as the classic
     * view's does. */
    int32_t wx = s_ghost.x, wy = s_ghost.y;
    float h = Units_SiteHeight(world, s_ghost.def_idx, wx, wy);
    int n = 0;
    const CobPiece *pieces = Units_GhostPiecesFacing(s_ghost.def_idx, s_ghost.color_idx,
                                                     s_ghost.facing, &n);
    static const float ok[3]  = { 60.0f / 255.0f, 220.0f / 255.0f, 90.0f / 255.0f };
    static const float bad[3] = { 200.0f / 255.0f, 60.0f / 255.0f, 60.0f / 255.0f };
    const float heading = Units_BuildHeadingFacing(s_ghost.def_idx, s_ghost.facing);
    const int ground = View3D_GroundPiecesOf(def, m);
    GL3D_SetTint(s_ghost.valid ? ok : bad, 0.5f);
    s_ghost.lift = 0.0f;
    if (ground) {
        s_ghost.lift = memo_ground_lift(&s_ghost_lift, world, m, s_ghost.def_idx,
                                        s_ghost.facing, wx, wy, h, heading, 0.0f, 0.0f);
        GL3D_SetDepthWrite(0);
        draw_model_part(m, pieces, n, 0, (float)wx, h, (float)wy, heading, 0.0f, 0.0f,
                        140.0f / 255.0f, V3_PART_GROUND, s_ghost.lift);
        GL3D_SetDepthWrite(1);
        s_counts.ghost_grounds++;
    }
    draw_model_part(m, pieces, n, 0, (float)wx, h, (float)wy, heading, 0.0f, 0.0f,
                    140.0f / 255.0f, ground ? V3_PART_STANDING : V3_PART_ALL, 0.0f);
    GL3D_SetTint(NULL, 0.0f);
    s_counts.ghosts++;
}

/* A building's flat ground pieces: a build pad, a floor. A walking
 * unit's flat parts (a rug, a talon plate) and a floating building's
 * stay with it. */
int View3D_GroundPiecesOf(const UnitDef *def, const GpuModel *m) {
    return def && m && m->flat_count > 0 && !(def->max_velocity > 0.0f) &&
           !def->yard_floats;
}

/* Overwrites v.xforms on a miss, so never call it mid-frame. */
float View3D_DebugGroundLift(const GameWorld *world, int handle) {
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    if (!world || handle < 0 || handle >= count) return 0.0f;
    const Unit *u = &units[handle];
    const UnitDef *def = Units_GetDef(u->def_idx);
    const GpuModel *m = def ? ModelStore_Get(def->objectname, u->team_color_idx) : NULL;
    if (!View3D_GroundPiecesOf(def, m)) return 0.0f;
    float h = (float)Terrain_SampleHeight(world, u->world_x, u->world_y);
    return unit_ground_lift(world, handle, u, m, h);
}

void View3D_DebugForgetGroundLifts(void) { forget_ground_lifts(); }

float View3D_DebugGhostLift(void) { return s_ghost.lift; }

/* The Intangible Mass: the model flat in the mean of its side's build
 * colours, which the classic view's per pixel shimmer averages to. */
static void draw_mass(const GpuModel *m, const Unit *u, const UnitDef *def, float h,
                      int mass, int part, float lift) {
    const uint32_t *pal = Units_BuildPaletteRGBA(def->side);
    if (!pal) return;
    float rgb[3] = { 0.0f, 0.0f, 0.0f };
    for (int i = 0; i < 128; i++) {
        rgb[0] += (float)(pal[i] & 0xFFu);
        rgb[1] += (float)((pal[i] >> 8) & 0xFFu);
        rgb[2] += (float)((pal[i] >> 16) & 0xFFu);
    }
    for (int k = 0; k < 3; k++) rgb[k] /= 128.0f * 255.0f;
    GL3D_SetTint(rgb, 1.0f);
    draw_model_part(m, u->cob ? u->cob->pieces : NULL, u->cob ? u->cob->piece_count : 0, 0,
                    (float)u->world_x, h, (float)u->world_y, u->heading, u->pitch, Units_DrawRoll(u),
                    (float)mass / 255.0f, part, lift);
    GL3D_SetTint(NULL, 0.0f);
}

/* One entry per visible unit. The references last until the end of this
 * frame. Each pass keeps the original unit order, including ghosts. */
typedef struct SceneUnit {
    const Unit *unit;
    const UnitDef *def;
    const GpuModel *model;
    float ground, lift, height, alpha;
    int body, mass, part;
} SceneUnit;

typedef struct UnitPass {
    uint16_t index[TAK_MAX_UNITS];
    int count;
} UnitPass;

typedef struct UnitScene {
    SceneUnit visible[TAK_MAX_UNITS];
    UnitPass pads, solid, ghosts;
} UnitScene;

static UnitScene scene;

static void prepare_units(const GameWorld *world, const float planes[6][4]) {
    int count = 0, visible = 0;
    const Unit *units = Units_GetActive(&count);
    scene.pads.count = scene.solid.count = scene.ghosts.count = 0;
    for (int i = 0; i < count; i++) {
        const Unit *u = &units[i];
        if (u->alive != UNIT_ALIVE_ACTIVE && u->alive != UNIT_ALIVE_DYING) continue;
        const int body = Units_NanoframeBodyShown(u);
        const int mass = Units_IntangibleMassAlpha(u);
        if (!body && mass == 0) continue;
        if (!Units_IsVisibleToLocalPlayer(u)) continue;
        const UnitDef *def = Units_GetDef(u->def_idx);
        if (!def) continue;
        const GpuModel *m = ModelStore_Get(def->objectname, u->team_color_idx);
        if (!m) continue;

        /* A lifted pad and the structure above it can cross the frustum
         * independently. The pad uses terrain height without flight altitude. */
        float ground = (float)Terrain_SampleHeight(world, u->world_x, u->world_y);
        int split = View3D_GroundPiecesOf(def, m);
        float lift = split ? unit_ground_lift(world, i, u, m, ground) : 0.0f;
        float c[3] = { (float)u->world_x, ground + lift, (float)u->world_y };
        int pad = split && Camera3D_SphereInFrustum(planes, c, m->radius_px);
        float height = ground + Units_DrawnAlt(world, u);
        c[1] = height + m->height_px * 0.5f;
        int standing = Camera3D_SphereInFrustum(planes, c, m->radius_px);
        if (!pad && !standing) continue;

        int drawn_alpha = Units_DrawnAlpha(u);
        float alpha = (float)drawn_alpha / 255.0f;
        if (u->magic_death)
            alpha *= (float)u->magic_death_fade / (float)UNIT_MAGIC_DEATH_TICKS;
        SceneUnit *item = &scene.visible[visible];
        item->unit = u;
        item->def = def;
        item->model = m;
        item->ground = ground;
        item->lift = lift;
        item->height = height;
        item->alpha = alpha;
        item->body = body;
        item->mass = mass;
        item->part = split ? V3_PART_STANDING : V3_PART_ALL;
        if (pad) scene.pads.index[scene.pads.count++] = (uint16_t)visible;
        if (standing) {
            UnitPass *pass = drawn_alpha < 255 ? &scene.ghosts : &scene.solid;
            pass->index[pass->count++] = (uint16_t)visible;
        }
        visible++;
    }
}

static void draw_unit_pass(const UnitPass *pass, int pads) {
    if (pads) GL3D_SetDepthWrite(0);
    for (int i = 0; i < pass->count; i++) {
        const SceneUnit *item = &scene.visible[pass->index[i]];
        const Unit *u = item->unit;
        float h = pads ? item->ground : item->height;
        float lift = pads ? item->lift : 0.0f;
        int part = pads ? V3_PART_GROUND : item->part;
        /* A nanoframe with only mass still needs its front surface depth. */
        if (item->body || !pads) {
            if (!item->body) GL3D_SetColorWrite(0);
            draw_model_part(item->model, u->cob ? u->cob->pieces : NULL,
                            u->cob ? u->cob->piece_count : 0, 0,
                            (float)u->world_x, h, (float)u->world_y,
                            u->heading, u->pitch, Units_DrawRoll(u),
                            item->body ? item->alpha : 1.0f, part, lift);
            if (!item->body) GL3D_SetColorWrite(1);
        }
        if (item->mass > 0)
            draw_mass(item->model, u, item->def, h, item->mass, part, lift);
    }
    if (pads) GL3D_SetDepthWrite(1);
    else s_counts.units += pass->count;
}

static SpriteTex *sprite_for(const GameWorld *world, const FeatureDef *fd) {
    for (int i = 0; i < v.sprite_count; i++) {
        if (v.sprites[i].fd == fd) return v.sprites[i].tex ? &v.sprites[i] : NULL;
    }
    if (v.sprite_count >= (int)(sizeof(v.sprites) / sizeof(v.sprites[0]))) return NULL;
    SpriteTex *s = &v.sprites[v.sprite_count++];
    memset(s, 0, sizeof(*s));
    s->fd = fd;
    const uint32_t *pixels = NULL;
    if (Units_FeatureSpriteFrame(fd, world->features_rgba, 0, &pixels,
                                 &s->w, &s->h, &s->off_x, &s->off_y) <= 0 || !pixels)
        return NULL;
    s->tex = GL3D_UploadTextureRGBA(pixels, s->w, s->h, 1, 1);
    return s->tex ? s : NULL;
}

typedef struct Billboard {
    GL3D_Texture *tex;
    float x, z, top, bottom, off_x, w, shade;
    int flat;   /* a pad lies on the ground rather than standing up */
    float u0, u1, v0, v1;   /* the cell this frame lies in */
} Billboard;

static int billboard_cmp(const void *a, const void *b) {
    const Billboard *x = (const Billboard *)a, *y = (const Billboard *)b;
    return (x->tex > y->tex) - (x->tex < y->tex);
}

static void draw_billboards(const Billboard *bb, int n) {
    if (n <= 0 || ensure_stream(n * 4, n * 6) != 0) return;
    /* Billboards face the camera about the vertical. */
    float rx = cosf(v.cam.yaw), rz = -sinf(v.cam.yaw);
    int start = 0;
    while (start < n) {
        int end = start;
        while (end < n && bb[end].tex == bb[start].tex) end++;
        int nv = 0, ni = 0;
        for (int i = start; i < end; i++) {
            const Billboard *b = &bb[i];
            float *o = v.stream_v + (size_t)nv * 9;
            float s = b->shade;
            if (b->flat) {
                /* On the ground, north up, its foreshortened height
                 * stretched back out (legacy:197689). */
                float x0 = b->x - b->off_x, x1 = x0 + b->w;
                float z0 = b->z - (b->top - b->bottom) * 0.5f;
                float z1 = b->z + (b->top - b->bottom) * 0.5f;
                float y = b->bottom;
                put_vert(o + 0,  x0, y, z0, b->u0, b->v0, s, s, s, 1.0f);
                put_vert(o + 9,  x1, y, z0, b->u1, b->v0, s, s, s, 1.0f);
                put_vert(o + 18, x1, y, z1, b->u1, b->v1, s, s, s, 1.0f);
                put_vert(o + 27, x0, y, z1, b->u0, b->v1, s, s, s, 1.0f);
            } else {
                float lx = b->x - rx * b->off_x, lz = b->z - rz * b->off_x;
                float hx = b->x + rx * (b->w - b->off_x), hz = b->z + rz * (b->w - b->off_x);
                put_vert(o + 0,  lx, b->top, lz,    b->u0, b->v0, s, s, s, 1.0f);
                put_vert(o + 9,  hx, b->top, hz,    b->u1, b->v0, s, s, s, 1.0f);
                put_vert(o + 18, hx, b->bottom, hz, b->u1, b->v1, s, s, s, 1.0f);
                put_vert(o + 27, lx, b->bottom, lz, b->u0, b->v1, s, s, s, 1.0f);
            }
            uint16_t *q = v.stream_i + ni;
            q[0] = (uint16_t)nv; q[1] = (uint16_t)(nv + 1); q[2] = (uint16_t)(nv + 2);
            q[3] = (uint16_t)nv; q[4] = (uint16_t)(nv + 2); q[5] = (uint16_t)(nv + 3);
            nv += 4; ni += 6;
        }
        GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, bb[start].tex, 1, 0);
        start = end;
    }
}

/* A feature's death or burn sequence, or one of its flames, in one
 * texture: the frames in a grid of cells the size of the largest, at
 * most V3_SEQ_TEX_MAX a side. */
#define V3_SEQ_TEX_MAX 2048
typedef struct SeqTex {
    const FeatureDef *fd;
    int which;
    GL3D_Texture *tex;
    int frames, cols, cell_w, cell_h, tex_w, tex_h;
    int *w, *h, *ox, *oy;   /* one allocation, frames each */
} SeqTex;
static SeqTex s_seq_tex[96];
static int    s_seq_tex_count;

static void free_seq_tex(void) {
    for (int i = 0; i < s_seq_tex_count; i++) {
        if (s_seq_tex[i].tex) GL3D_FreeTexture(s_seq_tex[i].tex);
        if (s_seq_tex[i].w) tak_free(s_seq_tex[i].w);
    }
    memset(s_seq_tex, 0, sizeof(s_seq_tex));
    s_seq_tex_count = 0;
}

static const SeqTex *seq_tex_for(const GameWorld *world, const FeatureDef *fd, int which) {
    for (int i = 0; i < s_seq_tex_count; i++)
        if (s_seq_tex[i].fd == fd && s_seq_tex[i].which == which)
            return s_seq_tex[i].tex ? &s_seq_tex[i] : NULL;
    if (s_seq_tex_count >= (int)(sizeof(s_seq_tex) / sizeof(s_seq_tex[0]))) return NULL;
    SeqTex *s = &s_seq_tex[s_seq_tex_count++];
    memset(s, 0, sizeof(*s));
    s->fd = fd;
    s->which = which;
    int n = Units_FeatureSequenceFrame(fd, which, world->features_rgba, 0,
                                       NULL, NULL, NULL, NULL, NULL);
    if (n <= 0) return NULL;
    s->w = (int *)tak_calloc((size_t)n * 4, sizeof(int));
    const uint32_t **px = (const uint32_t **)tak_calloc((size_t)n, sizeof(*px));
    if (!s->w || !px) { tak_free(px); return NULL; }
    s->h = s->w + n;
    s->ox = s->h + n;
    s->oy = s->ox + n;
    int cw = 1, ch = 1;
    for (int f = 0; f < n; f++) {
        Units_FeatureSequenceFrame(fd, which, world->features_rgba, f, &px[f],
                                   &s->w[f], &s->h[f], &s->ox[f], &s->oy[f]);
        if (!px[f]) s->w[f] = s->h[f] = 0;
        if (s->w[f] > cw) cw = s->w[f];
        if (s->h[f] > ch) ch = s->h[f];
    }
    int cols = V3_SEQ_TEX_MAX / cw;
    if (cols < 1) cols = 1;
    if (cols > n) cols = n;
    int rows = (n + cols - 1) / cols;
    uint32_t *atlas = rows * ch <= V3_SEQ_TEX_MAX
        ? (uint32_t *)tak_calloc((size_t)cols * (size_t)cw * (size_t)rows * (size_t)ch,
                                 sizeof(uint32_t))
        : NULL;
    if (atlas) {
        size_t stride = (size_t)cols * (size_t)cw;
        for (int f = 0; f < n; f++) {
            if (!px[f]) continue;
            size_t at = (size_t)(f / cols) * (size_t)ch * stride +
                        (size_t)(f % cols) * (size_t)cw;
            for (int y = 0; y < s->h[f]; y++)
                memcpy(atlas + at + (size_t)y * stride, px[f] + (size_t)y * (size_t)s->w[f],
                       (size_t)s->w[f] * sizeof(uint32_t));
        }
        s->tex = GL3D_UploadTextureRGBA(atlas, cols * cw, rows * ch, 0, 1);
    }
    tak_free(atlas);
    tak_free(px);
    s->frames = n;
    s->cols = cols;
    s->cell_w = cw;
    s->cell_h = ch;
    s->tex_w = cols * cw;
    s->tex_h = rows * ch;
    return s->tex ? s : NULL;
}

/* A frame of a feature's art stood up where the feature is, anchored as
 * its idle picture is, and moved `toward` px on the way to the eye so a
 * flame stands before or behind it. */
static int put_feature_frame(Billboard *b, const SeqTex *s, int frame, float x,
                             float z, float h, float toward, float shade) {
    if (frame < 0) frame = 0;
    if (frame >= s->frames) frame = s->frames - 1;
    if (s->w[frame] <= 0 || s->h[frame] <= 0) return 0;
    int col = frame % s->cols, row = frame / s->cols;
    b->tex = s->tex;
    b->flat = 0;
    b->shade = shade;
    b->x = x + sinf(v.cam.yaw) * toward;
    b->z = z + cosf(v.cam.yaw) * toward;
    b->off_x = (float)s->ox[frame];
    b->w = (float)s->w[frame];
    b->top = h + (float)s->oy[frame] * V3_SPRITE_RISE;
    b->bottom = h - (float)(s->h[frame] - s->oy[frame]) * 0.5f;
    b->u0 = (float)(col * s->cell_w) / (float)s->tex_w;
    b->u1 = (float)(col * s->cell_w + s->w[frame]) / (float)s->tex_w;
    b->v0 = (float)(row * s->cell_h) / (float)s->tex_h;
    b->v1 = (float)(row * s->cell_h + s->h[frame]) / (float)s->tex_h;
    return 1;
}

/* A feature dying or burning shows the frame the simulation has reached
 * of its death or burn sequence, and while it burns its back flame
 * behind it and its front flame before it, as the classic view draws it
 * (legacy:211228-211240). Writes up to three billboards. */
static int feature_at_work(const GameWorld *world, const FeatureDef *fd,
                           const struct MapFeature *mf, int32_t wx, int32_t wy,
                           const float planes[6][4], Billboard *out) {
    int burning = mf->fx == FEATURE_FX_BURNING;
    const SeqTex *body = seq_tex_for(world, fd, burning ? UNITS_FEAT_SEQ_BURN
                                                        : UNITS_FEAT_SEQ_DIE);
    if (!body) return 0;
    float h = (float)Terrain_SampleHeight(world, wx, wy);
    float centre[3] = { (float)wx, h + (float)body->cell_h * 0.5f, (float)wy };
    if (!Camera3D_SphereInFrustum(planes, centre, (float)(body->cell_w + body->cell_h)))
        return 0;
    float shade = Fog_ShowsGround(world, wx, wy) ? 1.0f : 0.5f;
    int n = 0;
    if (burning && mf->back_on) {
        const SeqTex *s = seq_tex_for(world, fd, UNITS_FEAT_SEQ_BACK_FLAME);
        if (s && mf->back_frame < s->frames &&
            put_feature_frame(&out[n], s, mf->back_frame, (float)wx, (float)wy, h,
                              -2.0f, shade)) {
            n++;
            s_counts.flames++;
        }
    }
    n += put_feature_frame(&out[n], body, mf->anim_frame, (float)wx, (float)wy, h,
                           0.0f, shade);
    if (burning && mf->front_on) {
        const SeqTex *s = seq_tex_for(world, fd, UNITS_FEAT_SEQ_FRONT_FLAME);
        if (s && mf->front_frame < s->frames &&
            put_feature_frame(&out[n], s, mf->front_frame, (float)wx, (float)wy, h,
                              2.0f, shade)) {
            n++;
            s_counts.flames++;
        }
    }
    if (n > 0) s_counts.features_at_work++;
    return n;
}

static void draw_features(const GameWorld *world, const float planes[6][4]) {
    if (!world->features || world->feature_count <= 0) return;
    /* One billboard a feature, and two more for each at work. */
    int at_work = 0;
    for (int i = 0; i < world->feature_count; i++)
        if (world->features[i].fx != FEATURE_FX_NONE) at_work++;
    Billboard *bb = (Billboard *)tak_malloc(sizeof(Billboard) *
                                            (size_t)(world->feature_count + 2 * at_work));
    if (!bb) return;
    int nb = 0;
    for (int i = 0; i < world->feature_count; i++) {
        const struct MapFeature *mf = &world->features[i];
        const FeatureDef *fd = Features_GetByIndex(mf->global_idx);
        if (!fd) continue;
        if (v3_hidden(mf->tile_x, mf->tile_z)) continue;
        if (fd->object[0]) {
            if (!Features_InstanceShown(world, i)) continue;
            int c = (mf->color_idx >= 0 && mf->color_idx <= 11) ? mf->color_idx : 0;
            const GpuModel *m = ModelStore_GetPainted(fd->object, c,
                                                      Units_FeaturePaint(fd));
            if (!m) continue;
            float h = (float)Terrain_SampleHeight(world, mf->world_x, mf->world_y);
            float centre[3] = { (float)mf->world_x, h + m->height_px * 0.5f, (float)mf->world_y };
            if (!Camera3D_SphereInFrustum(planes, centre, m->radius_px)) continue;
            const float to_rad = 6.2831853f / 65536.0f;
            draw_model_at(m, NULL, 0, 1, (float)mf->world_x, h, (float)mf->world_y,
                          (float)mf->heading * to_rad, (float)mf->pitch * to_rad,
                          (float)mf->roll * to_rad, 1.0f);
            continue;
        }
        int fp_x, fp_z;
        Features_InstanceFootprint(world, i, &fp_x, &fp_z);
        int32_t wx = mf->tile_x * 16 + fp_x * 8;
        int32_t wy = mf->tile_z * 16 + fp_z * 8;
        if (!Features_InstanceShown(world, i)) continue;
        /* A sprite has no object name to find a model by, so an
         * artist's model for it goes by the sequence name: the standing
         * stones around a mana site are models3d/verhenge01.glb and so
         * on. One stands where the picture would have lain. */
        if (mf->fx == FEATURE_FX_DYING || mf->fx == FEATURE_FX_BURNING) {
            int k = feature_at_work(world, fd, mf, wx, wy, planes, &bb[nb]);
            if (k > 0) {
                nb += k;
                s_counts.features++;
                continue;
            }
        }
        const GpuModel *am = fd->seqname[0] ? ModelStore_GetArtists(fd->seqname) : NULL;
        if (am) {
            float h = (float)Terrain_SampleHeight(world, wx, wy);
            float centre[3] = { (float)wx, h + am->height_px * 0.5f, (float)wy };
            if (!Camera3D_SphereInFrustum(planes, centre, am->radius_px)) continue;
            draw_model_at(am, NULL, 0, 1, (float)wx, h, (float)wy, 0.0f, 0.0f, 0.0f, 1.0f);
            s_counts.features++;
            continue;
        }
        SpriteTex *s = sprite_for(world, fd);
        if (!s) continue;
        float h = (float)Terrain_SampleHeight(world, wx, wy);
        Billboard *b = &bb[nb];
        b->tex = s->tex;
        b->x = (float)wx;
        b->z = (float)wy;
        b->flat = tak_stricmp(fd->category, "mana") == 0;
        if (b->flat) {
            /* A pad's picture is the ground it covers, seen at the tilt. */
            b->bottom = h + 0.5f;
            b->top = b->bottom + (float)s->h / Units_GetTanTilt();
        } else {
            b->top = h + (float)s->off_y * V3_SPRITE_RISE;
            b->bottom = h - (float)(s->h - s->off_y) * 0.5f;
        }
        b->off_x = (float)s->off_x;
        b->w = (float)s->w;
        b->u0 = 0.0f; b->u1 = 1.0f; b->v0 = 0.0f; b->v1 = 1.0f;
        b->shade = Fog_ShowsGround(world, wx, wy) ? 1.0f : 0.5f;
        float centre[3] = { b->x, (b->top + b->bottom) * 0.5f, b->z };
        if (!Camera3D_SphereInFrustum(planes, centre, (float)(s->w + s->h))) continue;
        nb++;
        s_counts.features++;
    }
    if (nb > 1) qsort(bb, (size_t)nb, sizeof(Billboard), billboard_cmp);
    draw_billboards(bb, nb);
    tak_free(bb);
}

/* The ground, or the sea where it covers the ground. */
static float surface_height(const GameWorld *world, float x, float z) {
    float g = (float)Terrain_SampleHeight(world, (int32_t)x, (int32_t)z);
    float sea = (float)world->water_height;
    return world->water_height > 0 && sea > g ? sea : g;
}

/* A soft footprint in one stream for the visible opaque units. The
 * edges follow slopes. Do not project a hidden or ghost unit onto the map. */
static void draw_contacts(const GameWorld *world) {
    static const float rim[8][2] = {
        {1,0}, {.707f,.707f}, {0,1}, {-.707f,.707f},
        {-1,0}, {-.707f,-.707f}, {0,-1}, {.707f,-.707f}
    };
    enum { BATCH = 2048 };
    if (!Units_GetShadowsOn() || !scene.solid.count) return;
    int cap = scene.solid.count < BATCH ? scene.solid.count : BATCH;
    if (ensure_stream(cap * 9, cap * 24) != 0) return;
    int nv = 0, ni = 0;
    for (int i = 0; i < scene.solid.count; ++i) {
        const SceneUnit *s = &scene.visible[scene.solid.index[i]];
        if (!s->body || s->mass || s->def->no_shadow || s->unit->magic_death) continue;
        float x = s->unit->world_x, z = s->unit->world_y;
        float y = surface_height(world, x, z);
        float radius = fmaxf(6.f, fminf(80.f, s->model->foot_radius_px * 1.18f));
        float opacity = 0.52f / (1.f + fmaxf(0, s->height - y) / 65.f);
        put_vert(v.stream_v + nv * 9, x, y + 1.f, z, 0, 0, .045f,.036f,.055f,opacity);
        for (int j = 0; j < 8; ++j) {
            float px = x + radius * rim[j][0], pz = z + radius * rim[j][1];
            float py = surface_height(world, px, pz);
            put_vert(v.stream_v + (nv+1+j)*9, px, py + 1.f, pz, 0, 0, .045f,.036f,.055f,0);
            v.stream_i[ni++] = (uint16_t)nv;
            v.stream_i[ni++] = (uint16_t)(nv+1+j);
            v.stream_i[ni++] = (uint16_t)(nv+1+((j+1)&7));
        }
        nv += 9;
        if (nv == cap * 9) {
            GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 1);
            nv = ni = 0;
        }
    }
    if (nv) GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 1);
}

/* Draw at HUD resolution, under the same clip as the world. Project the
 * standing model's top, including its altitude, through this frame's VP. */
static void draw_damage_bars(const GameWorld *world, SDL_Renderer *renderer, const float m[16]) {
    if (!Units_GetHealthBarsOn()) return;
    const SDL_Rect r = v.viewport;
    for (int i = 0; i < scene.solid.count; ++i) {
        const SceneUnit *s = &scene.visible[scene.solid.index[i]];
        const Unit *u = s->unit;
        if (u->alive != UNIT_ALIVE_ACTIVE || u->health < 1 || u->max_health < 1 ||
            (u->player_id != Units_LocalPlayer() && !world->cfg.power_codes)) continue;
        float x = u->world_x, y = s->height + s->model->height_px, z = u->world_y;
        float w = m[3]*x + m[7]*y + m[11]*z + m[15];
        if (w <= 0) continue;
        float sx = (m[0]*x + m[4]*y + m[8]*z + m[12]) / w;
        float sy = (m[1]*x + m[5]*y + m[9]*z + m[13]) / w;
        if (fabsf(sx) > 1.f || fabsf(sy) > 1.f) continue;
        SDL_Rect bar = {r.x + (int)((sx + 1)*r.w*.5f) - 16,
                        r.y + (int)((1 - sy)*r.h*.5f) - 7, 32, 5};
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderFillRect(renderer, &bar);
        int fill = (int)((int64_t)u->health * 30 / u->max_health);
        bar.x++; bar.y++; bar.h = 3; bar.w = fill > 30 ? 30 : fill;
        SDL_SetRenderDrawColor(renderer, fill < 20 ? 255 : 0, fill >= 10 ? 255 : 0, 0, 255);
        SDL_RenderFillRect(renderer, &bar);
    }
}

/* Your own selected cloaked units show how near an enemy may come, a
 * white ring at mincloakdistance (legacy:180534-180536). */
static void draw_cloak_rings(const GameWorld *world) {
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    if (n <= 0) return;
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    const int segs = 48;
    if (ensure_stream(n * segs * 2, n * segs * 6) != 0) return;
    int nv = 0, ni = 0;
    for (int k = 0; k < n; k++) {
        int h = sel[k];
        if (h < 0 || h >= count) continue;
        const Unit *u = &units[h];
        const UnitDef *def = Units_GetDef(u->def_idx);
        if (u->alive != UNIT_ALIVE_ACTIVE || !u->cloaked || !def ||
            u->player_id != Units_LocalPlayer() || def->min_cloak_distance <= 0)
            continue;
        float r = (float)def->min_cloak_distance;
        for (int s = 0; s < segs; s++) {
            float a = (float)s / (float)segs * 2.0f * V3_PI;
            float ca = cosf(a), sa = sinf(a);
            float x0 = (float)u->world_x + ca * r, z0 = (float)u->world_y + sa * r;
            float x1 = (float)u->world_x + ca * (r + 1.5f), z1 = (float)u->world_y + sa * (r + 1.5f);
            put_vert(v.stream_v + (size_t)(nv + 2 * s) * 9, x0,
                     surface_height(world, x0, z0) + 1.5f, z0, 0, 0, 1, 1, 1, 1);
            put_vert(v.stream_v + (size_t)(nv + 2 * s + 1) * 9, x1,
                     surface_height(world, x1, z1) + 1.5f, z1, 0, 0, 1, 1, 1, 1);
        }
        for (int s = 0; s < segs; s++) {
            int a = nv + 2 * s, b = nv + 2 * ((s + 1) % segs);
            uint16_t *q = v.stream_i + ni;
            q[0] = (uint16_t)a; q[1] = (uint16_t)(a + 1); q[2] = (uint16_t)b;
            q[3] = (uint16_t)(a + 1); q[4] = (uint16_t)(b + 1); q[5] = (uint16_t)b;
            ni += 6;
        }
        nv += segs * 2;
    }
    if (nv > 0) GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 0);
}

/* A sight jammer's haze on the ground or the water, a mesh that follows
 * the surface and goes under the fog as the ground does (D-045). */
static void draw_jam_haze(const GameWorld *world, const float planes[6][4]) {
    FogHaze hz[FOG_HAZE_MAX];
    int n = Fog_JamHazes(world, hz, FOG_HAZE_MAX);
    if (n <= 0) return;
    const float cr = (float)FOG_HAZE_R / 255.0f, cg = (float)FOG_HAZE_G / 255.0f,
                cb = (float)FOG_HAZE_B / 255.0f;
    for (int h = 0; h < n; h++) {
        float rad = (float)hz[h].radius;
        const float centre[3] = { (float)hz[h].x, (float)world->water_height,
                                  (float)hz[h].y };
        if (!Camera3D_SphereInFrustum(planes, centre, rad + 256.0f)) continue;
        /* Rings every 24 px or so up to the rim, and the rim's own two. */
        int inner = hz[h].radius / 28;
        if (inner < 2) inner = 2;
        if (inner > 62) inner = 62;
        int rings = inner + 2;
        int segs = hz[h].radius / 4;
        if (segs < 48) segs = 48;
        if (segs > 256) segs = 256;
        if (ensure_stream(segs * rings, segs * (rings - 1) * 6) != 0) return;
        for (int k = 0; k < rings; k++) {
            float t = k < inner ? FOG_HAZE_RIM_IN * (float)k / (float)(inner - 1)
                                : (k == inner ? FOG_HAZE_RIM_PEAK : 1.0f);
            float a = Fog_HazeAlpha(t);
            for (int s = 0; s < segs; s++) {
                float ang = (float)s / (float)segs * 2.0f * V3_PI;
                float x = (float)hz[h].x + cosf(ang) * rad * t;
                float z = (float)hz[h].y + sinf(ang) * rad * t;
                /* It stops at the map's edge. */
                if (x < 0.0f) x = 0.0f;
                if (z < 0.0f) z = 0.0f;
                if (x > v.map_w) x = v.map_w;
                if (z > v.map_h) z = v.map_h;
                put_vert(v.stream_v + (size_t)(k * segs + s) * 9, x,
                         surface_height(world, x, z) + 4.0f, z, 0, 0, cr, cg, cb, a);
            }
        }
        int ni = 0;
        for (int k = 0; k + 1 < rings; k++) {
            for (int s = 0; s < segs; s++) {
                int s1 = (s + 1) % segs;
                uint16_t a0 = (uint16_t)(k * segs + s), a1 = (uint16_t)(k * segs + s1);
                uint16_t b0 = (uint16_t)(a0 + segs), b1 = (uint16_t)(a1 + segs);
                uint16_t *q = v.stream_i + ni;
                q[0] = a0; q[1] = b0; q[2] = b1;
                q[3] = a0; q[4] = b1; q[5] = a1;
                ni += 6;
            }
        }
        GL3D_DrawSprites(v.stream_v, segs * rings, v.stream_i, ni, NULL, 0, 1);
    }
}

/* A ring of twelve chords on the ground or the water around each
 * selected unit, turning as the classic view's does (legacy:211001-211030). */
static void draw_selection_rings(const GameWorld *world) {
    int n = 0;
    const int *sel = Units_GetSelection(&n);
    if (n <= 0) return;
    int count = 0;
    const Unit *units = Units_GetActive(&count);
    #define RING_SEGS  12
    const int verts_per = RING_SEGS * 4;
    const int idxs_per  = RING_SEGS * 6;
    if (ensure_stream(n * verts_per, n * idxs_per) != 0) return;
    int nv = 0, ni = 0;
    uint32_t sim_tick = Units_SimTick();
    #define RING_STEP (2.0f * V3_PI / 6.0f)
    #define RING_CHORD (3276.0f * 2.0f * V3_PI / 65536.0f)
    for (int k = 0; k < n; k++) {
        int h = sel[k];
        if (h < 0 || h >= count) continue;
        const Unit *u = &units[h];
        if (u->alive != UNIT_ALIVE_ACTIVE) continue;
        const UnitDef *def = Units_GetDef(u->def_idx);
        const GpuModel *m = def ? ModelStore_Get(def->objectname, u->team_color_idx) : NULL;
        float rad = m ? m->foot_radius_px + 4.0f : 24.0f;
        float cr = 0.2f, cg = 1.0f;
        if (u->player_id != Units_LocalPlayer()) { cr = 1.0f; cg = 0.3f; }
        float phase = (float)((2u * u->stable_id + sim_tick) % 240u)
                    * (2.0f * V3_PI / 240.0f);
        float cx = (float)u->world_x, cz = (float)u->world_y;
        float own = surface_height(world, cx, cz);
        float lo = own - rad * 0.5f, hi = own + rad * 0.5f;
        for (int seg = 0; seg < 12; seg++) {
            float a0, a1;
            if (seg < 6) {
                a0 = phase + (float)seg * RING_STEP;
                a1 = a0 - RING_CHORD;
            } else {
                a0 = -phase - (float)(seg - 6) * RING_STEP;
                a1 = a0 + RING_CHORD;
            }
            float angles[2] = { a0, a1 };
            for (int e = 0; e < 2; e++) {
                float ca = cosf(angles[e]), sa = sinf(angles[e]);
                float ix = cx + ca * rad,         iz = cz + sa * rad;
                float ox = cx + ca * (rad + 1.5f), oz = cz + sa * (rad + 1.5f);
                float iy = fmaxf(lo, fminf(hi, surface_height(world, ix, iz))) + 1.5f;
                float oy = fmaxf(lo, fminf(hi, surface_height(world, ox, oz))) + 1.5f;
                int vi = nv + (seg * 2 + e) * 2;
                put_vert(v.stream_v + (size_t)(vi    ) * 9, ix, iy, iz, 0, 0, cr, cg, 0.2f, 1.0f);
                put_vert(v.stream_v + (size_t)(vi + 1) * 9, ox, oy, oz, 0, 0, cr, cg, 0.2f, 1.0f);
            }
            int bv = nv + seg * 4;
            uint16_t *q = v.stream_i + ni;
            q[0] = (uint16_t)bv; q[1] = (uint16_t)(bv + 1); q[2] = (uint16_t)(bv + 2);
            q[3] = (uint16_t)(bv + 1); q[4] = (uint16_t)(bv + 3); q[5] = (uint16_t)(bv + 2);
            ni += 6;
        }
        nv += verts_per;
    }
    if (nv > 0) GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 0);
    #undef RING_SEGS
    #undef RING_STEP
    #undef RING_CHORD
}

/* A flat quad over x0..x1 by z0..z1 at height y, one colour, onto the stream. */
static void put_quad_xz(int *nv, int *ni, float x0, float x1, float z0, float z1,
                        float y, float r, float g, float b, float a) {
    float *o = v.stream_v + (size_t)*nv * 9;
    put_vert(o,      x0, y, z0, 0, 0, r, g, b, a);
    put_vert(o + 9,  x1, y, z0, 0, 0, r, g, b, a);
    put_vert(o + 18, x1, y, z1, 0, 0, r, g, b, a);
    put_vert(o + 27, x0, y, z1, 0, 0, r, g, b, a);
    uint16_t *q = v.stream_i + *ni;
    const uint16_t k = (uint16_t)*nv;
    q[0] = k; q[1] = (uint16_t)(k + 1); q[2] = (uint16_t)(k + 2);
    q[3] = k; q[4] = (uint16_t)(k + 2); q[5] = (uint16_t)(k + 3);
    *nv += 4;
    *ni += 6;
}

/* Past the map's edges the view is black, as the classic view and
 * unexplored ground are: a skirt down from the edge and a floor out
 * to the far plane. */
static void draw_map_edge(const GameWorld *world) {
    const TNTFile *t = &world->tnt;
    const int cols = (int)(v.map_w / V3_TILE_PX), rows = (int)(v.map_h / V3_TILE_PX);
    if (!t->heightmap || cols < 1 || rows < 1) return;
    const int ring = 2 * (cols + rows);
    if (2 * ring + 8 > 65535 || ensure_stream(2 * ring + 8, 6 * ring + 24) != 0) return;
    const float floor_y = -1.0f, out = v.cam.far_z;
    int nv = 0, ni = 0;
    for (int k = 0; k < ring; k++) {
        int tx, tz;
        if (k < cols)                 { tx = k;                    tz = 0; }
        else if (k < cols + rows)     { tx = cols;                 tz = k - cols; }
        else if (k < 2 * cols + rows) { tx = 2 * cols + rows - k;  tz = rows; }
        else                          { tx = 0;                    tz = ring - k; }
        float x = (float)(tx * V3_TILE_PX), z = (float)(tz * V3_TILE_PX);
        put_vert(v.stream_v + (size_t)nv * 9, x, height_at_tile(t, tx, tz), z, 0, 0, 0, 0, 0, 1);
        put_vert(v.stream_v + (size_t)(nv + 1) * 9, x, floor_y, z, 0, 0, 0, 0, 0, 1);
        nv += 2;
    }
    for (int k = 0; k < ring; k++) {
        int a = 2 * k, b = 2 * ((k + 1) % ring);
        uint16_t *q = v.stream_i + ni;
        q[0] = (uint16_t)a; q[1] = (uint16_t)(a + 1); q[2] = (uint16_t)b;
        q[3] = (uint16_t)(a + 1); q[4] = (uint16_t)(b + 1); q[5] = (uint16_t)b;
        ni += 6;
    }
    const float in[4][2]  = { { 0, 0 }, { v.map_w, 0 }, { v.map_w, v.map_h }, { 0, v.map_h } };
    const float rim[4][2] = { { -out, -out }, { v.map_w + out, -out },
                              { v.map_w + out, v.map_h + out }, { -out, v.map_h + out } };
    const int base = nv;
    for (int c = 0; c < 4; c++) {
        put_vert(v.stream_v + (size_t)(nv++) * 9, in[c][0], floor_y, in[c][1], 0, 0, 0, 0, 0, 1);
        put_vert(v.stream_v + (size_t)(nv++) * 9, rim[c][0], floor_y, rim[c][1], 0, 0, 0, 0, 0, 1);
    }
    for (int c = 0; c < 4; c++) {
        int i0 = base + 2 * c, i1 = base + 2 * ((c + 1) % 4);
        uint16_t *q = v.stream_i + ni;
        q[0] = (uint16_t)i0; q[1] = (uint16_t)(i0 + 1); q[2] = (uint16_t)(i1 + 1);
        q[3] = (uint16_t)i0; q[4] = (uint16_t)(i1 + 1); q[5] = (uint16_t)i1;
        ni += 6;
    }
    GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 0);
    /* The border is drawn black on its own ground, so the map ends at the
     * play area's edge with nothing showing under the ground there. */
    enum { STRIP_V = 16384 };
    if (!v.col_top || ensure_stream(STRIP_V, 3 * STRIP_V) != 0) return;
    nv = ni = 0;
    for (int cx = 0; cx < v.cols; cx++) {
        if (nv + 2 * (v.rows + 2) > STRIP_V) {
            GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 0);
            nv = ni = 0;
        }
        const int span[2][2] = { { 0, v.col_top[cx] }, { v.col_end[cx], v.rows } };
        for (int k = 0; k < 2; k++) {
            if (span[k][1] <= span[k][0]) continue;
            for (int tz = span[k][0]; tz <= span[k][1]; tz++) {
                for (int e = 0; e < 2; e++)
                    put_vert(v.stream_v + (size_t)(nv++) * 9, (float)((cx + e) * V3_TILE_PX),
                             height_at_tile(t, cx + e, tz), (float)(tz * V3_TILE_PX),
                             0, 0, 0, 0, 0, 1);
                if (tz == span[k][0]) continue;
                uint16_t *q = v.stream_i + ni;
                const uint16_t a = (uint16_t)(nv - 4);
                q[0] = a; q[1] = (uint16_t)(a + 2); q[2] = (uint16_t)(a + 1);
                q[3] = (uint16_t)(a + 1); q[4] = (uint16_t)(a + 2); q[5] = (uint16_t)(a + 3);
                ni += 6;
            }
        }
    }
    if (ni > 0) GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 0);
}

static void draw_water(const GameWorld *world) {
    if (world->water_height <= 0 || !v.col_top || 4 * v.cols > 65535) return;
    if (ensure_stream(4 * v.cols, 6 * v.cols) != 0) return;
    float y = (float)world->water_height;
    float r = 0.16f, g = 0.36f, b = 0.62f, a = 0.55f;
    /* The sea covers the ground drawn, a quad a run of columns alike. */
    int nv = 0, ni = 0;
    for (int c0 = 0, c1; c0 < v.cols; c0 = c1) {
        for (c1 = c0 + 1; c1 < v.cols && v.col_top[c1] == v.col_top[c0] &&
                          v.col_end[c1] == v.col_end[c0]; c1++) {}
        if (v.col_end[c0] <= v.col_top[c0]) continue;
        put_quad_xz(&nv, &ni, (float)(c0 * V3_TILE_PX), (float)(c1 * V3_TILE_PX),
                    (float)(v.col_top[c0] * V3_TILE_PX), (float)(v.col_end[c0] * V3_TILE_PX),
                    y, r, g, b, a);
    }
    if (ni > 0) GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 1);
}

/* ── The view ─────────────────────────────────────────────────────── */

/* A weapon's sprite strip on the GPU, one per art slot. */
typedef struct EffectTex {
    int             sprite_idx;
    GL3D_Texture   *tex;
    ProjSpriteStrip strip;
} EffectTex;
static EffectTex s_effect_tex[128];
static int       s_effect_tex_count;

static void free_effect_tex(void) {
    for (int i = 0; i < s_effect_tex_count; i++) {
        if (s_effect_tex[i].tex) GL3D_FreeTexture(s_effect_tex[i].tex);
    }
    memset(s_effect_tex, 0, sizeof(s_effect_tex));
    s_effect_tex_count = 0;
}

static EffectTex *effect_tex_for(int sprite_idx) {
    for (int i = 0; i < s_effect_tex_count; i++) {
        if (s_effect_tex[i].sprite_idx == sprite_idx)
            return s_effect_tex[i].tex ? &s_effect_tex[i] : NULL;
    }
    if (s_effect_tex_count >= (int)(sizeof(s_effect_tex) / sizeof(s_effect_tex[0]))) return NULL;
    EffectTex *e = &s_effect_tex[s_effect_tex_count++];
    memset(e, 0, sizeof(*e));
    e->sprite_idx = sprite_idx;
    if (Units_ProjectileSpriteStrip(sprite_idx, &e->strip) <= 0) return NULL;
    e->tex = GL3D_UploadTextureRGBA(e->strip.pixels, e->strip.cell_w * e->strip.num_frames,
                                    e->strip.cell_h, 0, 1);
    return e->tex ? e : NULL;
}

/* A frame of a strip stood up at a point, anchored the way the classic
 * blit anchors it: the frame's top left sits (ox, oy) from the point. */
static void put_billboard(Billboard *b, const EffectTex *e, int frame,
                          float x, float y, float z) {
    const ProjSpriteStrip *st = &e->strip;
    float sw = (float)(st->cell_w * st->num_frames);
    b->tex = e->tex;
    b->flat = 0;
    b->shade = 1.0f;
    b->x = x;
    b->z = z;
    b->off_x = (float)st->ox[frame];
    b->w = (float)st->fw[frame];
    b->top = y + (float)st->oy[frame];
    b->bottom = b->top - (float)st->fh[frame];
    b->u0 = (float)(frame * st->cell_w) / sw;
    b->v0 = 0.0f;
    b->u1 = (float)(frame * st->cell_w + st->fw[frame]) / sw;
    b->v1 = (float)st->fh[frame] / (float)st->cell_h;
}

/* Projectiles in flight and the impact sprites where they landed.
 * Frame choice matches the classic passes. */
static void draw_effects(const GameWorld *world, const float planes[6][4]) {
    int pn = 0, en = 0;
    const Projectile *ps = Units_GetProjectiles(&pn);
    const ProjectileEffect *es = Units_GetProjectileEffects(&en);
    if (pn + en <= 0) return;
    Billboard *bb = (Billboard *)tak_malloc(sizeof(Billboard) * (size_t)(pn + en));
    if (!bb) return;
    int nb = 0;
    for (int i = 0; i < pn; i++) {
        const Projectile *p = &ps[i];
        if (!p->alive || p->is_beam || p->hidden) continue;
        if (!Units_ProjectileVisible(world, p)) continue;
        float c[3] = { (float)p->world_x, p->height, (float)p->world_y };
        if (p->art_kind == UNIT_WEAPON_ART_MODEL) {
            const char *name = p->art_idx >= 0 ? Units_ProjectileModelName(p->art_idx) : NULL;
            int colour = p->color_idx > 11 ? 0 : p->color_idx;
            const GpuModel *m = name ? ModelStore_Get(name, colour) : NULL;
            if (m) {
                if (!Camera3D_SphereInFrustum(planes, c, m->radius_px)) continue;
                draw_model_at(m, NULL, 0, 1, c[0], c[1], c[2], p->heading, p->pitch, p->roll, 1.0f);
                s_counts.projectiles++;
                continue;
            }
        } else if (p->art_kind == UNIT_WEAPON_ART_SPRITE) {
            EffectTex *e = p->art_idx >= 0 ? effect_tex_for(p->art_idx) : NULL;
            if (e) {
                int nf = e->strip.num_frames;
                int frame = nf > 1 ? (int)((p->age_ticks / 2) % (uint16_t)nf) : 0;
                if (e->strip.fw[frame] <= 0 || e->strip.fh[frame] <= 0) continue;
                if (!Camera3D_SphereInFrustum(planes, c, (float)(e->strip.cell_w + e->strip.cell_h))) continue;
                put_billboard(&bb[nb++], e, frame, c[0], c[1], c[2]);
                s_counts.projectiles++;
                continue;
            }
        } else {
            /* A weapon that names no art flies unseen, as in the classic view. */
            continue;
        }
        /* Art named but missing: the bright dot the classic view draws. */
        if (p->visual_kind == UNIT_PROJECTILE_VIS_REMOTE) continue;
        if (!Camera3D_SphereInFrustum(planes, c, 8.0f)) continue;
        Billboard *b = &bb[nb++];
        b->tex = NULL; b->flat = 0; b->shade = 1.0f;
        b->x = c[0]; b->z = c[2];
        b->off_x = 3.0f; b->w = 6.0f;
        b->top = c[1] + 3.0f; b->bottom = c[1] - 3.0f;
        b->u0 = 0.0f; b->u1 = 1.0f; b->v0 = 0.0f; b->v1 = 1.0f;
        s_counts.projectiles++;
    }
    for (int i = 0; i < en; i++) {
        const ProjectileEffect *e = &es[i];
        /* The provisional light flash has no picture and no 3D form. */
        if (!e->alive || e->delay_ticks || e->glow_w) continue;
        if (!Units_EffectShows(world, e)) continue;
        EffectTex *et = effect_tex_for(e->sprite_idx);
        if (!et) continue;
        int nf = et->strip.num_frames;
        int frame = Units_EffectPicture(e);
        if (frame >= nf) {
            if (!e->loops || nf <= 0) continue;
            frame %= nf;
        }
        if (et->strip.fw[frame] <= 0 || et->strip.fh[frame] <= 0) continue;
        float c[3] = { (float)e->world_x, (float)e->height, (float)e->world_y };
        if (!Camera3D_SphereInFrustum(planes, c, (float)(et->strip.cell_w + et->strip.cell_h))) continue;
        put_billboard(&bb[nb], et, frame, c[0], c[1], c[2]);
        /* Shifted on the billboard as the classic view shifts it on screen. */
        bb[nb].off_x -= (float)e->pic_dx;
        bb[nb].top += (float)e->pic_dy;
        bb[nb].bottom += (float)e->pic_dy;
        nb++;
        s_counts.effects++;
    }
    if (nb > 1) qsort(bb, (size_t)nb, sizeof(Billboard), billboard_cmp);
    draw_billboards(bb, nb);
    tak_free(bb);
}

/* Wake and thrust points: a speck of the point's colour facing the
 * camera, the classic view's one pixel. */
#define V3_WAKE_PX 1.5f
static void draw_wakes(const GameWorld *world, const float planes[6][4]) {
    int en = 0;
    const ProjectileEffect *es = Units_GetProjectileEffects(&en);
    int n = 0;
    for (int i = 0; i < en; i++) if (es[i].alive && es[i].wake_owner_id) n++;
    if (n <= 0 || ensure_stream(n * 4, n * 6) != 0) return;
    float rx = cosf(v.cam.yaw) * V3_WAKE_PX * 0.5f, rz = -sinf(v.cam.yaw) * V3_WAKE_PX * 0.5f;
    int nv = 0, ni = 0;
    for (int i = 0; i < en; i++) {
        const ProjectileEffect *e = &es[i];
        if (!e->alive || !e->wake_owner_id || !Units_EffectShows(world, e)) continue;
        float c[3] = { (float)e->world_x, (float)e->height, (float)e->world_y };
        if (!Camera3D_SphereInFrustum(planes, c, V3_WAKE_PX)) continue;
        float r = (float)((e->argb >> 16) & 0xff) / 255.0f;
        float g = (float)((e->argb >> 8) & 0xff) / 255.0f;
        float b = (float)(e->argb & 0xff) / 255.0f;
        float a = (float)((e->argb >> 24) & 0xff) / 255.0f;
        float h = V3_WAKE_PX * 0.5f;
        float *o = v.stream_v + (size_t)nv * 9;
        put_vert(o + 0,  c[0] - rx, c[1] + h, c[2] - rz, 0.0f, 0.0f, r, g, b, a);
        put_vert(o + 9,  c[0] + rx, c[1] + h, c[2] + rz, 1.0f, 0.0f, r, g, b, a);
        put_vert(o + 18, c[0] + rx, c[1] - h, c[2] + rz, 1.0f, 1.0f, r, g, b, a);
        put_vert(o + 27, c[0] - rx, c[1] - h, c[2] - rz, 0.0f, 1.0f, r, g, b, a);
        uint16_t *q = v.stream_i + ni;
        q[0] = (uint16_t)nv; q[1] = (uint16_t)(nv + 1); q[2] = (uint16_t)(nv + 2);
        q[3] = (uint16_t)nv; q[4] = (uint16_t)(nv + 2); q[5] = (uint16_t)(nv + 3);
        nv += 4; ni += 6;
        s_counts.wakes++;
    }
    if (nv > 0) GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 1, 0);
}

/* Lightning bolts: a jagged ribbon laid over as the classic view draws it,
 * a core in a soft band for the bolt's life, jittered each frame. */
#define V3_BEAM_SEGS 8
static void draw_beams(const GameWorld *world) {
    int beams = Units_GetBoltCount();
    if (beams <= 0) return;
    const int per_pass_v = (V3_BEAM_SEGS + 1) * 2, per_pass_i = V3_BEAM_SEGS * 6;
    if (ensure_stream(beams * 3 * per_pass_v, beams * 3 * per_pass_i) != 0) return;
    static unsigned flicker;
    flicker++;
    float rx = cosf(v.cam.yaw), rz = -sinf(v.cam.yaw);
    static const float half_w[3] = { 12.0f, 2.5f, 0.75f };
    static const float alpha[3] = { 0.12f, 0.3f, 0.85f };
    int nv = 0, ni = 0;
    for (int i = 0; i < beams; i++) {
        int age = 0, life = 0;
        const Projectile *p = Units_GetBolt(i, &age, &life);
        if (!p || !Units_ProjectileVisible(world, p)) continue;
        float fade = (float)Units_BoltStrength(age, life) / 256.0f;
        float ax = (float)p->src_x, az = (float)p->src_y;
        float ay = Units_BeamStartHeight(p);
        float bx = (float)p->world_x, bz = (float)p->world_y;
        /* The ray's end is where it stopped: its target, or whatever
         * was in the way. */
        float by = p->height + 8.0f;
        float jitter[V3_BEAM_SEGS + 1];
        for (int s = 0; s <= V3_BEAM_SEGS; s++) {
            unsigned h = (flicker * 2654435761u) ^ ((unsigned)i * 40503u) ^ ((unsigned)s * 97u);
            h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
            jitter[s] = (s == 0 || s == V3_BEAM_SEGS) ? 0.0f : ((float)(h % 1000u) / 1000.0f - 0.5f) * 10.0f;
        }
        float r = p->beam_rgb[0][0] / 255.0f, gg = p->beam_rgb[0][1] / 255.0f,
              b = p->beam_rgb[0][2] / 255.0f;
        for (int pass = 0; pass < 3; pass++) {
            float a = alpha[pass] * fade, hw = half_w[pass];
            int base = nv;
            for (int s = 0; s <= V3_BEAM_SEGS; s++) {
                float t = (float)s / (float)V3_BEAM_SEGS;
                float x = ax + (bx - ax) * t + rx * jitter[s];
                float y = ay + (by - ay) * t;
                float z = az + (bz - az) * t + rz * jitter[s];
                put_vert(v.stream_v + (size_t)(nv + 2 * s) * 9, x - rx * hw, y, z - rz * hw, 0, 0, r, gg, b, a);
                put_vert(v.stream_v + (size_t)(nv + 2 * s + 1) * 9, x + rx * hw, y, z + rz * hw, 0, 0, r, gg, b, a);
            }
            for (int s = 0; s < V3_BEAM_SEGS; s++) {
                int q0 = base + 2 * s;
                uint16_t *q = v.stream_i + ni;
                q[0] = (uint16_t)q0; q[1] = (uint16_t)(q0 + 1); q[2] = (uint16_t)(q0 + 2);
                q[3] = (uint16_t)(q0 + 1); q[4] = (uint16_t)(q0 + 3); q[5] = (uint16_t)(q0 + 2);
                ni += 6;
            }
            nv += per_pass_v;
        }
        s_counts.beams++;
    }
    if (nv > 0) GL3D_DrawSprites(v.stream_v, nv, v.stream_i, ni, NULL, 0, 1);
}

static int v3_init(TAK_Platform *plat) {
    if (v.ready) return 0;
    if (!plat || !plat->window || !plat->renderer) return -1;
    if (GL3D_Init(plat->window, plat->renderer) != 0) {
        fprintf(stderr, "View3D: no usable GL context, staying classic\n");
        return -1;
    }
    v.inited_gl = 1;
    v.plat = plat;
    v.light[0] = -0.35f; v.light[1] = 0.80f; v.light[2] = 0.48f;
    float len = sqrtf(v.light[0] * v.light[0] + v.light[1] * v.light[1] + v.light[2] * v.light[2]);
    v.light[0] /= len; v.light[1] /= len; v.light[2] /= len;
    Camera3D_ClassicPreset(&v.cam, 0.0f, 0.0f, 16, 9);
    v.ready = 1;
    return 0;
}

static void v3_shutdown(TAK_Platform *plat) {
    (void)plat;
    if (!v.inited_gl) return;
    free_terrain();
    ModelStore_Clear();
    forget_ground_lifts();
    free_effect_tex();
    if (v.stream_v) tak_free(v.stream_v);
    if (v.stream_i) tak_free(v.stream_i);
    GL3D_Shutdown();
    memset(&v, 0, sizeof(v));
}

/* The terrain, and with it the map size the camera is clamped to, is
 * built for this battle. Until the first frame builds it the size is
 * nought or another map's, and a clamp would pin the camera to a
 * corner. The models are this battle's too, and a match keeps to the
 * archives' ones. */
static int v3_built_for(const GameWorld *world) {
    return v.built_for == world && v.built_grid == world->grid &&
           v.built_models == Obj3D_GameFolderModels();
}

static void v3_render(const GameWorld *world, TAK_Platform *plat,
                      const SDL_Rect *viewport) {
    memset(&s_counts, 0, sizeof(s_counts));
    if (!v.ready || !world || !world->loaded || !plat) return;
    double t0 = (double)SDL_GetPerformanceCounter();
    if (!v3_built_for(world)) {
        free_terrain();
        ModelStore_Clear();
        forget_ground_lifts();
        free_effect_tex();
        if (build_terrain(world) != 0) return;
        retarget_from_classic(world, 1);
    }
    if (world->cam_x != v.synced_cam_x || world->cam_y != v.synced_cam_y) {
        /* Somebody else moved the classic camera: the minimap, a test. */
        retarget_from_classic(world, 1);
    }
    v.viewport = viewport ? *viewport : (SDL_Rect){ 0, 0, plat->window_w, plat->window_h };
    if (v.viewport.w < 1) v.viewport.w = 1;
    if (v.viewport.h < 1) v.viewport.h = 1;
    v.cam.aspect = (float)v.viewport.w / (float)v.viewport.h;
    Camera3D_Clamp(&v.cam, v.play_w, v.play_h, ground_height, (void *)world);

    float vp[16], eye[3], planes[6][4];
    Camera3D_ViewProj(&v.cam, vp);
    Camera3D_Eye(&v.cam, eye);
    Camera3D_FrustumPlanes(vp, planes);
    refresh_fog(world);
    set_mist(world);

    const float sky[3] = { 0.55f, 0.68f, 0.86f };
    GL3D_SetVisualOptions(Settings_GetInt(TAK_SETTING_SHADING, 1),
                          Settings_GetInt(TAK_SETTING_AA, 0),
                          Settings_GetInt(TAK_SETTING_VOLUME, 1));
    GL3D_BeginFrame(plat->renderer, plat->window_w, plat->window_h, &v.viewport, sky);
    GL3D_SetCamera(vp, eye, v.light);
    GL3D_SetFog(v.fog_tex, v.map_w, v.map_h);
    /* Freeze wind and emission with the battle, including paused replays. */
    GL3D_SetTime((float)Units_SimTick() / 60.0f);
    for (int i = 0; i < v.seg_count; i++) {
        const TerrainSeg *s = &v.segs[i];
        if (s->mesh >= v.mesh_count || !v.meshes[s->mesh]) continue;
        if (!Camera3D_SphereInFrustum(planes, s->centre, s->radius)) continue;
        GL3D_Texture *tex = s->chunk < v.chunk_count ? v.chunk_tex[s->chunk] : NULL;
        GL3D_DrawTerrain(v.meshes[s->mesh], tex, s->first_index, s->index_count);
    }
    draw_map_edge(world);
    prepare_units(world, planes);
    draw_unit_pass(&scene.pads, 1);
    draw_features(world, planes);
    draw_contacts(world);
    draw_selection_rings(world);
    draw_cloak_rings(world);
    GL3D_BeginModelPass();
    draw_unit_pass(&scene.solid, 0);
    GL3D_EndModelPass();
    draw_build_ghost(world);
    draw_effects(world, planes);
    draw_wakes(world, planes);
    draw_beams(world);
    draw_water(world);
    draw_jam_haze(world, planes);
    draw_unit_pass(&scene.ghosts, 0);
    GL3D_EndFrame();
    draw_damage_bars(world, plat->renderer, vp);
    s_counts.completed = 1;

    double freq = (double)SDL_GetPerformanceFrequency();
    double now = (double)SDL_GetPerformanceCounter();
    double ms = (now - t0) * 1000.0 / freq;
    if (v.render_frames == 0) v.window_t0 = t0;
    v.render_ms_sum += ms;
    if (++v.render_frames >= V3_FPS_WINDOW) {
        double secs = (now - v.window_t0) / freq;
        v.render_ms_last_avg = v.render_ms_sum / (double)v.render_frames;
        v.render_frames_last = v.render_frames;
        v.fps_last = secs > 0.0 ? (double)v.render_frames / secs : 0.0;
        fprintf(stderr, "View3D: %d frames, render %.2f ms average, %.0f frames per second\n",
                v.render_frames, v.render_ms_last_avg, v.fps_last);
        v.render_ms_sum = 0.0;
        v.render_frames = 0;
    }
}

static int v3_pointer_to_world(const GameWorld *world, const TAK_Platform *plat,
                               int wx, int wy, int32_t *out_x, int32_t *out_y) {
    (void)plat;
    if (!v.ready || !world || !world->loaded) return 0;
    if (wx < v.viewport.x || wy < v.viewport.y ||
        wx >= v.viewport.x + v.viewport.w || wy >= v.viewport.y + v.viewport.h)
        return 0;
    float o[3], d[3], gx = 0.0f, gz = 0.0f;
    Camera3D_PointerRay(&v.cam, v.viewport.w, v.viewport.h,
                        (float)(wx - v.viewport.x), (float)(wy - v.viewport.y), o, d);
    if (!Camera3D_RayHitGround(o, d, v.cam.far_z, ground_height, (void *)world, &gx, &gz))
        return 0;
    if (gx < 0.0f || gz < 0.0f || gx >= v.map_w || gz >= v.map_h) return 0;
    /* Ground the view leaves undrawn takes no order. */
    if (v3_hidden((int)gx / V3_TILE_PX, (int)gz / V3_TILE_PX)) return 0;
    /* Hand back the flat reading the order path lifts onto the ground
     * itself, the inverse of the classic lift (legacy:197689). */
    float h = ground_height((void *)world, gx, gz);
    if (out_x) *out_x = (int32_t)gx;
    if (out_y) *out_y = (int32_t)(gz - h * Units_GetTanTilt());
    return 1;
}

/* The unit the pointer's ray meets where it is drawn, a flyer up at
 * its height and not the ground under it. */
static int v3_pointer_to_unit(const GameWorld *world, const TAK_Platform *plat,
                              int wx, int wy) {
    (void)plat;
    if (!v.ready || !world || !world->loaded) return -1;
    if (wx < v.viewport.x || wy < v.viewport.y ||
        wx >= v.viewport.x + v.viewport.w || wy >= v.viewport.y + v.viewport.h)
        return -1;
    float o[3], d[3];
    Camera3D_PointerRay(&v.cam, v.viewport.w, v.viewport.h,
                        (float)(wx - v.viewport.x), (float)(wy - v.viewport.y), o, d);
    return Units_PickRay(o, d);
}

static void v3_scroll(GameWorld *world, int32_t dx, int32_t dy) {
    if (!v.ready || !world || (!dx && !dy) || !v3_built_for(world)) return;
    /* A screen pixel of scroll covers more ground the further out the
     * camera sits, relative to the classic preset's distance. */
    float scale = v.cam.dist / 1000.0f;
    if (scale < 0.25f) scale = 0.25f;
    Camera3D_Pan(&v.cam, (float)dx * scale, -(float)dy * scale);
    Camera3D_Clamp(&v.cam, v.play_w, v.play_h, ground_height, world);
    write_classic_cam(world);
}

static const TAK_View k_view3d = {
    "3d",
    v3_init,
    v3_shutdown,
    v3_render,
    v3_pointer_to_world,
    v3_pointer_to_unit,
    v3_scroll,
};

const TAK_View *View_3D(void) { return &k_view3d; }
View3DDrawCounts View3D_DebugDrawCounts(void) {
    return s_counts;
}

int View3D_IsReady(void) { return v.ready; }
Camera3D *View3D_Camera(void) { return &v.cam; }

double View3D_RenderMsAverage(int *out_frames) {
    if (out_frames) *out_frames = v.render_frames_last;
    return v.render_ms_last_avg;
}

void View3D_EnterFrom(const GameWorld *world) {
    if (!v.ready || !world) return;
    int vw = world->viewport_w > 0 ? world->viewport_w : 16;
    int vh = world->viewport_h > 0 ? world->viewport_h : 9;
    Camera3D_ClassicPreset(&v.cam, (float)(world->cam_x + vw / 2),
                           (float)(world->cam_y + vh / 2), vw, vh);
    v.synced_cam_x = world->cam_x;
    v.synced_cam_y = world->cam_y;
    v.dragging = 0;
    fprintf(stderr, "View3D: camera over (%.0f, %.0f)\n", v.cam.target_x, v.cam.target_z);
}

void View3D_LeaveTo(GameWorld *world) {
    if (!v.ready || !world) return;
    write_classic_cam(world);
}

void View3D_Input(GameWorld *world, const TAK_Platform *plat,
                  const uint8_t *keys, const uint8_t *prev_keys,
                  float frame_dt, int mouse_x, int mouse_y,
                  int middle_down, int wheel_dy) {
    (void)plat;
    if (!v.ready || !world || !keys || !v3_built_for(world)) return;
    /* A key this tick may have set the classic camera, a bookmark among them. */
    if (world->cam_x != v.synced_cam_x || world->cam_y != v.synced_cam_y)
        retarget_from_classic(world, 0);
    float dyaw = 0.0f, dpitch = 0.0f, zoom = 1.0f;
    const float turn = 1.7f * frame_dt, tilt = 1.1f * frame_dt;
    /* A turn key turns an armed building instead while one is placed. */
    uint8_t cam_keys[SDL_NUM_SCANCODES];
    if (HUD_GetBuildPlacementDefIdx() >= 0) {
        memcpy(cam_keys, keys, sizeof(cam_keys));
        Keybinds_ReleaseHeld(KA_TURN_BUILDING_CW, cam_keys);
        Keybinds_ReleaseHeld(KA_TURN_BUILDING_CCW, cam_keys);
        keys = cam_keys;
    }
    if (Keybinds_Held(KA_CAM_TURN_LEFT, keys))  dyaw += turn;
    if (Keybinds_Held(KA_CAM_TURN_RIGHT, keys)) dyaw -= turn;
    if (Keybinds_Held(KA_CAM_TILT_UP, keys))    dpitch -= tilt;
    if (Keybinds_Held(KA_CAM_TILT_DOWN, keys))  dpitch += tilt;
    if (Keybinds_Held(KA_CAM_ZOOM_IN, keys))    zoom *= powf(0.35f, frame_dt);
    if (Keybinds_Held(KA_CAM_ZOOM_OUT, keys))   zoom *= powf(1.0f / 0.35f, frame_dt);
    if (wheel_dy) zoom *= powf(0.82f, (float)wheel_dy);
    if (middle_down) {
        if (v.dragging) {
            dyaw   -= (float)(mouse_x - v.last_mx) * 0.006f;
            dpitch += (float)(mouse_y - v.last_my) * 0.006f;
        }
        v.dragging = 1;
        v.last_mx = mouse_x;
        v.last_my = mouse_y;
    } else {
        v.dragging = 0;
    }
    if (Keybinds_Pressed(KA_CAM_RESET, keys, prev_keys)) {
        Camera3D_ClassicPreset(&v.cam, v.cam.target_x, v.cam.target_z,
                               v.viewport.w, v.viewport.h);
    }
    Camera3D_Orbit(&v.cam, dyaw, dpitch);
    Camera3D_Zoom(&v.cam, zoom);
    Camera3D_Clamp(&v.cam, v.play_w, v.play_h, ground_height, world);
    write_classic_cam(world);
}
