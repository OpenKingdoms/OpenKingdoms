/* WebGPU implementation of the existing 3D view. The host owns the
 * device, colour attachment, SDL overlay and presentation. */
#include "tak_gl3d.h"
#include "tak_fog_mist.h"
#include "tak_memory.h"
#include "host.h"
#include "world_shader.h"
#include <stdio.h>
#include <string.h>

enum {
    BLEND = 4, NO_DEPTH = 8, NO_COLOR = 16, CULL = 32,
    PIPE_COUNT = 64, BUCKETS = 256
};

struct GL3D_Texture {
    WGPUTexture image;
    WGPUTextureView view;
    int width, height, filter, grey, bound;
    GL3D_Texture *next;
};

struct GL3D_Mesh {
    WGPUBuffer vertices, indices;
    GL3D_Layout layout;
    int count;
    GL3D_Mesh *next;
};

typedef struct Material {
    GL3D_Texture *textures[4];
    WGPUBindGroup group;
    struct Material *next;
} Material;

/* Storage layouts match Draw and Node in world_shader.h. */
typedef struct Draw {
    float vp[16], model[16], eye_time[4], light_alpha[4], map_cut_fog[4];
    float tint[4], emission_pulse[4], surface[4];
    uint32_t pose[4];
} Draw;
typedef struct Node { float row[3][4]; } Node;
_Static_assert(sizeof(Draw) == 240 && sizeof(Node) == 48, "WGSL storage layout");

typedef struct Command {
    const GL3D_Mesh *mesh; /* NULL selects the streamed sprite buffers */
    WGPUBindGroup material;
    unsigned key, first, count, instance, instances;
    int vertex;
    unsigned link, next, last;
} Command;

typedef struct Stream {
    unsigned char *data;
    size_t used, capacity, gpu_size;
    WGPUBuffer gpu;
} Stream;

static struct {
    WGPUDevice device;
    WGPUQueue queue;
    SDL_Renderer *renderer;
    WGPUShaderModule shader;
    WGPUBindGroupLayout storage_layout, material_layout;
    WGPUPipelineLayout layout;
    WGPURenderPipeline pipelines[2 * PIPE_COUNT];
    WGPUSampler samplers[4];
    Material *materials[BUCKETS];
    GL3D_Texture *white, *fog, *cloud, *dead_tex;
    GL3D_Mesh *dead_mesh;
    WGPUTextureView depth, color, msaa;
    int antialias;
    int width, height;
    SDL_Rect viewport;
    WGPUColor sky;
    Stream draws, nodes, vertices, indices;
    WGPUBindGroup storage;
    Command *commands;
    Draw *scratch;
    size_t scratch_count, first_solid;
    size_t count, capacity;
    Draw state;
    int no_depth, no_color, model_pass, failed;
} g;

int GL3D_LayoutFloats(GL3D_Layout layout) {
    switch (layout) {
    case GL3D_LAYOUT_TERRAIN: return 8;
    case GL3D_LAYOUT_MODEL: return 13;
    case GL3D_LAYOUT_SPRITE: return 9;
    case GL3D_LAYOUT_MODEL_PBR: return 17;
    default: return 0;
    }
}

static WGPUBuffer new_buffer(size_t size, WGPUBufferUsage usage, const void *data) {
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.size = (size + 3) & ~(size_t)3;
    desc.usage = usage;
    desc.mappedAtCreation = data != NULL;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(g.device, &desc);
    if (buffer && data) {
        void *dst = wgpuBufferGetMappedRange(buffer, 0, desc.size);
        if (!dst) { wgpuBufferRelease(buffer); return NULL; }
        memcpy(dst, data, size);
        wgpuBufferUnmap(buffer);
    }
    return buffer;
}

GL3D_Mesh *GL3D_UploadMesh(GL3D_Layout layout, const float *verts, int vert_count,
                           const uint16_t *indices, int index_count) {
    int stride = GL3D_LayoutFloats(layout);
    if (!g.device || !verts || !indices || !stride || vert_count < 1 || index_count < 1)
        return NULL;
    GL3D_Mesh *mesh = tak_calloc(1, sizeof(*mesh));
    if (!mesh) return NULL;
    mesh->layout = layout;
    mesh->count = index_count;
    mesh->vertices = new_buffer(sizeof(float) * stride * vert_count, WGPUBufferUsage_Vertex, verts);
    mesh->indices = new_buffer(sizeof(uint16_t) * index_count, WGPUBufferUsage_Index, indices);
    if (!mesh->vertices || !mesh->indices) { GL3D_FreeMesh(mesh); return NULL; }
    return mesh;
}

/* Commands retain the C handles until EndFrame encodes them. WebGPU then
 * keeps submitted resources alive independently of our references. */
