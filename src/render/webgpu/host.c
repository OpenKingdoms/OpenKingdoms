/* One WebGPU surface for the world and the existing SDL overlay. The
 * software renderer draws into CPU memory, so game frames never need
 * a GPU readback. Only the explicit screenshot command maps a buffer. */
#include "host.h"
#include <stdio.h>
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#elif defined(__APPLE__)
#include <SDL_metal.h>
#else
#include <SDL_syswm.h>
#endif

typedef struct Atlas {
    SDL_Texture *key;
    GL3D_Texture *image;
    struct Atlas *next;
} Atlas;

typedef struct Layer {
    WGPUTexture texture;
    WGPUBindGroup group;
    Uint8 *previous;
    Uint8 *packed;
    size_t capacity;
    int valid;
} Layer;

static struct {
    WGPUInstance instance;
    WGPUSurface surface;
    WGPUDevice device;
    WGPUQueue queue;
    WGPUTextureFormat format;
    WGPUPresentMode mode;
    WGPUTexture target;
    WGPUTextureView view;
    WGPURenderPipeline pipeline, straight;
    Layer overlay, canvas;
    size_t uploaded;
    int direct, stats;
    SDL_Renderer *renderer;
    SDL_Surface *base, *pixels;
    SDL_Texture *resized;
    Atlas *atlas[256];
    int w, h, drawn, configured, can_copy;
#ifndef __EMSCRIPTEN__
#ifdef __APPLE__
    SDL_MetalView metal;
#endif
    WGPUAdapter adapter;
    int failed;
#endif
} host;

WGPUDevice WgHost_Device(void) { return host.device; }
WGPUTextureFormat WgHost_Format(void) { return host.format; }

static Atlas **lookup(SDL_Texture *key) {
    Atlas **slot = &host.atlas[((uintptr_t)key >> 5) & 255];
    while (*slot && (*slot)->key != key) slot = &(*slot)->next;
    return slot;
}

GL3D_Texture *WgHost_Texture(SDL_Texture *key) {
    Atlas *a = *lookup(key);
    return a ? a->image : NULL;
}

void WgHost_Forget(SDL_Texture *key) {
    Atlas **slot = lookup(key);
    Atlas *a = *slot;
    if (a) {
        *slot = a->next;
        GL3D_FreeTexture(a->image);
        SDL_free(a);
    }
}

void WgHost_Register(SDL_Texture *key, const uint32_t *rgba, int w, int h) {
    if (!host.device || !key) return;
    WgHost_Forget(key);
    Atlas *a = SDL_malloc(sizeof(*a));
    if (!a) return;
    a->image = GL3D_UploadTextureRGBA(rgba, w, h, 0, 0);
    if (!a->image) { SDL_free(a); return; }
    a->key = key;
    a->next = NULL;
    *lookup(key) = a;
}

#ifndef __EMSCRIPTEN__
static void on_error(WGPUDevice const *d, WGPUErrorType type, WGPUStringView msg,
                     void *a, void *b) {
    fprintf(stderr, "WebGPU error %d: %.*s\n", type, (int)msg.length, msg.data);
}

static void on_device(WGPURequestDeviceStatus status, WGPUDevice d, WGPUStringView msg,
                      void *a, void *b) {
    if (status != WGPURequestDeviceStatus_Success) {
        fprintf(stderr, "WebGPU device: %.*s\n", (int)msg.length, msg.data);
        host.failed = 1;
        return;
    }
    host.device = d;
}

static void on_adapter(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView msg,
                       void *a, void *b) {
    if (status != WGPURequestAdapterStatus_Success) {
        fprintf(stderr, "WebGPU adapter: %.*s\n", (int)msg.length, msg.data);
        host.failed = 1;
        return;
    }
    host.adapter = adapter;
    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(adapter, &info) == WGPUStatus_Success) {
#ifdef __APPLE__
        fprintf(stderr, "WebGPU Dawn Metal: %.*s\n", (int)info.device.length, info.device.data);
#else
        fprintf(stderr, "WebGPU Dawn backend %d: %.*s\n", info.backendType,
                (int)info.device.length, info.device.data);
#endif
        wgpuAdapterInfoFreeMembers(info);
    }
    WGPUDeviceDescriptor desc = WGPU_DEVICE_DESCRIPTOR_INIT;
    desc.uncapturedErrorCallbackInfo.callback = on_error;
    WGPURequestDeviceCallbackInfo cb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = on_device;
    wgpuAdapterRequestDevice(adapter, &desc, cb);
}
#endif

