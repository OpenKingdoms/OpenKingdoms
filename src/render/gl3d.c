/*
 * gl3d.c -- the 3D view's renderer, see tak_gl3d.h.
 *
 * The GL entry points are fetched through SDL on the desktop and are
 * the linked functions in the browser, behind one table, so the draw
 * code reads the same on both. Shaders are written to GLSL ES 1.00,
 * which every WebGL context and every desktop compatibility context
 * accepts, with only the version line differing.
 */

#include "tak_gl3d.h"
#include "tak_fog_mist.h"
#include "tak_memory.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __EMSCRIPTEN__
#include <GLES3/gl3.h>
#include <emscripten.h>
#define GLF(name) gl##name
#else
#include <SDL_opengl.h>
#define GLF(name) gl.name
#endif

#ifndef APIENTRY
#define APIENTRY
#endif

/* ── The entry points ─────────────────────────────────────────────── */

#define GL3D_FUNCS(X) \
    X(void,   Enable,           (GLenum)) \
    X(void,   Disable,          (GLenum)) \
    X(GLboolean, IsEnabled,     (GLenum)) \
    X(void,   GetIntegerv,      (GLenum, GLint *)) \
    X(void,   GetBooleanv,      (GLenum, GLboolean *)) \
    X(void,   GetFloatv,        (GLenum, GLfloat *)) \
    X(GLenum, GetError,         (void)) \
    X(const GLubyte *, GetString, (GLenum)) \
    X(void,   Viewport,         (GLint, GLint, GLsizei, GLsizei)) \
    X(void,   Scissor,          (GLint, GLint, GLsizei, GLsizei)) \
    X(void,   Clear,            (GLbitfield)) \
    X(void,   ClearColor,       (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void,   DepthFunc,        (GLenum)) \
    X(void,   DepthMask,        (GLboolean)) \
    X(void,   ColorMask,        (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void,   CullFace,         (GLenum)) \
    X(void,   FrontFace,        (GLenum)) \
    X(void,   BlendFunc,        (GLenum, GLenum)) \
    X(void,   BlendFuncSeparate,(GLenum, GLenum, GLenum, GLenum)) \
    X(void,   BlendEquation,    (GLenum)) \
    X(void,   BlendEquationSeparate, (GLenum, GLenum)) \
    X(void,   ActiveTexture,    (GLenum)) \
    X(void,   BindTexture,      (GLenum, GLuint)) \
    X(void,   GenTextures,      (GLsizei, GLuint *)) \
    X(void,   DeleteTextures,   (GLsizei, const GLuint *)) \
    X(void,   TexImage2D,       (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void,   TexSubImage2D,    (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void,   TexParameteri,    (GLenum, GLenum, GLint)) \
    X(void,   PixelStorei,      (GLenum, GLint)) \
    X(void,   GenBuffers,       (GLsizei, GLuint *)) \
    X(void,   DeleteBuffers,    (GLsizei, const GLuint *)) \
    X(void,   BindBuffer,       (GLenum, GLuint)) \
    X(void,   BufferData,       (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(GLuint, CreateShader,     (GLenum)) \
    X(void,   ShaderSource,     (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void,   CompileShader,    (GLuint)) \
    X(void,   GetShaderiv,      (GLuint, GLenum, GLint *)) \
    X(void,   GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void,   DeleteShader,     (GLuint)) \
    X(GLuint, CreateProgram,    (void)) \
    X(void,   AttachShader,     (GLuint, GLuint)) \
    X(void,   LinkProgram,      (GLuint)) \
    X(void,   GetProgramiv,     (GLuint, GLenum, GLint *)) \
    X(void,   GetProgramInfoLog,(GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void,   UseProgram,       (GLuint)) \
    X(void,   DeleteProgram,    (GLuint)) \
    X(GLint,  GetUniformLocation, (GLuint, const GLchar *)) \
    X(void,   BindAttribLocation, (GLuint, GLuint, const GLchar *)) \
    X(void,   Uniform1i,        (GLint, GLint)) \
    X(void,   Uniform1f,        (GLint, GLfloat)) \
    X(void,   Uniform2f,        (GLint, GLfloat, GLfloat)) \
    X(void,   Uniform3f,        (GLint, GLfloat, GLfloat, GLfloat)) \
    X(void,   Uniform4fv,       (GLint, GLsizei, const GLfloat *)) \
    X(void,   UniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat *)) \
    X(void,   VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void,   EnableVertexAttribArray, (GLuint)) \
    X(void,   DisableVertexAttribArray, (GLuint)) \
    X(void,   GetVertexAttribiv, (GLuint, GLenum, GLint *)) \
    X(void,   DrawElements,     (GLenum, GLsizei, GLenum, const void *))

#ifndef __EMSCRIPTEN__
static struct {
#define GL3D_DECL(ret, name, args) ret (APIENTRY *name) args;
    GL3D_FUNCS(GL3D_DECL)
#undef GL3D_DECL
    /* Optional render target for supersampling on GL 2.1. */
    void (APIENTRY *GenRenderbuffers)(GLsizei, GLuint *);
    void (APIENTRY *BindRenderbuffer)(GLenum, GLuint);
    void (APIENTRY *DeleteRenderbuffers)(GLsizei, const GLuint *);
    void (APIENTRY *RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
    void (APIENTRY *FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
    GLenum (APIENTRY *CheckFramebufferStatus)(GLenum);
    /* Optional: absent on a bare GL 2.1 context, then no mipmaps. */
    void (APIENTRY *GenerateMipmap)(GLenum);
    /* Desktop only, for putting SDL's fixed function arrays back. */
    void (APIENTRY *EnableClientState)(GLenum);
    void (APIENTRY *DisableClientState)(GLenum);
    void (APIENTRY *Color4f)(GLfloat, GLfloat, GLfloat, GLfloat);
} gl;
#ifndef GL_VERTEX_ARRAY
#define GL_VERTEX_ARRAY 0x8074
#define GL_COLOR_ARRAY 0x8076
#define GL_TEXTURE_COORD_ARRAY 0x8078
#endif
#endif

/* ── State ────────────────────────────────────────────────────────── */

struct GL3D_Texture { GLuint id; int w, h; SDL_GLContext ctx; };
struct GL3D_Mesh    { GLuint vbo, ibo; GL3D_Layout layout; int vert_count, index_count; };

typedef struct Program {
    GLuint id;
    GLint  u_vp, u_model, u_eye, u_light, u_tex, u_fog, u_mapsize;
    GLint  u_nodes, u_texscale, u_textured, u_alpha, u_alphacut;
    GLint  u_usefog, u_nodebase;
    GLint  u_tint, u_tintmix;
    /* The PBR program alone. */
    GLint  u_nrmtex, u_mrtex, u_emtex, u_hasnrm, u_hasmr, u_hasem;
    GLint  u_emissive, u_metallic, u_roughness, u_nrmscale, u_blend;
    GLint  u_cloud, u_layers;
    GLint  u_time, u_pulse, u_shading, u_volume;
    GLint  u_ramp;
} Program;

static struct {
    int         ready;
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_GLContext context;
    Program     terrain, model, model_pbr, sprite;
    const Program *common;   /* last program given the current frame uniforms */
    Program     classic;   /* the classic view's models, depth per model */
    Program     classic_shade;   /* the same, shaded through a palette ramp */
    int         max_nodes;
    /* The web scene and supersampled desktop scene render offscreen. */
    SDL_Texture *target;
    int         target_w, target_h;
    SDL_Rect    target_dst;
    int         in_target;
    /* SDL gives the target a colour attachment only. */
    GLuint      depth_rb;
    int         depth_w, depth_h;
    float       viewproj[16], eye[3], light[3];
    int         unlit, antialias, volume;
    float       time;               /* seconds, for what breathes */
    float       tint[3], tint_mix;
    GL3D_Texture *fog, *cloud;
    float layers[16];
    float       map_w, map_h;
    GLuint      stream_vbo, stream_ibo;
    /* SDL's GL state at BeginFrame, put back at EndFrame. */
    struct {
        GLint program, active_tex, tex2d, array_buf, elem_buf;
        GLint viewport[4], scissor[4];
        GLint blend_src_rgb, blend_dst_rgb, blend_src_a, blend_dst_a;
        GLint blend_eq_rgb, blend_eq_a, cull_mode, front_face, depth_func;
        GLboolean blend, scissor_on, depth_test, cull, depth_mask, color_mask[4];
        GLboolean tex2d_on, va_vertex, va_color, va_texcoord;
        GLint attrib_on[8];
        GLfloat clear_color[4], color[4];
    } saved;
    SDL_Texture *bound_sdl_tex;   /* the atlas bound through SDL this frame */
    /* Only consecutive opaque 3DO draws in the solid unit pass. A NULL
     * mesh means the next draw must establish all state from scratch. */
    struct {
        int active;
        const GL3D_Mesh *mesh;
        SDL_Texture *texture;
        int textured, node_base;
        float sx, sy;
    } opaque;
    int frame_open;
    int classic_open;      /* a GL3D_ClassicBegin session is running */
    GLuint classic_prog;   /* the program the session has in use */
    int classic_shade_failed;
    float classic_vp[16];
    int depth_bits;        /* the window's, read on the first session */
    int no_depth_write;    /* GL3D_SetDepthWrite(0) is in force */
    int no_color_write;    /* GL3D_SetColorWrite(0) is in force */
} g;

int GL3D_LayoutFloats(GL3D_Layout layout) {
    switch (layout) {
    case GL3D_LAYOUT_TERRAIN: return 8;
    case GL3D_LAYOUT_MODEL:   return 13;
    case GL3D_LAYOUT_MODEL_PBR: return 17;
    case GL3D_LAYOUT_SPRITE:  return 9;
    default: return 0;
    }
}

int GL3D_Available(void) { return g.ready; }
SDL_Renderer *GL3D_Renderer(void) { return g.ready ? g.renderer : NULL; }
int GL3D_MaxNodesPerDraw(void) { return g.max_nodes; }

/* ── Shaders ──────────────────────────────────────────────────────── */

#ifdef __EMSCRIPTEN__
#define GLSL_VERSION "#version 100\n"
#else
#define GLSL_VERSION "#version 120\n"
#endif
#define GLSL_PRECISION "#ifdef GL_ES\nprecision highp float;\n#endif\n"

/* Integrate extinction along a bounded eye ray through the viewer's fog.
 * Unexplored pixels start black. No terrain colour enters their mist. */
#define FOG_GLSL \
    "uniform float u_volume, u_time;\n" \
    "uniform vec2 u_mapsize;\n" \
    "uniform vec3 u_eye;\n" \
    "varying vec3 v_point;\n" \
    "uniform sampler2D u_cloud;\n" \
    "uniform vec4 layers[4];\n" \
    "vec3 rolling(vec3 scene, float f, vec3 point) {\n" \
    "  if (f < 0.25 || f >= 0.999 || layers[3].y <= 0.0) { return scene; }\n" \
    "  vec4 veil = layers[0];\n" \
    "  vec4 a = layers[1];\n" \
    "  vec4 b = layers[2];\n" \
    "  float c0 = texture2D(u_cloud, fract(point.xz * a.z + a.xy)).r;\n" \
    "  float c1 = texture2D(u_cloud, fract(point.xz * b.z + b.xy)).r;\n" \
    "  float tint = mix(mix(layers[3].x * veil.w, c0, a.w), c1, b.w);\n" \
    "  float weight = 1.0 - smoothstep(0.50,0.96,f);\n" \
    "  return (scene * (1.0 - weight * layers[3].y) + veil.rgb * (weight * tint)) * smoothstep(0.25,0.48,f);\n" \
    "}\n" \
    "float cloud(vec2 p) {\n" \
    "  vec2 a = floor(p);\n" \
    "  vec2 b = fract(p);\n" \
    "  vec2 w = b*b*(3.0 - 2.0*b);\n" \
    "  vec4 cells = dot(a, vec2(0.1031, 0.1397)) + vec4(0.0,0.1031,0.1397,0.2428);\n" \
    "  vec4 h = fract(cells);\n" \
    "  vec4 n = fract(h * (h + 17.23) * (h + 5.61));\n" \
    "  return mix(mix(n.x,n.y,w.x), mix(n.z,n.w,w.x), w.y) - 0.5;\n" \
    "}\n" \
    "vec3 mist(vec3 groundColor, float f) {\n" \
    "  vec3 scene = rolling(groundColor, f, v_point);\n" \
    "  if (u_volume < 0.5 || f >= 0.999) return scene;\n" \
    "  vec3 ray = u_eye - v_point;\n" \
    "  if (f < 0.25) {\n" \
    "    ray *= max(64.0, u_eye.y - 64.0) / max(ray.y, length(ray) * 0.10);\n" \
    "  }\n" \
    "  vec3 origin = u_eye - ray;\n" \
    "  float span = min(1.0, 104.0 / max(ray.y, 0.001));\n" \
    "  span = min(span, 260.0 / max(length(ray), 1.0));\n" \
    "  float tau = 0.0;\n" \
    "  for (int i = 0; i < 6; ++i) {\n" \
    "    float t = (float(i) + 0.5) / 6.0;\n" \
    "    vec3 q = origin + ray * (t * span);\n" \
    "    float cover = 1.0 - smoothstep(0.46, 0.99, texture2D(u_fog, q.xz / u_mapsize).r);\n" \
    "    float density = 1.0;\n" \
    "    if (layers[3].y > 0.0) {\n" \
    "      vec4 l = layers[1];\n" \
    "      vec2 uv = (q.xz + vec2(q.y * 0.4, -q.y * 0.2)) * l.z + l.xy;\n" \
    "      density = 0.32 + 1.4 * texture2D(u_cloud, fract(uv)).r;\n" \
    "    } else {\n" \
    "      vec2 p = (q.xz + vec2(5.0,-3.0) * u_time) * 0.008 + vec2(0.004,-0.003) * q.y;\n" \
    "      float curl = cloud(p);\n" \
    "      float billow = cloud(vec2(1.84*p.x + 1.37*p.y, 1.84*p.y - 1.37*p.x) + curl);\n" \
    "      density = 1.0 + 1.10*curl + 0.72*billow;\n" \
    "    }\n" \
    "    tau += cover * (1.0 - 0.85*t) * density;\n" \
    "  }\n" \
    "  float opacity = 1.0 - exp(-tau * length(ray) * span * 0.0028);\n" \
    "  float edge = smoothstep(0.25, 0.48, f);\n" \
    "  float strength = layers[3].y > 0.0 ? 1.0 - 0.75 * edge : 1.0;\n" \
    "  float explored = layers[3].y > 0.0 ? edge : smoothstep(0.08, 0.53, f);\n" \
    "  vec3 air = mix(vec3(0.115,0.145,0.19), vec3(0.33,0.395,0.47), explored);\n" \
    "  return mix(scene, air, opacity * (1.0 - smoothstep(0.65,1.0,f)) * strength);\n" \
    "}\n"

static const char *k_terrain_vs =
    GLSL_VERSION GLSL_PRECISION
    "attribute vec3 a_pos; attribute vec3 a_nrm; attribute vec2 a_uv;\n"
    "uniform mat4 u_vp; uniform vec3 u_light; uniform vec3 u_eye; uniform vec2 u_mapsize;\n"
    "varying vec2 v_uv; varying float v_light; varying vec2 v_fog; varying float v_dist;\n"
    "varying vec3 v_point;\n"
    "uniform float u_shading;\n"
    "void main() {\n"
    "  v_point = a_pos;\n"
    "  gl_Position = u_vp * vec4(a_pos, 1.0);\n"
    "  v_uv = a_uv;\n"
    "  v_light = u_shading < 0.5 ? 1.0 : 0.58 + 0.42 * max(dot(normalize(a_nrm), u_light), 0.0);\n"
    "  v_fog = a_pos.xz / u_mapsize;\n"
    "  v_dist = length(a_pos - u_eye);\n"
    "}\n";

static const char *k_terrain_fs =
    GLSL_VERSION GLSL_PRECISION
    "uniform sampler2D u_tex; uniform sampler2D u_fog;\n"
    FOG_GLSL
    "varying vec2 v_uv; varying float v_light; varying vec2 v_fog; varying float v_dist;\n"
    "void main() {\n"
    "  vec3 c = texture2D(u_tex, v_uv).rgb * v_light;\n"
    "  float f = texture2D(u_fog, v_fog).r;\n"
    "  float vis = f < 0.25 ? 0.0 : (f < 0.75 && layers[3].y <= 0.0 ? 0.5 : 1.0);\n"
    "  float haze = clamp((v_dist - 2500.0) / 9000.0, 0.0, 0.55);\n"
    "  c = mix(c * vis, vec3(0.62, 0.70, 0.80), haze * step(0.25, f));\n"
    "  gl_FragColor = vec4(mist(c, f), 1.0);\n"
    "}\n";

/* %d is the node budget, filled in at build time. */
static const char *k_model_vs_fmt =
    GLSL_VERSION GLSL_PRECISION
    "attribute vec3 a_pos; attribute vec3 a_nrm; attribute vec2 a_uv;\n"
    "attribute vec4 a_col; attribute float a_node;\n"
    "uniform mat4 u_vp; uniform mat4 u_model; uniform vec4 u_nodes[%d];\n"
    "uniform vec2 u_texscale; uniform vec3 u_light; uniform vec3 u_eye;\n"
    "uniform float u_nodebase;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying vec3 v_face; varying vec3 v_world; varying float v_dist;\n"
    "void main() {\n"
    "  int n = (int(a_node) - int(u_nodebase)) * 3;\n"
#ifdef __EMSCRIPTEN__
    /* ES 1.00 guarantees a uniform array index only as a constant or
     * a loop counter, so the row is found by walking. */
    "  vec4 r0 = u_nodes[0]; vec4 r1 = u_nodes[1]; vec4 r2 = u_nodes[2];\n"
    "  for (int i = 0; i < %d; i += 3) {\n"
    "    if (i == n) { r0 = u_nodes[i]; r1 = u_nodes[i + 1]; r2 = u_nodes[i + 2]; }\n"
    "  }\n"
#else
    "  vec4 r0 = u_nodes[n]; vec4 r1 = u_nodes[n + 1]; vec4 r2 = u_nodes[n + 2];\n"
#endif
    "  vec3 p = vec3(dot(r0.xyz, a_pos) + r0.w, dot(r1.xyz, a_pos) + r1.w, dot(r2.xyz, a_pos) + r2.w);\n"
    "  vec3 nn = vec3(dot(r0.xyz, a_nrm), dot(r1.xyz, a_nrm), dot(r2.xyz, a_nrm));\n"
    "  vec4 wp = u_model * vec4(p, 1.0);\n"
    "  vec3 wn = normalize(mat3(u_model) * nn);\n"
    "  gl_Position = u_vp * wp;\n"
    "  v_uv = a_uv * u_texscale;\n"
    "  v_col = a_col;\n"
    "  v_face = wn; v_world = wp.xyz;\n"
    "  v_dist = length(wp.xyz - u_eye);\n"
    "}\n";

/* Face the generated 3DO normal toward the visible triangle, including
 * reversed fans. ES 1.00 without derivatives uses the eye direction. */
static const char *k_model_fs =
    GLSL_VERSION
#ifdef __EMSCRIPTEN__
    "#ifdef GL_OES_standard_derivatives\n"
    "#extension GL_OES_standard_derivatives : enable\n"
    "#endif\n"
#endif
    GLSL_PRECISION
    "uniform vec3 u_light; uniform vec3 u_eye;\n"
    "uniform sampler2D u_tex; uniform float u_textured; uniform float u_alpha;\n"
    "uniform vec3 u_tint; uniform float u_tintmix;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying vec3 v_face; varying vec3 v_world; varying float v_dist;\n"
    "uniform float u_shading;\n"
    "void main() {\n"
    "  vec4 t = u_textured > 0.5 ? texture2D(u_tex, v_uv) : vec4(1.0);\n"
    "  vec4 c = t * v_col;\n"
    "  vec3 n = normalize(v_face);\n"
    "#if defined(GL_ES) && !defined(GL_OES_standard_derivatives)\n"
    "  vec3 face = u_eye - v_world;\n"
    "#else\n"
    "  vec3 face = cross(dFdx(v_world), dFdy(v_world));\n"
    "#endif\n"
    "  if (dot(n, face) < 0.0) n = -n;\n"
    "  float light = u_shading < 0.5 ? 1.0 : 0.5 + 0.5 * max(dot(n, u_light), 0.0);\n"
    "  if (c.a < 0.2) discard;\n"
    "  float haze = clamp((v_dist - 2500.0) / 9000.0, 0.0, 0.55);\n"
    "  vec3 lit = mix(c.rgb * light, u_tint, u_tintmix);\n"
    "  vec3 rgb = mix(lit, vec3(0.62, 0.70, 0.80), haze);\n"
    "  gl_FragColor = vec4(rgb, c.a * u_alpha);\n"
    "}\n";

/* The same piece transform, with a tangent carried along so the
 * fragment can bend its normal by a map. The bitangent's sign is the
 * tangent's fourth number, as glTF has it. */
static const char *k_model_pbr_vs_fmt =
    GLSL_VERSION GLSL_PRECISION
    "attribute vec3 a_pos; attribute vec3 a_nrm; attribute vec2 a_uv;\n"
    "attribute vec4 a_col; attribute float a_node; attribute vec4 a_tan;\n"
    "uniform mat4 u_vp; uniform mat4 u_model; uniform vec4 u_nodes[%d];\n"
    "uniform vec2 u_texscale; uniform float u_nodebase;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying vec3 v_nrm; varying vec3 v_tan;\n"
    "varying vec3 v_bit; varying vec3 v_wpos;\n"
    "void main() {\n"
    "  int n = (int(a_node) - int(u_nodebase)) * 3;\n"
#ifdef __EMSCRIPTEN__
    "  vec4 r0 = u_nodes[0]; vec4 r1 = u_nodes[1]; vec4 r2 = u_nodes[2];\n"
    "  for (int i = 0; i < %d; i += 3) {\n"
    "    if (i == n) { r0 = u_nodes[i]; r1 = u_nodes[i + 1]; r2 = u_nodes[i + 2]; }\n"
    "  }\n"
#else
    "  vec4 r0 = u_nodes[n]; vec4 r1 = u_nodes[n + 1]; vec4 r2 = u_nodes[n + 2];\n"
#endif
    "  vec3 p = vec3(dot(r0.xyz, a_pos) + r0.w, dot(r1.xyz, a_pos) + r1.w, dot(r2.xyz, a_pos) + r2.w);\n"
    "  vec3 nn = vec3(dot(r0.xyz, a_nrm), dot(r1.xyz, a_nrm), dot(r2.xyz, a_nrm));\n"
    "  vec3 tt = vec3(dot(r0.xyz, a_tan.xyz), dot(r1.xyz, a_tan.xyz), dot(r2.xyz, a_tan.xyz));\n"
    "  vec4 wp = u_model * vec4(p, 1.0);\n"
    /* Gltf_ToUnitMesh already converted the normal to the model basis. */
    "  vec3 wn = normalize(mat3(u_model) * nn);\n"
    "  vec3 wt = mat3(u_model) * tt;\n"
    "  float tl = length(wt);\n"
    "  wt = tl > 0.0 ? wt / tl : vec3(0.0);\n"
    "  gl_Position = u_vp * wp;\n"
    "  v_uv = a_uv * u_texscale;\n"
    "  v_col = a_col;\n"
    "  v_nrm = wn;\n"
    "  v_tan = wt;\n"
    "  v_bit = cross(wn, wt) * a_tan.w;\n"
    "  v_wpos = wp.xyz;\n"
    "}\n";

/* Half lambert like the shipped models, so the two sit together, with
 * a highlight whose sharpness and colour come from roughness and
 * metal, and light the surface gives off added on top. */
static const char *k_model_pbr_fs =
    GLSL_VERSION GLSL_PRECISION
    "uniform sampler2D u_tex; uniform sampler2D u_nrmtex; uniform sampler2D u_mrtex;\n"
    "uniform sampler2D u_emtex;\n"
    "uniform float u_textured; uniform float u_hasnrm; uniform float u_hasmr; uniform float u_hasem;\n"
    "uniform float u_alpha; uniform float u_alphacut; uniform float u_blend;\n"
    "uniform float u_metallic; uniform float u_roughness; uniform float u_nrmscale;\n"
    "uniform float u_time; uniform float u_pulse;\n"
    "uniform vec3 u_emissive; uniform vec3 u_light; uniform vec3 u_eye;\n"
    "uniform vec3 u_tint; uniform float u_tintmix;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying vec3 v_nrm; varying vec3 v_tan;\n"
    "varying vec3 v_bit; varying vec3 v_wpos;\n"
    "uniform float u_shading;\n"
    "void main() {\n"
    "  vec4 t = u_textured > 0.5 ? texture2D(u_tex, v_uv) : vec4(1.0);\n"
    "  vec4 c = t * v_col;\n"
    "  if (u_alphacut > 0.0 && c.a < u_alphacut) discard;\n"
    "  float alpha = u_blend > 0.5 ? c.a : 1.0;\n"
    "  vec3 N = normalize(v_nrm);\n"
    "  if (u_hasnrm > 0.5) {\n"
    "    vec3 tn = texture2D(u_nrmtex, v_uv).xyz * 2.0 - 1.0;\n"
    "    tn.xy *= u_nrmscale;\n"
    "    vec3 T = v_tan; vec3 B = v_bit;\n"
    "    if (dot(T, T) > 0.0 && dot(B, B) > 0.0) N = normalize(tn.x * normalize(T) + tn.y * normalize(B) + tn.z * N);\n"
    "  }\n"
    "  float rough = u_roughness; float metal = u_metallic;\n"
    "  if (u_hasmr > 0.5) { vec4 mr = texture2D(u_mrtex, v_uv); rough *= mr.g; metal *= mr.b; }\n"
    "  rough = clamp(rough, 0.04, 1.0);\n"
    "  vec3 L = normalize(u_light);\n"
    "  vec3 V = normalize(u_eye - v_wpos);\n"
    "  vec3 H = normalize(L + V);\n"
    "  float ndl = max(dot(N, L), 0.0);\n"
    "  float ndh = max(dot(N, H), 0.0);\n"
    "  float diff = 0.5 + 0.5 * ndl;\n"
    "  float shin = mix(96.0, 4.0, rough);\n"
    "  float spec = pow(ndh, shin) * (1.0 - 0.75 * rough) * ndl;\n"
    "  vec3 f0 = mix(vec3(0.04), c.rgb, metal);\n"
    /* Light glances off a smooth surface at its edges: the Schlick
     * fraction, faded out as the surface roughens. Glass and polished
     * metal read as such; stone stays stone. */
    "  float ndv = max(dot(N, V), 0.0);\n"
    "  float rim = pow(1.0 - ndv, 5.0) * (1.0 - rough) * (1.0 - rough);\n"
    "  vec3 fspec = f0 + (vec3(1.0) - f0) * rim;\n"
    "  vec3 rgb = c.rgb * (1.0 - 0.9 * metal) * diff + fspec * spec + fspec * rim * 0.5;\n"
    /* A glowing part breathes over about two seconds. */
    "  float breath = u_pulse > 0.5 ? 0.6 + 0.4 * sin(u_time * 3.0) : 1.0;\n"
    "  vec3 em = (u_hasem > 0.5 ? texture2D(u_emtex, v_uv).rgb : vec3(1.0)) * u_emissive * breath;\n"
    "  rgb = mix(c.rgb, rgb, u_shading) + em;\n"
    "  rgb = mix(rgb, u_tint, u_tintmix);\n"
    "  float haze = clamp((length(v_wpos - u_eye) - 2500.0) / 9000.0, 0.0, 0.55);\n"
    "  rgb = mix(rgb, vec3(0.62, 0.70, 0.80), haze);\n"
    "  gl_FragColor = vec4(rgb, alpha * u_alpha);\n"
    "}\n";

static const char *k_sprite_vs =
    GLSL_VERSION GLSL_PRECISION
    "attribute vec3 a_pos; attribute vec2 a_uv; attribute vec4 a_col;\n"
    "uniform mat4 u_vp; uniform vec3 u_eye; uniform vec2 u_mapsize;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying float v_dist; varying vec2 v_fog;\n"
    "varying vec3 v_point;\n"
    "void main() {\n"
    "  v_point = a_pos;\n"
    "  gl_Position = u_vp * vec4(a_pos, 1.0);\n"
    "  v_uv = a_uv; v_col = a_col;\n"
    "  v_dist = length(a_pos - u_eye);\n"
    "  v_fog = a_pos.xz / u_mapsize;\n"
    "}\n";

static const char *k_sprite_fs =
    GLSL_VERSION GLSL_PRECISION
    "uniform sampler2D u_tex; uniform sampler2D u_fog;\n"
    FOG_GLSL
    "uniform float u_textured; uniform float u_alphacut; uniform float u_usefog;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying float v_dist; varying vec2 v_fog;\n"
    "void main() {\n"
    "  vec4 t = u_textured > 0.5 ? texture2D(u_tex, v_uv) : vec4(1.0);\n"
    "  vec4 c = t * v_col;\n"
    "  if (c.a < u_alphacut) discard;\n"
    "  float f = u_usefog > 0.5 ? texture2D(u_fog, v_fog).r : 1.0;\n"
    "  float vis = f < 0.25 ? 0.0 : (f < 0.75 && layers[3].y <= 0.0 ? 0.5 : 1.0);\n"
    "  if (f < 0.25) discard;\n"
    "  float haze = clamp((v_dist - 2500.0) / 9000.0, 0.0, 0.55);\n"
    "  gl_FragColor = vec4(mist(mix(c.rgb * vis, vec3(0.62, 0.70, 0.80), haze), f), c.a);\n"
    "}\n";

static GLuint compile(GLenum kind, const char *src) {
    GLuint s = GLF(CreateShader)(kind);
    const GLchar *srcs[1] = { src };
    GLF(ShaderSource)(s, 1, srcs, NULL);
    GLF(CompileShader)(s);
    GLint ok = 0;
    GLF(GetShaderiv)(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        GLsizei n = 0;
        GLF(GetShaderInfoLog)(s, (GLsizei)sizeof(log), &n, log);
        fprintf(stderr, "GL3D: shader failed: %.*s\n", (int)n, log);
        GLF(DeleteShader)(s);
        return 0;
    }
    return s;
}

static int build_program(Program *p, const char *vs_src, const char *fs_src) {
    memset(p, 0, sizeof(*p));
    GLuint vs = compile(GL_VERTEX_SHADER, vs_src);
    GLuint fs = compile(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs) return -1;
    p->id = GLF(CreateProgram)();
    GLF(AttachShader)(p->id, vs);
    GLF(AttachShader)(p->id, fs);
    GLF(BindAttribLocation)(p->id, 0, "a_pos");
    GLF(BindAttribLocation)(p->id, 1, "a_nrm");
    GLF(BindAttribLocation)(p->id, 2, "a_uv");
    GLF(BindAttribLocation)(p->id, 3, "a_col");
    GLF(BindAttribLocation)(p->id, 4, "a_node");
    GLF(BindAttribLocation)(p->id, 5, "a_tan");
    GLF(LinkProgram)(p->id);
    GLF(DeleteShader)(vs);
    GLF(DeleteShader)(fs);
    GLint ok = 0;
    GLF(GetProgramiv)(p->id, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        GLsizei n = 0;
        GLF(GetProgramInfoLog)(p->id, (GLsizei)sizeof(log), &n, log);
        fprintf(stderr, "GL3D: link failed: %.*s\n", (int)n, log);
        GLF(DeleteProgram)(p->id);
        p->id = 0;
        return -1;
    }
    p->u_vp       = GLF(GetUniformLocation)(p->id, "u_vp");
    p->u_model    = GLF(GetUniformLocation)(p->id, "u_model");
    p->u_eye      = GLF(GetUniformLocation)(p->id, "u_eye");
    p->u_light    = GLF(GetUniformLocation)(p->id, "u_light");
    p->u_tex      = GLF(GetUniformLocation)(p->id, "u_tex");
    p->u_fog      = GLF(GetUniformLocation)(p->id, "u_fog");
    p->u_mapsize  = GLF(GetUniformLocation)(p->id, "u_mapsize");
    p->u_nodes    = GLF(GetUniformLocation)(p->id, "u_nodes");
    p->u_texscale = GLF(GetUniformLocation)(p->id, "u_texscale");
    p->u_textured = GLF(GetUniformLocation)(p->id, "u_textured");
    p->u_alpha    = GLF(GetUniformLocation)(p->id, "u_alpha");
    p->u_alphacut = GLF(GetUniformLocation)(p->id, "u_alphacut");
    p->u_usefog   = GLF(GetUniformLocation)(p->id, "u_usefog");
    p->u_nodebase = GLF(GetUniformLocation)(p->id, "u_nodebase");
    p->u_tint     = GLF(GetUniformLocation)(p->id, "u_tint");
    p->u_tintmix  = GLF(GetUniformLocation)(p->id, "u_tintmix");
    p->u_ramp     = GLF(GetUniformLocation)(p->id, "u_ramp");
    p->u_nrmtex   = GLF(GetUniformLocation)(p->id, "u_nrmtex");
    p->u_mrtex    = GLF(GetUniformLocation)(p->id, "u_mrtex");
    p->u_emtex    = GLF(GetUniformLocation)(p->id, "u_emtex");
    p->u_hasnrm   = GLF(GetUniformLocation)(p->id, "u_hasnrm");
    p->u_hasmr    = GLF(GetUniformLocation)(p->id, "u_hasmr");
    p->u_hasem    = GLF(GetUniformLocation)(p->id, "u_hasem");
    p->u_emissive = GLF(GetUniformLocation)(p->id, "u_emissive");
    p->u_metallic = GLF(GetUniformLocation)(p->id, "u_metallic");
    p->u_roughness = GLF(GetUniformLocation)(p->id, "u_roughness");
    p->u_nrmscale = GLF(GetUniformLocation)(p->id, "u_nrmscale");
    p->u_blend    = GLF(GetUniformLocation)(p->id, "u_blend");
    p->u_shading  = GLF(GetUniformLocation)(p->id, "u_shading");
    p->u_cloud    = GLF(GetUniformLocation)(p->id, "u_cloud");
    p->u_layers   = GLF(GetUniformLocation)(p->id, "layers[0]");
    p->u_volume   = GLF(GetUniformLocation)(p->id, "u_volume");
    p->u_time     = GLF(GetUniformLocation)(p->id, "u_time");
    p->u_pulse    = GLF(GetUniformLocation)(p->id, "u_pulse");
    return 0;
}

/* The model vertex shaders take the node row count in their text. */
static char *format_model_vs(const char *fmt, int nodes) {
    char *out = (char *)tak_malloc(strlen(fmt) + 64);
    if (!out) return NULL;
#ifdef __EMSCRIPTEN__
    sprintf(out, fmt, nodes * 3, nodes * 3);
#else
    sprintf(out, fmt, nodes * 3);
#endif
    return out;
}

/* ── Init ─────────────────────────────────────────────────────────── */

int GL3D_Init(SDL_Window *window, SDL_Renderer *renderer) {
    /* A helper still up from a renderer since destroyed holds nothing usable. */
    if (g.ready && g.renderer == renderer && g.context == SDL_GL_GetCurrentContext()) return 0;
    memset(&g, 0, sizeof(g));
    if (!window || !renderer) return -1;
    g.context = SDL_GL_GetCurrentContext();
    if (!g.context) {
        fprintf(stderr, "GL3D: the renderer has no GL context\n");
        return -1;
    }
#ifndef __EMSCRIPTEN__
#define GL3D_LOAD(ret, name, args) \
    gl.name = (ret (APIENTRY *) args)SDL_GL_GetProcAddress("gl" #name); \
    if (!gl.name) { fprintf(stderr, "GL3D: no gl" #name "\n"); return -1; }
    GL3D_FUNCS(GL3D_LOAD)
#undef GL3D_LOAD
#define OPTIONAL_FBO(name) do { \
        void *proc = SDL_GL_GetProcAddress("gl" #name); \
        if (!proc) proc = SDL_GL_GetProcAddress("gl" #name "EXT"); \
        memcpy(&gl.name, &proc, sizeof gl.name); \
    } while (0)
    OPTIONAL_FBO(GenRenderbuffers);
    OPTIONAL_FBO(BindRenderbuffer);
    OPTIONAL_FBO(DeleteRenderbuffers);
    OPTIONAL_FBO(RenderbufferStorage);
    OPTIONAL_FBO(FramebufferRenderbuffer);
    OPTIONAL_FBO(CheckFramebufferStatus);
#undef OPTIONAL_FBO
    gl.GenerateMipmap = (void (APIENTRY *)(GLenum))SDL_GL_GetProcAddress("glGenerateMipmap");
    gl.EnableClientState = (void (APIENTRY *)(GLenum))SDL_GL_GetProcAddress("glEnableClientState");
    gl.DisableClientState = (void (APIENTRY *)(GLenum))SDL_GL_GetProcAddress("glDisableClientState");
    gl.Color4f = (void (APIENTRY *)(GLfloat, GLfloat, GLfloat, GLfloat))SDL_GL_GetProcAddress("glColor4f");
#endif
    g.window = window;
    g.renderer = renderer;

    /* The node budget: three vec4 rows per node out of the vertex
     * uniform store, less what the matrices take. */
    GLint vec4s = 0;
#ifdef __EMSCRIPTEN__
    GLF(GetIntegerv)(GL_MAX_VERTEX_UNIFORM_VECTORS, &vec4s);
#else
    GLF(GetIntegerv)(GL_MAX_VERTEX_UNIFORM_COMPONENTS, &vec4s);
    vec4s /= 4;
#endif
    (void)GLF(GetError)();
    int nodes = (vec4s - 16) / 3;
    if (nodes > 64) nodes = 64;
    if (nodes < 8) nodes = 8;
    g.max_nodes = nodes;

    char *model_vs = format_model_vs(k_model_vs_fmt, nodes);
    char *pbr_vs = format_model_vs(k_model_pbr_vs_fmt, nodes);
    if (!model_vs || !pbr_vs) {
        if (model_vs) tak_free(model_vs);
        if (pbr_vs) tak_free(pbr_vs);
        return -1;
    }
    int rc = build_program(&g.terrain, k_terrain_vs, k_terrain_fs);
    if (rc == 0) rc = build_program(&g.model, model_vs, k_model_fs);
    if (rc == 0) rc = build_program(&g.model_pbr, pbr_vs, k_model_pbr_fs);
    if (rc == 0) rc = build_program(&g.sprite, k_sprite_vs, k_sprite_fs);
    tak_free(model_vs);
    tak_free(pbr_vs);
    if (rc != 0) return -1;

    GLF(GenBuffers)(1, &g.stream_vbo);
    GLF(GenBuffers)(1, &g.stream_ibo);
    fprintf(stderr, "GL3D: %s, %d nodes per draw\n",
            (const char *)GLF(GetString)(GL_VERSION), g.max_nodes);
    g.ready = 1;
    return 0;
}

void GL3D_Shutdown(void) {
    if (!g.ready) return;
    if (g.terrain.id) GLF(DeleteProgram)(g.terrain.id);
    if (g.model.id)   GLF(DeleteProgram)(g.model.id);
    if (g.model_pbr.id) GLF(DeleteProgram)(g.model_pbr.id);
    if (g.sprite.id)  GLF(DeleteProgram)(g.sprite.id);
    if (g.classic.id) GLF(DeleteProgram)(g.classic.id);
    if (g.classic_shade.id) GLF(DeleteProgram)(g.classic_shade.id);
    if (g.stream_vbo) GLF(DeleteBuffers)(1, &g.stream_vbo);
    if (g.stream_ibo) GLF(DeleteBuffers)(1, &g.stream_ibo);
    if (g.depth_rb) GLF(DeleteRenderbuffers)(1, &g.depth_rb);
    if (g.target) SDL_DestroyTexture(g.target);
    memset(&g, 0, sizeof(g));
}

/* ── Frame ────────────────────────────────────────────────────────── */

static void save_state(void) {
    GLF(GetIntegerv)(GL_CURRENT_PROGRAM, &g.saved.program);
    GLF(GetIntegerv)(GL_ACTIVE_TEXTURE, &g.saved.active_tex);
    GLF(GetIntegerv)(GL_TEXTURE_BINDING_2D, &g.saved.tex2d);
    GLF(GetIntegerv)(GL_ARRAY_BUFFER_BINDING, &g.saved.array_buf);
    GLF(GetIntegerv)(GL_ELEMENT_ARRAY_BUFFER_BINDING, &g.saved.elem_buf);
    GLF(GetIntegerv)(GL_VIEWPORT, g.saved.viewport);
    GLF(GetIntegerv)(GL_SCISSOR_BOX, g.saved.scissor);
    GLF(GetIntegerv)(GL_BLEND_SRC_RGB, &g.saved.blend_src_rgb);
    GLF(GetIntegerv)(GL_BLEND_DST_RGB, &g.saved.blend_dst_rgb);
    GLF(GetIntegerv)(GL_BLEND_SRC_ALPHA, &g.saved.blend_src_a);
    GLF(GetIntegerv)(GL_BLEND_DST_ALPHA, &g.saved.blend_dst_a);
    GLF(GetIntegerv)(GL_BLEND_EQUATION_RGB, &g.saved.blend_eq_rgb);
    GLF(GetIntegerv)(GL_BLEND_EQUATION_ALPHA, &g.saved.blend_eq_a);
    GLF(GetIntegerv)(GL_CULL_FACE_MODE, &g.saved.cull_mode);
    GLF(GetIntegerv)(GL_FRONT_FACE, &g.saved.front_face);
    GLF(GetIntegerv)(GL_DEPTH_FUNC, &g.saved.depth_func);
    g.saved.blend      = GLF(IsEnabled)(GL_BLEND);
    g.saved.scissor_on = GLF(IsEnabled)(GL_SCISSOR_TEST);
    g.saved.depth_test = GLF(IsEnabled)(GL_DEPTH_TEST);
    g.saved.cull       = GLF(IsEnabled)(GL_CULL_FACE);
    GLF(GetBooleanv)(GL_DEPTH_WRITEMASK, &g.saved.depth_mask);
    GLF(GetBooleanv)(GL_COLOR_WRITEMASK, g.saved.color_mask);
    /* SDL sets its clear colour and its draw colour only when they
     * change, so both have to come back exactly as they were. */
    GLF(GetFloatv)(GL_COLOR_CLEAR_VALUE, g.saved.clear_color);
#ifndef __EMSCRIPTEN__
    GLF(GetFloatv)(GL_CURRENT_COLOR, g.saved.color);
#endif
    for (int i = 0; i < 8; i++) {
        g.saved.attrib_on[i] = 0;
        GLF(GetVertexAttribiv)((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &g.saved.attrib_on[i]);
    }
#ifndef __EMSCRIPTEN__
    g.saved.tex2d_on    = GLF(IsEnabled)(GL_TEXTURE_2D);
    g.saved.va_vertex   = GLF(IsEnabled)(GL_VERTEX_ARRAY);
    g.saved.va_color    = GLF(IsEnabled)(GL_COLOR_ARRAY);
    g.saved.va_texcoord = GLF(IsEnabled)(GL_TEXTURE_COORD_ARRAY);
#endif
    (void)GLF(GetError)();
}

static void set_enabled(GLenum cap, GLboolean on) {
    if (on) GLF(Enable)(cap); else GLF(Disable)(cap);
}

static void restore_state(void) {
    for (int i = 0; i < 8; i++) {
        if (g.saved.attrib_on[i]) GLF(EnableVertexAttribArray)((GLuint)i);
        else GLF(DisableVertexAttribArray)((GLuint)i);
    }
    GLF(BindBuffer)(GL_ARRAY_BUFFER, (GLuint)g.saved.array_buf);
    GLF(BindBuffer)(GL_ELEMENT_ARRAY_BUFFER, (GLuint)g.saved.elem_buf);
    GLF(UseProgram)((GLuint)g.saved.program);
    GLF(ActiveTexture)((GLenum)g.saved.active_tex);
    if (g.bound_sdl_tex) {
        /* Unbinding through SDL keeps its texture cache truthful. */
        SDL_GL_UnbindTexture(g.bound_sdl_tex);
        g.bound_sdl_tex = NULL;
    } else {
        GLF(BindTexture)(GL_TEXTURE_2D, (GLuint)g.saved.tex2d);
#ifndef __EMSCRIPTEN__
        set_enabled(GL_TEXTURE_2D, g.saved.tex2d_on);
#endif
    }
    GLF(Viewport)(g.saved.viewport[0], g.saved.viewport[1],
                  g.saved.viewport[2], g.saved.viewport[3]);
    GLF(Scissor)(g.saved.scissor[0], g.saved.scissor[1],
                 g.saved.scissor[2], g.saved.scissor[3]);
    set_enabled(GL_SCISSOR_TEST, g.saved.scissor_on);
    set_enabled(GL_BLEND, g.saved.blend);
    GLF(BlendFuncSeparate)((GLenum)g.saved.blend_src_rgb, (GLenum)g.saved.blend_dst_rgb,
                           (GLenum)g.saved.blend_src_a, (GLenum)g.saved.blend_dst_a);
    GLF(BlendEquationSeparate)((GLenum)g.saved.blend_eq_rgb, (GLenum)g.saved.blend_eq_a);
    set_enabled(GL_DEPTH_TEST, g.saved.depth_test);
    GLF(DepthFunc)((GLenum)g.saved.depth_func);
    GLF(DepthMask)(g.saved.depth_mask);
    GLF(ColorMask)(g.saved.color_mask[0], g.saved.color_mask[1],
                   g.saved.color_mask[2], g.saved.color_mask[3]);
    set_enabled(GL_CULL_FACE, g.saved.cull);
    GLF(CullFace)((GLenum)g.saved.cull_mode);
    GLF(FrontFace)((GLenum)g.saved.front_face);
    GLF(ClearColor)(g.saved.clear_color[0], g.saved.clear_color[1],
                    g.saved.clear_color[2], g.saved.clear_color[3]);
#ifndef __EMSCRIPTEN__
    if (gl.Color4f) {
        gl.Color4f(g.saved.color[0], g.saved.color[1], g.saved.color[2], g.saved.color[3]);
    }
    if (gl.EnableClientState && gl.DisableClientState) {
        (g.saved.va_vertex ? gl.EnableClientState : gl.DisableClientState)(GL_VERTEX_ARRAY);
        (g.saved.va_color ? gl.EnableClientState : gl.DisableClientState)(GL_COLOR_ARRAY);
        (g.saved.va_texcoord ? gl.EnableClientState : gl.DisableClientState)(GL_TEXTURE_COORD_ARRAY);
    }
#endif
    (void)GLF(GetError)();
}

/* The framebuffer SDL binds for its target texture has no depth
 * attachment, so one of ours is attached each frame. Without it
 * nothing in the scene is depth tested. */
static int attach_depth(int w, int h) {
    GLint fbo = 0;
    GLF(GetIntegerv)(GL_FRAMEBUFFER_BINDING, &fbo);
    if (fbo == 0) return 0;
    if (g.depth_rb && (g.depth_w != w || g.depth_h != h)) {
        GLF(DeleteRenderbuffers)(1, &g.depth_rb);
        g.depth_rb = 0;
    }
    if (!g.depth_rb) {
        GLF(GenRenderbuffers)(1, &g.depth_rb);
        GLF(BindRenderbuffer)(GL_RENDERBUFFER, g.depth_rb);
        /* At battle zoom 16-bit depth can merge dry terrain with the
         * water plane. WebGL 2 guarantees a 24-bit depth attachment. */
#ifdef __EMSCRIPTEN__
        int depth24 = EM_ASM_INT({
            return !!Module['canvas'].getContext('webgl2');
        });
#else
        int depth24 = 1;
#endif
        GLF(RenderbufferStorage)(GL_RENDERBUFFER,
                              depth24 ? GL_DEPTH_COMPONENT24 : GL_DEPTH_COMPONENT16, w, h);
        GLF(BindRenderbuffer)(GL_RENDERBUFFER, 0);
        g.depth_w = w;
        g.depth_h = h;
    }
    GLF(FramebufferRenderbuffer)(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                              g.depth_rb);
    if (GLF(CheckFramebufferStatus)(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        GLF(FramebufferRenderbuffer)(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
        return 0;
    }
    return 1;
}

void GL3D_SetVisualOptions(int shading, int antialias, int volume) {
    g.unlit = !shading;
    g.antialias = antialias;
    g.volume = volume;
}

void GL3D_BeginFrame(SDL_Renderer *renderer, int win_w, int win_h,
                     const SDL_Rect *viewport, const float sky[3]) {
    if (!g.ready || g.frame_open) return;
    SDL_RenderFlush(renderer);
    save_state();
    g.frame_open = 1;
    g.common = NULL;
    g.bound_sdl_tex = NULL;

    /* The viewport in drawable pixels, y up, which on a high density
     * screen is not the window's own pixel grid. */
    int dw = win_w, dh = win_h;
    SDL_GL_GetDrawableSize(g.window, &dw, &dh);
    if (win_w < 1) win_w = 1;
    if (win_h < 1) win_h = 1;
    SDL_Rect r = viewport ? *viewport : (SDL_Rect){ 0, 0, win_w, win_h };
    int x0 = r.x * dw / win_w;
    int x1 = (r.x + r.w) * dw / win_w;
    int y0 = r.y * dh / win_h;
    int y1 = (r.y + r.h) * dh / win_h;
    int tw = x1 - x0, th = y1 - y0;
    int scale = g.antialias ? 2 : 1;
#ifdef __EMSCRIPTEN__
    int offscreen = 1;
#else
    int offscreen = g.antialias && gl.GenRenderbuffers && gl.BindRenderbuffer &&
        gl.DeleteRenderbuffers && gl.RenderbufferStorage && gl.FramebufferRenderbuffer &&
        gl.CheckFramebufferStatus;
#endif
    g.in_target = 0;
    /* Limit supersampling memory at large desktop resolutions. Retry at
     * display resolution in the browser if the larger target is unavailable. */
    if (tw > 4096 || th > 4096 || (int64_t)tw * th > 4096 * 1024) scale = 1;
#ifndef __EMSCRIPTEN__
    if ((!offscreen || scale == 1) && g.target) {
        SDL_DestroyTexture(g.target);
        g.target = NULL;
        if (g.depth_rb) GLF(DeleteRenderbuffers)(1, &g.depth_rb);
        g.depth_rb = 0;
    }
#endif
    for (; offscreen && scale >= 1; --scale) {
#ifndef __EMSCRIPTEN__
        if (scale == 1) break;
#endif
        int w = (tw > 0 ? tw : 1) * scale, h = (th > 0 ? th : 1) * scale;
        if (!g.target || g.target_w != w || g.target_h != h) {
            if (g.target) SDL_DestroyTexture(g.target);
            g.target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_TARGET, w, h);
            if (!g.target) continue;
            SDL_SetTextureScaleMode(g.target, scale == 1 ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
            g.target_w = w;
            g.target_h = h;
        }
        if (SDL_SetRenderTarget(renderer, g.target) != 0) continue;
        SDL_RenderFlush(renderer);
        if (!attach_depth(w, h)) {
            SDL_SetRenderTarget(renderer, NULL);
            continue;
        }
        g.target_dst = r;
        g.in_target = 1;
        GLF(Viewport)(0, 0, w, h);
        GLF(Scissor)(0, 0, w, h);
        break;
    }
    if (!g.in_target) {
        GLF(Viewport)(x0, dh - y1, tw, th);
        GLF(Scissor)(x0, dh - y1, tw, th);
    }
    GLF(Enable)(GL_SCISSOR_TEST);

    GLF(ColorMask)(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    GLF(DepthMask)(GL_TRUE);
    GLF(ClearColor)(sky[0], sky[1], sky[2], 1.0f);
    GLF(Clear)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    GLF(Enable)(GL_DEPTH_TEST);
    GLF(DepthFunc)(GL_LEQUAL);
    GLF(Disable)(GL_BLEND);
    GLF(Disable)(GL_CULL_FACE);
    GLF(ActiveTexture)(GL_TEXTURE0);
#ifndef __EMSCRIPTEN__
    GLF(Disable)(GL_TEXTURE_2D);
#endif
    for (int i = 0; i < 8; i++) GLF(DisableVertexAttribArray)((GLuint)i);
}

void GL3D_EndFrame(void) {
    if (!g.ready || !g.frame_open) return;
    /* SDL reuses framebuffers for other targets of this size. */
    if (g.in_target)
        GLF(FramebufferRenderbuffer)(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
    restore_state();
    g.frame_open = 0;
    if (g.in_target) {
        SDL_SetRenderTarget(g.renderer, NULL);
        g.in_target = 0;
        /* Rows run top down in the texture and the scene was drawn
         * bottom up, hence the flip. */
        SDL_RenderCopyEx(g.renderer, g.target, NULL, &g.target_dst, 0.0, NULL,
                         SDL_FLIP_VERTICAL);
    }
}

void GL3D_SetCamera(const float viewproj[16], const float eye[3],
                    const float light_dir[3]) {
    memcpy(g.viewproj, viewproj, sizeof(g.viewproj));
    g.common = NULL;
    memcpy(g.eye, eye, sizeof(g.eye));
    memcpy(g.light, light_dir, sizeof(g.light));
}

void GL3D_SetTime(float seconds) {
    g.time = seconds;
    g.common = NULL;
}
void GL3D_SetTint(const float rgb[3], float mix) {
    g.common = NULL;
    if (!rgb || mix <= 0.0f) { g.tint_mix = 0.0f; return; }
    g.tint[0] = rgb[0]; g.tint[1] = rgb[1]; g.tint[2] = rgb[2];
    g.tint_mix = mix > 1.0f ? 1.0f : mix;
}

void GL3D_SetMist(GL3D_Texture *tile, const FogMistFrame *frame) {
    g.cloud = tile;
    float *layers = g.layers;
    if (!tile || !frame) {
        memset(layers, 0, 16 * sizeof(float));
        return;
    }
    memcpy(layers, frame->veil, sizeof frame->veil);
    memcpy(layers + 4, frame->layer, sizeof frame->layer);
    layers[12] = frame->shade;
    layers[13] = frame->density;
}

void GL3D_SetFog(GL3D_Texture *fog, float map_w, float map_h) {
    g.fog = fog;
    g.common = NULL;
    g.map_w = map_w > 0.0f ? map_w : 1.0f;
    g.map_h = map_h > 0.0f ? map_h : 1.0f;
}

/* ── Textures ─────────────────────────────────────────────────────── */

#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif

/* Our images are tightly packed. SDL leaves the row length of its last
 * upload behind, and it sets its own again before its next one. */
static void unpack_tight(int alignment) {
    GLF(PixelStorei)(GL_UNPACK_ALIGNMENT, alignment);
#ifndef __EMSCRIPTEN__
    GLF(PixelStorei)(GL_UNPACK_ROW_LENGTH, 0);
#endif
}

GL3D_Texture *GL3D_UploadTextureRGBA(const uint32_t *rgba, int w, int h,
                                     int mipmap, int linear) {
    if (!g.ready || !rgba || w <= 0 || h <= 0) return NULL;
    GL3D_Texture *t = (GL3D_Texture *)tak_malloc(sizeof(*t));
    if (!t) return NULL;
    t->w = w; t->h = h;
    t->ctx = SDL_GL_GetCurrentContext();
    GLF(GenTextures)(1, &t->id);
    GLF(BindTexture)(GL_TEXTURE_2D, t->id);
    unpack_tight(4);
    GLF(TexImage2D)(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    /* WebGL 1 samples a mipmapped texture of any other size as black. */
    int pot = (w & (w - 1)) == 0 && (h & (h - 1)) == 0;
    int have_mips = 0;
#ifdef __EMSCRIPTEN__
    if (mipmap && pot) { glGenerateMipmap(GL_TEXTURE_2D); have_mips = 1; }
#else
    if (mipmap && pot && gl.GenerateMipmap) { gl.GenerateMipmap(GL_TEXTURE_2D); have_mips = 1; }
#endif
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
        have_mips ? GL_LINEAR_MIPMAP_LINEAR : (linear ? GL_LINEAR : GL_NEAREST));
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLF(BindTexture)(GL_TEXTURE_2D, 0);
    return t;
}

GL3D_Texture *GL3D_UploadTextureGrey(const uint8_t *grey, int w, int h) {
    if (!g.ready || !grey || w <= 0 || h <= 0) return NULL;
    GL3D_Texture *t = (GL3D_Texture *)tak_malloc(sizeof(*t));
    if (!t) return NULL;
    t->w = w; t->h = h;
    t->ctx = SDL_GL_GetCurrentContext();
    GLF(GenTextures)(1, &t->id);
    GLF(BindTexture)(GL_TEXTURE_2D, t->id);
    unpack_tight(1);
    GLF(TexImage2D)(GL_TEXTURE_2D, 0, GL_LUMINANCE, w, h, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, grey);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLF(PixelStorei)(GL_UNPACK_ALIGNMENT, 4);
    GLF(BindTexture)(GL_TEXTURE_2D, 0);
    return t;
}

void GL3D_UpdateTextureGrey(GL3D_Texture *tex, const uint8_t *grey, int w, int h) {
    if (!g.ready || !tex || !grey || w != tex->w || h != tex->h) return;
    GLF(BindTexture)(GL_TEXTURE_2D, tex->id);
    unpack_tight(1);
    GLF(TexSubImage2D)(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_LUMINANCE, GL_UNSIGNED_BYTE, grey);
    GLF(PixelStorei)(GL_UNPACK_ALIGNMENT, 4);
    GLF(BindTexture)(GL_TEXTURE_2D, 0);
}

void GL3D_FreeTexture(GL3D_Texture *tex) {
    if (!tex) return;
    /* The 3D view may have shut the helper down. A texture lives while its context does. */
    if (tex->id && tex->ctx && tex->ctx == SDL_GL_GetCurrentContext())
        GLF(DeleteTextures)(1, &tex->id);
    tak_free(tex);
}

/* ── Meshes ───────────────────────────────────────────────────────── */

GL3D_Mesh *GL3D_UploadMesh(GL3D_Layout layout, const float *verts, int vert_count,
                           const uint16_t *indices, int index_count) {
    if (!g.ready || !verts || !indices || vert_count <= 0 || index_count <= 0) return NULL;
    int floats = GL3D_LayoutFloats(layout);
    if (floats == 0) return NULL;
    GL3D_Mesh *m = (GL3D_Mesh *)tak_malloc(sizeof(*m));
    if (!m) return NULL;
    m->layout = layout;
    m->vert_count = vert_count;
    m->index_count = index_count;
    GLF(GenBuffers)(1, &m->vbo);
    GLF(GenBuffers)(1, &m->ibo);
    GLF(BindBuffer)(GL_ARRAY_BUFFER, m->vbo);
    GLF(BufferData)(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * (size_t)floats * (size_t)vert_count),
                    verts, GL_STATIC_DRAW);
    GLF(BindBuffer)(GL_ELEMENT_ARRAY_BUFFER, m->ibo);
    GLF(BufferData)(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint16_t) * (size_t)index_count),
                    indices, GL_STATIC_DRAW);
    GLF(BindBuffer)(GL_ARRAY_BUFFER, 0);
    GLF(BindBuffer)(GL_ELEMENT_ARRAY_BUFFER, 0);
    return m;
}

void GL3D_FreeMesh(GL3D_Mesh *mesh) {
    if (!mesh) return;
    if (g.ready) {
        if (mesh->vbo) GLF(DeleteBuffers)(1, &mesh->vbo);
        if (mesh->ibo) GLF(DeleteBuffers)(1, &mesh->ibo);
    }
    tak_free(mesh);
}

/* Point the attribute arrays at a bound buffer of the given layout. */
static void bind_layout(GL3D_Layout layout, int model_arrays_enabled) {
    GLsizei stride = (GLsizei)(sizeof(float) * (size_t)GL3D_LayoutFloats(layout));
    const char *base = NULL;
    if (!model_arrays_enabled)
        for (int i = 0; i < 8; i++) GLF(DisableVertexAttribArray)((GLuint)i);
    switch (layout) {
    case GL3D_LAYOUT_TERRAIN:
        GLF(VertexAttribPointer)(0, 3, GL_FLOAT, GL_FALSE, stride, base + 0);
        GLF(VertexAttribPointer)(1, 3, GL_FLOAT, GL_FALSE, stride, base + 12);
        GLF(VertexAttribPointer)(2, 2, GL_FLOAT, GL_FALSE, stride, base + 24);
        GLF(EnableVertexAttribArray)(0);
        GLF(EnableVertexAttribArray)(1);
        GLF(EnableVertexAttribArray)(2);
        break;
    case GL3D_LAYOUT_MODEL:
        GLF(VertexAttribPointer)(0, 3, GL_FLOAT, GL_FALSE, stride, base + 0);
        GLF(VertexAttribPointer)(1, 3, GL_FLOAT, GL_FALSE, stride, base + 12);
        GLF(VertexAttribPointer)(2, 2, GL_FLOAT, GL_FALSE, stride, base + 24);
        GLF(VertexAttribPointer)(3, 4, GL_FLOAT, GL_FALSE, stride, base + 32);
        GLF(VertexAttribPointer)(4, 1, GL_FLOAT, GL_FALSE, stride, base + 48);
        if (!model_arrays_enabled)
            for (int i = 0; i < 5; i++) GLF(EnableVertexAttribArray)((GLuint)i);
        break;
    case GL3D_LAYOUT_MODEL_PBR:
        GLF(VertexAttribPointer)(0, 3, GL_FLOAT, GL_FALSE, stride, base + 0);
        GLF(VertexAttribPointer)(1, 3, GL_FLOAT, GL_FALSE, stride, base + 12);
        GLF(VertexAttribPointer)(2, 2, GL_FLOAT, GL_FALSE, stride, base + 24);
        GLF(VertexAttribPointer)(3, 4, GL_FLOAT, GL_FALSE, stride, base + 32);
        GLF(VertexAttribPointer)(4, 1, GL_FLOAT, GL_FALSE, stride, base + 48);
        GLF(VertexAttribPointer)(5, 4, GL_FLOAT, GL_FALSE, stride, base + 52);
        for (int i = 0; i < 6; i++) GLF(EnableVertexAttribArray)((GLuint)i);
        break;
    case GL3D_LAYOUT_SPRITE:
        GLF(VertexAttribPointer)(0, 3, GL_FLOAT, GL_FALSE, stride, base + 0);
        GLF(VertexAttribPointer)(2, 2, GL_FLOAT, GL_FALSE, stride, base + 12);
        GLF(VertexAttribPointer)(3, 4, GL_FLOAT, GL_FALSE, stride, base + 20);
        GLF(EnableVertexAttribArray)(0);
        GLF(EnableVertexAttribArray)(2);
        GLF(EnableVertexAttribArray)(3);
        break;
    }
}

static void use_common(const Program *p) {
    /* SDL can change the current program. Uniforms belong to the program
     * itself and survive rebinding it between consecutive draws. */
    GLF(UseProgram)(p->id);
    if (g.common == p) return;
    g.common = p;
    GLF(UniformMatrix4fv)(p->u_vp, 1, GL_FALSE, g.viewproj);
    if (p->u_eye >= 0)   GLF(Uniform3f)(p->u_eye, g.eye[0], g.eye[1], g.eye[2]);
    if (p->u_light >= 0) GLF(Uniform3f)(p->u_light, g.light[0], g.light[1], g.light[2]);
    if (p->u_shading >= 0) GLF(Uniform1f)(p->u_shading, g.unlit ? 0.f : 1.f);
    if (p->u_layers >= 0) {
        GLF(Uniform4fv)(p->u_layers, 4, g.layers);
        GLF(Uniform1i)(p->u_cloud, 2);
        GLF(ActiveTexture)(GL_TEXTURE2);
        GLF(BindTexture)(GL_TEXTURE_2D, g.cloud ? g.cloud->id : (g.fog ? g.fog->id : 0));
        GLF(ActiveTexture)(GL_TEXTURE0);
    }
    if (p->u_volume >= 0) GLF(Uniform1f)(p->u_volume, g.volume ? 1.f : 0.f);
    if (p->u_time >= 0)  GLF(Uniform1f)(p->u_time, g.time);
    if (p->u_tintmix >= 0) GLF(Uniform1f)(p->u_tintmix, g.tint_mix);
    if (p->u_tint >= 0) GLF(Uniform3f)(p->u_tint, g.tint[0], g.tint[1], g.tint[2]);
    if (p->u_tex >= 0)   GLF(Uniform1i)(p->u_tex, 0);
    if (p->u_mapsize >= 0) GLF(Uniform2f)(p->u_mapsize, g.map_w, g.map_h);
    if (p->u_fog >= 0) GLF(Uniform1i)(p->u_fog, 1);
    if (p == &g.model_pbr) {
        GLF(Uniform1i)(p->u_nrmtex, 1);
        GLF(Uniform1i)(p->u_mrtex, 2);
        GLF(Uniform1i)(p->u_emtex, 3);
    }
}

/* Bind one of our textures on unit 0, or an SDL texture, and hand back
 * the coordinate scale the SDL texture wants. */
static int bind_texture(GL3D_Texture *tex, SDL_Texture *sdl_tex, float *sx, float *sy) {
    *sx = 1.0f; *sy = 1.0f;
    GLF(ActiveTexture)(GL_TEXTURE0);
    if (sdl_tex) {
        float tw = 1.0f, th = 1.0f;
        if (SDL_GL_BindTexture(sdl_tex, &tw, &th) == 0) {
            g.bound_sdl_tex = sdl_tex;
            *sx = tw; *sy = th;
            return 1;
        }
        return 0;
    }
    if (g.bound_sdl_tex) {
        SDL_GL_UnbindTexture(g.bound_sdl_tex);
        g.bound_sdl_tex = NULL;
    }
    GLF(BindTexture)(GL_TEXTURE_2D, tex ? tex->id : 0);
    return 1;
}

/* ── Draws ────────────────────────────────────────────────────────── */

void GL3D_DrawTerrain(const GL3D_Mesh *mesh, GL3D_Texture *tex,
                      int first_index, int index_count) {
    if (!g.ready || !g.frame_open || !mesh || index_count <= 0) return;
    const Program *p = &g.terrain;
    use_common(p);
    float sx, sy;
    bind_texture(tex, NULL, &sx, &sy);
    GLF(ActiveTexture)(GL_TEXTURE1);
    GLF(BindTexture)(GL_TEXTURE_2D, g.fog ? g.fog->id : 0);
    GLF(ActiveTexture)(GL_TEXTURE0);
    GLF(Disable)(GL_BLEND);
    GLF(DepthMask)(GL_TRUE);
    GLF(Disable)(GL_CULL_FACE);
    GLF(BindBuffer)(GL_ARRAY_BUFFER, mesh->vbo);
    GLF(BindBuffer)(GL_ELEMENT_ARRAY_BUFFER, mesh->ibo);
    bind_layout(GL3D_LAYOUT_TERRAIN, 0);
    GLF(DrawElements)(GL_TRIANGLES, index_count, GL_UNSIGNED_SHORT,
                      (const char *)NULL + (size_t)first_index * sizeof(uint16_t));
}

void GL3D_BeginModelPass(void) {
    g.opaque.active = 1;
    g.opaque.mesh = NULL;
}

void GL3D_EndModelPass(void) {
    if (g.opaque.mesh) GLF(Disable)(GL_CULL_FACE);
    g.opaque.mesh = NULL;
    g.opaque.active = 0;
}

void GL3D_DrawModel(const GL3D_Mesh *mesh, const float model[16],
                    const float *node_xforms, const uint8_t *node_hidden,
                    int node_count, const GL3D_ModelBatch *batches,
                    int batch_count, float alpha) {
    if (!g.ready || !g.frame_open || !mesh || !node_xforms || node_count <= 0) return;
    const int pbr = mesh->layout == GL3D_LAYOUT_MODEL_PBR;
    const Program *p = pbr ? &g.model_pbr : &g.model;
    int cache = g.opaque.active && !pbr && alpha == 1.0f &&
                !g.no_color_write && !g.no_depth_write && !g.tint_mix;
    int reuse = cache && g.opaque.mesh && g.common == p;
    use_common(p);
    GLF(UniformMatrix4fv)(p->u_model, 1, GL_FALSE, model);
    if (!reuse) {
        GLF(Uniform1f)(p->u_alpha, alpha);
        if (g.no_color_write) GLF(ColorMask)(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        if (alpha < 1.0f) {
            GLF(Enable)(GL_BLEND);
            GLF(BlendFunc)(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            GLF(DepthMask)(GL_FALSE);
        } else {
            GLF(Disable)(GL_BLEND);
            GLF(DepthMask)(g.no_depth_write ? GL_FALSE : GL_TRUE);
        }
        GLF(Enable)(GL_CULL_FACE);
        GLF(CullFace)(GL_BACK);
        GLF(FrontFace)(GL_CW);
    }
    /* Attribute pointers capture the VBO. On a mesh change only the
     * array enables survive, even though the layout is identical. */
    if (!reuse || mesh != g.opaque.mesh) {
        GLF(BindBuffer)(GL_ARRAY_BUFFER, mesh->vbo);
        GLF(BindBuffer)(GL_ELEMENT_ARRAY_BUFFER, mesh->ibo);
        bind_layout(mesh->layout, reuse);
    }
    g.opaque.mesh = cache ? mesh : NULL;

    /* One pose can serve multiple material batches of this model.
     * Only combine ranges when the entire pose fits the shader. */
    int loaded_lo = -1, loaded_hi = -1;
    int last_textured = reuse ? g.opaque.textured : -1;
    int node_base = reuse ? g.opaque.node_base : -1;
    float last_sx = reuse ? g.opaque.sx : -1.0f;
    float last_sy = reuse ? g.opaque.sy : -1.0f;
    SDL_Texture *bound = reuse ? g.opaque.texture : NULL;
    float rows[64 * 12];
    for (int b = 0; b < batch_count; b++) {
        const GL3D_ModelBatch *bt = &batches[b];
        if (bt->index_count <= 0) continue;
        int lo = bt->node_lo, hi = bt->node_hi;
        if (lo < 0) lo = 0;
        if (hi >= node_count) hi = node_count - 1;
        int n = hi - lo + 1;
        if (n <= 0 || n > g.max_nodes) continue;
        if (node_hidden) {
            int node = lo;
            while (node <= hi && node_hidden[node]) node++;
            if (node > hi) continue;
        }
        if (lo < loaded_lo || hi > loaded_hi) {
            if (batch_count > 1 && node_count <= g.max_nodes) {
                lo = 0;
                n = node_count;
            }
            loaded_lo = lo;
            loaded_hi = lo + n - 1;
            /* A hidden piece collapses onto its origin and draws nothing. */
            for (int i = 0; i < n; i++) {
                const float *x = node_xforms + (size_t)(lo + i) * 12;
                float *r = rows + (size_t)i * 12;
                if (node_hidden && node_hidden[lo + i]) {
                    memset(r, 0, sizeof(float) * 12);
                    continue;
                }
                r[0] = x[0]; r[1] = x[1]; r[2] = x[2]; r[3]  = x[9];
                r[4] = x[3]; r[5] = x[4]; r[6] = x[5]; r[7]  = x[10];
                r[8] = x[6]; r[9] = x[7]; r[10] = x[8]; r[11] = x[11];
            }
            GLF(Uniform4fv)(p->u_nodes, n * 3, rows);
            if (node_base != lo) {
                GLF(Uniform1f)(p->u_nodebase, (float)lo);
                node_base = lo;
            }
        }
        float sx = last_sx, sy = last_sy;
        if (!bound || bt->sdl_tex != bound) {
            int ok = bind_texture(bt->tex, bt->sdl_tex, &sx, &sy);
            bound = cache && ok ? bt->sdl_tex : NULL;
        }
        if (sx != last_sx || sy != last_sy) {
            GLF(Uniform2f)(p->u_texscale, sx, sy);
            last_sx = sx;
            last_sy = sy;
        }
        int textured = bt->tex || bt->sdl_tex;
        if (textured != last_textured) {
            GLF(Uniform1f)(p->u_textured, (float)textured);
            last_textured = textured;
        }
        if (pbr) {
            /* The surface's maps, on their own units, and the state
             * this batch asks for. Blending parts come last in the
             * mesh, so what they blend over is already there. */
            GLF(ActiveTexture)(GL_TEXTURE1);
            GLF(BindTexture)(GL_TEXTURE_2D, bt->normal_tex ? bt->normal_tex->id : 0);
            GLF(ActiveTexture)(GL_TEXTURE2);
            GLF(BindTexture)(GL_TEXTURE_2D, bt->mr_tex ? bt->mr_tex->id : 0);
            GLF(ActiveTexture)(GL_TEXTURE3);
            GLF(BindTexture)(GL_TEXTURE_2D, bt->emissive_tex ? bt->emissive_tex->id : 0);
            GLF(ActiveTexture)(GL_TEXTURE0);
            GLF(Uniform1f)(p->u_hasnrm, bt->normal_tex ? 1.0f : 0.0f);
            GLF(Uniform1f)(p->u_hasmr, bt->mr_tex ? 1.0f : 0.0f);
            GLF(Uniform1f)(p->u_hasem, bt->emissive_tex ? 1.0f : 0.0f);
            GLF(Uniform3f)(p->u_emissive, bt->emissive[0], bt->emissive[1], bt->emissive[2]);
            GLF(Uniform1f)(p->u_metallic, bt->metallic);
            GLF(Uniform1f)(p->u_roughness, bt->roughness);
            GLF(Uniform1f)(p->u_nrmscale, bt->normal_scale);
            GLF(Uniform1f)(p->u_alphacut, bt->alpha_cutoff);
            GLF(Uniform1f)(p->u_blend, bt->blend ? 1.0f : 0.0f);
            GLF(Uniform1f)(p->u_pulse, bt->pulse ? 1.0f : 0.0f);
            if (bt->blend || alpha < 1.0f) {
                GLF(Enable)(GL_BLEND);
                GLF(BlendFunc)(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                GLF(DepthMask)(GL_FALSE);
            } else {
                GLF(Disable)(GL_BLEND);
                GLF(DepthMask)(g.no_depth_write ? GL_FALSE : GL_TRUE);
            }
            if (bt->double_sided) GLF(Disable)(GL_CULL_FACE);
            else GLF(Enable)(GL_CULL_FACE);
        }
        GLF(DrawElements)(GL_TRIANGLES, bt->index_count, GL_UNSIGNED_SHORT,
                          (const char *)NULL + (size_t)bt->first_index * sizeof(uint16_t));
    }
    if (cache) {
        g.opaque.texture = bound;
        g.opaque.textured = last_textured;
        g.opaque.node_base = node_base;
        g.opaque.sx = last_sx;
        g.opaque.sy = last_sy;
        return;  /* Keep culling until the next draw or EndModelPass. */
    }
    if (pbr) {
        for (int u = 3; u >= 1; u--) {
            GLF(ActiveTexture)(GL_TEXTURE0 + (GLenum)u);
            GLF(BindTexture)(GL_TEXTURE_2D, 0);
        }
        GLF(ActiveTexture)(GL_TEXTURE0);
    }
    GLF(Disable)(GL_CULL_FACE);
    GLF(DepthMask)(GL_TRUE);
    GLF(Disable)(GL_BLEND);
    if (g.no_color_write) GLF(ColorMask)(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void GL3D_SetDepthWrite(int on) { g.no_depth_write = on ? 0 : 1; }
void GL3D_SetColorWrite(int on) { g.no_color_write = on ? 0 : 1; }

void GL3D_DrawSprites(const float *verts, int vert_count,
                      const uint16_t *indices, int index_count,
                      GL3D_Texture *tex, int alpha_cut, int blend) {
    if (!g.ready || !g.frame_open || !verts || !indices) return;
    if (vert_count <= 0 || index_count <= 0) return;
    const Program *p = &g.sprite;
    use_common(p);
    float sx, sy;
    bind_texture(tex, NULL, &sx, &sy);
    GLF(Uniform1f)(p->u_textured, tex ? 1.0f : 0.0f);
    GLF(Uniform1f)(p->u_alphacut, alpha_cut ? 0.5f : 0.0f);
    /* Blended surfaces and billboards vanish under the fog the way the
     * ground does; the plain rings draw as they are. */
    GLF(Uniform1f)(p->u_usefog, (g.fog && (blend || tex)) ? 1.0f : 0.0f);
    GLF(ActiveTexture)(GL_TEXTURE1);
    GLF(BindTexture)(GL_TEXTURE_2D, g.fog ? g.fog->id : 0);
    GLF(ActiveTexture)(GL_TEXTURE0);
    if (blend) {
        GLF(Enable)(GL_BLEND);
        GLF(BlendFunc)(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        GLF(DepthMask)(GL_FALSE);
    } else {
        GLF(Disable)(GL_BLEND);
        GLF(DepthMask)(GL_TRUE);
    }
    GLF(Disable)(GL_CULL_FACE);
    GLF(BindBuffer)(GL_ARRAY_BUFFER, g.stream_vbo);
    GLF(BufferData)(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(float) * 9 * (size_t)vert_count),
                    verts, GL_STREAM_DRAW);
    GLF(BindBuffer)(GL_ELEMENT_ARRAY_BUFFER, g.stream_ibo);
    GLF(BufferData)(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint16_t) * (size_t)index_count),
                    indices, GL_STREAM_DRAW);
    bind_layout(GL3D_LAYOUT_SPRITE, 0);
    GLF(DrawElements)(GL_TRIANGLES, index_count, GL_UNSIGNED_SHORT, NULL);
    GLF(DepthMask)(GL_TRUE);
    GLF(Disable)(GL_BLEND);
}

/* ── The classic view's models ───────────────────────────────────────
 * Screen space triangles in SDL's window between its batches, depth tested.
 * A vertex is x y z, u v, r g b a, then the .shd row its face takes. */
static const char *k_classic_vs =
    GLSL_VERSION GLSL_PRECISION
    "attribute vec3 a_pos; attribute vec2 a_uv; attribute vec4 a_col; attribute float a_node;\n"
    "uniform mat4 u_vp; uniform vec2 u_texscale;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying float v_row;\n"
    "void main() {\n"
    "  gl_Position = u_vp * vec4(a_pos, 1.0);\n"
    "  v_uv = a_uv * u_texscale; v_col = a_col; v_row = a_node;\n"
    "}\n";

/* A clear texel, or a face SDL would blend to nothing, is discarded
 * before it can write depth. */
static const char *k_classic_fs =
    GLSL_VERSION GLSL_PRECISION
    "uniform sampler2D u_tex; uniform float u_textured;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying float v_row;\n"
    "void main() {\n"
    "  vec4 t = u_textured > 0.5 ? texture2D(u_tex, v_uv) : vec4(1.0);\n"
    "  if (t.a < 0.5 || v_col.a <= 0.0) discard;\n"
    "  gl_FragColor = t * v_col;\n"
    "}\n";

/* The texel is a palette index (luminance) and coverage (alpha); the
 * ramp, 256 indices by 32 .shd rows, gives the colour the baked copy has. */
static const char *k_classic_shade_fs =
    GLSL_VERSION GLSL_PRECISION
    "uniform sampler2D u_tex; uniform sampler2D u_ramp;\n"
    "varying vec2 v_uv; varying vec4 v_col; varying float v_row;\n"
    "void main() {\n"
    "  vec4 t = texture2D(u_tex, v_uv);\n"
    "  if (t.a < 0.5 || v_col.a <= 0.0) discard;\n"
    "  float i = floor(t.r * 255.0 + 0.5);\n"
    "  gl_FragColor = texture2D(u_ramp, vec2((i + 0.5) / 256.0, (v_row + 0.5) / 32.0)) * v_col;\n"
    "}\n";

int GL3D_ClassicDepthBits(void) { return g.depth_bits; }

/* Reads the window's depth bits, outside a session. */
static void read_depth_bits(void) {
    if (g.depth_bits) return;
    GLint bits = 0;
    GLF(GetIntegerv)(GL_DEPTH_BITS, &bits);
    (void)GLF(GetError)();
    g.depth_bits = bits > 0 ? bits : -1;
    fprintf(stderr, "GL3D: classic view depth %d bits\n", (int)bits);
}

/* GL work outside a frame or a session keeps SDL's state as SDL left it. */
static int keep_sdl_begin(void) {
    if (g.frame_open || g.classic_open) return 0;
    SDL_RenderFlush(g.renderer);
    save_state();
    return 1;
}

static void keep_sdl_end(int kept) {
    if (kept) restore_state();
}

int GL3D_ClassicShadeInit(SDL_Renderer *renderer) {
    if (!g.ready || renderer != g.renderer || SDL_GetRenderTarget(renderer)) return -1;
    const int kept = keep_sdl_begin();
    read_depth_bits();
    int rc = g.depth_bits >= 16 ? 0 : -1;
    if (rc == 0 && !g.classic.id) rc = build_program(&g.classic, k_classic_vs, k_classic_fs);
    if (rc == 0 && !g.classic_shade.id)
        rc = build_program(&g.classic_shade, k_classic_vs, k_classic_shade_fs);
    keep_sdl_end(kept);
    return rc;
}

GL3D_Texture *GL3D_UploadClassicIndex(const uint8_t *la, int w, int h) {
    if (!g.ready || !la || w <= 0 || h <= 0) return NULL;
    GL3D_Texture *t = (GL3D_Texture *)tak_malloc(sizeof(*t));
    if (!t) return NULL;
    t->w = w; t->h = h;
    t->ctx = SDL_GL_GetCurrentContext();
    const int kept = keep_sdl_begin();
    GLF(GenTextures)(1, &t->id);
    GLF(BindTexture)(GL_TEXTURE_2D, t->id);
    unpack_tight(2);
    GLF(TexImage2D)(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, w, h, 0, GL_LUMINANCE_ALPHA,
                    GL_UNSIGNED_BYTE, la);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    GLF(TexParameteri)(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLF(PixelStorei)(GL_UNPACK_ALIGNMENT, 4);
    const int ok = GLF(GetError)() == GL_NO_ERROR;
    keep_sdl_end(kept);
    if (!ok) { GL3D_FreeTexture(t); return NULL; }
    return t;
}

GL3D_Texture *GL3D_UploadClassicRamp(const uint32_t *rgba) {
    if (!g.ready || !rgba) return NULL;
    const int kept = keep_sdl_begin();
    GL3D_Texture *t = GL3D_UploadTextureRGBA(rgba, 256, 32, 0, 0);
    keep_sdl_end(kept);
    return t;
}

int GL3D_ClassicBegin(SDL_Renderer *renderer, int clear_depth) {
    if (!g.ready || g.frame_open || g.classic_open || renderer != g.renderer) return -1;
    /* Window pixels only: a render target or a scale would need its own mapping. */
    float scx = 1.0f, scy = 1.0f;
    SDL_RenderGetScale(renderer, &scx, &scy);
    if (SDL_GetRenderTarget(renderer) || scx != 1.0f || scy != 1.0f) return -1;
    if (!g.classic.id && build_program(&g.classic, k_classic_vs, k_classic_fs) != 0) return -1;
    /* The 3D view's shutdown takes the programs with it; a failure here
     * leaves the session drawing from the SDL copy. */
    if (!g.classic_shade.id && !g.classic_shade_failed &&
        build_program(&g.classic_shade, k_classic_vs, k_classic_shade_fs) != 0)
        g.classic_shade_failed = 1;
    int ow = 0, oh = 0;
    SDL_Rect vp;
    if (SDL_GetRendererOutputSize(renderer, &ow, &oh) != 0 || ow < 1 || oh < 1) return -1;
    SDL_RenderGetViewport(renderer, &vp);
    if (vp.w < 1 || vp.h < 1) return -1;
    SDL_RenderFlush(renderer);
    save_state();
    read_depth_bits();
    if (g.depth_bits < 16) { restore_state(); return -1; }
    /* SDL sets its viewport and clip lazily, at its next draw, so both
     * are put in place here from what it holds. */
    GLF(Viewport)(vp.x, oh - vp.y - vp.h, vp.w, vp.h);
    GLF(Disable)(GL_SCISSOR_TEST);
    GLF(DepthMask)(GL_TRUE);
    if (clear_depth) GLF(Clear)(GL_DEPTH_BUFFER_BIT);
    if (SDL_RenderIsClipEnabled(renderer)) {
        SDL_Rect c;
        SDL_RenderGetClipRect(renderer, &c);
        GLF(Scissor)(vp.x + c.x, oh - (vp.y + c.y + c.h), c.w, c.h);
        GLF(Enable)(GL_SCISSOR_TEST);
    }
    /* Viewport pixels to clip space, depth 1 nearest. */
    float *m = g.classic_vp;
    memset(m, 0, sizeof(g.classic_vp));
    m[0] = 2.0f / (float)vp.w;  m[12] = -1.0f;
    m[5] = -2.0f / (float)vp.h; m[13] = 1.0f;
    m[10] = -2.0f;              m[14] = 1.0f;
    m[15] = 1.0f;
    GLF(Enable)(GL_DEPTH_TEST);
    GLF(Disable)(GL_CULL_FACE);
    g.classic_prog = 0;
    GLF(BindBuffer)(GL_ARRAY_BUFFER, g.stream_vbo);
    GLF(BindBuffer)(GL_ELEMENT_ARRAY_BUFFER, g.stream_ibo);
    g.classic_open = 1;
    return 0;
}

static const Program *classic_use(const Program *p) {
    if (g.classic_prog != p->id) {
        GLF(UseProgram)(p->id);
        GLF(UniformMatrix4fv)(p->u_vp, 1, GL_FALSE, g.classic_vp);
        GLF(Uniform1i)(p->u_tex, 0);
        if (p->u_ramp >= 0) GLF(Uniform1i)(p->u_ramp, 1);
        g.classic_prog = p->id;
    }
    return p;
}

void GL3D_ClassicDraw(SDL_Texture *tex, const GL3D_Texture *index, const GL3D_Texture *ramp,
                      const float *verts, int vert_count,
                      const uint16_t *indices, int index_count, GL3D_ClassicPass pass) {
    if (!g.classic_open || vert_count <= 0 || index_count <= 0) return;
    const int shaded = index && ramp && g.classic_shade.id;
    const Program *p = classic_use(shaded ? &g.classic_shade : &g.classic);
    float sx = 1.0f, sy = 1.0f;
    if (shaded) {
        GLF(ActiveTexture)(GL_TEXTURE1);
        GLF(BindTexture)(GL_TEXTURE_2D, ramp->id);
        GLF(ActiveTexture)(GL_TEXTURE0);
        GLF(BindTexture)(GL_TEXTURE_2D, index->id);
    } else {
        if (tex) SDL_GL_BindTexture(tex, &sx, &sy);
        GLF(Uniform1f)(p->u_textured, tex ? 1.0f : 0.0f);
    }
    GLF(Uniform2f)(p->u_texscale, sx, sy);
    /* A translucent model writes its depth first, then blends only the
     * faces that won it, once. */
    if (pass == GL3D_CLASSIC_COLOUR) {
        GLF(DepthFunc)(GL_EQUAL);
        GLF(DepthMask)(GL_FALSE);
        GLF(ColorMask)(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        GLF(Enable)(GL_BLEND);
        GLF(BlendFuncSeparate)(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        GLF(BlendEquation)(GL_FUNC_ADD);
    } else {
        GLF(DepthFunc)(GL_LESS);
        GLF(DepthMask)(GL_TRUE);
        const GLboolean c = pass == GL3D_CLASSIC_OPAQUE ? GL_TRUE : GL_FALSE;
        GLF(ColorMask)(c, c, c, c);
        GLF(Disable)(GL_BLEND);
    }
    const GLsizei stride = (GLsizei)(sizeof(float) * GL3D_CLASSIC_FLOATS);
    const char *base = NULL;
    GLF(BufferData)(GL_ARRAY_BUFFER, (GLsizeiptr)(stride * (size_t)vert_count), verts, GL_STREAM_DRAW);
    for (int i = 0; i < 8; i++) GLF(DisableVertexAttribArray)((GLuint)i);
    GLF(VertexAttribPointer)(0, 3, GL_FLOAT, GL_FALSE, stride, base + 0);
    GLF(VertexAttribPointer)(2, 2, GL_FLOAT, GL_FALSE, stride, base + 12);
    GLF(VertexAttribPointer)(3, 4, GL_FLOAT, GL_FALSE, stride, base + 20);
    GLF(VertexAttribPointer)(4, 1, GL_FLOAT, GL_FALSE, stride, base + 36);
    GLF(EnableVertexAttribArray)(0);
    GLF(EnableVertexAttribArray)(2);
    GLF(EnableVertexAttribArray)(3);
    GLF(EnableVertexAttribArray)(4);
    GLF(BufferData)(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(uint16_t) * (size_t)index_count),
                    indices, GL_STREAM_DRAW);
    GLF(DrawElements)(GL_TRIANGLES, index_count, GL_UNSIGNED_SHORT, NULL);
    if (!shaded && tex) SDL_GL_UnbindTexture(tex);
}

void GL3D_ClassicEnd(void) {
    if (!g.classic_open) return;
    /* Unit 1 held a ramp; SDL draws through unit 0 alone. */
    GLF(ActiveTexture)(GL_TEXTURE1);
    GLF(BindTexture)(GL_TEXTURE_2D, 0);
    GLF(ActiveTexture)(GL_TEXTURE0);
    restore_state();
    g.classic_open = 0;
}