void GL3D_FreeMesh(GL3D_Mesh *mesh) {
    if (!mesh) return;
    if (g.color) {
        mesh->next = g.dead_mesh;
        g.dead_mesh = mesh;
        return;
    }
    if (mesh->vertices) wgpuBufferRelease(mesh->vertices);
    if (mesh->indices) wgpuBufferRelease(mesh->indices);
    tak_free(mesh);
}

static void write_level(WGPUQueue queue, GL3D_Texture *tex, int level,
                        const void *pixels, int w, int h) {
    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = tex->image;
    dst.mipLevel = level;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = w * (tex->grey ? 1 : 4);
    WGPUExtent3D extent = {w, h, 1};
    wgpuQueueWriteTexture(queue, &dst, pixels, (size_t)layout.bytesPerRow * h, &layout, &extent);
}

/* Only static power-of-two images get mipmaps, as in the GL renderer.
 * Halve in place after the first level. No staging surface or readback. */
static void downsample(uint8_t *dst, const uint8_t *src, int w, int h) {
    int dx = w > 1 ? 4 : 0, dy = h > 1 ? w * 4 : 0;
    for (int y = 0; y < h; y += 2) {
        for (int x = 0; x < w; x += 2) {
            const uint8_t *p = src + ((size_t)y * w + x) * 4;
            for (int c = 0; c < 4; c++)
                *dst++ = (uint8_t)((p[c] + p[c + dx] + p[c + dy] + p[c + dx + dy] + 2) / 4);
        }
    }
}

static GL3D_Texture *upload(const void *pixels, int w, int h, int grey, int mip, int linear) {
    WGPUDevice device = WgHost_Device();
    if (!device || !pixels || w < 1 || h < 1) return NULL;
    GL3D_Texture *tex = tak_calloc(1, sizeof(*tex));
    if (!tex) return NULL;
    tex->width = w;
    tex->height = h;
    tex->grey = grey;
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.size = (WGPUExtent3D){w, h, 1};
    desc.format = grey ? WGPUTextureFormat_R8Unorm : WGPUTextureFormat_RGBA8Unorm;
    desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    uint8_t *scratch = NULL;
    if (mip && !(w & (w - 1)) && !(h & (h - 1)) && (w > 1 || h > 1)) {
        scratch = tak_malloc((size_t)(w > 1 ? w / 2 : 1) * (h > 1 ? h / 2 : 1) * 4);
        if (scratch)
            for (int n = w > h ? w : h; n > 1; n /= 2) desc.mipLevelCount++;
    }
    tex->filter = (linear ? 1 : 0) | (scratch ? 2 : 0);
    tex->image = wgpuDeviceCreateTexture(device, &desc);
    if (tex->image) tex->view = wgpuTextureCreateView(tex->image, NULL);
    if (!tex->view) {
        tak_free(scratch);
        GL3D_FreeTexture(tex);
        return NULL;
    }
    WGPUQueue queue = wgpuDeviceGetQueue(device);
    write_level(queue, tex, 0, pixels, w, h);
    for (uint32_t level = 1; level < desc.mipLevelCount; level++) {
        downsample(scratch, pixels, w, h);
        if (w > 1) w /= 2;
        if (h > 1) h /= 2;
        pixels = scratch;
        write_level(queue, tex, level, pixels, w, h);
    }
    wgpuQueueRelease(queue);
    tak_free(scratch);
    return tex;
}

GL3D_Texture *GL3D_UploadTextureRGBA(const uint32_t *rgba, int w, int h, int mipmap, int linear) {
    return upload(rgba, w, h, 0, mipmap, linear);
}

GL3D_Texture *GL3D_UploadTextureGrey(const uint8_t *grey, int w, int h) {
    return upload(grey, w, h, 1, 0, 1);
}

void GL3D_UpdateTextureGrey(GL3D_Texture *tex, const uint8_t *grey, int w, int h) {
    if (!tex || !grey || !tex->grey || w != tex->width || h != tex->height) return;
    WGPUDevice device = WgHost_Device();
    if (!device) return;
    WGPUQueue queue = wgpuDeviceGetQueue(device);
    write_level(queue, tex, 0, grey, w, h);
    wgpuQueueRelease(queue);
}

static void forget_materials(GL3D_Texture *tex) {
    for (int i = 0; i < BUCKETS; i++) {
        Material **link = &g.materials[i];
        while (*link) {
            Material *m = *link;
            if (!tex || m->textures[0] == tex || m->textures[1] == tex ||
                m->textures[2] == tex || m->textures[3] == tex) {
                *link = m->next;
                wgpuBindGroupRelease(m->group);
                tak_free(m);
            } else link = &m->next;
        }
    }
}