static int start(SDL_Window *window, int vsync) {
    host.instance = wgpuCreateInstance(NULL);
    if (!host.instance) return -1;
#ifdef __EMSCRIPTEN__
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector src =
        WGPU_EMSCRIPTEN_SURFACE_SOURCE_CANVAS_HTML_SELECTOR_INIT;
    src.selector = (WGPUStringView){"#canvas", WGPU_STRLEN};
#elif defined(__APPLE__)
    host.metal = SDL_Metal_CreateView(window);
    if (!host.metal) return -1;
    WGPUSurfaceSourceMetalLayer src = WGPU_SURFACE_SOURCE_METAL_LAYER_INIT;
    src.layer = SDL_Metal_GetLayer(host.metal);
#else
    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (!SDL_GetWindowWMInfo(window, &wm)) return -1;
    WGPUChainedStruct *chain = NULL;
#if defined(SDL_VIDEO_DRIVER_WINDOWS)
    WGPUSurfaceSourceWindowsHWND win = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
    if (wm.subsystem == SDL_SYSWM_WINDOWS) {
        win.hwnd = wm.info.win.window;
        win.hinstance = wm.info.win.hinstance;
        chain = &win.chain;
    }
#endif
#if defined(SDL_VIDEO_DRIVER_WAYLAND)
    WGPUSurfaceSourceWaylandSurface wl = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
    if (wm.subsystem == SDL_SYSWM_WAYLAND) {
        wl.display = wm.info.wl.display;
        wl.surface = wm.info.wl.surface;
        chain = &wl.chain;
    }
#endif
#if defined(SDL_VIDEO_DRIVER_X11)
    WGPUSurfaceSourceXlibWindow x11 = WGPU_SURFACE_SOURCE_XLIB_WINDOW_INIT;
    if (wm.subsystem == SDL_SYSWM_X11) {
        x11.display = wm.info.x11.display;
        x11.window = wm.info.x11.window;
        chain = &x11.chain;
    }
#endif
    if (!chain) return -1;
#endif
    WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
#if defined(__EMSCRIPTEN__) || defined(__APPLE__)
    sd.nextInChain = &src.chain;
#else
    sd.nextInChain = chain;
#endif
    host.surface = wgpuInstanceCreateSurface(host.instance, &sd);
    if (!host.surface) return -1;
    host.mode = WGPUPresentMode_Fifo;
#ifdef __EMSCRIPTEN__
    host.device = emscripten_webgpu_get_device();
    if (!host.device) return -1;
    host.format = EM_ASM_INT({return navigator.gpu.getPreferredCanvasFormat() === 'rgba8unorm';})
        ? WGPUTextureFormat_RGBA8Unorm : WGPUTextureFormat_BGRA8Unorm;
#else
    WGPURequestAdapterOptions opts = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
#if defined(__APPLE__)
    opts.backendType = WGPUBackendType_Metal;
#elif defined(_WIN32)
    opts.backendType = WGPUBackendType_D3D12;
#else
    opts.backendType = WGPUBackendType_Vulkan;
#endif
    opts.compatibleSurface = host.surface;
    WGPURequestAdapterCallbackInfo cb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    cb.callback = on_adapter;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    wgpuInstanceRequestAdapter(host.instance, &opts, cb);
    Uint32 t = SDL_GetTicks();
    while (!host.device && !host.failed && SDL_GetTicks() - t < 10000) {
        SDL_PumpEvents();
        wgpuInstanceProcessEvents(host.instance);
        SDL_Delay(1);
    }
    if (!host.device) return -1;
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(host.surface, host.adapter, &caps) != WGPUStatus_Success)
        return -1;
    for (size_t i = 0; i < caps.formatCount; ++i) {
        if (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm ||
            caps.formats[i] == WGPUTextureFormat_RGBA8Unorm) {
            host.format = caps.formats[i];
            break;
        }
    }
    for (size_t i = 0; !vsync && i < caps.presentModeCount; ++i)
        if (caps.presentModes[i] == WGPUPresentMode_Immediate) host.mode = caps.presentModes[i];
    host.can_copy = (caps.usages & WGPUTextureUsage_CopySrc) != 0;
    wgpuSurfaceCapabilitiesFreeMembers(caps);
    if (!host.format) return -1;
#endif
    host.queue = wgpuDeviceGetQueue(host.device);
    fprintf(stderr, "WebGPU game: format=%d present=%s copy=%d\n", host.format,
            host.mode == WGPUPresentMode_Immediate ? "immediate" : "fifo", host.can_copy);
    return host.queue ? 0 : -1;
}

