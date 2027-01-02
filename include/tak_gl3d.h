/*
 * tak_gl3d.h -- the 3D view's renderer, the one place that touches GL.
 *
 * Everything the 3D view draws goes through this small API: a frame,
 * a camera, textures, meshes and three kinds of draw. The GL calls
 * live in gl3d.c and nowhere else, so moving to another graphics API
 * later is a change to one file. The feature level is the OpenGL ES
 * 2.0 subset of ES 3.0, which is what WebGL exposes and what SDL's
 * desktop GL context gives us in a compatibility profile.
 *
 * The SDL renderer keeps drawing the HUD through the same context, so
 * a frame here flushes SDL's queue first and puts back every piece of
 * GL state SDL caches before it returns.
 */
#ifndef TAK_GL3D_H
#define TAK_GL3D_H

#include <SDL.h>
#include <stdint.h>

typedef struct GL3D_Texture GL3D_Texture;
typedef struct GL3D_Mesh    GL3D_Mesh;

/* Vertex layouts, floats per vertex in brackets.
 *   TERRAIN: x y z, nx ny nz, u v                          (8)
 *   MODEL:   x y z, nx ny nz, u v, r g b a, node           (13)
 *   SPRITE:  x y z, u v, r g b a                           (9) */
typedef enum GL3D_Layout {
    GL3D_LAYOUT_TERRAIN = 0,
    GL3D_LAYOUT_MODEL   = 1,
    GL3D_LAYOUT_SPRITE  = 2,
    /* MODEL with a tangent after the node: what an artist's model
     * with a normal map draws through. */
    GL3D_LAYOUT_MODEL_PBR = 3
} GL3D_Layout;

/* Shared by every 3D backend, so vertex data means the same to each. */
static inline int GL3D_LayoutFloats(GL3D_Layout layout) {
    switch (layout) {
    case GL3D_LAYOUT_TERRAIN:   return 8;
    case GL3D_LAYOUT_MODEL:     return 13;
    case GL3D_LAYOUT_MODEL_PBR: return 17;
    case GL3D_LAYOUT_SPRITE:    return 9;
    default:                    return 0;
    }
}

/* One draw range of a model: a texture (an SDL texture the atlas
 * already uploaded, or one of ours, or neither for flat colour) and
 * the index range whose vertices belong to nodes node_lo..node_hi. */
typedef struct GL3D_ModelBatch {
    SDL_Texture  *sdl_tex;
    GL3D_Texture *tex;
    int           first_index;
    int           index_count;
    int           node_lo;
    int           node_hi;     /* inclusive */
    /* How the surface takes light, for a mesh in the MODEL_PBR
     * layout. A 3DO model leaves all of this zero. */
    GL3D_Texture *normal_tex;  /* NULL for none */
    GL3D_Texture *mr_tex;      /* rough in green, metal in blue, or NULL */
    GL3D_Texture *emissive_tex;
    float         emissive[3];
    float         metallic;
    float         roughness;
    float         normal_scale;
    float         alpha_cutoff; /* fainter fragments are dropped, 0 for none */
    uint8_t       blend;        /* drawn over what is there, not depth written */
    uint8_t       double_sided;
    uint8_t       pulse;        /* its emission breathes with the clock */
} GL3D_ModelBatch;

/* Bring up GL on the renderer's context. Returns 0, or -1 when the
 * renderer has no GL context or it lacks shaders. */
int  GL3D_Init(SDL_Window *window, SDL_Renderer *renderer);
void GL3D_Shutdown(void);
int  GL3D_Available(void);

/* Nodes one model draw can carry, from the context's uniform budget. */
int  GL3D_MaxNodesPerDraw(void);

/* Flush the SDL renderer, remember its GL state, and open the depth
 * buffer over the viewport (window pixels, y down). The sky colour
 * clears the viewport. EndFrame puts SDL's state back. */
void GL3D_BeginFrame(SDL_Renderer *renderer, int win_w, int win_h,
                     const SDL_Rect *viewport, const float sky[3]);
void GL3D_EndFrame(void);

void GL3D_SetCamera(const float viewproj[16], const float eye[3],
                    const float light_dir[3]);
/* The fog lookup: one byte per cell over the whole map, 0 unexplored,
 * 128 explored, 255 in sight. NULL draws everything lit. */
void GL3D_SetFog(GL3D_Texture *fog, float map_w, float map_h);

/* The clock the shaders breathe by, in seconds. Set once a frame. */
void GL3D_SetTime(float seconds);
/* Mix every model fragment this much of the way to a colour, for a
 * preview that says whether its site will take it. NULL or 0 for none. */