void GL3D_FreeTexture(GL3D_Texture *tex) {
    if (!tex) return;
    if (g.fog == tex) g.fog = NULL;
    if (g.cloud == tex) g.cloud = NULL;
    if (g.color) {
        tex->next = g.dead_tex;
        g.dead_tex = tex;
        return;
    }
    if (tex->bound) forget_materials(tex);
    if (tex->view) wgpuTextureViewRelease(tex->view);
    if (tex->image) wgpuTextureRelease(tex->image);
    tak_free(tex);
}

static WGPUBindGroup material(GL3D_Texture *base, GL3D_Texture *fog_or_normal,
                              GL3D_Texture *mr, GL3D_Texture *emission) {
    GL3D_Texture *textures[4] = {base ? base : g.white, fog_or_normal ? fog_or_normal : g.white,
                                 mr ? mr : g.white, emission ? emission : g.white};
    unsigned bucket = ((uintptr_t)textures[0] >> 4) % BUCKETS;
    for (Material *m = g.materials[bucket]; m; m = m->next)
        if (!memcmp(m->textures, textures, sizeof textures)) return m->group;
    Material *m = tak_malloc(sizeof(*m));
    if (!m) return NULL;
    WGPUBindGroupEntry e[6];
    for (int i = 0; i < 6; i++) {
        e[i] = WGPU_BIND_GROUP_ENTRY_INIT;
        e[i].binding = i;
        if (i < 4) {
            e[i].textureView = textures[i]->view;
            textures[i]->bound = 1;
        }
    }
    e[4].sampler = g.samplers[textures[0]->filter];
    e[5].sampler = g.samplers[3];
    WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    desc.layout = g.material_layout;
    desc.entries = e;
    desc.entryCount = 6;
    m->group = wgpuDeviceCreateBindGroup(g.device, &desc);
    if (!m->group) { tak_free(m); return NULL; }
    memcpy(m->textures, textures, sizeof textures);
    m->next = g.materials[bucket];
    g.materials[bucket] = m;
    return m->group;
}

static WGPUBindGroupLayout make_layout(int storage) {
    WGPUBindGroupLayoutEntry e[6];
    int count = storage ? 2 : 6;
    for (int i = 0; i < count; i++) {
        e[i] = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
        e[i].binding = i;
        e[i].visibility = WGPUShaderStage_Fragment;
        if (storage) {
            e[i].visibility = WGPUShaderStage_Vertex | (i ? 0 : WGPUShaderStage_Fragment);
            e[i].buffer.type = WGPUBufferBindingType_ReadOnlyStorage;
            e[i].buffer.minBindingSize = i ? sizeof(Node) : sizeof(Draw);
        } else if (i < 4) {
            e[i].texture.sampleType = WGPUTextureSampleType_Float;
            e[i].texture.viewDimension = WGPUTextureViewDimension_2D;
        } else {
            e[i].sampler.type = WGPUSamplerBindingType_Filtering;
        }
    }
    WGPUBindGroupLayoutDescriptor desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    desc.entries = e;
    desc.entryCount = count;
    return wgpuDeviceCreateBindGroupLayout(g.device, &desc);
}

static WGPURenderPipeline pipeline(unsigned key) {
    if (g.msaa) key += PIPE_COUNT;
    if (g.pipelines[key]) return g.pipelines[key];
    GL3D_Layout type = key & 3;
    static const char *vs[] = {"terrain", "model", "sprite", "gltf"};
    static const char *fs[] = {"ground", "solid", "billboard", "material"};
    static const WGPUVertexFormat formats[] = {
        WGPUVertexFormat_Float32x3, WGPUVertexFormat_Float32x3, WGPUVertexFormat_Float32x2,
        WGPUVertexFormat_Float32x4, WGPUVertexFormat_Float32, WGPUVertexFormat_Float32x4
    };
    static const unsigned offsets[] = {0, 3, 6, 8, 12, 13};
    int n = 0;
    WGPUVertexAttribute attr[6];
    int stride = GL3D_LayoutFloats(type);
    for (int i = 0; i < 6; i++) {
        if (type == GL3D_LAYOUT_SPRITE && (i == 1 || i > 3)) continue;
        if (offsets[i] >= (unsigned)stride) break;
        attr[n] = WGPU_VERTEX_ATTRIBUTE_INIT;
        attr[n].shaderLocation = i;
        attr[n].format = formats[i];
        attr[n].offset = (offsets[i] - (type == GL3D_LAYOUT_SPRITE && i ? 3 : 0)) * sizeof(float);
        n++;
    }
    WGPUVertexBufferLayout buffer = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
    buffer.arrayStride = stride * sizeof(float);
    buffer.attributeCount = n;
    buffer.attributes = attr;
    WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
    blend.color.operation = WGPUBlendOperation_Add;
    blend.color.srcFactor = WGPUBlendFactor_SrcAlpha;
    blend.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    blend.alpha = blend.color;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = WgHost_Format();
    if (key & BLEND) target.blend = &blend;
    if (key & NO_COLOR) target.writeMask = WGPUColorWriteMask_None;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = g.shader;
    fragment.entryPoint = (WGPUStringView){fs[type], WGPU_STRLEN};
    fragment.targetCount = 1;
    fragment.targets = &target;
    WGPUDepthStencilState depth = WGPU_DEPTH_STENCIL_STATE_INIT;
    depth.format = WGPUTextureFormat_Depth24Plus;
    depth.depthCompare = WGPUCompareFunction_LessEqual;
    depth.depthWriteEnabled = key & (BLEND | NO_DEPTH) ? WGPUOptionalBool_False : WGPUOptionalBool_True;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = g.layout;
    desc.vertex.module = g.shader;
    desc.vertex.entryPoint = (WGPUStringView){vs[type], WGPU_STRLEN};
    desc.vertex.bufferCount = 1;
    desc.vertex.buffers = &buffer;
    desc.fragment = &fragment;
    desc.depthStencil = &depth;
    desc.multisample.count = g.msaa ? 4 : 1;
    desc.primitive.frontFace = WGPUFrontFace_CW;
    desc.primitive.cullMode = key & CULL ? WGPUCullMode_Back : WGPUCullMode_None;
    g.pipelines[key] = wgpuDeviceCreateRenderPipeline(g.device, &desc);
    return g.pipelines[key];
}