static WGPURenderPipeline hud_pipeline(int straight) {
    static const char shader[] =
        "@vertex fn vs(@builtin(vertex_index) i:u32) -> @builtin(position) vec4f {"
        " let p = array<vec2f,3>(vec2f(-1,-1),vec2f(3,-1),vec2f(-1,3));"
        " return vec4f(p[i],0,1); }"
        "@group(0) @binding(0) var ui:texture_2d<f32>;"
        "@fragment fn fs(@builtin(position) p:vec4f) -> @location(0) vec4f {"
        " return textureLoad(ui,vec2i(p.xy),0); }";
    WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
    source.code = (WGPUStringView){shader, sizeof shader - 1};
    WGPUShaderModuleDescriptor module = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    module.nextInChain = &source.chain;
    WGPUShaderModule stage = wgpuDeviceCreateShaderModule(host.device, &module);
    if (!stage) return NULL;
    /* SDL primitives are premultiplied. UI_Offscreen retains straight alpha. */
    WGPUBlendState blend = WGPU_BLEND_STATE_INIT;
    blend.color.srcFactor = WGPUBlendFactor_One;
    blend.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
    blend.alpha = blend.color;
    if (straight) blend.color.srcFactor = WGPUBlendFactor_SrcAlpha;
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = host.format;
    target.blend = &blend;
    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = stage;
    fragment.targetCount = 1;
    fragment.targets = &target;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.vertex.module = stage;
    desc.fragment = &fragment;
    WGPURenderPipeline pipeline = wgpuDeviceCreateRenderPipeline(host.device, &desc);
    wgpuShaderModuleRelease(stage);
    return pipeline;
}

static void release_frame(void) {
    if (host.view) wgpuTextureViewRelease(host.view);
    if (host.target) wgpuTextureRelease(host.target);
    host.view = NULL;
    host.target = NULL;
    host.direct = host.drawn = 0;
    host.uploaded = 0;
}

static void release_layer(Layer *layer) {
    if (layer->group) wgpuBindGroupRelease(layer->group);
    if (layer->texture) wgpuTextureRelease(layer->texture);
    SDL_free(layer->previous);
    SDL_free(layer->packed);
    memset(layer, 0, sizeof *layer);
}

static int create_layer(Layer *layer, WGPURenderPipeline pipeline, int w, int h) {
    WGPUTextureDescriptor tex = WGPU_TEXTURE_DESCRIPTOR_INIT;
    tex.size = (WGPUExtent3D){w,h,1};
    tex.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    tex.format = WGPUTextureFormat_RGBA8Unorm;
    layer->texture = wgpuDeviceCreateTexture(host.device, &tex);
    if (!layer->texture) return -1;
    WGPUBindGroupEntry entry = WGPU_BIND_GROUP_ENTRY_INIT;
    entry.textureView = wgpuTextureCreateView(layer->texture, NULL);
    WGPUBindGroupDescriptor bg = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bg.layout = wgpuRenderPipelineGetBindGroupLayout(pipeline, 0);
    bg.entryCount = 1;
    bg.entries = &entry;
    layer->group = wgpuDeviceCreateBindGroup(host.device, &bg);
    wgpuBindGroupLayoutRelease(bg.layout);
    wgpuTextureViewRelease(entry.textureView);
    if (!layer->group) {
        release_layer(layer);
        return -1;
    }
    layer->previous = SDL_malloc((size_t)w * h * 4);
    return 0;
}

/* A moving cursor or minimap dot typically touches only a small part
 * of a band. Pack the dirty rectangle so the gaps between rows never
 * cross the WASM/WebGPU boundary. Fall back to whole rows on OOM. */
static void write_band(Layer *layer, const SDL_Surface *src, int top, int bottom,
                       int left, int right) {
    const Uint8 *pixels = src->pixels;
    int height = bottom - top;
    int width = right - left;
    size_t start = (size_t)top * src->pitch;
    const Uint8 *data = pixels + start;
    int pitch = src->pitch;
    if (width < src->w) {
        size_t needed = (size_t)width * 4 * height;
        if (needed > layer->capacity) {
            Uint8 *next = SDL_realloc(layer->packed, needed);
            if (next) {
                layer->packed = next;
                layer->capacity = needed;
            }
        }
        if (needed <= layer->capacity) {
            pitch = width * 4;
            for (int i = 0; i < height; ++i)
                memcpy(layer->packed + (size_t)i * pitch,
                       data + (size_t)i * src->pitch + left * 4, pitch);
            data = layer->packed;
        } else {
            width = src->w;
            left = 0;
        }
    }

    WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    dst.texture = layer->texture;
    dst.origin.x = left;
    dst.origin.y = top;
    WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
    layout.bytesPerRow = pitch;
    WGPUExtent3D extent = {width, height, 1};
    size_t bytes = (size_t)pitch * height;
    wgpuQueueWriteTexture(host.queue, &dst, data, bytes, &layout, &extent);
    host.uploaded += bytes;
    if (layer->previous && src->pitch == src->w * 4)
        memcpy(layer->previous + start, pixels + start, (size_t)src->pitch * height);
}

