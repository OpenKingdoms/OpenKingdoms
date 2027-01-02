/*
 * tak_model_store.h -- where the 3D view gets a model from.
 *
 * The view asks by object name and team colour and gets back a model
 * baked into GPU buffers with its named pieces, and never learns which
 * source it came from. There are two sources: an artist's glTF in
 * models3d, preferred when one is there, and the shipped 3DO through
 * the unit renderer's bake. Both produce the same UnitMesh.
 *
 * Only the 3D view asks for a model. The classic view bakes the 3DO by
 * its own path and reads only ModelStore_FlatNodes here, for the build
 * sparkle ring's box.
 */
#ifndef TAK_MODEL_STORE_H
#define TAK_MODEL_STORE_H

#include "tak_gl3d.h"
#include "tak_unit.h"

#define MODEL_STORE_MAX_BATCHES 96

typedef struct GpuModel {
    char        name[TAK_UNITDEF_OBJ_MAX];
    int         color_idx;
    /* The texture a statue's every face takes, "" for none. */
    char        paint[32];
    /* The baked pieces, owned here: node names, parents, offsets and
     * the vertex to node map the piece transforms are composed over. */
    UnitMesh   *mesh;
    GL3D_Mesh  *gl;
    SDL_Texture *sheet;
    int sheet_pixels;
    GL3D_ModelBatch batches[MODEL_STORE_MAX_BATCHES];
    int         batch_count;
    /* Bounds at rest in model units, for culling, and the sphere that
     * holds them in map pixels once the model scale is applied. */
    float       aabb_min[3], aabb_max[3];
    float       radius_px;
    float       height_px;
    float       foot_radius_px;   /* the footprint's reach on the ground */
    /* An artist's model, not the shipped one. Its pictures are the
     * store's, shared by every colour of it, not this model's. */
    uint8_t     from_gltf;
    /* For an artist's model: the shipped model's node that each of
     * its nodes takes its piece state from, by name, or -1 for a piece
     * the script does not know. piece_src_count is the shipped node
     * count, which is how many pieces a unit's script keeps state for.
     * 0 when there is no shipped model behind the name. */
    int16_t     piece_src[UNIT_MESH_MAX_NODES];
    int         piece_src_count;
    /* Nodes that lie flat on the model's own ground plane at rest, and
     * the flat or empty nodes under them: a build pad, a floor. The 3D view draws a
     * building's flat ground pieces on the terrain rather than in it. */
    uint8_t     flat_node[UNIT_MESH_MAX_NODES];
    int         flat_count;
} GpuModel;

/* Which of a mesh's nodes lie flat on the model's ground plane (y = 0,
 * where the model stands) at rest, within half a pixel, with the flat or
 * empty nodes under such a node too, into flat (one byte a node).
 * Returns how many. */
int  ModelStore_FlatNodes(const UnitMesh *mesh, uint8_t *flat);

/* The model for an object name in a team colour, baked on first use
 * and cached. NULL when there is no such model or GL is not up. */
const GpuModel *ModelStore_Get(const char *object_name, int color_idx);

/* The shipped model painted all over with one texture, a stone or ice
 * statue (legacy:197875-197886). An artist's model is not painted. */
const GpuModel *ModelStore_GetPainted(const char *object_name, int color_idx,
                                      const char *paint);

/* Drop every cached model. Run with the GL context alive. */
void ModelStore_Clear(void);

/* How many models the store holds. */
int  ModelStore_Count(void);

/* An artist's model for a name that has no shipped model behind it,
 * such as a sprite feature's sequence name. NULL when the folder holds
 * none, and the miss is remembered so the folder is asked once. */
const GpuModel *ModelStore_GetArtists(const char *name);

#endif /* TAK_MODEL_STORE_H */