int GL3D_Available(void) { return g.device != NULL; }
SDL_Renderer *GL3D_Renderer(void) { return g.renderer; }
int GL3D_MaxNodesPerDraw(void) { return 128; }

int GL3D_Init(SDL_Window *window, SDL_Renderer *renderer) {
    (void)window;
    if (g.device && g.device == WgHost_Device() && renderer == g.renderer) return 0;
    GL3D_Shutdown();
    g.device = WgHost_Device();
    if (!g.device) return -1;
    g.queue = wgpuDeviceGetQueue(g.device);
    g.renderer = renderer;
    g.state.map_cut_fog[0] = g.state.map_cut_fog[1] = 1;
    g.storage_layout = make_layout(1);
    g.material_layout = make_layout(0);
    if (!g.storage_layout || !g.material_layout || !g.queue) goto fail;
    WGPUBindGroupLayout groups[] = {g.storage_layout, g.material_layout};
    WGPUPipelineLayoutDescriptor layout = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    layout.bindGroupLayouts = groups;
    layout.bindGroupLayoutCount = 2;
    g.layout = wgpuDeviceCreatePipelineLayout(g.device, &layout);
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = (WGPUStringView){world_shader, sizeof world_shader - 1};
    WGPUShaderModuleDescriptor module = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    module.nextInChain = &source.chain;
    g.shader = wgpuDeviceCreateShaderModule(g.device, &module);
    if (!g.layout || !g.shader) goto fail;
    for (int i = 0; i < 4; i++) {
        WGPUSamplerDescriptor s = WGPU_SAMPLER_DESCRIPTOR_INIT;
        s.magFilter = i & 1 ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
        s.minFilter = i ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
        s.mipmapFilter = i & 2 ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
        g.samplers[i] = wgpuDeviceCreateSampler(g.device, &s);
        if (!g.samplers[i]) goto fail;
    }
    uint32_t white = 0xffffffffu;
    g.white = GL3D_UploadTextureRGBA(&white, 1, 1, 0, 0);
    if (!g.white || !pipeline(GL3D_LAYOUT_TERRAIN) || !pipeline(GL3D_LAYOUT_MODEL | CULL) ||
        !pipeline(GL3D_LAYOUT_MODEL_PBR | CULL) || !pipeline(GL3D_LAYOUT_SPRITE)) goto fail;
    fprintf(stderr, "WebGPU world: ready, %d nodes per model\n", GL3D_MaxNodesPerDraw());
    return 0;
fail:
    GL3D_Shutdown();
    return -1;
}

static void retire(void) {
    g.color = NULL;
    while (g.dead_tex) {
        GL3D_Texture *t = g.dead_tex;
        g.dead_tex = t->next;
        GL3D_FreeTexture(t);
    }
    while (g.dead_mesh) {
        GL3D_Mesh *m = g.dead_mesh;
        g.dead_mesh = m->next;
        GL3D_FreeMesh(m);
    }
}