/* Each surface has many writers. Compare final pixels, including erased
 * pixels, so menus, pointer trails and changes of view need no special
 * invalidation. Bound a run of changed rows to 32-pixel columns. */
static void update_layer(Layer *layer, const SDL_Surface *src) {
    int tight = src->pitch == src->w * 4;
    if (!layer->valid || !tight || !layer->previous) {
        write_band(layer, src, 0, src->h, 0, src->w);
        layer->valid = tight && layer->previous;
        return;
    }
    int top = -1, left = src->w, right = 0;
    for (int y = 0; y < src->h; ++y) {
        size_t offset = (size_t)y * src->pitch;
        const Uint8 *row = (const Uint8 *)src->pixels + offset;
        const Uint8 *old = layer->previous + offset;
        if (!memcmp(row, old, src->pitch)) {
            if (top >= 0) {
                write_band(layer, src, top, y, left, right);
                top = -1;
            }
            continue;
        }
        if (top < 0) {
            top = y;
            left = src->w;
            right = 0;
        }
        int x = 0;
        while (x + 32 <= left && !memcmp(row + x * 4, old + x * 4, 128)) x += 32;
        left = x;
        x = src->w;
        while (x - 32 >= right && !memcmp(row + (x - 32) * 4, old + (x - 32) * 4, 128))
            x -= 32;
        right = x;
    }
    if (top >= 0) write_band(layer, src, top, src->h, left, right);
}

int WgHost_SetCanvas(SDL_Surface *canvas) {
    host.direct = 0;
    if (!host.drawn || canvas->w != host.w || canvas->h != host.h ||
        canvas->format->format != SDL_PIXELFORMAT_RGBA32) return 0;
    if (!host.canvas.group && create_layer(&host.canvas, host.straight, host.w, host.h)) return 0;
    update_layer(&host.canvas, canvas);
    host.direct = 1;
    return 1;
}

int WgHost_HasCanvas(void) { return host.direct; }

static void release_size(void) {
    release_frame();
    release_layer(&host.overlay);
    release_layer(&host.canvas);
    if (host.resized) {
        SDL_SetRenderTarget(host.renderer, NULL);
        SDL_DestroyTexture(host.resized);
    }
    if (host.pixels != host.base) SDL_FreeSurface(host.pixels);
    host.resized = NULL;
    host.pixels = NULL;
    host.w = host.h = 0;
}

static int set_size(int w, int h) {
    if (w <= 0 || h <= 0) return -1;
    if (host.w == w && host.h == h) return 0;
    release_size();
    if (host.base->w == w && host.base->h == h) host.pixels = host.base;
    else {
        /* Preserve the SDL renderer and its textures when the window changes. */
        host.pixels = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
        host.resized = SDL_CreateTexture(host.renderer, SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_TARGET, w, h);
        if (!host.pixels || !host.resized || SDL_SetRenderTarget(host.renderer, host.resized))
            return -1;
    }
    if (create_layer(&host.overlay, host.pipeline, w, h)) return -1;
    host.w = w;
    host.h = h;
    host.configured = 0;
    return 0;
}

void WgHost_Resize(int w, int h) {
    if (set_size(w,h)) fprintf(stderr, "WebGPU: cannot resize HUD to %d x %d\n", w,h);
}

SDL_Renderer *WgHost_Init(SDL_Window *window, int vsync) {
    int w,h;
    SDL_GetWindowSize(window,&w,&h);
    if (start(window,vsync)) goto fail;
    host.pipeline = hud_pipeline(0);
    host.straight = hud_pipeline(1);
    host.stats = SDL_getenv("TAK_HUD_STATS") != NULL;
    host.base = SDL_CreateRGBSurfaceWithFormat(0,w,h,32,SDL_PIXELFORMAT_RGBA32);
    if (!host.pipeline || !host.straight || !host.base) goto fail;
    host.renderer = SDL_CreateSoftwareRenderer(host.base);
    if (!host.renderer || set_size(w,h)) goto fail;
    return host.renderer;
fail:
    WgHost_Shutdown();
    SDL_SetError("WebGPU could not initialize. Launch the OpenGL build.");
    return NULL;
}