void GL3D_SetTint(const float rgb[3], float mix);

GL3D_Texture *GL3D_UploadTextureRGBA(const uint32_t *rgba, int w, int h,
                                     int mipmap, int linear);
GL3D_Texture *GL3D_UploadTextureGrey(const uint8_t *grey, int w, int h);
void GL3D_UpdateTextureGrey(GL3D_Texture *tex, const uint8_t *grey, int w, int h);
void GL3D_FreeTexture(GL3D_Texture *tex);

GL3D_Mesh *GL3D_UploadMesh(GL3D_Layout layout, const float *verts, int vert_count,
                           const uint16_t *indices, int index_count);
void GL3D_FreeMesh(GL3D_Mesh *mesh);

/* Opaque terrain, one texture, one index range of a TERRAIN mesh. */
void GL3D_DrawTerrain(const GL3D_Mesh *mesh, GL3D_Texture *tex,
                      int first_index, int index_count);

/* A model: its MODEL mesh, a model matrix, twelve floats per node
 * (a row major 3x3 rotation then a translation, node local to model
 * space), which nodes are hidden, and its batches. alpha under one
 * blends the whole model. */
/* Opaque model draws write depth, unless this has turned it off: the
 * 3D view draws flat ground pieces so they never hide what stands on
 * them. On again with 1. */
void GL3D_SetDepthWrite(int on);
/* Off: models write depth only, so a later translucent pass over the
 * same model blends only its front surface. */
void GL3D_SetColorWrite(int on);

/* Brackets the 3D view's opaque unit pass, in which a backend may group
 * draws of the same model. Draw order and the picture stay the same. */
void GL3D_BeginModelPass(void);
void GL3D_EndModelPass(void);

void GL3D_DrawModel(const GL3D_Mesh *mesh, const float model[16],
                    const float *node_xforms, const uint8_t *node_hidden,
                    int node_count, const GL3D_ModelBatch *batches,
                    int batch_count, float alpha);

/* Streamed SPRITE geometry: billboards with an alpha cut, or blended
 * translucent surfaces such as water with no depth write. */
void GL3D_DrawSprites(const float *verts, int vert_count,
                      const uint16_t *indices, int index_count,
                      GL3D_Texture *tex, int alpha_cut, int blend);

/* The classic view's models, drawn into SDL's window (units.c). No SDL
 * draw may come between Begin and End. Verts: x y z (1 nearest), u v, r g b a,
 * then the .shd row, in pixels. */
#define GL3D_CLASSIC_FLOATS 10
typedef enum GL3D_ClassicPass {
    GL3D_CLASSIC_OPAQUE = 0,   /* colour and depth */
    GL3D_CLASSIC_DEPTH  = 1,   /* depth only, the first of a translucent pair */
    GL3D_CLASSIC_COLOUR = 2    /* blended where the depth pass won */
} GL3D_ClassicPass;

int  GL3D_ClassicBegin(SDL_Renderer *renderer, int clear_depth);
/* With `index` and `ramp` a face is shaded on the GPU from a palette index
 * atlas; else `tex`, an SDL texture, or none for flat colour. */
void GL3D_ClassicDraw(SDL_Texture *tex, const GL3D_Texture *index, const GL3D_Texture *ramp,
                      const float *verts, int vert_count,
                      const uint16_t *indices, int index_count, GL3D_ClassicPass pass);
void GL3D_ClassicEnd(void);
/* GPU shading: 0 when the shading program builds and the window has depth. */
int  GL3D_ClassicShadeInit(SDL_Renderer *renderer);
/* An index atlas, luminance the palette index and alpha the coverage, and a
 * palette's 256 by 32 .shd ramp; nearest sampled. NULL on failure. */
GL3D_Texture *GL3D_UploadClassicIndex(const uint8_t *la, int w, int h);
GL3D_Texture *GL3D_UploadClassicRamp(const uint32_t *rgba);
/* The window's depth bits: 0 before the first session, -1 for none. */
int  GL3D_ClassicDepthBits(void);
/* The Visual page's Anti Aliasing: on, the classic sessions and the
 * desktop 3D view multisample where the window has samples. */
void GL3D_SetAntialias(int on);
/* A desktop window made with samples draws SDL's own batches without
 * them. Returns the samples it has, 0 for none. */
int  GL3D_WindowSamplesOff(void);
/* The renderer the helper was started on. */
SDL_Renderer *GL3D_Renderer(void);

#endif /* TAK_GL3D_H */