void GL3D_Shutdown(void) {
    retire();
    forget_materials(NULL);
    GL3D_FreeTexture(g.white);
    if (g.msaa) wgpuTextureViewRelease(g.msaa);
    for (int i = 0; i < 2 * PIPE_COUNT; i++)
        if (g.pipelines[i]) wgpuRenderPipelineRelease(g.pipelines[i]);
    for (int i = 0; i < 4; i++)
        if (g.samplers[i]) wgpuSamplerRelease(g.samplers[i]);
    if (g.storage) wgpuBindGroupRelease(g.storage);
    if (g.depth) wgpuTextureViewRelease(g.depth);
    if (g.layout) wgpuPipelineLayoutRelease(g.layout);
    if (g.material_layout) wgpuBindGroupLayoutRelease(g.material_layout);
    if (g.storage_layout) wgpuBindGroupLayoutRelease(g.storage_layout);
    if (g.shader) wgpuShaderModuleRelease(g.shader);
    if (g.queue) wgpuQueueRelease(g.queue);
    Stream *streams[] = {&g.draws, &g.nodes, &g.vertices, &g.indices};
    for (int i = 0; i < 4; i++) {
        if (streams[i]->gpu) wgpuBufferRelease(streams[i]->gpu);
        tak_free(streams[i]->data);
    }
    tak_free(g.commands);
    tak_free(g.scratch);
    memset(&g, 0, sizeof g);
}

void GL3D_SetVisualOptions(int shading, int antialias, int volume) {
    g.state.pose[3] = !shading;
    g.state.map_cut_fog[3] = volume ? 1.f : 0.f;
    g.antialias = !!antialias;
}

static WGPUTextureView attachment(int w, int h, WGPUTextureFormat format, int samples) {
    WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
    desc.size = (WGPUExtent3D){w, h, 1};
    desc.format = format;
    desc.sampleCount = samples;
    desc.usage = WGPUTextureUsage_RenderAttachment;
    WGPUTexture tex = wgpuDeviceCreateTexture(g.device, &desc);
    if (!tex) return NULL;
    WGPUTextureView view = wgpuTextureCreateView(tex, NULL);
    wgpuTextureRelease(tex);
    return view;
}

void GL3D_BeginFrame(SDL_Renderer *renderer, int w, int h,
                     const SDL_Rect *viewport, const float sky[3]) {
    if (!g.device || g.color || renderer != g.renderer || w < 1 || h < 1) return;
    SDL_Rect full = {0, 0, w, h};
    if (!SDL_IntersectRect(viewport ? viewport : &full, &full, &g.viewport)) return;
    /* Resolve only the scene. The HUD follows at the display resolution. */
    if (!g.depth || w != g.width || h != g.height || !!g.msaa != g.antialias) {
        if (g.depth) wgpuTextureViewRelease(g.depth);
        if (g.msaa) wgpuTextureViewRelease(g.msaa);
        g.msaa = g.antialias ? attachment(w, h, WgHost_Format(), 4) : NULL;
        g.depth = attachment(w, h, WGPUTextureFormat_Depth24Plus, g.msaa ? 4 : 1);
        if (!g.depth) return;
        g.width = w;
        g.height = h;
    }
    g.sky = (WGPUColor){sky[0], sky[1], sky[2], 1};
    g.draws.used = g.nodes.used = g.vertices.used = g.indices.used = 0;
    g.count = 0;
    g.failed = g.model_pass = 0;
    g.color = WgHost_Frame(w, h);
}

void GL3D_SetCamera(const float vp[16], const float eye[3], const float light[3]) {
    memcpy(g.state.vp, vp, 16 * sizeof(float));
    memcpy(g.state.eye_time, eye, 3 * sizeof(float));
    memcpy(g.state.light_alpha, light, 3 * sizeof(float));
}

void GL3D_SetTime(float seconds) { g.state.eye_time[3] = seconds; }
void GL3D_SetDepthWrite(int on) { g.no_depth = !on; }
void GL3D_SetColorWrite(int on) { g.no_color = !on; }
void GL3D_BeginModelPass(void) {
    g.model_pass = 1;
    g.first_solid = g.count;
}

/* Stable bins within a run of opaque draws. The first occurrence fixes the
 * submission order and each bin keeps its original instance order. Only
 * Draw records move. Their pose offsets still refer to the same node data. */
static int same_batch(const Command *a, const Command *b) {
    return a->mesh == b->mesh && a->material == b->material &&
           a->key == b->key && a->first == b->first &&
           a->count == b->count && a->vertex == b->vertex;
}