static WGPUTextureView acquire(void) {
    if (host.view) return host.view;
    if (host.w <= 0 || host.h <= 0) return NULL;
    if (!host.configured) {
        WGPUSurfaceConfiguration config = WGPU_SURFACE_CONFIGURATION_INIT;
        config.device = host.device;
        config.format = host.format;
        config.width = host.w;
        config.height = host.h;
        config.presentMode = host.mode;
        config.usage = WGPUTextureUsage_RenderAttachment;
        if (host.can_copy) config.usage |= WGPUTextureUsage_CopySrc;
        wgpuSurfaceConfigure(host.surface, &config);
        host.configured = 1;
    }
    WGPUSurfaceTexture frame = WGPU_SURFACE_TEXTURE_INIT;
    wgpuSurfaceGetCurrentTexture(host.surface, &frame);
    if (frame.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
        frame.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
        if (frame.texture) wgpuTextureRelease(frame.texture);
        host.configured = 0;
        return NULL;
    }
    host.target = frame.texture;
    host.view = wgpuTextureCreateView(host.target, NULL);
    if (!host.view) release_frame();
    return host.view;
}

static void clear_world(void) {
    /* At native size the software renderer targets our RGBA32 memory.
     * Respect the world clip and any earlier queued writes. After a
     * resize SDL owns the target texture and must perform the clear. */
    if (!host.resized && SDL_RenderFlush(host.renderer) == 0) {
        SDL_Rect rect = {0, 0, host.w, host.h};
        if (SDL_RenderIsClipEnabled(host.renderer)) {
            SDL_Rect clip;
            SDL_RenderGetClipRect(host.renderer, &clip);
            if (!SDL_IntersectRect(&rect, &clip, &rect)) return;
        }
        Uint8 *row = (Uint8 *)host.base->pixels + (size_t)rect.y * host.base->pitch + rect.x * 4;
        for (int i = 0; i < rect.h; ++i)
            memset(row + (size_t)i * host.base->pitch, 0, (size_t)rect.w * 4);
        return;
    }

    /* SDL_RenderClear ignores the clip. Leave the opaque sidebar intact. */
    SDL_BlendMode old;
    Uint8 r,g,b,a;
    SDL_GetRenderDrawBlendMode(host.renderer,&old);
    SDL_GetRenderDrawColor(host.renderer,&r,&g,&b,&a);
    SDL_SetRenderDrawBlendMode(host.renderer,SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(host.renderer,0,0,0,0);
    SDL_RenderFillRect(host.renderer,NULL);
    SDL_SetRenderDrawColor(host.renderer,r,g,b,a);
    SDL_SetRenderDrawBlendMode(host.renderer,old);
}

WGPUTextureView WgHost_Frame(int w, int h) {
    if (set_size(w,h)) return NULL;
    clear_world();
    host.drawn = acquire() != NULL;
    return host.view;
}

static int composite(void) {
    if (!acquire()) return -1;
    SDL_RenderFlush(host.renderer);
    SDL_Surface *src = host.pixels;
    if (host.resized && SDL_RenderReadPixels(host.renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                                             src->pixels,src->pitch) != 0)
        return -1;
    update_layer(&host.overlay, src);
    if (host.stats) fprintf(stderr, "HUD direct=%d uploaded=%zu full=%zu\n",
                            host.direct, host.uploaded, (size_t)host.w * host.h * 4);

    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = host.view;
    color.loadOp = host.drawn ? WGPULoadOp_Load : WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = (WGPUColor){0,0,0,1};
    WGPURenderPassDescriptor desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    desc.colorAttachmentCount = 1;
    desc.colorAttachments = &color;
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(host.device,NULL);
    if (!enc) return -1;
    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(enc,&desc);
    if (!pass) { wgpuCommandEncoderRelease(enc); return -1; }
    wgpuRenderPassEncoderSetPipeline(pass,host.pipeline);
    wgpuRenderPassEncoderSetBindGroup(pass,0,host.overlay.group,0,NULL);
    wgpuRenderPassEncoderDraw(pass,3,1,0,0);
    if (host.direct) {
        wgpuRenderPassEncoderSetPipeline(pass,host.straight);
        wgpuRenderPassEncoderSetBindGroup(pass,0,host.canvas.group,0,NULL);
        wgpuRenderPassEncoderDraw(pass,3,1,0,0);
    }
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
    WGPUCommandBuffer cmds = wgpuCommandEncoderFinish(enc,NULL);
    wgpuCommandEncoderRelease(enc);
    if (!cmds) return -1;
    wgpuQueueSubmit(host.queue,1,&cmds);
    wgpuCommandBufferRelease(cmds);
    return 0;
}

void WgHost_Present(void) {
    int rc = composite();
#ifndef __EMSCRIPTEN__
    if (!rc && wgpuSurfacePresent(host.surface) != WGPUStatus_Success) rc = -1;
#endif
    if (rc) {
        host.configured = 0;
        fprintf(stderr, "WebGPU: skipped a frame, retrying surface configuration\n");
    }
    release_frame();
    wgpuInstanceProcessEvents(host.instance);
}

#ifndef __EMSCRIPTEN__
static void mapped(WGPUMapAsyncStatus status, WGPUStringView msg, void *data, void *unused) {
    int *done = data;
    *done = status == WGPUMapAsyncStatus_Success ? 1 : -1;
    if (*done < 0) fprintf(stderr, "WebGPU map: %.*s\n", (int)msg.length, msg.data);
}
#endif

int WgHost_Capture(SDL_Surface *dest) {
#ifdef __EMSCRIPTEN__
    return SDL_SetError("Use browser canvas capture");
#else
    if (!host.can_copy || host.w != dest->w || host.h != dest->h || composite() != 0)
        return SDL_SetError("WebGPU surface unavailable for capture");
    unsigned pitch = (host.w * 4 + 255) & ~255u;
    WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
    desc.size = (size_t)pitch * host.h;
    desc.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    WGPUBuffer buf = wgpuDeviceCreateBuffer(host.device,&desc);
    if (!buf) return -1;
    WGPUTexelCopyBufferInfo to = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    to.buffer = buf;
    to.layout.bytesPerRow = pitch;
    WGPUTexelCopyTextureInfo from = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    from.texture = host.target;
    WGPUExtent3D extent = {host.w,host.h,1};
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(host.device,NULL);
    wgpuCommandEncoderCopyTextureToBuffer(enc,&from,&to,&extent);
    WGPUCommandBuffer cmds = wgpuCommandEncoderFinish(enc,NULL);
    wgpuCommandEncoderRelease(enc);
    if (!cmds) { wgpuBufferRelease(buf); return -1; }
    wgpuQueueSubmit(host.queue,1,&cmds);
    wgpuCommandBufferRelease(cmds);
    int done = 0, rc = -1;
    WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    cb.callback = mapped;
    cb.userdata1 = &done;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    wgpuBufferMapAsync(buf,WGPUMapMode_Read,0,desc.size,cb);
    while (!done) { wgpuInstanceProcessEvents(host.instance); SDL_Delay(1); }
    if (done == 1) {
        const void *src = wgpuBufferGetConstMappedRange(buf,0,desc.size);
        Uint32 format = host.format == WGPUTextureFormat_BGRA8Unorm
            ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32;
        if (src) rc = SDL_ConvertPixels(host.w,host.h,format,src,pitch,
                                         SDL_PIXELFORMAT_RGBA32,dest->pixels,dest->pitch);
        wgpuBufferUnmap(buf);
    }
    wgpuBufferRelease(buf);
    return rc;
#endif
}

void WgHost_Shutdown(void) {
    release_size();
    for (int i=0; i<256; ++i)
        while (host.atlas[i]) WgHost_Forget(host.atlas[i]->key);
    if (host.renderer) SDL_DestroyRenderer(host.renderer);
    if (host.base) SDL_FreeSurface(host.base);
    if (host.pipeline) wgpuRenderPipelineRelease(host.pipeline);
    if (host.straight) wgpuRenderPipelineRelease(host.straight);
    if (host.surface) wgpuSurfaceRelease(host.surface);
    if (host.queue) wgpuQueueRelease(host.queue);
    if (host.device) wgpuDeviceRelease(host.device);
#ifndef __EMSCRIPTEN__
    if (host.adapter) wgpuAdapterRelease(host.adapter);
#ifdef __APPLE__
    if (host.metal) SDL_Metal_DestroyView(host.metal);
#endif
#endif
    if (host.instance) wgpuInstanceRelease(host.instance);
    memset(&host,0,sizeof host);
}