static void group_solid(void) {
    size_t begin = g.first_solid, end = g.count;
    if (end <= begin + 1) return;
    Command *commands = g.commands;
    unsigned first = commands[begin].instance;
    size_t count = g.draws.used / sizeof(Draw) - first;
    if (count > g.scratch_count) {
        Draw *scratch = tak_realloc(g.scratch, count * sizeof(Draw));
        if (!scratch) return; /* Unbatched commands are still valid. */
        g.scratch = scratch;
        g.scratch_count = count;
    }
    unsigned buckets[BUCKETS] = {0};
    size_t unique = begin;
    for (size_t i = begin; i < end; i++) {
        Command *c = &commands[i];
        unsigned h = (((uintptr_t)c->mesh >> 4) ^ ((uintptr_t)c->material >> 4)
                     ^ c->first ^ c->key) % BUCKETS;
        unsigned j = buckets[h];
        while (j && !same_batch(c, &commands[j - 1])) j = commands[j - 1].link;
        if (!j) {
            c->link = buckets[h];
            buckets[h] = (unsigned)i + 1;
            c->last = (unsigned)i + 1;
            unique++;
        } else {
            Command *head = &commands[j - 1];
            commands[head->last - 1].next = (unsigned)i;
            head->last = (unsigned)i + 1;
            c->last = 0;
        }
    }
    if (unique == end) return;
    Draw *draws = (Draw *)g.draws.data;
    size_t dst = begin;
    unsigned offset = 0;
    for (size_t i = begin; i < end; i++) {
        if (!commands[i].last) continue;
        Command batch = commands[i];
        batch.instance = first + offset;
        batch.instances = 0;
        size_t k = i;
        do {
            Command *part = &commands[k];
            memcpy(g.scratch + offset, draws + part->instance,
                   part->instances * sizeof(Draw));
            batch.instances += part->instances;
            offset += part->instances;
            k = part->next;
        } while (k);
        commands[dst++] = batch;
    }
    memcpy(draws + first, g.scratch, count * sizeof(Draw));
    g.count = dst;
}

void GL3D_EndModelPass(void) {
    if (g.model_pass) group_solid();
    g.model_pass = 0;
}

void GL3D_SetTint(const float rgb[3], float mix) {
    if (rgb) memcpy(g.state.tint, rgb, 3 * sizeof(float));
    g.state.tint[3] = !rgb || mix <= 0 ? 0 : (mix > 1 ? 1 : mix);
}

void GL3D_SetMist(GL3D_Texture *tile, const FogMistFrame *frame) {
    g.cloud = tile;
    float *layers = g.state.model;
    if (!tile || !frame) {
        memset(layers, 0, 16 * sizeof(float));
        return;
    }
    memcpy(layers, frame->veil, sizeof frame->veil);
    memcpy(layers + 4, frame->layer, sizeof frame->layer);
    layers[12] = frame->shade;
    layers[13] = frame->density;
}

void GL3D_SetFog(GL3D_Texture *fog, float w, float h) {
    g.fog = fog;
    g.state.map_cut_fog[0] = w > 0 ? w : 1;
    g.state.map_cut_fog[1] = h > 0 ? h : 1;
}

/* Each stream grows to the scene's high water mark. Queue writes happen
 * once per stream, after recording all poses and before the render pass. */
static void *append(Stream *stream, size_t bytes) {
    if (g.failed || bytes > (128u << 20) - stream->used) {
        g.failed = 1;
        return NULL;
    }
    size_t end = stream->used + bytes;
    if (end > stream->capacity) {
        size_t size = stream->capacity ? stream->capacity : 4096;
        while (size < end) size *= 2;
        void *data = tak_realloc(stream->data, size);
        if (!data) { g.failed = 1; return NULL; }
        stream->data = data;
        stream->capacity = size;
    }
    void *out = stream->data + stream->used;
    stream->used = end;
    return out;
}

static Draw *record(const GL3D_Mesh *mesh, unsigned key, WGPUBindGroup group,
                    int first, int count, int vertex, int instanceable) {
    if (!group) { g.failed = 1; return NULL; }
    if (first < 0 || count <= 0 || (mesh && first > mesh->count - count)) return NULL;
    if (g.model_pass && !instanceable) group_solid();
    unsigned instance = (unsigned)(g.draws.used / sizeof(Draw));
    Draw *draw = append(&g.draws, sizeof(Draw));
    if (!draw) return NULL;
    *draw = g.state;
    if (instanceable && g.count > g.first_solid) {
        Command *last = &g.commands[g.count - 1];
        if (last->mesh == mesh && last->material == group && last->key == key &&
            last->first == (unsigned)first && last->count == (unsigned)count) {
            last->instances++;
            return draw;
        }
    }
    if (g.count == g.capacity) {
        size_t capacity = g.capacity ? g.capacity * 2 : 256;
        Command *commands = tak_realloc(g.commands, capacity * sizeof(Command));
        if (!commands) { g.failed = 1; return NULL; }
        g.commands = commands;
        g.capacity = capacity;
    }
    g.commands[g.count++] = (Command){mesh, group, key, first, count, instance, 1, vertex, 0, 0, 0};
    if (!instanceable) g.first_solid = g.count;
    return draw;
}

void GL3D_DrawTerrain(const GL3D_Mesh *mesh, GL3D_Texture *tex, int first, int count) {
    if (!g.color || !mesh || mesh->layout != GL3D_LAYOUT_TERRAIN) return;
    record(mesh, mesh->layout, material(tex, g.fog, g.cloud, NULL), first, count, 0, 0);
}

void GL3D_DrawModel(const GL3D_Mesh *mesh, const float model[16],
                    const float *xforms, const uint8_t *hidden, int node_count,
                    const GL3D_ModelBatch *batches, int batch_count, float alpha) {
    if (!g.color || !mesh || !model || !xforms || !batches || batch_count < 1 ||
        node_count <= 0 || node_count > GL3D_MaxNodesPerDraw()) return;
    int pbr = mesh->layout == GL3D_LAYOUT_MODEL_PBR;
    if (!pbr && mesh->layout != GL3D_LAYOUT_MODEL) return;
    unsigned pose = (unsigned)(g.nodes.used / sizeof(Node));
    Node *nodes = append(&g.nodes, sizeof(Node) * node_count);
    if (!nodes) return;
    for (int i = 0; i < node_count; i++) {
        if (hidden && hidden[i]) {
            memset(&nodes[i], 0, sizeof(Node));
            continue;
        }
        const float *x = xforms + i * 12;
        for (int j = 0; j < 3; j++) {
            memcpy(nodes[i].row[j], x + j * 3, 3 * sizeof(float));
            nodes[i].row[j][3] = x[9 + j];
        }
    }
    for (int i = 0; i < batch_count; i++) {
        const GL3D_ModelBatch *b = batches + i;
        int lo = b->node_lo < 0 ? 0 : b->node_lo;
        int hi = b->node_hi < node_count ? b->node_hi : node_count - 1;
        if (hidden) while (lo <= hi && hidden[lo]) lo++;
        if (lo > hi || b->index_count <= 0) continue;
        GL3D_Texture *base = b->sdl_tex ? WgHost_Texture(b->sdl_tex) : b->tex;
        WGPUBindGroup group = pbr ? material(base, b->normal_tex, b->mr_tex, b->emissive_tex)
                                  : material(base, NULL, NULL, NULL);
        unsigned key = mesh->layout;
        if (alpha < 1 || (pbr && b->blend)) key |= BLEND;
        if (g.no_color) key |= NO_COLOR;
        if (g.no_depth) key |= NO_DEPTH;
        if (!pbr || !b->double_sided) key |= CULL;
        Draw *d = record(mesh, key, group, b->first_index, b->index_count, 0,
                         g.model_pass && !(key & (BLEND | NO_COLOR | NO_DEPTH)));
        if (!d) continue;
        memcpy(d->model, model, sizeof d->model);
        d->pose[0] = pose;
        d->pose[1] = node_count;
        d->light_alpha[3] = alpha;
        if (pbr) {
            d->pose[2] = b->normal_tex != NULL;
            d->map_cut_fog[2] = b->alpha_cutoff;
            memcpy(d->emission_pulse, b->emissive, sizeof b->emissive);
            d->emission_pulse[3] = b->pulse;
            d->surface[0] = b->metallic;
            d->surface[1] = b->roughness;
            d->surface[2] = b->normal_scale;
            d->surface[3] = b->blend;
        }
    }
}

void GL3D_DrawSprites(const float *verts, int vert_count, const uint16_t *indices,
                      int index_count, GL3D_Texture *tex, int alpha_cut, int blend) {
    if (!g.color || !verts || !indices || vert_count < 1 || index_count < 1) return;
    size_t stride = 9 * sizeof(float);
    int vertex = (int)(g.vertices.used / stride);
    int first = (int)(g.indices.used / sizeof(uint16_t));
    void *v = append(&g.vertices, stride * vert_count);
    void *ix = append(&g.indices, sizeof(uint16_t) * index_count);
    if (!v || !ix) return;
    memcpy(v, verts, stride * vert_count);
    memcpy(ix, indices, sizeof(uint16_t) * index_count);
    WGPUBindGroup group = material(tex, (blend || tex) ? g.fog : NULL, g.cloud, NULL);
    Draw *d = record(NULL, GL3D_LAYOUT_SPRITE | (blend ? BLEND : 0),
                     group, first, index_count, vertex, 0);
    if (d) d->map_cut_fog[2] = alpha_cut ? 0.5f : 0;
}

static int flush(Stream *stream, WGPUBufferUsage usage) {
    if (!stream->used && usage != WGPUBufferUsage_Storage) return 1;
    size_t size = stream->capacity ? stream->capacity : 4096;
    if (stream->gpu_size < size) {
        WGPUBuffer gpu = new_buffer(size, usage | WGPUBufferUsage_CopyDst, NULL);
        if (!gpu) return 0;
        if (stream->gpu) wgpuBufferRelease(stream->gpu);
        stream->gpu = gpu;
        stream->gpu_size = size;
        if (usage == WGPUBufferUsage_Storage && g.storage) {
            wgpuBindGroupRelease(g.storage);
            g.storage = NULL;
        }
    }
    if (stream->used) {
        size_t bytes = (stream->used + 3) & ~(size_t)3;
        if (bytes > stream->used) memset(stream->data + stream->used, 0, bytes - stream->used);
        wgpuQueueWriteBuffer(g.queue, stream->gpu, 0, stream->data, bytes);
    }
    return 1;
}

static int upload_frame(void) {
    if (!flush(&g.draws, WGPUBufferUsage_Storage) || !flush(&g.nodes, WGPUBufferUsage_Storage) ||
        !flush(&g.vertices, WGPUBufferUsage_Vertex) || !flush(&g.indices, WGPUBufferUsage_Index))
        return 0;
    if (!g.storage) {
        WGPUBindGroupEntry entries[2];
        for (int i = 0; i < 2; i++) {
            Stream *s = i ? &g.nodes : &g.draws;
            entries[i] = WGPU_BIND_GROUP_ENTRY_INIT;
            entries[i].binding = i;
            entries[i].buffer = s->gpu;
            entries[i].size = s->gpu_size;
        }
        WGPUBindGroupDescriptor desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
        desc.layout = g.storage_layout;
        desc.entryCount = 2;
        desc.entries = entries;
        g.storage = wgpuDeviceCreateBindGroup(g.device, &desc);
    }
    return g.storage != NULL;
}

static void encode(WGPURenderPassEncoder pass) {
    SDL_Rect r = g.viewport;
    wgpuRenderPassEncoderSetViewport(pass, r.x, r.y, r.w, r.h, 0, 1);
    wgpuRenderPassEncoderSetScissorRect(pass, r.x, r.y, r.w, r.h);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, g.storage, 0, NULL);
    const Command *prev = NULL;
    for (size_t i = 0; i < g.count; i++) {
        const Command *c = &g.commands[i];
        if (!prev || prev->key != c->key) {
            WGPURenderPipeline pipe = pipeline(c->key);
            if (!pipe) { g.failed = 1; return; }
            wgpuRenderPassEncoderSetPipeline(pass, pipe);
        }
        if (!prev || prev->material != c->material)
            wgpuRenderPassEncoderSetBindGroup(pass, 1, c->material, 0, NULL);
        if (!prev || prev->mesh != c->mesh) {
            WGPUBuffer verts = c->mesh ? c->mesh->vertices : g.vertices.gpu;
            WGPUBuffer indices = c->mesh ? c->mesh->indices : g.indices.gpu;
            wgpuRenderPassEncoderSetVertexBuffer(pass, 0, verts, 0, WGPU_WHOLE_SIZE);
            wgpuRenderPassEncoderSetIndexBuffer(pass, indices, WGPUIndexFormat_Uint16, 0, WGPU_WHOLE_SIZE);
        }
        wgpuRenderPassEncoderDrawIndexed(pass, c->count, c->instances, c->first, c->vertex, c->instance);
        prev = c;
    }
}

void GL3D_EndFrame(void) {
    if (!g.color) return;
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = g.msaa ? g.msaa : g.color;
    color.resolveTarget = g.msaa ? g.color : NULL;
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = g.msaa ? WGPUStoreOp_Discard : WGPUStoreOp_Store;
    color.clearValue = g.sky;
    WGPURenderPassDepthStencilAttachment depth = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
    depth.view = g.depth;
    depth.depthLoadOp = WGPULoadOp_Clear;
    depth.depthStoreOp = WGPUStoreOp_Discard;
    depth.depthClearValue = 1;
    WGPURenderPassDescriptor desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    desc.colorAttachmentCount = 1;
    desc.colorAttachments = &color;
    desc.depthStencilAttachment = &depth;
    if (!g.failed && !upload_frame()) g.failed = 1;
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(g.device, NULL);
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &desc);
    if (!g.failed) encode(pass);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, NULL);
    if (commands) {
        wgpuQueueSubmit(g.queue, 1, &commands);
        wgpuCommandBufferRelease(commands);
    }
    wgpuCommandEncoderRelease(encoder);
    if (!commands || g.failed) fprintf(stderr, "WebGPU world: frame submission incomplete\n");
    retire();
}

/* Leave Classic on its existing CPU path. */
int GL3D_ClassicBegin(SDL_Renderer *renderer, int clear_depth) { return -1; }
void GL3D_ClassicDraw(SDL_Texture *tex, const GL3D_Texture *index, const GL3D_Texture *ramp,
                      const float *verts, int vert_count, const uint16_t *indices, int index_count,
                      GL3D_ClassicPass pass) {}
void GL3D_ClassicEnd(void) {}
int GL3D_ClassicShadeInit(SDL_Renderer *renderer) { return -1; }
GL3D_Texture *GL3D_UploadClassicIndex(const uint8_t *la, int w, int h) { return NULL; }
GL3D_Texture *GL3D_UploadClassicRamp(const uint32_t *rgba) { return NULL; }
int GL3D_ClassicDepthBits(void) { return -1; }
