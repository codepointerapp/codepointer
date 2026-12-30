// Owned wgpu-native (Vulkan) renderer for ui on Linux (pkg/ui/linux/wgpu_linux.c): 80-byte
// QuadInst, 64-byte ImageInst, 64-byte StrokeInst and 32-byte GlyphInst as instanced draws through
// shaders.wgsl.inc, in unified banded layer order (base then overlay; within each ascending draw
// band: quads, tris, images, strokes, glyphs), into a Vulkan swapchain or,
// offscreen target it can write out as a PNG. Built against wgpu-native v29 (webgpu.h + wgpu.h).
#define _POSIX_C_SOURCE 200809L
#include "ui_linux.h"
#include "../ui_ime.h"

// Direct single-pass HarfBuzz/FreeType/Fontconfig measurement whenever those headers are in the
// include path (every real desktop Linux build), unless -DUI_LINUX_MEASURE_DIRECT_HB=0 is set.
// When -DUI_LINUX_HAS_TEXT=1 is forced without those headers (e.g. headerless ui_text_shape mock
// unit tests), or when -DUI_LINUX_MEASURE_DIRECT_HB=0 is defined, the fallback path below is used.
#if !defined(UI_LINUX_MEASURE_DIRECT_HB) && UI_LINUX_HAS_TEXT && defined(__has_include)
#  if __has_include(<fontconfig/fontconfig.h>) && __has_include(<ft2build.h>) && \
      __has_include(<hb.h>) && __has_include(<hb-ft.h>)
#    define UI_LINUX_MEASURE_DIRECT_HB 1
#  endif
#endif
#ifndef UI_LINUX_MEASURE_DIRECT_HB
#  define UI_LINUX_MEASURE_DIRECT_HB 0
#endif

#if UI_LINUX_HAS_WGPU && UI_LINUX_MEASURE_DIRECT_HB
static void ui_measure_note_face(const UiText *t, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight, bool registered);
static void ui_measure_forget_text(const UiText *t);
#endif

#if UI_LINUX_HAS_WGPU
UI_LINUX_DEP_LIB("wgpu_native");
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <webgpu/webgpu.h>
#include <webgpu/wgpu.h>

// C23 embeds shaders.wgsl.inc as the NUL-terminated ui_shaders_wgsl array.
#include "shaders_wgsl.h"
#include "../ui_clips.h"

// Instances each buffer starts with; reserve_instances grows it for a larger frame.
#define INITIAL_QUADS   4096u
#define INITIAL_TRIS    4096u
#define INITIAL_STROKES 4096u
#define MAX_GLYPHS      32768u
#define MAX_CLIPS       16384u
_Static_assert(MAX_CLIPS == UI_CLIP_CAP, "MAX_CLIPS must match ui_clips.h UI_CLIP_CAP");
#define INITIAL_IMAGE_INSTS 1024u
// Image ids are 1..UI_MAX_IMAGES; 0 names none.
#define MAX_IMAGES      UI_MAX_IMAGES

// One uploaded image: its texture and the bind group image_fs reads it through. Releasing them
// while a submitted frame still reads them is safe: wgpu keeps a resource alive for its work.
typedef struct {
    WGPUTexture     tex;
    WGPUTextureView view;
    WGPUBindGroup   group;
} Image;

// Refcounted device-lost latch shared by UiGpu and async wait states (DeviceWait, MapWait) whose
// WGPUDevice or WGPUBuffer can outlive UiGpu and still hold a cloned ErrorSink. wgpu-native v29
// invokes deviceLostCallbackInfo 0..N times while any handle is live and never on normal drop, so
// the callback only sets `lost` and owns no ref; each handle-holder releases its GPU handle first.
typedef struct {
    atomic_uint refs;
    atomic_bool lost;
} DeviceLost;

static DeviceLost *device_lost_retain(DeviceLost *dl) {
    if (dl) atomic_fetch_add_explicit(&dl->refs, 1u, memory_order_relaxed);
    return dl;
}

static void device_lost_release(DeviceLost *dl) {
    if (dl && atomic_fetch_sub_explicit(&dl->refs, 1u, memory_order_acq_rel) == 1u) {
        free(dl);
    }
}

static void on_device_lost(WGPUDevice const *d, WGPUDeviceLostReason reason, WGPUStringView msg, void *u1, void *u2) {
    (void)d; (void)reason; (void)msg; (void)u2;
    DeviceLost *dl = (DeviceLost *)u1;
    if (dl) atomic_store_explicit(&dl->lost, true, memory_order_release);
}

struct UiGpu {
    UiLinuxPostPass     post_next;
    void               *post_ctx;
    WGPUInstance        instance;
    WGPUSurface         surface;
    WGPUAdapter         adapter;
    WGPUDevice          device;
    WGPUQueue           queue;
    WGPUShaderModule    shader;
    WGPUBindGroupLayout frame_bgl;
    WGPUBindGroupLayout image_bgl;
    WGPUPipelineLayout  frame_pl;
    WGPUPipelineLayout  image_pl;
    WGPURenderPipeline  quad_pso;
    WGPURenderPipeline  vibrancy_pso;
    WGPURenderPipeline  glyph_pso;
    WGPURenderPipeline  stroke_pso;
    WGPURenderPipeline  image_pso;
    WGPUBuffer          uni_buf;
    WGPUBuffer          quad_buf;
    WGPUBuffer          glyph_buf;
    WGPUBuffer          clip_buf;
    WGPUBuffer          tri_buf;
    WGPURenderPipeline  tri_pso;
    TriInst            *tris;
    WGPUBuffer          target_px_buf;
    WGPUBuffer          stroke_buf;
    WGPUBuffer          image_buf;
    WGPUTexture         atlas_tex;
    WGPUTextureView     atlas_view;
    WGPUSampler         nearest;
    WGPUSampler         linear;
    WGPUBindGroup       frame_bg;
    Image               images[MAX_IMAGES + UI_MAX_EXTERNAL];
    // Headless: the offscreen target every frame draws into and save_png reads.
    WGPUTexture         target_tex;
    WGPUTextureView     target_view;
    WGPUBuffer          readback_buf;
    uint64_t            readback_cap;
    // Instances that fit each buffer and its CPU copy, and the largest storage buffer a shader may read.
    uint32_t            quad_cap, tri_cap, stroke_cap, image_cap;
    uint64_t            max_storage;
    // The largest buffer the device makes.
    uint64_t            max_buffer;
    // The widest and tallest texture the device makes.
    uint32_t            max_dim;
    bool                short_reported, upload_reported;
    DeviceLost         *device_lost;
    // The swapchain's own format, and the sRGB format the pipelines draw through views of it.
    WGPUTextureFormat   surface_fmt;
    WGPUTextureFormat   view_fmt;
    WGPUCompositeAlphaMode alpha_mode;
    WGPUCompositeAlphaMode panel_alpha_mode;
    bool                surface_ok;
    bool                surface_configured;
    bool                headless;
    bool                theme_light;
    uint32_t            width_pt, height_pt;
    uint32_t            px_w, px_h;
    float               scale;
    uint32_t            frame_ix;
    UiText             *text;
    QuadInst           *quads;
    GlyphInst          *glyphs;
    ClipRect           *clips;
    uint32_t            prev_clip_count;
    StrokeInst         *strokes;
    ImageInst          *imgs;
    uint32_t            icon_run_prefix;
};

static WGPUStringView sv(const char *s) {
    return (WGPUStringView){ .data = s, .length = s ? strlen(s) : 0 };
}

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000uLL + (uint64_t)ts.tv_nsec;
}

static float srgb_to_lin(uint8_t c) {
    float s = (float)c / 255.0f;
    return s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
}

static uint8_t lin_to_srgb_u8(float c) {
    if (!(c > 0.0f)) return 0u;
    if (c >= 1.0f) return 255u;
    float s = c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
    if (!(s > 0.0f)) return 0u;
    if (s >= 1.0f) return 255u;
    return (uint8_t)roundf(s * 255.0f);
}

// Heap-allocated 2-owner wait states (refs = 2: caller + callback) for AllowSpontaneous callbacks.
// If the caller stops waiting early, it never touches the payload and drops its ref; when the late
// callback finishes and drops the final ref, it releases any unclaimed GPU object and frees state.
typedef struct {
    atomic_uint refs;
    atomic_bool done;
    WGPUAdapter adapter;
} AdapterWait;

static void adapter_wait_release(AdapterWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1u, memory_order_acq_rel) == 1u) {
        if (w->adapter) wgpuAdapterRelease(w->adapter);
        free(w);
    }
}

static void on_adapter(WGPURequestAdapterStatus st, WGPUAdapter a, WGPUStringView msg, void *u1, void *u2) {
    (void)u2;
    AdapterWait *w = (AdapterWait *)u1;
    if (!w) { if (a) wgpuAdapterRelease(a); return; }
    if (st == WGPURequestAdapterStatus_Success) {
        w->adapter = a;
    } else {
        if (a) wgpuAdapterRelease(a);
        fprintf(stderr, "ui wgpu: no adapter (%d): %.*s\n", (int)st, (int)msg.length, msg.data ? msg.data : "");
    }
    atomic_store_explicit(&w->done, true, memory_order_release);
    adapter_wait_release(w);
}

typedef struct {
    atomic_uint refs;
    atomic_bool done;
    WGPUDevice  device;
    DeviceLost *lost;
} DeviceWait;

static void device_wait_release(DeviceWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1u, memory_order_acq_rel) == 1u) {
        if (w->device) wgpuDeviceRelease(w->device);
        device_lost_release(w->lost);
        free(w);
    }
}

static void on_device(WGPURequestDeviceStatus st, WGPUDevice d, WGPUStringView msg, void *u1, void *u2) {
    (void)u2;
    DeviceWait *w = (DeviceWait *)u1;
    if (!w) { if (d) wgpuDeviceRelease(d); return; }
    if (st == WGPURequestDeviceStatus_Success) {
        w->device = d;
    } else {
        if (d) wgpuDeviceRelease(d);
        fprintf(stderr, "ui wgpu: no device (%d): %.*s\n", (int)st, (int)msg.length, msg.data ? msg.data : "");
    }
    atomic_store_explicit(&w->done, true, memory_order_release);
    device_wait_release(w);
}

static void on_error(WGPUDevice const *d, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
    (void)d; (void)u1; (void)u2;
    fprintf(stderr, "ui wgpu error (%d): %.*s\n", (int)type, (int)msg.length, msg.data ? msg.data : "");
}

typedef struct {
    atomic_uint        refs;
    atomic_bool        done;
    WGPUMapAsyncStatus status;
    // Owned buffer transferred to callback if the caller times out while map is still pending.
    WGPUBuffer         buf;
    DeviceLost        *lost;
} MapWait;

static void map_wait_release(MapWait *w) {
    if (atomic_fetch_sub_explicit(&w->refs, 1u, memory_order_acq_rel) == 1u) {
        if (w->buf) {
            if (w->status == WGPUMapAsyncStatus_Success) wgpuBufferUnmap(w->buf);
            wgpuBufferRelease(w->buf);
        }
        device_lost_release(w->lost);
        free(w);
    }
}

static void on_map(WGPUMapAsyncStatus st, WGPUStringView msg, void *u1, void *u2) {
    (void)msg; (void)u2;
    MapWait *w = (MapWait *)u1;
    if (!w) return;
    w->status = st;
    atomic_store_explicit(&w->done, true, memory_order_release);
    map_wait_release(w);
}

static WGPURenderPipeline make_pso_with_blend(UiGpu *g, WGPUPipelineLayout pl, const char *vs, const char *fs, WGPUBlendState blend) {
    WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
    target.format = g->view_fmt;
    target.blend = &blend;
    target.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
    frag.module = g->shader;
    frag.entryPoint = sv(fs);
    frag.targetCount = 1;
    frag.targets = &target;
    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.layout = pl;
    desc.vertex.module = g->shader;
    desc.vertex.entryPoint = sv(vs);
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &frag;
    return wgpuDeviceCreateRenderPipeline(g->device, &desc);
}

// Standard pipelines blend premultiplied source-over, as metal_mac.m's do.
static WGPURenderPipeline make_pso(UiGpu *g, WGPUPipelineLayout pl, const char *vs, const char *fs) {
    WGPUBlendState blend = {
        .color = { .operation = WGPUBlendOperation_Add, .srcFactor = WGPUBlendFactor_One, .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha },
        .alpha = { .operation = WGPUBlendOperation_Add, .srcFactor = WGPUBlendFactor_One, .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha },
    };
    return make_pso_with_blend(g, pl, vs, fs, blend);
}

static WGPUBuffer make_buffer(UiGpu *g, WGPUBufferUsage usage, uint64_t size) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = usage | WGPUBufferUsage_CopyDst;
    bd.size = size;
    return wgpuDeviceCreateBuffer(g->device, &bd);
}

static WGPUTextureFormat srgb_of(WGPUTextureFormat f) {
    if (f == WGPUTextureFormat_BGRA8Unorm) return WGPUTextureFormat_BGRA8UnormSrgb;
    if (f == WGPUTextureFormat_RGBA8Unorm) return WGPUTextureFormat_RGBA8UnormSrgb;
    return f;
}

// Picks the swapchain format (an sRGB one, or an 8-bit one drawn through an sRGB view of it) and
// the supported alpha modes before any pipeline is made for that format.
static void choose_surface_format(UiGpu *g, UiSurfaceKind kind) {
    WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
    if (wgpuSurfaceGetCapabilities(g->surface, g->adapter, &caps) != WGPUStatus_Success) return;
    WGPUTextureFormat pick = WGPUTextureFormat_Undefined;
    for (size_t i = 0; i < caps.formatCount && pick == WGPUTextureFormat_Undefined; i++) {
        if (caps.formats[i] == WGPUTextureFormat_BGRA8UnormSrgb || caps.formats[i] == WGPUTextureFormat_RGBA8UnormSrgb) pick = caps.formats[i];
    }
    for (size_t i = 0; i < caps.formatCount && pick == WGPUTextureFormat_Undefined; i++) {
        if (srgb_of(caps.formats[i]) != caps.formats[i]) pick = caps.formats[i];
    }
    if (pick == WGPUTextureFormat_Undefined && caps.formatCount > 0) pick = caps.formats[0];
    if (pick != WGPUTextureFormat_Undefined) {
        g->surface_fmt = pick;
        g->view_fmt = srgb_of(pick);
    }
    g->alpha_mode = WGPUCompositeAlphaMode_Auto;
    g->panel_alpha_mode = WGPUCompositeAlphaMode_Auto;
    for (size_t i = 0; i < caps.alphaModeCount; i++) {
        WGPUCompositeAlphaMode mode = caps.alphaModes[i];
        if (mode == WGPUCompositeAlphaMode_Opaque) g->alpha_mode = mode;
        // Vulkan on X11 often exposes only Opaque and Inherit. Inherit lets
        // the compositor use the ARGB visual's premultiplied pixels.
        if (mode == WGPUCompositeAlphaMode_Premultiplied) {
            g->panel_alpha_mode = mode;
        } else if (kind == UI_SURFACE_XCB && mode == WGPUCompositeAlphaMode_Inherit &&
                   g->panel_alpha_mode == WGPUCompositeAlphaMode_Auto) {
            g->panel_alpha_mode = mode;
        }
    }
    wgpuSurfaceCapabilitiesFreeMembers(caps);
}

// Like present, set/cancel on the owner thread. No hook survives a successful draw.
bool ui_gpu_post_next(UiGpu *g, UiLinuxPostPass fn, void *ctx) {
    if (!g || !g->headless) return false;
    g->post_next = fn;
    g->post_ctx = fn ? ctx : NULL;
    return true;
}

static bool is_device_lost(const UiGpu *g) {
    return g && g->device_lost && atomic_load_explicit(&g->device_lost->lost, memory_order_acquire);
}

static void mark_device_lost(UiGpu *g) {
    if (g && g->device_lost) atomic_store_explicit(&g->device_lost->lost, true, memory_order_release);
}

// wgpu-core wraps DeviceError::Lost inside outer queue/buffer/command errors via
// #[error(transparent)], which misses wgpu-native's handle_error downcast_ref::<DeviceError>()
// check so the failure arrives in the error scope instead of deviceLostCallbackInfo. Match that text too.
static bool msg_is_device_lost(WGPUStringView msg) {
    static const char needle[] = "device is lost";
    const size_t nlen = sizeof(needle) - 1u;
    if (!msg.data || msg.length < nlen) return false;
    for (size_t i = 0; i + nlen <= msg.length; i++) {
        size_t j = 0;
        for (; j < nlen; j++) {
            char c = msg.data[i + j];
            if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
            if (c != needle[j]) break;
        }
        if (j == nlen) return true;
    }
    return false;
}

static void on_scope(WGPUPopErrorScopeStatus st, WGPUErrorType type, WGPUStringView msg, void *u1, void *u2) {
    if (st != WGPUPopErrorScopeStatus_Success || type != WGPUErrorType_NoError) {
        *(bool *)u1 = true;
        UiGpu *g = (UiGpu *)u2;
        if (g && msg_is_device_lost(msg)) mark_device_lost(g);
    }
}

// wgpu returns a handle even when it could not make the object, and submitting one aborts; only the
// error scopes tell. It may report running out of memory as either kind.
static void push_scopes(UiGpu *g) {
    wgpuDevicePushErrorScope(g->device, WGPUErrorFilter_Validation);
    wgpuDevicePushErrorScope(g->device, WGPUErrorFilter_OutOfMemory);
}

// Sets *failed if anything since push_scopes failed. wgpu-native answers each pop before it returns.
static void pop_scopes(UiGpu *g, bool *failed) {
    WGPUPopErrorScopeCallbackInfo pop = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
    pop.mode = WGPUCallbackMode_AllowSpontaneous;
    pop.callback = on_scope;
    pop.userdata1 = failed;
    pop.userdata2 = g;
    wgpuDevicePopErrorScope(g->device, pop);
    wgpuDevicePopErrorScope(g->device, pop);
    if (is_device_lost(g)) *failed = true;
}

// wgpu returns a non-null invalid encoder handle on OOM or device loss; check its error scopes
// before recording or finishing so invalid encoders are never passed to wgpuCommandEncoderFinish.
static WGPUCommandEncoder create_encoder_checked(UiGpu *g) {
    if (!g || !g->device || is_device_lost(g)) return NULL;
    bool failed = false;
    push_scopes(g);
    WGPUCommandEncoder enc = wgpuDeviceCreateCommandEncoder(g->device, NULL);
    pop_scopes(g, &failed);
    if (!failed && enc && !is_device_lost(g)) return enc;
    if (enc) wgpuCommandEncoderRelease(enc);
    mark_device_lost(g);
    return NULL;
}

// Probes whether g->device is lost (or unable to create an encoder) proactively before a fatal
// surface call or after one failed without firing deviceLostCallbackInfo. Creates and immediately
// releases an unfinished encoder (0 command buffers) under error scopes, conservatively latching
// device_lost on any error.
static bool probe_device_lost(UiGpu *g) {
    if (is_device_lost(g)) return true;
    WGPUCommandEncoder enc = create_encoder_checked(g);
    if (enc) wgpuCommandEncoderRelease(enc);
    return is_device_lost(g);
}

// Sizes the swapchain (windowed) or the offscreen target (headless) to the window in pixels.
static bool configure_targets(UiGpu *g) {
    if (is_device_lost(g)) return false;
    float fw = roundf((float)g->width_pt * g->scale), fh = roundf((float)g->height_pt * g->scale);
    uint32_t pw = !(fw >= 1.0f) ? 1u : (fw > (float)g->max_dim ? g->max_dim : (uint32_t)fw);
    uint32_t ph = !(fh >= 1.0f) ? 1u : (fh > (float)g->max_dim ? g->max_dim : (uint32_t)fh);
    if (g->headless) {
        if (g->target_tex && g->px_w == pw && g->px_h == ph) return true;
        if (g->target_view) wgpuTextureViewRelease(g->target_view);
        if (g->target_tex) wgpuTextureRelease(g->target_tex);
        WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
        td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst | WGPUTextureUsage_TextureBinding;
        td.size = (WGPUExtent3D){ pw, ph, 1 };
        td.format = g->view_fmt;
        bool failed = false;
        push_scopes(g);
        g->target_tex = wgpuDeviceCreateTexture(g->device, &td);
        g->target_view = g->target_tex ? wgpuTextureCreateView(g->target_tex, NULL) : NULL;
        pop_scopes(g, &failed);
        g->px_w = pw; g->px_h = ph;
        if (!failed && g->target_view) return true;
        if (g->target_view) wgpuTextureViewRelease(g->target_view);
        if (g->target_tex) wgpuTextureRelease(g->target_tex);
        g->target_view = NULL;
        g->target_tex = NULL;
        return false;
    }
    if (g->surface_ok && g->px_w == pw && g->px_h == ph) return true;
    if (probe_device_lost(g)) return false;
    WGPUSurfaceConfiguration cfg = WGPU_SURFACE_CONFIGURATION_INIT;
    cfg.device = g->device;
    cfg.format = g->surface_fmt;
    cfg.usage = WGPUTextureUsage_RenderAttachment;
    cfg.width = pw;
    cfg.height = ph;
    cfg.viewFormatCount = g->view_fmt != g->surface_fmt ? 1 : 0;
    cfg.viewFormats = &g->view_fmt;
    cfg.alphaMode = g->alpha_mode;
    cfg.presentMode = WGPUPresentMode_Fifo;
    wgpuSurfaceConfigure(g->surface, &cfg);
    g->px_w = pw; g->px_h = ph;
    g->surface_ok = true;
    g->surface_configured = true;
    return true;
}

static bool make_pipelines(UiGpu *g) {
    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = (WGPUStringView){ .data = ui_shaders_wgsl, .length = sizeof(ui_shaders_wgsl) - 1 };
    WGPUShaderModuleDescriptor smd = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    smd.nextInChain = &wgsl.chain;
    g->shader = wgpuDeviceCreateShaderModule(g->device, &smd);
    if (!g->shader) return false;

    // Group 0, every pipeline: uniforms, the six instance/clip buffers, glyph atlas, target size.
    WGPUBindGroupLayoutEntry fe[10];
    memset(fe, 0, sizeof(fe));
    for (uint32_t b = 0; b < 6; b++) {
        fe[b].binding = b;
        fe[b].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
        fe[b].buffer.type = b == 0 ? WGPUBufferBindingType_Uniform : WGPUBufferBindingType_ReadOnlyStorage;
    }
    fe[6].binding = 6; fe[6].visibility = WGPUShaderStage_Fragment;
    fe[6].texture.sampleType = WGPUTextureSampleType_Float; fe[6].texture.viewDimension = WGPUTextureViewDimension_2D;
    fe[7].binding = 7; fe[7].visibility = WGPUShaderStage_Fragment; fe[7].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor fd = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    fe[8] = fe[1]; fe[8].binding = 8;
    fe[9] = fe[0]; fe[9].binding = 9; fe[9].visibility = WGPUShaderStage_Fragment;
    fd.entryCount = 10; fd.entries = fe;
    g->frame_bgl = wgpuDeviceCreateBindGroupLayout(g->device, &fd);

    // Group 1, images only: the image's texture and a linear sampler.
    WGPUBindGroupLayoutEntry ie[2];
    memset(ie, 0, sizeof(ie));
    ie[0].binding = 0; ie[0].visibility = WGPUShaderStage_Fragment;
    ie[0].texture.sampleType = WGPUTextureSampleType_Float; ie[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    ie[1].binding = 1; ie[1].visibility = WGPUShaderStage_Fragment; ie[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor id = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
    id.entryCount = 2; id.entries = ie;
    g->image_bgl = wgpuDeviceCreateBindGroupLayout(g->device, &id);
    if (!g->frame_bgl || !g->image_bgl) return false;

    WGPUBindGroupLayout both[2] = { g->frame_bgl, g->image_bgl };
    WGPUPipelineLayoutDescriptor pld = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
    pld.bindGroupLayoutCount = 1; pld.bindGroupLayouts = both;
    g->frame_pl = wgpuDeviceCreatePipelineLayout(g->device, &pld);
    pld.bindGroupLayoutCount = 2;
    g->image_pl = wgpuDeviceCreatePipelineLayout(g->device, &pld);
    if (!g->frame_pl || !g->image_pl) return false;

    WGPUBlendState vib_blend = {
        .color = { .operation = WGPUBlendOperation_Add, .srcFactor = WGPUBlendFactor_Zero, .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha },
        .alpha = { .operation = WGPUBlendOperation_Add, .srcFactor = WGPUBlendFactor_Zero, .dstFactor = WGPUBlendFactor_OneMinusSrcAlpha },
    };
    g->quad_pso = make_pso(g, g->frame_pl, "quad_vs", "quad_fs");
    g->vibrancy_pso = make_pso_with_blend(g, g->frame_pl, "quad_vs", "vibrancy_fs", vib_blend);
    g->glyph_pso = make_pso(g, g->frame_pl, "glyph_vs", "glyph_fs");
    g->tri_pso = make_pso(g, g->frame_pl, "tri_vs", "tri_fs");
    g->stroke_pso = make_pso(g, g->frame_pl, "stroke_vs", "stroke_fs");
    g->image_pso = make_pso(g, g->image_pl, "image_vs", "image_fs");
    return g->tri_pso && g->quad_pso && g->vibrancy_pso && g->glyph_pso && g->stroke_pso && g->image_pso;
}

static WGPUBindGroup make_frame_group(UiGpu *g) {
    WGPUBindGroupEntry be[10];
    memset(be, 0, sizeof(be));
    WGPUBuffer bufs[6] = { g->uni_buf, g->quad_buf, g->glyph_buf, g->clip_buf, g->stroke_buf, g->image_buf };
    for (uint32_t b = 0; b < 6; b++) {
        be[b].binding = b;
        be[b].buffer = bufs[b];
        be[b].size = wgpuBufferGetSize(bufs[b]);
    }
    be[8].binding = 8; be[8].buffer = g->tri_buf; be[8].size = wgpuBufferGetSize(g->tri_buf);
    be[9].binding = 9; be[9].buffer = g->target_px_buf;
    be[9].size = wgpuBufferGetSize(g->target_px_buf);
    be[6].binding = 6; be[6].textureView = g->atlas_view;
    be[7].binding = 7; be[7].sampler = g->nearest;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = g->frame_bgl; bgd.entryCount = 10; bgd.entries = be;
    return wgpuDeviceCreateBindGroup(g->device, &bgd);
}

// Doubles the storage buffer in *buf until `need` instances fit, points the frame's bind group at it
// and returns a CPU copy of the same size, which the caller owns. Returns NULL with nothing changed
// when they already fit or there is no memory; past the device's limit it grows as far as that.
// Call it before this frame writes to *buf: the contents are not kept. A submitted frame may still
// read the old buffer, which wgpu keeps alive for it.
static void *reserve_instances(UiGpu *g, WGPUBuffer *buf, uint32_t *cap, uint64_t need, size_t stride) {
    if (need <= *cap) return NULL;
    uint64_t limit = g->max_storage / stride;
    if (limit > UINT32_MAX) limit = UINT32_MAX;
    uint64_t next = *cap;
    while (next < need && next < limit) next *= 2u;
    if (next > limit) next = limit;
    if (next <= *cap) return NULL;
    void *items = calloc((size_t)next, stride);
    if (!items) return NULL;

    bool failed = false;
    push_scopes(g);
    WGPUBuffer old = *buf;
    WGPUBuffer grown = make_buffer(g, WGPUBufferUsage_Storage, next * stride);
    WGPUBindGroup group = NULL;
    if (grown) {
        *buf = grown;
        group = make_frame_group(g);
    }
    pop_scopes(g, &failed);
    if (failed || !group) {
        *buf = old;
        if (group) wgpuBindGroupRelease(group);
        if (grown) wgpuBufferRelease(grown);
        free(items);
        return NULL;
    }
    wgpuBindGroupRelease(g->frame_bg);
    g->frame_bg = group;
    wgpuBufferRelease(old);
    *cap = (uint32_t)next;
    return items;
}

// Makes room for the frame's quads, triangles, strokes and images. What still does not fit is not
// drawn, and the first such frame says so.
static void reserve_frame(
    UiGpu *g, uint64_t quads, uint64_t tris, uint64_t strokes, uint64_t images
) {
    void *items = reserve_instances(g, &g->quad_buf, &g->quad_cap, quads, sizeof(QuadInst));
    if (items) { free(g->quads); g->quads = items; }
    if (is_device_lost(g)) return;
    items = reserve_instances(g, &g->tri_buf, &g->tri_cap, tris, sizeof(TriInst));
    if (items) { free(g->tris); g->tris = items; }
    if (is_device_lost(g)) return;
    items = reserve_instances(g, &g->stroke_buf, &g->stroke_cap, strokes, sizeof(StrokeInst));
    if (items) { free(g->strokes); g->strokes = items; }
    if (is_device_lost(g)) return;
    items = reserve_instances(g, &g->image_buf, &g->image_cap, images, sizeof(ImageInst));
    if (items) { free(g->imgs); g->imgs = items; }
    if (is_device_lost(g)) return;
    if (!g->short_reported && (quads > g->quad_cap || tris > g->tri_cap ||
                               strokes > g->stroke_cap || images > g->image_cap)) {
        g->short_reported = true;
        fprintf(
            stderr,
            "ui wgpu: a frame is too large to draw whole: room for %u of %llu quads, "
            "%u of %llu triangles, %u of %llu strokes, %u of %llu images\n",
            g->quad_cap, (unsigned long long)quads, g->tri_cap, (unsigned long long)tris,
            g->stroke_cap, (unsigned long long)strokes,
            g->image_cap, (unsigned long long)images
        );
    }
}

// A buffer to copy from and the memory to fill it through, or NULL when there is no memory for it. The
// caller unmaps it before the copy and releases it. wgpuQueueWriteBuffer and wgpuQueueWriteTexture
// allocate the same staging memory, but running out there loses the device, and wgpu-native aborts on
// the next submit.
static WGPUBuffer make_staging(UiGpu *g, uint64_t size, uint8_t **mapped) {
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_MapWrite | WGPUBufferUsage_CopySrc;
    bd.size = size;
    bd.mappedAtCreation = true;
    bool failed = false;
    push_scopes(g);
    WGPUBuffer staging = wgpuDeviceCreateBuffer(g->device, &bd);
    pop_scopes(g, &failed);
    *mapped = staging && !failed ? wgpuBufferGetMappedRange(staging, 0, (size_t)size) : NULL;
    if (*mapped) return staging;
    if (staging) wgpuBufferRelease(staging);
    return NULL;
}

// Records a copy of a frame's instances into dst, ahead of the pass that draws them. False when there
// is no memory for it: the caller must not draw them, and the first such frame says so.
static bool upload_instances(UiGpu *g, WGPUCommandEncoder enc, WGPUBuffer dst, const void *items, size_t size, const char *what) {
    uint8_t *mapped;
    WGPUBuffer staging = make_staging(g, size, &mapped);
    if (!staging) {
        if (!is_device_lost(g) && !g->upload_reported) {
            g->upload_reported = true;
            fprintf(stderr, "ui wgpu: no memory to upload a frame's %s: drawing it without them\n", what);
        }
        return false;
    }
    memcpy(mapped, items, size);
    wgpuBufferUnmap(staging);
    wgpuCommandEncoderCopyBufferToBuffer(enc, staging, 0, dst, 0, size);
    wgpuBufferRelease(staging);
    return true;
}

// Bytes a row of w pixels takes in a buffer that wgpu copies to or from a texture.
static uint32_t copy_row_bytes(uint32_t w) {
    return (w * 4u + 255u) & ~255u;
}

// How many of `rows` such rows fit one buffer: 0 when not even one does.
static uint32_t copy_rows(const UiGpu *g, uint32_t row_bytes, uint32_t rows) {
    uint64_t fit = g->max_buffer / row_bytes;
    return fit < rows ? (uint32_t)fit : rows;
}

static bool make_resources(UiGpu *g) {
    WGPULimits lim = WGPU_LIMITS_INIT;
    if (wgpuDeviceGetLimits(g->device, &lim) != WGPUStatus_Success) return false;
    g->max_storage = lim.maxStorageBufferBindingSize < lim.maxBufferSize ? lim.maxStorageBufferBindingSize : lim.maxBufferSize;
    g->max_buffer = lim.maxBufferSize;
    g->max_dim = lim.maxTextureDimension2D;
    if (g->max_dim < UI_ATLAS_DIM) return false;
    g->quad_cap = INITIAL_QUADS;
    g->tri_cap = INITIAL_TRIS;
    g->stroke_cap = INITIAL_STROKES;
    g->image_cap = INITIAL_IMAGE_INSTS;
    g->uni_buf = make_buffer(g, WGPUBufferUsage_Uniform, sizeof(FrameUniforms));
    g->quad_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)INITIAL_QUADS * sizeof(QuadInst));
    g->glyph_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)MAX_GLYPHS * sizeof(GlyphInst));
    g->clip_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)MAX_CLIPS * sizeof(ClipRect));
    g->tri_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)INITIAL_TRIS * sizeof(TriInst));
    g->stroke_buf = make_buffer(g, WGPUBufferUsage_Storage, (uint64_t)INITIAL_STROKES * sizeof(StrokeInst));
    g->image_buf = make_buffer(
        g, WGPUBufferUsage_Storage, (uint64_t)INITIAL_IMAGE_INSTS * sizeof(ImageInst)
    );
    if (!g->tri_buf || !g->uni_buf || !g->quad_buf || !g->glyph_buf || !g->clip_buf || !g->stroke_buf || !g->image_buf) return false;

    WGPUTextureDescriptor ad = WGPU_TEXTURE_DESCRIPTOR_INIT;
    ad.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    ad.size = (WGPUExtent3D){ UI_ATLAS_DIM, UI_ATLAS_DIM, 1 };
    ad.format = WGPUTextureFormat_R8Unorm;
    g->atlas_tex = wgpuDeviceCreateTexture(g->device, &ad);
    g->atlas_view = g->atlas_tex ? wgpuTextureCreateView(g->atlas_tex, NULL) : NULL;

    WGPUSamplerDescriptor sd = WGPU_SAMPLER_DESCRIPTOR_INIT;
    sd.addressModeU = WGPUAddressMode_ClampToEdge;
    sd.addressModeV = WGPUAddressMode_ClampToEdge;
    sd.magFilter = WGPUFilterMode_Nearest; sd.minFilter = WGPUFilterMode_Nearest;
    g->nearest = wgpuDeviceCreateSampler(g->device, &sd);
    sd.magFilter = WGPUFilterMode_Linear; sd.minFilter = WGPUFilterMode_Linear;
    g->linear = wgpuDeviceCreateSampler(g->device, &sd);
    if (!g->atlas_view || !g->nearest || !g->linear) return false;

    g->target_px_buf = make_buffer(g, WGPUBufferUsage_Uniform, 2u * sizeof(float));
    if (!g->target_px_buf) return false;
    g->frame_bg = make_frame_group(g);

    g->quads = calloc(INITIAL_QUADS, sizeof(QuadInst));
    g->glyphs = calloc(MAX_GLYPHS, sizeof(GlyphInst));
    g->clips = calloc(MAX_CLIPS, sizeof(ClipRect));
    g->imgs = calloc(INITIAL_IMAGE_INSTS, sizeof(ImageInst));
    return g->frame_bg && g->quads && g->glyphs && g->clips && g->imgs;
}

// Every window shares one instance, released with the last of them: NVIDIA's Vulkan driver (620.73.04)
// calls a null pointer when a window presents after another window's instance is gone.
static pthread_mutex_t g_instance_mu = PTHREAD_MUTEX_INITIALIZER;
static WGPUInstance    g_instance;
static uint32_t        g_instance_refs;

static WGPUInstance acquire_instance(void) {
    pthread_mutex_lock(&g_instance_mu);
    if (!g_instance) {
        WGPUInstanceDescriptor idesc = WGPU_INSTANCE_DESCRIPTOR_INIT;
        g_instance = wgpuCreateInstance(&idesc);
    }
    WGPUInstance instance = g_instance;
    if (instance) g_instance_refs++;
    pthread_mutex_unlock(&g_instance_mu);
    return instance;
}

static void release_instance(void) {
    pthread_mutex_lock(&g_instance_mu);
    if (--g_instance_refs == 0u) {
        wgpuInstanceRelease(g_instance);
        g_instance = NULL;
    }
    pthread_mutex_unlock(&g_instance_mu);
}

UiGpu *ui_gpu_create(const UiSurface *surf, uint32_t width_pt, uint32_t height_pt, float scale) {
    UiGpu *g = calloc(1, sizeof(UiGpu));
    if (!g) return NULL;
    g->width_pt = width_pt > 0 ? width_pt : 1u;
    g->height_pt = height_pt > 0 ? height_pt : 1u;
    g->scale = (isfinite(scale) && scale >= 0.25f) ? scale : 1.0f;
    g->headless = !surf || surf->kind == UI_SURFACE_HEADLESS;
    g->surface_fmt = WGPUTextureFormat_BGRA8UnormSrgb;
    g->view_fmt = WGPUTextureFormat_BGRA8UnormSrgb;

    g->instance = acquire_instance();
    if (!g->instance) { free(g); return NULL; }
    if (!g->headless) {
        WGPUSurfaceDescriptor sd = WGPU_SURFACE_DESCRIPTOR_INIT;
        WGPUSurfaceSourceWaylandSurface wl = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;
        WGPUSurfaceSourceXCBWindow xcb = WGPU_SURFACE_SOURCE_XCB_WINDOW_INIT;
        if (surf->kind == UI_SURFACE_WAYLAND && surf->display && surf->wl_surface) {
            wl.display = surf->display;
            wl.surface = surf->wl_surface;
            sd.nextInChain = &wl.chain;
        } else if (surf->kind == UI_SURFACE_XCB && surf->display && surf->xcb_window != 0u) {
            xcb.connection = surf->display;
            xcb.window = surf->xcb_window;
            sd.nextInChain = &xcb.chain;
        } else {
            fprintf(stderr, "ui wgpu: invalid surface descriptor (kind=%d)\n", (int)surf->kind);
            ui_gpu_destroy(g);
            return NULL;
        }
        // wgpu-native v29 panics and aborts in wgpuInstanceCreateSurface instead of returning
        // NULL when no backend can create a surface; check for a Vulkan adapter first (the only
        // backend requested below). Passing NULL for adapters drops them after counting.
        WGPUInstanceEnumerateAdapterOptions enumerate_options = {
            .nextInChain = NULL,
            .backends = WGPUInstanceBackend_Vulkan,
        };
        if (wgpuInstanceEnumerateAdapters(g->instance, &enumerate_options, NULL) == 0u) {
            fprintf(stderr, "ui wgpu: no Vulkan graphics adapter; install a Vulkan driver and "
                            "loader (libvulkan.so.1)\n");
            ui_gpu_destroy(g);
            return NULL;
        }
        g->surface = wgpuInstanceCreateSurface(g->instance, &sd);
        if (!g->surface) {
            fprintf(stderr, "ui wgpu: no surface for the window\n");
            ui_gpu_destroy(g);
            return NULL;
        }
    }

    WGPURequestAdapterOptions aopts = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    aopts.backendType = WGPUBackendType_Vulkan;
    aopts.compatibleSurface = g->surface;
    AdapterWait *aw = calloc(1, sizeof(*aw));
    if (!aw) { ui_gpu_destroy(g); return NULL; }
    atomic_init(&aw->refs, 2u);
    atomic_init(&aw->done, false);
    WGPURequestAdapterCallbackInfo aci = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    aci.mode = WGPUCallbackMode_AllowSpontaneous;
    aci.callback = on_adapter;
    aci.userdata1 = aw;
    wgpuInstanceRequestAdapter(g->instance, &aopts, aci);
    for (int i = 0; i < 1000 && !atomic_load_explicit(&aw->done, memory_order_acquire); i++) {
        wgpuInstanceProcessEvents(g->instance);
        if (i >= 16 && !atomic_load_explicit(&aw->done, memory_order_acquire)) {
            struct timespec ts = { 0, 1000000L };
            nanosleep(&ts, NULL);
        }
    }
    if (atomic_load_explicit(&aw->done, memory_order_acquire)) {
        g->adapter = aw->adapter;
        aw->adapter = NULL;
    }
    adapter_wait_release(aw);
    if (!g->adapter) { ui_gpu_destroy(g); return NULL; }

    // A device allows textures up to 8192 pixels a side unless asked for more.
    WGPULimits lim = WGPU_LIMITS_INIT;
    if (wgpuAdapterGetLimits(g->adapter, &lim) != WGPUStatus_Success) {
        fprintf(stderr, "ui wgpu: could not read the adapter's limits\n");
        ui_gpu_destroy(g);
        return NULL;
    }
    WGPULimits want = WGPU_LIMITS_INIT;
    want.maxTextureDimension2D = lim.maxTextureDimension2D < UI_MAX_IMAGE_DIM ? lim.maxTextureDimension2D : UI_MAX_IMAGE_DIM;
    DeviceWait *dw = calloc(1, sizeof(*dw));
    if (!dw) { ui_gpu_destroy(g); return NULL; }
    g->device_lost = calloc(1, sizeof(*g->device_lost));
    if (!g->device_lost) { free(dw); ui_gpu_destroy(g); return NULL; }
    atomic_init(&g->device_lost->refs, 1u);
    atomic_init(&g->device_lost->lost, false);
    atomic_init(&dw->refs, 2u);
    atomic_init(&dw->done, false);
    dw->lost = device_lost_retain(g->device_lost);
    WGPUDeviceDescriptor ddesc = WGPU_DEVICE_DESCRIPTOR_INIT;
    ddesc.requiredLimits = &want;
    ddesc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    ddesc.deviceLostCallbackInfo.callback = on_device_lost;
    ddesc.deviceLostCallbackInfo.userdata1 = g->device_lost;
    ddesc.uncapturedErrorCallbackInfo.callback = on_error;
    WGPURequestDeviceCallbackInfo dci = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    dci.mode = WGPUCallbackMode_AllowSpontaneous;
    dci.callback = on_device;
    dci.userdata1 = dw;
    wgpuAdapterRequestDevice(g->adapter, &ddesc, dci);
    for (int i = 0; i < 1000 && !atomic_load_explicit(&dw->done, memory_order_acquire); i++) {
        wgpuInstanceProcessEvents(g->instance);
        if (i >= 16 && !atomic_load_explicit(&dw->done, memory_order_acquire)) {
            struct timespec ts = { 0, 1000000L };
            nanosleep(&ts, NULL);
        }
    }
    if (atomic_load_explicit(&dw->done, memory_order_acquire)) {
        g->device = dw->device;
        dw->device = NULL;
    }
    device_wait_release(dw);
    if (!g->device) { ui_gpu_destroy(g); return NULL; }
    g->queue = wgpuDeviceGetQueue(g->device);

    if (!g->headless) choose_surface_format(g, surf->kind);
    g->text = ui_text_create(g->scale);
    // Windowed targets are configured on first render, after the shell has
    // selected the compositing mode. Headless readback needs its target now.
    if (!g->queue || !g->text || !make_pipelines(g) || !make_resources(g) || (g->headless && !configure_targets(g))) {
        fprintf(stderr, "ui wgpu: could not build the renderer\n");
        ui_gpu_destroy(g);
        return NULL;
    }
    return g;
}

void ui_gpu_enable_transparency(UiGpu *g) {
    if (!g) return;
    if (g->panel_alpha_mode != WGPUCompositeAlphaMode_Auto && g->alpha_mode != g->panel_alpha_mode) {
        g->alpha_mode = g->panel_alpha_mode;
        // A resize may have configured the swapchain already: the next frame does it again.
        g->surface_ok = false;
    }
}

void ui_gpu_set_theme(UiGpu *g, bool light) {
    if (!g) return;
    g->theme_light = light;
}

uint32_t ui_gpu_max_dim(const UiGpu *g) {
    return g ? g->max_dim : UI_MAX_IMAGE_DIM;
}

void ui_gpu_resize(UiGpu *g, uint32_t width_pt, uint32_t height_pt, float scale) {
    if (!g) return;
    uint32_t next_w = width_pt > 0 ? width_pt : g->width_pt;
    uint32_t next_h = height_pt > 0 ? height_pt : g->height_pt;
    float next_sc = (isfinite(scale) && scale >= 0.25f) ? scale : g->scale;
    bool target_ready = g->headless ? (g->target_view != NULL) : g->surface_ok;
    if (next_w == g->width_pt && next_h == g->height_pt && next_sc == g->scale && target_ready) return;
    g->width_pt = next_w;
    g->height_pt = next_h;
    if (next_sc != g->scale) {
        g->scale = next_sc;
        ui_text_set_scale(g->text, next_sc);
    }
    g->surface_ok = false;
    // Windowed surfaces reconfigure once in ui_gpu_render_scene so bursts of resize events
    // coalesce instead of recreating the swapchain on every configure.
    if (g->headless) configure_targets(g);
}

void ui_gpu_retire_swapchain(UiGpu *g) {
    if (g) g->surface_ok = false;
}

bool ui_gpu_register_face(UiGpu *g, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight) {
    if (!g) return false;
    bool ok = ui_text_register_face(g->text, face, spec, spec_len, weight);
#if UI_LINUX_MEASURE_DIRECT_HB
    ui_measure_note_face(g->text, face, spec, spec_len, weight, ok);
#endif
    return ok;
}

static void drop_image(Image *im) {
    if (im->group) wgpuBindGroupRelease(im->group);
    if (im->view) wgpuTextureViewRelease(im->view);
    if (im->tex) wgpuTextureRelease(im->tex);
    memset(im, 0, sizeof(*im));
}

// External slots are disjoint from persistent still images, including auto allocation.
static uint32_t image_index(uint32_t id) {
    uint32_t slot = id & ~UI_IMAGE_EXTERNAL;
    if ((id & UI_IMAGE_EXTERNAL) && slot && slot <= UI_MAX_EXTERNAL) return MAX_IMAGES + slot - 1;
    return id && id <= MAX_IMAGES ? id - 1 : UINT32_MAX;
}

// Copies tight RGBA rows into a w by h texture, through as many staging buffers as the device's
// largest one calls for. False, with nothing submitted, when there is no memory for them.
static bool fill_texture(UiGpu *g, WGPUTexture tex, const uint8_t *rgba, uint32_t w, uint32_t h) {
    size_t row = (size_t)w * 4u;
    uint32_t bpr = copy_row_bytes(w), step = copy_rows(g, bpr, h);
    if (step == 0u) return false;
    WGPUCommandEncoder enc = create_encoder_checked(g);
    if (!enc) return false;
    bool failed = false;
    push_scopes(g);
    for (uint32_t y = 0, rows; !failed && y < h; y += rows) {
        rows = h - y < step ? h - y : step;
        uint8_t *mapped;
        WGPUBuffer staging = make_staging(g, (uint64_t)bpr * rows, &mapped);
        if (!staging) { failed = true; break; }
        for (uint32_t r = 0; r < rows; r++) memcpy(mapped + (size_t)r * bpr, rgba + (size_t)(y + r) * row, row);
        wgpuBufferUnmap(staging);
        WGPUTexelCopyBufferInfo src = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
        src.buffer = staging;
        src.layout.bytesPerRow = bpr;
        src.layout.rowsPerImage = rows;
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = tex;
        dst.origin.y = y;
        WGPUExtent3D ext = { w, rows, 1 };
        wgpuCommandEncoderCopyBufferToTexture(enc, &src, &dst, &ext);
        wgpuBufferRelease(staging);
    }
    WGPUCommandBuffer cb = (failed || is_device_lost(g)) ? NULL : wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    pop_scopes(g, &failed);
    bool ok = cb && !failed && !is_device_lost(g);
    // Submitting now, not with the next frame, also frees what finished uploads held while a covered
    // window draws nothing.
    if (ok) wgpuQueueSubmit(g->queue, 1, &cb);
    if (cb) wgpuCommandBufferRelease(cb);
    return ok;
}

uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {
    if (!g || !g->device || is_device_lost(g) || !rgba || w == 0 || h == 0 || w > g->max_dim || h > g->max_dim) return 0;
    if ((uint64_t)w * (uint64_t)h * 4u > len) return 0;
    uint32_t slot;
    if (image == 0) {
        slot = MAX_IMAGES;
        for (uint32_t i = 0; i < MAX_IMAGES; i++) {
            if (!g->images[i].tex) { slot = i; break; }
        }
        if (slot == MAX_IMAGES) return 0;
    } else {
        slot = image_index(image);
        if (slot == UINT32_MAX) return 0;
    }
    // A new texture every upload: the one a submitted frame still reads is never written.
    WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
    td.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    td.size = (WGPUExtent3D){ w, h, 1 };
    td.format = WGPUTextureFormat_RGBA8UnormSrgb;
    bool failed = false;
    push_scopes(g);
    Image im = { .tex = wgpuDeviceCreateTexture(g->device, &td) };
    im.view = im.tex ? wgpuTextureCreateView(im.tex, NULL) : NULL;
    WGPUBindGroupEntry be[2];
    memset(be, 0, sizeof(be));
    be[0].binding = 0; be[0].textureView = im.view;
    be[1].binding = 1; be[1].sampler = g->linear;
    WGPUBindGroupDescriptor bgd = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
    bgd.layout = g->image_bgl; bgd.entryCount = 2; bgd.entries = be;
    im.group = im.view ? wgpuDeviceCreateBindGroup(g->device, &bgd) : NULL;
    pop_scopes(g, &failed);
    if (failed || !im.group || !fill_texture(g, im.tex, rgba, w, h)) { drop_image(&im); return 0; }
    drop_image(&g->images[slot]);
    g->images[slot] = im;
    return image ? image : slot + 1;
}

void ui_gpu_release_image(UiGpu *g, uint32_t image) {
    uint32_t slot = image_index(image);
    if (g && slot != UINT32_MAX) drop_image(&g->images[slot]);
}

// Draws 'count' image instances from 'first', one draw per run of instances naming the same image;
// an instance whose image is not uploaded draws nothing.
static void draw_images(UiGpu *g, WGPURenderPassEncoder rp, uint32_t first, uint32_t count) {
    if (count == 0) return;
    wgpuRenderPassEncoderSetPipeline(rp, g->image_pso);
    wgpuRenderPassEncoderSetBindGroup(rp, 0, g->frame_bg, 0, NULL);
    uint32_t i = first, end = first + count;
    while (i < end) {
        uint32_t img = g->imgs[i].image;
        uint32_t j = i + 1;
        while (j < end && g->imgs[j].image == img) j++;
        uint32_t slot = image_index(img);
        if (slot != UINT32_MAX && g->images[slot].group) {
            wgpuRenderPassEncoderSetBindGroup(rp, 1, g->images[slot].group, 0, NULL);
            wgpuRenderPassEncoderDraw(rp, 6, j - i, 0, i);
        }
        i = j;
    }
}

static void draw(WGPURenderPassEncoder rp, WGPURenderPipeline pso, uint32_t first, uint32_t count) {
    if (count == 0) return;
    wgpuRenderPassEncoderSetPipeline(rp, pso);
    wgpuRenderPassEncoderDraw(rp, 6, count, 0, first);
}

// Coalesces contiguous runs of regular quads vs QUAD_VIBRANCY (kind == 1) hole punches while
// preserving exact painter's order.
static void draw_quads(UiGpu *g, WGPURenderPassEncoder rp, uint32_t first, uint32_t count) {
    if (count == 0) return;
    uint32_t i = first, end = first + count;
    while (i < end) {
        bool is_vib = g->quads[i].kind == 1u;
        uint32_t j = i + 1;
        while (j < end && (g->quads[j].kind == 1u) == is_vib) j++;
        wgpuRenderPassEncoderSetPipeline(rp, is_vib ? g->vibrancy_pso : g->quad_pso);
        wgpuRenderPassEncoderDraw(rp, 6, j - i, 0, i);
        i = j;
    }
}

// Whether strokes[0..sn) can upload directly without partitioning: base before overlay, every clip
// slot valid, no overlay stroke cut off past cap, and non-decreasing draw bands within each layer.
static bool strokes_direct_banded(
    const StrokeInst *strokes, uint32_t sn, uint64_t stroke_count, uint32_t cap, uint32_t fb_cn,
    uint32_t *out_base, uint32_t *out_base_max_band, uint32_t base_mask[UI_BAND_MASK_WORDS],
    uint32_t *out_ov_max_band, uint32_t ov_mask[UI_BAND_MASK_WORDS]
) {
    uint32_t bm[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t om[UI_BAND_MASK_WORDS] = { 0 };
    bool seen_ov = false;
    uint32_t base = 0u, base_max = 0u, ov_max = 0u, prev_b = 0u;
    for (uint32_t i = 0u; i < sn; i++) {
        if (!clip_ok(strokes[i].meta[0], fb_cn)) return false;
        uint32_t b = ui_stroke_band(&strokes[i]);
        if ((strokes[i].meta[2] & UI_STROKE_OVERLAY) != 0u) {
            if (!seen_ov) {
                seen_ov = true;
                prev_b = 0u;
            }
            if (b < prev_b) return false;
            prev_b = b;
            if (b > ov_max) ov_max = b;
            ui_band_mask_set(om, b);
        } else if (seen_ov) {
            return false;
        } else {
            if (b < prev_b) return false;
            prev_b = b;
            if (b > base_max) base_max = b;
            ui_band_mask_set(bm, b);
            base++;
        }
    }
    if (seen_ov && stroke_count > cap) return false;
    memcpy(base_mask, bm, sizeof(bm));
    memcpy(ov_mask, om, sizeof(om));
    *out_base = base;
    *out_base_max_band = base_max;
    *out_ov_max_band = ov_max;
    return true;
}

static uint32_t shape_layer_glyphs(
    UiText *text, const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len, bool overlay,
    GlyphInst *glyphs, uint32_t start,
    ClipRect *clips, uint32_t *cn, uint32_t fb_cn,
    uint32_t max_band, const uint32_t g_mask[UI_BAND_MASK_WORDS],
    uint32_t *g_first, uint32_t *g_count
) {
    if (max_band == 0u) {
        return ui_text_shape(text, runs, run_count, text_bytes, text_len, overlay,
            glyphs, start, MAX_GLYPHS, clips, cn, MAX_CLIPS, fb_cn);
    }
    memset(g_first, 0, (UI_MAX_DRAW_BAND + 1u) * sizeof(uint32_t));
    memset(g_count, 0, (UI_MAX_DRAW_BAND + 1u) * sizeof(uint32_t));
    uint32_t total = 0u;
    for (uint32_t b = ui_band_mask_next(g_mask, 0u); b <= UI_MAX_DRAW_BAND; b = ui_band_mask_next(g_mask, b + 1u)) {
        uint32_t pos = start + total;
        g_first[b] = pos;
        if (pos >= MAX_GLYPHS) break;
        uint32_t wrote = ui_text_shape_band(text, runs, run_count, text_bytes, text_len, overlay,
            glyphs, pos, MAX_GLYPHS, clips, cn, MAX_CLIPS, fb_cn, (int32_t)b);
        if (wrote > MAX_GLYPHS - pos) wrote = MAX_GLYPHS - pos;
        g_count[b] = wrote;
        total += wrote;
    }
    return total;
}

static void draw_layer(
    UiGpu *g, WGPURenderPassEncoder rp,
    uint32_t q_start, uint32_t q_count,
    uint32_t t_start, uint32_t t_count,
    uint32_t i_start, uint32_t i_count,
    const StrokeInst *s_src, uint32_t s_start, uint32_t s_count,
    uint32_t ig_start, uint32_t ig_count,
    uint32_t g_start, uint32_t g_count,
    uint32_t max_band, const uint32_t mask[UI_BAND_MASK_WORDS],
    const uint32_t ig_mask[UI_BAND_MASK_WORDS],
    const uint32_t *ig_first, const uint32_t *ig_count_by_band,
    const uint32_t g_mask[UI_BAND_MASK_WORDS],
    const uint32_t *g_first, const uint32_t *g_count_by_band
) {
    if (max_band == 0u) {
        draw_quads(g, rp, q_start, q_count);
        if (t_count) {
            wgpuRenderPassEncoderSetPipeline(rp, g->tri_pso);
            wgpuRenderPassEncoderDraw(rp, 3, t_count, 0, t_start);
        }
        draw_images(g, rp, i_start, i_count);
        draw(rp, g->stroke_pso, s_start, s_count);
        draw(rp, g->glyph_pso, ig_start, ig_count);
        draw(rp, g->glyph_pso, g_start, g_count);
        return;
    }
    uint32_t qi = q_start, qe = q_start + q_count;
    uint32_t ti = t_start, te = t_start + t_count;
    uint32_t ii = i_start, ie = i_start + i_count;
    uint32_t si = s_start, se = s_start + s_count;
    for (uint32_t b = ui_band_mask_next(mask, 0u); b <= UI_MAX_DRAW_BAND; b = ui_band_mask_next(mask, b + 1u)) {
        if (qi < qe) {
            uint32_t q_end = ui_quad_band_end(g->quads, qi, qe, b);
            draw_quads(g, rp, qi, q_end - qi);
            qi = q_end;
        }
        if (ti < te) {
            uint32_t t_end = ui_tri_band_end(g->tris, ti, te, b);
            if (t_end > ti) {
                wgpuRenderPassEncoderSetPipeline(rp, g->tri_pso);
                wgpuRenderPassEncoderDraw(rp, 3, t_end - ti, 0, ti);
            }
            ti = t_end;
        }
        if (ii < ie) {
            uint32_t i_end = ui_image_band_end(g->imgs, ii, ie, b);
            draw_images(g, rp, ii, i_end - ii);
            ii = i_end;
        }
        if (si < se) {
            uint32_t s_end = ui_stroke_band_end(s_src, si, se, b);
            draw(rp, g->stroke_pso, si, s_end - si);
            si = s_end;
        }
        if (ig_first && ui_band_mask_has(ig_mask, b)) {
            draw(rp, g->glyph_pso, ig_first[b], ig_count_by_band[b]);
        }
        if (ui_band_mask_has(g_mask, b)) {
            draw(rp, g->glyph_pso, g_first[b], g_count_by_band[b]);
        }
    }
}

void ui_gpu_set_icon_run_prefix(UiGpu *g, uint32_t count) {
    if (g) g->icon_run_prefix = count;
}

// Releasing an unpresented swapchain texture calls surface_discard, which aborts in wgpu-native
// when the parent device is lost; release the view and skip the texture release once lost (the
// intentionally abandoned handle is never called or dropped again, so its ErrorSink cannot fire).
static void release_unpresented_frame(UiGpu *g, WGPUTextureView view, WGPUTexture frame_tex) {
    if (g->headless) return;
    if (view) wgpuTextureViewRelease(view);
    if (frame_tex && !probe_device_lost(g)) wgpuTextureRelease(frame_tex);
}

// The view this frame draws into: the offscreen target, or the swapchain's next texture. Retries
// once after reconfiguring when the swapchain reports Outdated or Lost.
static WGPUTextureView acquire(UiGpu *g, WGPUTexture *frame_tex) {
    *frame_tex = NULL;
    if (is_device_lost(g)) return NULL;
    if (g->headless) return g->target_view;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (is_device_lost(g)) return NULL;
        WGPUSurfaceTexture st = WGPU_SURFACE_TEXTURE_INIT;
        wgpuSurfaceGetCurrentTexture(g->surface, &st);
        if (st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
            st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
            if (st.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) g->surface_ok = false;
            if (!st.texture) return NULL;
            *frame_tex = st.texture;
            WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
            vd.format = g->view_fmt;
            vd.dimension = WGPUTextureViewDimension_2D;
            vd.mipLevelCount = 1;
            vd.arrayLayerCount = 1;
            bool failed = false;
            push_scopes(g);
            WGPUTextureView view = wgpuTextureCreateView(st.texture, &vd);
            pop_scopes(g, &failed);
            if (failed || !view) {
                if (view) wgpuTextureViewRelease(view);
                return NULL;
            }
            return view;
        }
        release_unpresented_frame(g, NULL, st.texture);
        if (is_device_lost(g)) return NULL;
        if (st.status == WGPUSurfaceGetCurrentTextureStatus_Outdated ||
            st.status == WGPUSurfaceGetCurrentTextureStatus_Lost) {
            g->surface_ok = false;
            if (attempt == 0 && configure_targets(g)) continue;
        }
        return NULL;
    }
    return NULL;
}

static uint64_t present_elapsed_us(bool presented, uint64_t t0, uint64_t t1) {
    if (!presented) return 0uLL;
    uint64_t us = t1 > t0 ? (t1 - t0) / 1000uLL : 0uLL;
    return us > 0uLL ? us : 1uLL;
}

uint64_t ui_gpu_render_scene(
    UiGpu *g,
    const TriInst *tris, uint32_t tri_count,
    const QuadInst *quads, uint32_t quad_count,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    const StrokeInst *strokes, uint32_t stroke_count,
    const ImageInst *images, uint32_t image_count,
    const ClipRect *clips, uint32_t clip_count,
    float sidebar_w_pt
) {
    if (!g) return 0;
    uint32_t ic_prefix = g->icon_run_prefix;
    g->icon_run_prefix = 0u;
    if (ic_prefix > run_count) ic_prefix = run_count;
    if (!g->device || is_device_lost(g) || !configure_targets(g)) return 0;
    bool sidebar = isfinite(sidebar_w_pt) && sidebar_w_pt > 0.0f;
    uint32_t img_need = images ? image_count : 0u;
    reserve_frame(
        g, (quads ? (uint64_t)quad_count : 0u) + sidebar,
        tris ? tri_count : 0u, strokes ? stroke_count : 0u, img_need
    );
    if (is_device_lost(g)) return 0;
    bool fresh = ui_text_begin_frame(g->text);

    uint32_t base_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t ov_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t base_max_band = 0u, ov_max_band = 0u;
    uint32_t prim_base_mask[UI_BAND_MASK_WORDS], prim_ov_mask[UI_BAND_MASK_WORDS];

    // Quads in two layers, the base window then the modal overlay, behind a sidebar backing where
    // the Mac would show its vibrancy view (band 0).
    uint32_t qn = 0u;
    if (sidebar) {
        QuadInst bg;
        memset(&bg, 0, sizeof(bg));
        bg.rect = (blood_f32x4){ 0.0f, 0.0f, sidebar_w_pt, (float)g->height_pt };
        bg.fill = (blood_f16x4){ (_Float16)srgb_to_lin(24), (_Float16)srgb_to_lin(24), (_Float16)srgb_to_lin(26), (_Float16)1.0f };
        g->quads[qn++] = bg;
        ui_band_mask_set(base_mask, 0u);
    }
    // The frame's own clips take slots 0..fb_cn; the clips ui_text_shape appends for TextRuns
    // follow them, so neither overwrites the other.
    uint32_t fb_cn = clips ? (clip_count < MAX_CLIPS ? clip_count : MAX_CLIPS) : 0u;
    if (fb_cn > 0u) memcpy(g->clips, clips, (size_t)fb_cn * sizeof(ClipRect));

    uint32_t part_base_q = 0u, ov_q = 0u, base_q_max = 0u, ov_q_max = 0u;
    uint32_t q_cap = (g->quad_cap > qn) ? (g->quad_cap - qn) : 0u;
    ui_partition_quads_banded(quads, quad_count, fb_cn, g->quads + qn, q_cap,
        &part_base_q, &base_q_max, prim_base_mask, &ov_q, &ov_q_max, prim_ov_mask);
    uint32_t base_q = qn + part_base_q;
    qn = base_q + ov_q;
    ui_band_mask_or(base_mask, prim_base_mask);
    ui_band_mask_or(ov_mask, prim_ov_mask);
    if (base_q_max > base_max_band) base_max_band = base_q_max;
    if (ov_q_max > ov_max_band) ov_max_band = ov_q_max;

    uint32_t base_i = 0u, ov_i = 0u, base_i_max = 0u, ov_i_max = 0u;
    ui_partition_images_banded(images, img_need, fb_cn, g->imgs, g->image_cap,
        &base_i, &base_i_max, prim_base_mask, &ov_i, &ov_i_max, prim_ov_mask);
    uint32_t in_n = base_i + ov_i;
    ui_band_mask_or(base_mask, prim_base_mask);
    ui_band_mask_or(ov_mask, prim_ov_mask);
    if (base_i_max > base_max_band) base_max_band = base_i_max;
    if (ov_i_max > ov_max_band) ov_max_band = ov_i_max;

    // Partition canvas strokes into base layer and modal overlay (meta[2] & UI_STROKE_OVERLAY).
    // paint_live already emits base strokes before overlay strokes, each naming one of the frame's
    // clips, so when bands are also non-decreasing we upload directly; otherwise fall back to
    // ui_partition_strokes_banded into a lazily allocated split buffer.
    uint32_t sn = strokes ? (stroke_count < g->stroke_cap ? stroke_count : g->stroke_cap) : 0u;
    uint32_t base_s = 0u, ov_s = 0u, base_s_max = 0u, ov_s_max = 0u;
    bool strokes_sorted = true;
    if (sn > 0u) {
        strokes_sorted = strokes_direct_banded(strokes, sn, stroke_count, g->stroke_cap, fb_cn,
            &base_s, &base_s_max, prim_base_mask, &ov_s_max, prim_ov_mask);
        if (strokes_sorted) {
            ov_s = sn - base_s;
            ui_band_mask_or(base_mask, prim_base_mask);
            ui_band_mask_or(ov_mask, prim_ov_mask);
            if (base_s_max > base_max_band) base_max_band = base_s_max;
            if (ov_s_max > ov_max_band) ov_max_band = ov_s_max;
        } else {
            if (!g->strokes) g->strokes = calloc(g->stroke_cap, sizeof(StrokeInst));
            if (g->strokes) {
                ui_partition_strokes_banded(strokes, stroke_count, fb_cn, g->strokes, g->stroke_cap,
                    &base_s, &base_s_max, prim_base_mask, &ov_s, &ov_s_max, prim_ov_mask);
                sn = base_s + ov_s;
                ui_band_mask_or(base_mask, prim_base_mask);
                ui_band_mask_or(ov_mask, prim_ov_mask);
                if (base_s_max > base_max_band) base_max_band = base_s_max;
                if (ov_s_max > ov_max_band) ov_max_band = ov_s_max;
            } else {
                sn = 0u;
                base_s = 0u;
                ov_s = 0u;
            }
        }
    }

    uint32_t tn = 0u, base_t = 0u, ov_t = 0u, base_t_max = 0u, ov_t_max = 0u;
    if (tris && tri_count > 0u) {
        if (!g->tris) g->tris = calloc(g->tri_cap, sizeof(TriInst));
        if (!g->tris) return 0;
        ui_partition_tris_banded(tris, tri_count, fb_cn, g->tris, g->tri_cap,
            &base_t, &base_t_max, prim_base_mask, &ov_t, &ov_t_max, prim_ov_mask);
        tn = base_t + ov_t;
        ui_band_mask_or(base_mask, prim_base_mask);
        ui_band_mask_or(ov_mask, prim_ov_mask);
        if (base_t_max > base_max_band) base_max_band = base_t_max;
        if (ov_t_max > ov_max_band) ov_max_band = ov_t_max;
    }

    uint32_t base_ig_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t ov_ig_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t base_g_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t ov_g_mask[UI_BAND_MASK_WORDS] = { 0 };
    if (runs && run_count > 0u && text_bytes) {
        for (uint32_t i = 0u; i < run_count; i++) {
            const TextRun *tr = &runs[i];
            uint32_t b = ui_run_band(tr);
            bool is_ic = i < ic_prefix;
            if ((tr->align & UI_RUN_OVERLAY) != 0u) {
                ui_band_mask_set(is_ic ? ov_ig_mask : ov_g_mask, b);
                if (b > ov_max_band) ov_max_band = b;
            } else {
                ui_band_mask_set(is_ic ? base_ig_mask : base_g_mask, b);
                if (b > base_max_band) base_max_band = b;
            }
        }
        ui_band_mask_or(base_mask, base_ig_mask);
        ui_band_mask_or(base_mask, base_g_mask);
        ui_band_mask_or(ov_mask, ov_ig_mask);
        ui_band_mask_or(ov_mask, ov_g_mask);
    }

    uint32_t base_g_first[UI_MAX_DRAW_BAND + 1u];
    uint32_t base_g_count[UI_MAX_DRAW_BAND + 1u];
    uint32_t ov_g_first[UI_MAX_DRAW_BAND + 1u];
    uint32_t ov_g_count[UI_MAX_DRAW_BAND + 1u];
    uint32_t base_ig_first[UI_MAX_DRAW_BAND + 1u];
    uint32_t base_ig_count[UI_MAX_DRAW_BAND + 1u];
    uint32_t ov_ig_first[UI_MAX_DRAW_BAND + 1u];
    uint32_t ov_ig_count[UI_MAX_DRAW_BAND + 1u];
    // Shape caller TextRuns before lowered icon runs so caller text always keeps MAX_GLYPHS
    // priority; draw_layer emits the icon glyph ranges ahead of caller glyphs in each band.
    const TextRun *caller_runs = runs ? (runs + ic_prefix) : NULL;
    uint32_t caller_rn = run_count - ic_prefix;
    uint32_t cn, base_g, ov_g, base_ig, ov_ig;
    // When earlier frames' glyphs leave no room for this one's, start the atlas over and shape the
    // whole frame again: nothing of it is uploaded yet. A frame too big for an empty atlas draws
    // what fits, since another try would end the same way.
    do {
        cn = fb_cn;
        base_g = shape_layer_glyphs(g->text, caller_runs, caller_rn, text_bytes, text_len, false,
            g->glyphs, 0u, g->clips, &cn, fb_cn, base_max_band, base_g_mask,
            base_max_band ? base_g_first : NULL, base_max_band ? base_g_count : NULL);
        ov_g = shape_layer_glyphs(g->text, caller_runs, caller_rn, text_bytes, text_len, true,
            g->glyphs, base_g, g->clips, &cn, fb_cn, ov_max_band, ov_g_mask,
            ov_max_band ? ov_g_first : NULL, ov_max_band ? ov_g_count : NULL);
        base_ig = ov_ig = 0u;
        if (ic_prefix > 0u && runs) {
            base_ig = shape_layer_glyphs(g->text, runs, ic_prefix, text_bytes, text_len, false,
                g->glyphs, base_g + ov_g, g->clips, &cn, fb_cn, base_max_band, base_ig_mask,
                base_max_band ? base_ig_first : NULL, base_max_band ? base_ig_count : NULL);
            ov_ig = shape_layer_glyphs(g->text, runs, ic_prefix, text_bytes, text_len, true,
                g->glyphs, base_g + ov_g + base_ig, g->clips, &cn, fb_cn, ov_max_band, ov_ig_mask,
                ov_max_band ? ov_ig_first : NULL, ov_max_band ? ov_ig_count : NULL);
        }
    } while (!fresh && (fresh = ui_text_begin_frame(g->text)));
    uint32_t gn = base_g + ov_g + base_ig + ov_ig;
    uint32_t upload_cn = cn;
    if (cn < g->prev_clip_count) {
        memset(g->clips + cn, 0, (size_t)(g->prev_clip_count - cn) * sizeof(ClipRect));
        upload_cn = g->prev_clip_count;
    }

    if (is_device_lost(g) || (!g->headless && probe_device_lost(g))) return 0;
    uint64_t t0 = now_ns();

    WGPUTexture frame_tex = NULL;
    WGPUTextureView view = acquire(g, &frame_tex);
    if (!view) {
        release_unpresented_frame(g, NULL, frame_tex);
        return 0;
    }

    // Scope the fixed-size QueueWrite calls after acquire so repeated Timeout/Occluded frames
    // never accumulate pending_writes staging buffers; OOM or loss here latches device_lost.
    bool failed = false;
    push_scopes(g);
    float target_px[2] = {
        (float)(frame_tex ? wgpuTextureGetWidth(frame_tex) : g->px_w),
        (float)(frame_tex ? wgpuTextureGetHeight(frame_tex) : g->px_h),
    };
    wgpuQueueWriteBuffer(g->queue, g->target_px_buf, 0, target_px, sizeof(target_px));
    uint32_t dy0 = 0, dy1 = 0;
    if (ui_text_take_dirty(g->text, &dy0, &dy1)) {
        WGPUTexelCopyTextureInfo dst = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
        dst.texture = g->atlas_tex;
        dst.origin = (WGPUOrigin3D){ 0, dy0, 0 };
        WGPUTexelCopyBufferLayout lay = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
        lay.bytesPerRow = UI_ATLAS_DIM;
        lay.rowsPerImage = dy1 - dy0;
        WGPUExtent3D ext = { UI_ATLAS_DIM, dy1 - dy0, 1 };
        wgpuQueueWriteTexture(g->queue, &dst, ui_text_atlas(g->text) + (size_t)dy0 * UI_ATLAS_DIM, (size_t)(dy1 - dy0) * UI_ATLAS_DIM, &lay, &ext);
    }
    FrameUniforms u = { .viewport_pt = { (float)g->width_pt, (float)g->height_pt }, .scale = g->scale, .frame_ix = g->frame_ix++ };
    wgpuQueueWriteBuffer(g->queue, g->uni_buf, 0, &u, sizeof(u));
    if (gn) wgpuQueueWriteBuffer(g->queue, g->glyph_buf, 0, g->glyphs, (size_t)gn * sizeof(GlyphInst));
    if (upload_cn) wgpuQueueWriteBuffer(g->queue, g->clip_buf, 0, g->clips, (size_t)upload_cn * sizeof(ClipRect));
    pop_scopes(g, &failed);
    if (failed) {
        release_unpresented_frame(g, view, frame_tex);
        mark_device_lost(g);
        return 0;
    }
    g->prev_clip_count = cn;

    WGPUCommandEncoder enc = create_encoder_checked(g);
    if (!enc) {
        release_unpresented_frame(g, view, frame_tex);
        return 0;
    }
    failed = false;
    push_scopes(g);
    // After the small fixed-size writes above, which cannot fail safely, so these never starve them.
    const StrokeInst *s_src = strokes_sorted ? strokes : g->strokes;
    if (qn && !upload_instances(g, enc, g->quad_buf, g->quads, (size_t)qn * sizeof(QuadInst), "quads")) base_q = ov_q = 0u;
    if (tn && !upload_instances(g, enc, g->tri_buf, g->tris, (size_t)tn * sizeof(TriInst), "triangles")) base_t = ov_t = 0u;
    if (sn && !upload_instances(g, enc, g->stroke_buf, s_src, (size_t)sn * sizeof(StrokeInst), "strokes")) base_s = ov_s = 0u;
    if (in_n && !upload_instances(
        g, enc, g->image_buf, g->imgs, (size_t)in_n * sizeof(ImageInst), "images"
    )) base_i = ov_i = 0u;
    if (is_device_lost(g)) {
        wgpuCommandEncoderRelease(enc);
        pop_scopes(g, &failed);
        release_unpresented_frame(g, view, frame_tex);
        return 0;
    }

    bool transparent = g->alpha_mode == WGPUCompositeAlphaMode_Premultiplied ||
                       g->alpha_mode == WGPUCompositeAlphaMode_Inherit;
    WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    ca.view = view;
    ca.loadOp = WGPULoadOp_Clear;
    ca.storeOp = WGPUStoreOp_Store;
    ca.clearValue = (transparent || g->post_next) ? (WGPUColor){0}
        : g->theme_light
            ? (WGPUColor){ srgb_to_lin(236), srgb_to_lin(236), srgb_to_lin(236), 1.0 }
            : (WGPUColor){ srgb_to_lin(22), srgb_to_lin(22), srgb_to_lin(24), 1.0 };
    WGPURenderPassDescriptor rpd = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    rpd.colorAttachmentCount = 1;
    rpd.colorAttachments = &ca;
    WGPURenderPassEncoder rp = wgpuCommandEncoderBeginRenderPass(enc, &rpd);
    if (!rp) {
        wgpuCommandEncoderRelease(enc);
        pop_scopes(g, &failed);
        release_unpresented_frame(g, view, frame_tex);
        return 0;
    }
    wgpuRenderPassEncoderSetBindGroup(rp, 0, g->frame_bg, 0, NULL);
    draw_layer(g, rp, 0u, base_q, 0u, base_t, 0u, base_i, s_src, 0u, base_s,
        base_g + ov_g, base_ig, 0u, base_g,
        base_max_band, base_mask, base_ig_mask,
        (ic_prefix && base_max_band) ? base_ig_first : NULL, (ic_prefix && base_max_band) ? base_ig_count : NULL,
        base_g_mask,
        base_max_band ? base_g_first : NULL, base_max_band ? base_g_count : NULL);
    draw_layer(g, rp, base_q, ov_q, base_t, ov_t, base_i, ov_i, s_src, base_s, ov_s,
        base_g + ov_g + base_ig, ov_ig, base_g, ov_g,
        ov_max_band, ov_mask, ov_ig_mask,
        (ic_prefix && ov_max_band) ? ov_ig_first : NULL, (ic_prefix && ov_max_band) ? ov_ig_count : NULL,
        ov_g_mask,
        ov_max_band ? ov_g_first : NULL, ov_max_band ? ov_g_count : NULL);
    wgpuRenderPassEncoderEnd(rp);
    wgpuRenderPassEncoderRelease(rp);
    if (g->post_next && !is_device_lost(g)) {
        UiLinuxPostPass fn = g->post_next;
        void *ctx = g->post_ctx;
        g->post_next = NULL;
        g->post_ctx = NULL;
        fn(ctx, g->device, enc, g->target_tex, g->px_w, g->px_h);
    }
    WGPUCommandBuffer cb = is_device_lost(g) ? NULL : wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    pop_scopes(g, &failed);
    if (!cb || failed || is_device_lost(g)) {
        if (cb) wgpuCommandBufferRelease(cb);
        release_unpresented_frame(g, view, frame_tex);
        return 0;
    }
    wgpuQueueSubmit(g->queue, 1, &cb);
    wgpuCommandBufferRelease(cb);
    bool presented = true;
    if (!g->headless) {
        if (is_device_lost(g)) {
            presented = false;
            g->surface_ok = false;
            release_unpresented_frame(g, view, frame_tex);
        } else {
            presented = wgpuSurfacePresent(g->surface) == WGPUStatus_Success;
            if (presented) {
                wgpuTextureViewRelease(view);
                wgpuTextureRelease(frame_tex);
            } else {
                g->surface_ok = false;
                // wgpuSurfacePresent returns Error without firing deviceLostCallbackInfo on a lost
                // device; release_unpresented_frame probes before releasing the texture so
                // surface_discard cannot abort.
                release_unpresented_frame(g, view, frame_tex);
            }
        }
    }
    uint64_t t1 = now_ns();
    if (!is_device_lost(g)) wgpuDevicePoll(g->device, g->headless, NULL);
    return present_elapsed_us(presented, t0, t1);
}

// PNG writing without a PNG library: rows filtered Sub (1), wrapped in single-block fixed-Huffman
// deflate (falling back to stored blocks when incompressible), so the bytes need no external zlib.
static uint32_t crc32_of(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static bool write_chunk(FILE *fp, const char *type, const uint8_t *data, uint32_t len) {
    uint8_t head[8];
    put_be32(head, len);
    memcpy(head + 4, type, 4);
    uint32_t crc = crc32_of(crc32_of(0, head + 4, 4), data, len);
    uint8_t tail[4];
    put_be32(tail, crc);
    return fwrite(head, 1, 8, fp) == 8 && (len == 0 || fwrite(data, 1, len, fp) == len) && fwrite(tail, 1, 4, fp) == 4;
}

typedef struct {
    uint8_t *out;
    size_t   cap;
    size_t   len;
    uint32_t bits;
    uint32_t nbits;
    bool     full;
} PngBitW;

static void png_bw_put(PngBitW *bw, uint32_t val, uint32_t n) {
    if (bw->full) return;
    bw->bits |= val << bw->nbits;
    bw->nbits += n;
    while (bw->nbits >= 8u) {
        if (bw->len >= bw->cap) { bw->full = true; bw->nbits = 0u; bw->bits = 0u; return; }
        bw->out[bw->len++] = (uint8_t)bw->bits;
        bw->bits >>= 8u;
        bw->nbits -= 8u;
    }
}

static void png_bw_huff(PngBitW *bw, uint32_t code, uint32_t n) {
    uint32_t rev = 0u;
    for (uint32_t i = 0u; i < n; i++) rev = (rev << 1u) | ((code >> i) & 1u);
    png_bw_put(bw, rev, n);
}

static void png_bw_sym(PngBitW *bw, uint32_t sym) {
    if (sym <= 143u)      png_bw_huff(bw, 0x30u + sym, 8u);
    else if (sym <= 255u) png_bw_huff(bw, 0x190u + (sym - 144u), 9u);
    else if (sym <= 279u) png_bw_huff(bw, sym - 256u, 7u);
    else                  png_bw_huff(bw, 0xC0u + (sym - 280u), 8u);
}

static uint32_t adler32_of(const uint8_t *p, size_t n) {
    uint32_t a = 1u, b = 0u;
    size_t i = 0u;
    while (i < n) {
        size_t chunk = n - i;
        if (chunk > 5552u) chunk = 5552u;
        for (size_t k = 0u; k < chunk; k++) { a += p[i + k]; b += a; }
        a %= 65521u;
        b %= 65521u;
        i += chunk;
    }
    return (b << 16u) | a;
}

// Single-block RFC 1950/1951 fixed-Huffman LZ77 deflate; keeps zero extra shared-library deps
// (no libz/libpng link entry). Returns 0 if cap is reached or hash allocation fails.
static size_t zlib_deflate_fixed(const uint8_t *src, size_t n, uint8_t *out, size_t cap, uint32_t adler) {
    static const uint16_t lbase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t lext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dbase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t dext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    enum { HASH_BITS = 14, HASH_SIZE = 1 << HASH_BITS, HASH_MASK = HASH_SIZE - 1 };
    if (cap < 10u) return 0u;
    uint32_t *ht = calloc((size_t)HASH_SIZE, sizeof(uint32_t));
    if (!ht) return 0u;
    out[0] = 0x78u;
    out[1] = 0x01u;
    PngBitW bw = { .out = out + 2, .cap = cap - 6u };
    png_bw_put(&bw, 3u, 3u); // BFINAL=1, BTYPE=01 (fixed Huffman)
    size_t i = 0u;
    while (i < n && !bw.full) {
        size_t best_len = 0u, best_dist = 0u;
        if (i + 3u <= n) {
            uint32_t h = ((uint32_t)src[i] << 16u) | ((uint32_t)src[i + 1u] << 8u) | src[i + 2u];
            h = (h * 0x1E35A7BDu) >> (32u - HASH_BITS);
            uint32_t prev1 = ht[h & HASH_MASK];
            ht[h & HASH_MASK] = (uint32_t)(i + 1u); // 1-based so 0 marks empty; n <= 0x7FFFFFFF
            if (prev1 > 0u) {
                size_t p = (size_t)(prev1 - 1u);
                size_t dist = i - p;
                if (dist >= 1u && dist <= 32768u &&
                    src[p] == src[i] && src[p + 1u] == src[i + 1u] && src[p + 2u] == src[i + 2u]) {
                    size_t lim = n - i;
                    if (lim > 258u) lim = 258u;
                    size_t ml = 3u;
                    while (ml < lim && src[p + ml] == src[i + ml]) ml++;
                    best_len = ml;
                    best_dist = dist;
                }
            }
        }
        if (best_len >= 3u) {
            uint32_t li = 0u;
            while (li < 28u && best_len >= (size_t)lbase[li + 1u]) li++;
            png_bw_sym(&bw, 257u + li);
            if (lext[li]) png_bw_put(&bw, (uint32_t)(best_len - lbase[li]), lext[li]);
            uint32_t di = 0u;
            while (di < 29u && best_dist >= (size_t)dbase[di + 1u]) di++;
            png_bw_huff(&bw, di, 5u);
            if (dext[di]) png_bw_put(&bw, (uint32_t)(best_dist - dbase[di]), dext[di]);
            i += best_len;
        } else {
            png_bw_sym(&bw, src[i++]);
        }
    }
    free(ht);
    png_bw_sym(&bw, 256u);
    if (bw.nbits > 0u) png_bw_put(&bw, 0u, 8u - bw.nbits);
    if (bw.full) return 0u;
    size_t total = 2u + bw.len;
    put_be32(out + total, adler);
    return total + 4u;
}

static bool write_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!path || !rgba || w == 0u || h == 0u || (size_t)w > (SIZE_MAX - 1u) / 4u) return false;
    size_t bpr = (size_t)w * 4u;
    size_t row = bpr + 1u;
    if ((size_t)h > SIZE_MAX / row) return false;
    size_t raw_len = row * (size_t)h;
    if (raw_len > 0x7FFFFFFFu) return false;
    size_t blocks = (raw_len + 65534u) / 65535u;
    size_t z_cap = 2u + raw_len + blocks * 5u + 4u;
    if (z_cap > 0x7FFFFFFFu) return false;
    uint8_t *raw = malloc(raw_len);
    uint8_t *z = malloc(z_cap);
    if (!raw || !z) { free(raw); free(z); return false; }
    // PNG Sub filter (1): turns flat UI fills and horizontal gradients into zero runs.
    for (uint32_t y = 0u; y < h; y++) {
        uint8_t *dst = raw + (size_t)y * row;
        const uint8_t *src = rgba + (size_t)y * bpr;
        dst[0] = 1u;
        for (size_t x = 0u; x < bpr; x++) {
            dst[1u + x] = (uint8_t)(src[x] - (x >= 4u ? src[x - 4u] : 0u));
        }
    }
    uint32_t adler = adler32_of(raw, raw_len);
    size_t o = zlib_deflate_fixed(raw, raw_len, z, z_cap, adler);
    if (o == 0u) {
        z[0] = 0x78u;
        z[1] = 0x01u;
        o = 2u;
        size_t left = raw_len, pos = 0u;
        while (left > 0u) {
            uint16_t n = (uint16_t)(left > 65535u ? 65535u : left);
            z[o++] = left <= 65535u ? 1u : 0u;
            uint16_t nn = (uint16_t)~n;
            z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8u);
            z[o++] = (uint8_t)nn; z[o++] = (uint8_t)(nn >> 8u);
            memcpy(z + o, raw + pos, n);
            o += n;
            pos += n;
            left -= n;
        }
        put_be32(z + o, adler);
        o += 4u;
    }
    free(raw);
    FILE *fp = fopen(path, "wb");
    bool ok = fp != NULL;
    if (ok) {
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
        uint8_t ihdr[13];
        put_be32(ihdr, w);
        put_be32(ihdr + 4, h);
        ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
        static const uint8_t srgb_intent[1] = { 0 }; // Perceptual sRGB
        ok = fwrite(sig, 1, 8, fp) == 8 && write_chunk(fp, "IHDR", ihdr, 13) &&
             write_chunk(fp, "sRGB", srgb_intent, 1) &&
             write_chunk(fp, "IDAT", z, (uint32_t)o) && write_chunk(fp, "IEND", NULL, 0);
        ok = fclose(fp) == 0 && ok;
    }
    free(z);
    return ok;
}

UiText *ui_gpu_text(UiGpu *g) {
    return g ? g->text : NULL;
}

static void drop_readback_buf(UiGpu *g) {
    if (g->readback_buf) {
        wgpuBufferRelease(g->readback_buf);
        g->readback_buf = NULL;
    }
    g->readback_cap = 0uLL;
}

// Grows the headless readback buffer under its own scopes so a failed allocation never finishes
// an invalid command buffer (which wgpu-native retains until teardown if never submitted).
static bool ensure_readback_buf(UiGpu *g, uint64_t stage_total) {
    if (g->readback_buf && g->readback_cap >= stage_total) return true;
    drop_readback_buf(g);
    WGPUBufferDescriptor bd = WGPU_BUFFER_DESCRIPTOR_INIT;
    bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    bd.size = stage_total;
    bool failed = false;
    push_scopes(g);
    g->readback_buf = wgpuDeviceCreateBuffer(g->device, &bd);
    pop_scopes(g, &failed);
    if (failed || !g->readback_buf) { drop_readback_buf(g); return false; }
    g->readback_cap = stage_total;
    return true;
}

// Reads `rows` rows of the headless target, from row y, into dst as tight BGRA.
static bool read_rows(UiGpu *g, uint8_t *dst, uint32_t y, uint32_t rows) {
    if (is_device_lost(g)) return false;
    uint32_t bpr = copy_row_bytes(g->px_w);
    uint64_t stage_total = (uint64_t)bpr * rows;
    if (!ensure_readback_buf(g, stage_total)) return false;
    WGPUCommandEncoder enc = create_encoder_checked(g);
    if (!enc) { drop_readback_buf(g); return false; }
    bool failed = false;
    push_scopes(g);
    WGPUTexelCopyTextureInfo src = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
    src.texture = g->target_tex;
    src.origin.y = y;
    WGPUTexelCopyBufferInfo cpy = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
    cpy.buffer = g->readback_buf;
    cpy.layout.bytesPerRow = bpr;
    cpy.layout.rowsPerImage = rows;
    WGPUExtent3D ext = { g->px_w, rows, 1 };
    wgpuCommandEncoderCopyTextureToBuffer(enc, &src, &cpy, &ext);
    WGPUCommandBuffer cb = is_device_lost(g) ? NULL : wgpuCommandEncoderFinish(enc, NULL);
    wgpuCommandEncoderRelease(enc);
    pop_scopes(g, &failed);
    bool ok = cb && !failed && !is_device_lost(g);
    if (ok) wgpuQueueSubmit(g->queue, 1, &cb);
    if (cb) wgpuCommandBufferRelease(cb);
    if (!ok) { drop_readback_buf(g); return false; }

    MapWait *mw = calloc(1, sizeof(*mw));
    if (!mw) { drop_readback_buf(g); return false; }
    atomic_init(&mw->refs, 2u);
    atomic_init(&mw->done, false);
    mw->buf = g->readback_buf;
    mw->lost = device_lost_retain(g->device_lost);
    WGPUBufferMapCallbackInfo mci = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
    mci.mode = WGPUCallbackMode_AllowSpontaneous;
    mci.callback = on_map;
    mci.userdata1 = mw;
    bool map_failed = false;
    push_scopes(g);
    wgpuBufferMapAsync(g->readback_buf, WGPUMapMode_Read, 0, (size_t)stage_total, mci);
    pop_scopes(g, &map_failed);
    if (map_failed && !atomic_load_explicit(&mw->done, memory_order_acquire)) {
        wgpuInstanceProcessEvents(g->instance);
    }
    if (!map_failed && !atomic_load_explicit(&mw->done, memory_order_acquire) && !is_device_lost(g)) {
        wgpuDevicePoll(g->device, true, NULL);
    }
    for (int i = 0; i < 64 && !map_failed && !atomic_load_explicit(&mw->done, memory_order_acquire) && !is_device_lost(g); i++) {
        wgpuInstanceProcessEvents(g->instance);
        if (!atomic_load_explicit(&mw->done, memory_order_acquire) && !is_device_lost(g)) {
            wgpuDevicePoll(g->device, true, NULL);
        }
    }
    if (!atomic_load_explicit(&mw->done, memory_order_acquire)) {
        // Timed out with map still pending: detach readback_buf into mw so the late callback
        // unmaps (if mapped) and releases it safely without UAF or poisoning future readbacks.
        g->readback_buf = NULL;
        g->readback_cap = 0uLL;
        map_wait_release(mw);
        return false;
    }
    WGPUMapAsyncStatus map_st = mw->status;
    mw->buf = NULL; // caller retains ownership of g->readback_buf
    map_wait_release(mw);
    if (map_failed || map_st != WGPUMapAsyncStatus_Success) {
        drop_readback_buf(g);
        return false;
    }

    const uint8_t *mapped = wgpuBufferGetConstMappedRange(g->readback_buf, 0, (size_t)stage_total);
    if (!mapped) {
        wgpuBufferUnmap(g->readback_buf);
        drop_readback_buf(g);
        return false;
    }

    bool bgra = g->view_fmt == WGPUTextureFormat_BGRA8UnormSrgb || g->view_fmt == WGPUTextureFormat_BGRA8Unorm;
    size_t tight_bpr = (size_t)g->px_w * 4u;
    if (bgra && bpr == tight_bpr) {
        memcpy(dst, mapped, tight_bpr * rows);
    } else if (bgra) {
        for (uint32_t r = 0; r < rows; r++) {
            memcpy(dst + r * tight_bpr, mapped + (size_t)r * bpr, tight_bpr);
        }
    } else {
        for (uint32_t r = 0; r < rows; r++) {
            const uint8_t *srow = mapped + (size_t)r * bpr;
            uint8_t *drow = dst + r * tight_bpr;
            for (uint32_t x = 0; x < g->px_w; x++) {
                const uint8_t *sp = srow + (size_t)x * 4u;
                uint8_t *dp = drow + (size_t)x * 4u;
                dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = sp[3];
            }
        }
    }
    wgpuBufferUnmap(g->readback_buf);
    return true;
}

uint64_t ui_gpu_read_pixels(UiGpu *g, uint8_t *dst, uint64_t dst_cap) {
    if (!g || !g->device || is_device_lost(g) || !g->headless || !g->target_tex || g->px_w == 0 || g->px_h == 0) return 0uLL;
    if (dst_cap == 0uLL) {
        return ((uint64_t)g->px_w << 32) | (uint64_t)g->px_h;
    }
    if (!dst) return 0uLL;
    uint64_t tight_bpr = (uint64_t)g->px_w * 4uLL;
    if ((uint64_t)g->px_h > UINT64_MAX / tight_bpr) return 0uLL;
    uint64_t tight_total = tight_bpr * (uint64_t)g->px_h;
    if (dst_cap < tight_total || tight_total > (uint64_t)SIZE_MAX) return 0uLL;

    uint32_t step = copy_rows(g, copy_row_bytes(g->px_w), g->px_h);
    if (step == 0u) return 0uLL;
    for (uint32_t y = 0, rows; y < g->px_h; y += rows) {
        rows = g->px_h - y < step ? g->px_h - y : step;
        if (!read_rows(g, dst + (size_t)y * (size_t)tight_bpr, y, rows)) return 0uLL;
    }
    return tight_total;
}

bool ui_gpu_save_png(UiGpu *g, const char *path) {
    if (!g || is_device_lost(g) || !g->headless || !g->target_tex || !path || g->px_w == 0 || g->px_h == 0) return false;
    uint64_t tight_bpr = (uint64_t)g->px_w * 4uLL;
    if ((uint64_t)g->px_h > UINT64_MAX / tight_bpr) return false;
    uint64_t total = tight_bpr * (uint64_t)g->px_h;
    if (total > (uint64_t)SIZE_MAX) return false;
    uint8_t *px = malloc((size_t)total);
    if (!px) return false;
    if (ui_gpu_read_pixels(g, px, total) != total) {
        free(px);
        return false;
    }
    // ui_gpu_read_pixels returns tight BGRA linear-premultiplied texels (sRGB-encoded when view_fmt
    // is *_sRGB, or raw linear when unorm). Un-premultiply in linear space and encode to straight
    // gamma-sRGB RGBA8 so translucent pixels are neither darkened nor blown out.
    bool is_srgb = g->view_fmt == WGPUTextureFormat_BGRA8UnormSrgb ||
                   g->view_fmt == WGPUTextureFormat_RGBA8UnormSrgb;
    for (size_t i = 0; i < (size_t)total; i += 4u) {
        uint8_t bl = px[i + 0u];
        uint8_t gr = px[i + 1u];
        uint8_t r  = px[i + 2u];
        uint8_t al = px[i + 3u];
        if (al == 0u) {
            px[i + 0u] = 0u; px[i + 1u] = 0u; px[i + 2u] = 0u; px[i + 3u] = 0u;
        } else if (al == 255u && is_srgb) {
            px[i + 0u] = r; px[i + 1u] = gr; px[i + 2u] = bl; px[i + 3u] = 255u;
        } else {
            float af = (float)al / 255.0f;
            float rl = is_srgb ? srgb_to_lin(r)  : ((float)r  / 255.0f);
            float gl = is_srgb ? srgb_to_lin(gr) : ((float)gr / 255.0f);
            float bll = is_srgb ? srgb_to_lin(bl) : ((float)bl / 255.0f);
            px[i + 0u] = lin_to_srgb_u8(rl / af);
            px[i + 1u] = lin_to_srgb_u8(gl / af);
            px[i + 2u] = lin_to_srgb_u8(bll / af);
            px[i + 3u] = al;
        }
    }
    bool ok = write_png(path, px, g->px_w, g->px_h);
    free(px);
    return ok;
}

void ui_gpu_destroy(UiGpu *g) {
    if (!g) return;
    // Let every submitted frame finish before its buffers and textures go away.
    if (g->device && !is_device_lost(g)) wgpuDevicePoll(g->device, true, NULL);
    // The swapchain is the device's and the queue's: unconfigure it before either is released, or
    // wgpu destroys a surface that still points at them.
    if (g->surface && g->surface_configured) wgpuSurfaceUnconfigure(g->surface);
    for (uint32_t i = 0; i < MAX_IMAGES + UI_MAX_EXTERNAL; i++) drop_image(&g->images[i]);
#if UI_LINUX_MEASURE_DIRECT_HB
    ui_measure_forget_text(g->text);
#endif
    ui_text_destroy(g->text);
    free(g->tris);
    if (g->tri_buf) wgpuBufferRelease(g->tri_buf);
    if (g->target_px_buf) wgpuBufferRelease(g->target_px_buf);
    if (g->tri_pso) wgpuRenderPipelineRelease(g->tri_pso);
    free(g->quads); free(g->glyphs); free(g->clips); free(g->strokes); free(g->imgs);
    if (g->readback_buf) wgpuBufferRelease(g->readback_buf);
    if (g->target_view) wgpuTextureViewRelease(g->target_view);
    if (g->target_tex) wgpuTextureRelease(g->target_tex);
    if (g->frame_bg) wgpuBindGroupRelease(g->frame_bg);
    if (g->linear) wgpuSamplerRelease(g->linear);
    if (g->nearest) wgpuSamplerRelease(g->nearest);
    if (g->atlas_view) wgpuTextureViewRelease(g->atlas_view);
    if (g->atlas_tex) wgpuTextureRelease(g->atlas_tex);
    WGPUBuffer bufs[6] = { g->uni_buf, g->quad_buf, g->glyph_buf, g->clip_buf, g->stroke_buf, g->image_buf };
    for (int i = 0; i < 6; i++) if (bufs[i]) wgpuBufferRelease(bufs[i]);
    WGPURenderPipeline psos[5] = { g->quad_pso, g->vibrancy_pso, g->glyph_pso, g->stroke_pso, g->image_pso };
    for (int i = 0; i < 5; i++) if (psos[i]) wgpuRenderPipelineRelease(psos[i]);
    if (g->image_pl) wgpuPipelineLayoutRelease(g->image_pl);
    if (g->frame_pl) wgpuPipelineLayoutRelease(g->frame_pl);
    if (g->image_bgl) wgpuBindGroupLayoutRelease(g->image_bgl);
    if (g->frame_bgl) wgpuBindGroupLayoutRelease(g->frame_bgl);
    if (g->shader) wgpuShaderModuleRelease(g->shader);
    if (g->queue) wgpuQueueRelease(g->queue);
    if (g->device) wgpuDeviceRelease(g->device);
    if (g->adapter) wgpuAdapterRelease(g->adapter);
    if (g->surface) wgpuSurfaceRelease(g->surface);
    device_lost_release(g->device_lost);
    g->device_lost = NULL;
    if (g->instance) release_instance();
    free(g);
}

#else
#include <errno.h>

UiGpu *ui_gpu_create(const UiSurface *surf, uint32_t width_pt, uint32_t height_pt, float scale) {
    (void)surf; (void)width_pt; (void)height_pt; (void)scale;
    errno = ENOSYS;
    return NULL;
}

uint32_t ui_gpu_max_dim(const UiGpu *g) {
    (void)g;
    return UI_MAX_IMAGE_DIM;
}

void ui_gpu_enable_transparency(UiGpu *g) { (void)g; }

void ui_gpu_set_theme(UiGpu *g, bool light) { (void)g; (void)light; }

void ui_gpu_resize(UiGpu *g, uint32_t width_pt, uint32_t height_pt, float scale) {
    (void)g; (void)width_pt; (void)height_pt; (void)scale;
}

void ui_gpu_retire_swapchain(UiGpu *g) { (void)g; }

uint64_t ui_gpu_render_scene(
    UiGpu *g,
    const TriInst *tris, uint32_t tri_count,
    const QuadInst *quads, uint32_t quad_count,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    const StrokeInst *strokes, uint32_t stroke_count,
    const ImageInst *images, uint32_t image_count,
    const ClipRect *clips, uint32_t clip_count,
    float sidebar_w_pt
) {
    (void)g; (void)quads; (void)quad_count; (void)runs; (void)run_count;
    (void)tris; (void)tri_count;
    (void)text_bytes; (void)text_len; (void)strokes; (void)stroke_count;
    (void)images; (void)image_count; (void)clips; (void)clip_count; (void)sidebar_w_pt;
    errno = ENOSYS;
    return 0;
}

bool ui_gpu_register_face(UiGpu *g, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight) {
    (void)g; (void)face; (void)spec; (void)spec_len; (void)weight;
    errno = ENOSYS;
    return false;
}

uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {
    (void)g; (void)image; (void)rgba; (void)len; (void)w; (void)h;
    errno = ENOSYS;
    return 0;
}

void ui_gpu_release_image(UiGpu *g, uint32_t image) {
    (void)g; (void)image;
}

void ui_gpu_set_icon_run_prefix(UiGpu *g, uint32_t count) {
    (void)g; (void)count;
}

UiText *ui_gpu_text(UiGpu *g) {
    (void)g;
    return NULL;
}

bool ui_gpu_save_png(UiGpu *g, const char *path) {
    (void)g; (void)path;
    errno = ENOSYS;
    return false;
}

bool ui_gpu_post_next(UiGpu *g, UiLinuxPostPass fn, void *ctx) {
    (void)g; (void)fn; (void)ctx;
    return false;
}
uint64_t ui_gpu_read_pixels(UiGpu *g, uint8_t *dst, uint64_t dst_cap) {
    (void)g; (void)dst; (void)dst_cap;
    errno = ENOSYS;
    return 0uLL;
}

void ui_gpu_destroy(UiGpu *g) {
    (void)g;
}
#endif

#if UI_LINUX_HAS_TEXT
#include <math.h>
#include <string.h>

// Matches ui.engine.size_pt_to_milli (pkg/ui/gpu/abi.blood) for finite sizes and ft_size_milli (text_linux.c); invalid/non-finite sizes return 0.
static uint16_t ui_linux_size_milli(float size_pt) {
    if (!(size_pt > 0.0f) || !isfinite(size_pt)) return 0u;
    if (size_pt >= 1023.984375f) return 65535u;
    long long sm = llround((double)size_pt * 64.0);
    if (sm < 1) sm = 1;
    return (uint16_t)sm;
}

// Matches get_font (text_linux.c) quarter-pixel sizing from size_milli.
static uint32_t ui_linux_px_q4(uint16_t size_milli, float sc) {
    float pt = (float)size_milli / 64.0f;
    if (pt < 6.0f) pt = 6.0f;
    float q4 = roundf(pt * sc * 4.0f);
    return q4 < 24.0f ? 24u : (q4 > 65535.0f ? 65535u : (uint32_t)q4);
}

static uint64_t ui_measure_fnv1a(const uint8_t *bytes, size_t len) {
    uint64_t hv = 14695981039346656037uLL;
    for (size_t i = 0; i < len; i++) {
        hv = (hv ^ bytes[i]) * 1099511628211uLL;
    }
    return hv == 0uLL ? 1uLL : hv;
}

#define MEASURE_WIDTH_CAP       1024u
#define MEASURE_WIDTH_MAX_BYTES 96u
_Static_assert((MEASURE_WIDTH_CAP & (MEASURE_WIDTH_CAP - 1u)) == 0u, "MEASURE_WIDTH_CAP must be power of two");

typedef struct {
    uint64_t owner_id;
    uint64_t hash;
    float    width_pt;
    uint32_t px_q4;
    uint32_t scale_bits;
    uint16_t size_milli;
    uint8_t  face;
    uint8_t  len;
    bool     used;
    uint8_t  bytes[MEASURE_WIDTH_MAX_BYTES];
} MeasureWidthEntry;

static uint32_t ui_measure_scale_bits(float sc) {
    uint32_t bits = 0u;
    memcpy(&bits, &sc, sizeof(bits));
    return bits;
}

static uint64_t ui_measure_width_hash(
    uint64_t owner_id, const uint8_t *text, size_t text_len,
    uint32_t px_q4, uint32_t scale_bits, uint16_t size_milli, uint8_t face
) {
    uint64_t wh = ui_measure_fnv1a(text, text_len);
    wh = (wh ^ (uint64_t)text_len) * 1099511628211uLL;
    for (uint32_t b = 0u; b < 8u; b++) {
        wh = (wh ^ ((owner_id >> (b * 8u)) & 0xFFuLL)) * 1099511628211uLL;
    }
    for (uint32_t b = 0u; b < 4u; b++) {
        wh = (wh ^ (((uint64_t)px_q4 >> (b * 8u)) & 0xFFuLL)) * 1099511628211uLL;
    }
    for (uint32_t b = 0u; b < 4u; b++) {
        wh = (wh ^ (((uint64_t)scale_bits >> (b * 8u)) & 0xFFuLL)) * 1099511628211uLL;
    }
    wh = (wh ^ (uint64_t)(size_milli & 0xFFu)) * 1099511628211uLL;
    wh = (wh ^ (uint64_t)(size_milli >> 8u)) * 1099511628211uLL;
    wh = (wh ^ (uint64_t)face) * 1099511628211uLL;
    wh = (wh ^ (wh >> 30)) * 0xbf58476d1ce4e5b9uLL;
    wh = (wh ^ (wh >> 27)) * 0x94d049bb133111ebuLL;
    wh ^= wh >> 31;
    return wh == 0uLL ? 1uLL : wh;
}

static uint32_t ui_measure_width_slot(uint64_t wh) {
    return (uint32_t)(wh ^ (wh >> 32)) & (MEASURE_WIDTH_CAP - 1u);
}

static bool ui_measure_width_matches(
    const MeasureWidthEntry *we, uint64_t owner_id, uint64_t wh,
    uint32_t px_q4, uint32_t scale_bits, uint16_t size_milli, uint8_t face,
    const uint8_t *text, size_t text_len
) {
    if (text_len > MEASURE_WIDTH_MAX_BYTES || (!text && text_len > 0u)) return false;
    return we->used && we->owner_id == owner_id && we->hash == wh &&
           we->px_q4 == px_q4 && we->scale_bits == scale_bits &&
           we->size_milli == size_milli && we->face == face &&
           we->len == (uint8_t)text_len &&
           (text_len == 0u || memcmp(we->bytes, text, text_len) == 0);
}

static void ui_measure_width_store(
    MeasureWidthEntry *we, uint64_t owner_id, uint64_t wh, float width_pt,
    uint32_t px_q4, uint32_t scale_bits, uint16_t size_milli, uint8_t face,
    const uint8_t *text, size_t text_len
) {
    if (text_len > MEASURE_WIDTH_MAX_BYTES || (!text && text_len > 0u)) return;
    we->owner_id = owner_id;
    we->hash = wh;
    we->width_pt = width_pt;
    we->px_q4 = px_q4;
    we->scale_bits = scale_bits;
    we->size_milli = size_milli;
    we->face = face;
    we->len = (uint8_t)text_len;
    if (text_len > 0u) memcpy(we->bytes, text, text_len);
    we->used = true;
}

#if UI_LINUX_MEASURE_DIRECT_HB
UI_LINUX_DEP_LIB("harfbuzz");
UI_LINUX_DEP_LIB("fontconfig");
UI_LINUX_DEP_LIB("freetype");
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <fontconfig/fontconfig.h>
#include "fc_linux.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>
#include "hb_linux.h"

#define MEASURE_PATH_CAP  1024u
#define MEASURE_FONT_CAP  64u
#define MEASURE_REG_CAP   256u

typedef struct {
    char     path[MEASURE_PATH_CAP];
    uint64_t path_hash;
    int      face_ix;
    bool     set;
} MeasureFaceFile;

typedef struct {
    const UiText   *owner;
    uint64_t        id;
    uint8_t         face;
    bool            used;
    MeasureFaceFile file;
} MeasureRegFace;

typedef struct {
    char       path[MEASURE_PATH_CAP];
    uint64_t   path_hash;
    int        face_ix;
    uint32_t   px_q4;
    FT_Face    ft;
    hb_font_t *hb;
    uint64_t   last_use;
    bool       used;
} MeasureSizedFont;

typedef struct {
    bool              inited;
    bool              failed;
    FT_Library        ft;
    hb_buffer_t      *buf;
    MeasureFaceFile   sys_faces[UI_FACE_USER];
    MeasureFaceFile   fallback;
    MeasureRegFace    reg_faces[MEASURE_REG_CAP];
    MeasureSizedFont  fonts[MEASURE_FONT_CAP];
    uint64_t          clock;
    uint64_t          next_reg_id;
    MeasureWidthEntry widths[MEASURE_WIDTH_CAP];
} UiMeasureCtx;

static pthread_mutex_t g_measure_mu = PTHREAD_MUTEX_INITIALIZER;
static UiMeasureCtx    g_measure = { 0 };

static int ui_measure_fc_weight(uint32_t w) {
    if (w == UI_FACE_LIGHT) return FC_WEIGHT_LIGHT;
    return w == 0u ? FC_WEIGHT_REGULAR : (w == 1u ? FC_WEIGHT_MEDIUM : (w == 2u ? FC_WEIGHT_SEMIBOLD : FC_WEIGHT_BOLD));
}

static bool ui_measure_fc_find(const char *name, int weight, bool exact, MeasureFaceFile *out) {
    size_t n = 0u;
    if (!ui_fc_find_family(name, weight, exact,
                           out->path, sizeof(out->path), &out->face_ix, &n)) {
        return false;
    }
    out->path_hash = ui_measure_fnv1a((const uint8_t *)out->path, n);
    out->set = true;
    return true;
}

static bool ui_measure_resolve_spec(FT_Library ft, const char *name, size_t len, uint32_t weight, MeasureFaceFile *out) {
    memset(out, 0, sizeof(*out));
    if (memchr(name, '/', len) != NULL) {
        FT_Face probe = NULL;
        if (FT_New_Face(ft, name, 0, &probe) == 0) {
            FT_Done_Face(probe);
            if (len < sizeof(out->path)) {
                memcpy(out->path, name, len);
                out->path[len] = '\0';
                out->path_hash = ui_measure_fnv1a((const uint8_t *)out->path, len);
                out->face_ix = 0;
                out->set = true;
                return true;
            }
        }
        return false;
    }
    int fw = ui_measure_fc_weight(weight == UI_FACE_LIGHT ? UI_FACE_LIGHT : (weight > 3u ? 3u : weight));
    size_t n = 0u;
    if (ui_fc_resolve_name(name, fw, out->path, sizeof(out->path), &out->face_ix, &n)) {
        out->path_hash = ui_measure_fnv1a((const uint8_t *)out->path, n);
        out->set = true;
        return true;
    }
    return false;
}

static bool ui_measure_ensure_init_locked(void) {
    if (g_measure.inited) return !g_measure.failed;
    g_measure.inited = true;
    g_measure.buf = hb_buffer_create();
    if (!hb_buffer_allocation_successful(g_measure.buf) || FT_Init_FreeType(&g_measure.ft) != 0 || !FcInit()) {
        if (g_measure.buf) { hb_buffer_destroy(g_measure.buf); g_measure.buf = NULL; }
        if (g_measure.ft) { FT_Done_FreeType(g_measure.ft); g_measure.ft = NULL; }
        g_measure.failed = true;
        return false;
    }
    for (uint32_t w = 0; w < 4u; w++) {
        ui_measure_fc_find("sans-serif", ui_measure_fc_weight(w), false, &g_measure.sys_faces[w]);
    }
    ui_measure_fc_find("monospace", FC_WEIGHT_REGULAR, false, &g_measure.sys_faces[UI_FACE_MONO]);
    ui_measure_fc_find("sans-serif", FC_WEIGHT_LIGHT, false, &g_measure.sys_faces[UI_FACE_LIGHT]);
    ui_measure_fc_find("monospace", FC_WEIGHT_REGULAR, false, &g_measure.sys_faces[UI_FACE_TABULAR_MONO]);
    if (!ui_measure_fc_find("DejaVu Sans", FC_WEIGHT_REGULAR, true, &g_measure.fallback) &&
        !ui_measure_fc_find("Noto Sans", FC_WEIGHT_REGULAR, true, &g_measure.fallback)) {
        g_measure.fallback = g_measure.sys_faces[0];
    }
    if (!g_measure.sys_faces[0].set) {
        g_measure.failed = true;
        return false;
    }
    return true;
}

static MeasureSizedFont *ui_measure_get_sized_locked(const MeasureFaceFile *ff, uint32_t px_q4) {
    if (!ff || !ff->set) return NULL;
    uint32_t free_ix = MEASURE_FONT_CAP;
    uint32_t cold = MEASURE_FONT_CAP;
    for (uint32_t i = 0; i < MEASURE_FONT_CAP; i++) {
        MeasureSizedFont *e = &g_measure.fonts[i];
        if (e->used && e->px_q4 == px_q4 && e->face_ix == ff->face_ix &&
            e->path_hash == ff->path_hash && strcmp(e->path, ff->path) == 0) {
            e->last_use = ++g_measure.clock;
            return e;
        }
        if (!e->used) {
            if (free_ix == MEASURE_FONT_CAP) free_ix = i;
        } else if (cold == MEASURE_FONT_CAP || e->last_use < g_measure.fonts[cold].last_use) {
            cold = i;
        }
    }
    MeasureSizedFont *slot = &g_measure.fonts[free_ix < MEASURE_FONT_CAP ? free_ix : cold];
    if (slot->used) {
        if (slot->hb) hb_font_destroy(slot->hb);
        if (slot->ft) FT_Done_Face(slot->ft);
        memset(slot, 0, sizeof(*slot));
    }
    FT_Face ft_face = NULL;
    if (FT_New_Face(g_measure.ft, ff->path, ff->face_ix, &ft_face) != 0) return NULL;
    if (FT_Set_Char_Size(ft_face, 0, (FT_F26Dot6)(px_q4 * 16u), 72, 72) != 0) {
        bool selected = false;
        if (ft_face->num_fixed_sizes > 0 && ft_face->available_sizes) {
            int best = 0;
            double want_px = (double)px_q4 * 0.25;
            double best_diff = fabs((double)ft_face->available_sizes[0].height - want_px);
            for (int si = 1; si < ft_face->num_fixed_sizes; si++) {
                double d = fabs((double)ft_face->available_sizes[si].height - want_px);
                if (d < best_diff) { best_diff = d; best = si; }
            }
            selected = FT_Select_Size(ft_face, best) == 0;
        }
        if (!selected) {
            FT_Done_Face(ft_face);
            return NULL;
        }
    }
    hb_font_t *hb = hb_ft_font_create_referenced(ft_face);
    if (!hb) {
        FT_Done_Face(ft_face);
        return NULL;
    }
    memcpy(slot->path, ff->path, sizeof(slot->path));
    slot->path_hash = ff->path_hash;
    slot->face_ix = ff->face_ix;
    slot->px_q4 = px_q4;
    slot->ft = ft_face;
    slot->hb = hb;
    slot->last_use = ++g_measure.clock;
    slot->used = true;
    return slot;
}

static const MeasureRegFace *ui_measure_find_reg_locked(const UiText *t, uint8_t face) {
    for (uint32_t i = 0u; i < MEASURE_REG_CAP; i++) {
        if (g_measure.reg_faces[i].used &&
            g_measure.reg_faces[i].owner == t &&
            g_measure.reg_faces[i].face == face) {
            return &g_measure.reg_faces[i];
        }
    }
    return NULL;
}

#if UI_LINUX_HAS_WGPU
static void ui_measure_clear_widths_for_locked(MeasureWidthEntry *widths, uint64_t owner_id) {
    if (!widths || owner_id == 0uLL) return;
    for (uint32_t i = 0u; i < MEASURE_WIDTH_CAP; i++) {
        if (widths[i].used && widths[i].owner_id == owner_id) {
            widths[i].used = false;
        }
    }
}

static void ui_measure_note_face(const UiText *t, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight, bool registered) {
    if (!t || face < UI_FACE_USER || face >= UI_FACE_SLOTS) return;
    pthread_mutex_lock(&g_measure_mu);
    uint32_t slot = MEASURE_REG_CAP;
    uint32_t free_ix = MEASURE_REG_CAP;
    for (uint32_t i = 0; i < MEASURE_REG_CAP; i++) {
        if (g_measure.reg_faces[i].used && g_measure.reg_faces[i].owner == t && g_measure.reg_faces[i].face == (uint8_t)face) {
            slot = i;
            break;
        }
        if (!g_measure.reg_faces[i].used && free_ix == MEASURE_REG_CAP) free_ix = i;
    }
    if (slot < MEASURE_REG_CAP) {
        ui_measure_clear_widths_for_locked(g_measure.widths, g_measure.reg_faces[slot].id);
    }
    if (!registered || !spec || spec_len == 0 || spec_len >= MEASURE_PATH_CAP || memchr(spec, 0, (size_t)spec_len) != NULL) {
        if (slot < MEASURE_REG_CAP) memset(&g_measure.reg_faces[slot], 0, sizeof(g_measure.reg_faces[slot]));
        pthread_mutex_unlock(&g_measure_mu);
        return;
    }
    if (ui_measure_ensure_init_locked()) {
        char name[MEASURE_PATH_CAP];
        memcpy(name, spec, (size_t)spec_len);
        name[spec_len] = '\0';
        MeasureFaceFile ff;
        if (ui_measure_resolve_spec(g_measure.ft, name, (size_t)spec_len, weight, &ff)) {
            uint32_t dst_ix = slot < MEASURE_REG_CAP ? slot : free_ix;
            if (dst_ix < MEASURE_REG_CAP) {
                uint64_t id = ++g_measure.next_reg_id;
                if (id == 0uLL) id = ++g_measure.next_reg_id;
                g_measure.reg_faces[dst_ix].owner = t;
                g_measure.reg_faces[dst_ix].id = id;
                g_measure.reg_faces[dst_ix].face = (uint8_t)face;
                g_measure.reg_faces[dst_ix].used = true;
                g_measure.reg_faces[dst_ix].file = ff;
            }
        } else if (slot < MEASURE_REG_CAP) {
            memset(&g_measure.reg_faces[slot], 0, sizeof(g_measure.reg_faces[slot]));
        }
    }
    pthread_mutex_unlock(&g_measure_mu);
}

static void ui_measure_forget_text(const UiText *t) {
    if (!t) return;
    pthread_mutex_lock(&g_measure_mu);
    for (uint32_t i = 0; i < MEASURE_REG_CAP; i++) {
        if (g_measure.reg_faces[i].used && g_measure.reg_faces[i].owner == t) {
            ui_measure_clear_widths_for_locked(g_measure.widths, g_measure.reg_faces[i].id);
            memset(&g_measure.reg_faces[i], 0, sizeof(g_measure.reg_faces[i]));
        }
    }
    pthread_mutex_unlock(&g_measure_mu);
}
#endif

// Single-pass non-rasterizing HarfBuzz width measurement: never calls ui_text_shape or
// ui_text_begin_frame, so it never writes to or wipes the live glyph atlas.
float ui_text_measure(
    UiText *t, float scale, const uint8_t *text, uint64_t text_len,
    float size_pt, uint32_t weight, const uint8_t *family, uint64_t family_len
) {
    if (!t || !text || text_len == 0 || text_len > 1048576u || !isfinite(size_pt) || !(size_pt > 0.0f)) {
        return 0.0f;
    }
    float sc = (isfinite(scale) && scale >= 0.25f) ? scale : 1.0f;
    uint16_t size_milli = ui_linux_size_milli(size_pt);
    if (size_milli == 0u) return 0.0f;
    uint32_t px_q4 = ui_linux_px_q4(size_milli, sc);
    uint8_t face = (uint8_t)(weight < UI_FACE_SLOTS ? weight : 0u);
    bool custom_family = family != NULL && family_len > 0 && family_len < MEASURE_PATH_CAP &&
                         memchr(family, 0, (size_t)family_len) == NULL;

    uint32_t scale_bits = ui_measure_scale_bits(sc);
    uint64_t owner_id = 0uLL;
    uint64_t wh = 0uLL;
    uint32_t wslot = 0u;
    bool cacheable = !custom_family && text_len <= MEASURE_WIDTH_MAX_BYTES;

    pthread_mutex_lock(&g_measure_mu);
    const MeasureRegFace *reg = (!custom_family && face >= UI_FACE_USER)
        ? ui_measure_find_reg_locked(t, face) : NULL;
    if (cacheable) {
        // System faces and unregistered user faces resolve to shared sys_faces entries (id 0);
        // registered user faces carry a monotonic id on MeasureRegFace that changes on rebind.
        owner_id = reg ? reg->id : 0uLL;
        wh = ui_measure_width_hash(owner_id, text, (size_t)text_len, px_q4, scale_bits, size_milli, face);
        wslot = ui_measure_width_slot(wh);
        const MeasureWidthEntry *we = &g_measure.widths[wslot];
        if (ui_measure_width_matches(we, owner_id, wh, px_q4, scale_bits, size_milli, face, text, (size_t)text_len)) {
            float cached = we->width_pt;
            pthread_mutex_unlock(&g_measure_mu);
            return cached;
        }
    }
    if (!ui_measure_ensure_init_locked()) {
        pthread_mutex_unlock(&g_measure_mu);
        return 0.0f;
    }

    MeasureFaceFile custom_ff;
    const MeasureFaceFile *ff = NULL;
    if (custom_family) {
        char fname[MEASURE_PATH_CAP];
        memcpy(fname, family, (size_t)family_len);
        fname[family_len] = '\0';
        uint32_t cw = weight == UI_FACE_LIGHT ? UI_FACE_LIGHT : (weight <= 3u ? weight : 0u);
        if (ui_measure_resolve_spec(g_measure.ft, fname, (size_t)family_len, cw, &custom_ff)) {
            ff = &custom_ff;
        }
    }
    if (!ff) {
        if (face >= UI_FACE_USER) {
            if (custom_family) reg = ui_measure_find_reg_locked(t, face);
            if (reg) ff = &reg->file;
        } else if (g_measure.sys_faces[face].set) {
            ff = &g_measure.sys_faces[face];
        }
        if (!ff) ff = &g_measure.sys_faces[0];
    }

    MeasureSizedFont *fb = ui_measure_get_sized_locked(&g_measure.fallback, px_q4);
    MeasureSizedFont *f = ui_measure_get_sized_locked(ff, px_q4);
    if (!f) {
        pthread_mutex_unlock(&g_measure_mu);
        return 0.0f;
    }
    if (fb && (!fb->used || fb->px_q4 != px_q4 || fb->path_hash != g_measure.fallback.path_hash ||
               fb->face_ix != g_measure.fallback.face_ix || strcmp(fb->path, g_measure.fallback.path) != 0)) {
        fb = NULL;
    }
    if (fb == f) fb = NULL;

    ui_hb_shape_utf8(f->hb, f->ft, g_measure.buf, text, (uint32_t)text_len);
    unsigned int count = 0;
    const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(g_measure.buf, &count);
    const hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(g_measure.buf, &count);
    double w_px = 0.0;
    for (unsigned int i = 0; i < count; i++) {
        uint32_t cl = info[i].cluster;
        uint8_t ch = cl < text_len ? text[cl] : 0u;
        if (ch == '\t' || ch == '\r' || ch == '\n') {
            if (ch == '\t') {
                hb_font_t *shb = f->hb;
                hb_codepoint_t sg = 0;
                if (!hb_font_get_nominal_glyph(shb, ' ', &sg) && fb && fb->used) {
                    shb = fb->hb;
                    if (!hb_font_get_nominal_glyph(shb, ' ', &sg)) sg = 0;
                }
                if (sg != 0) w_px += (double)hb_font_get_glyph_h_advance(shb, sg) / 64.0;
            }
            continue;
        }
        if (info[i].codepoint == 0u && fb && fb->used) {
            FT_UInt fg = FT_Get_Char_Index(fb->ft, ui_utf8_scalar_at(text, (uint32_t)text_len, info[i].cluster));
            if (fg != 0u && FT_Load_Glyph(fb->ft, fg, FT_LOAD_DEFAULT | FT_LOAD_TARGET_LIGHT) == 0) {
                w_px += (double)fb->ft->glyph->advance.x / 64.0;
                continue;
            }
        }
        w_px += (double)pos[i].x_advance / 64.0;
    }
    float out_pt = w_px > 0.0 ? (float)(w_px / (double)sc) : 0.0f;
    if (cacheable) {
        ui_measure_width_store(
            &g_measure.widths[wslot], owner_id, wh, out_pt,
            px_q4, scale_bits, size_milli, face, text, (size_t)text_len
        );
    }
    pthread_mutex_unlock(&g_measure_mu);
    return out_pt;
}

#else
// Test-only headerless fallback compiled when -DUI_LINUX_HAS_TEXT=1 is forced without HarfBuzz/
// FreeType/Fontconfig headers (e.g. mock ui_text_shape outside-judge tests), or when
// -DUI_LINUX_MEASURE_DIRECT_HB=0 is explicitly defined. Real desktop builds always use the direct
// single-pass HarfBuzz measurer above.
//
// g_mock_widths and g_mock_owners are test-only, unsynchronized, and have no forget/rebind hook;
// callers reset them between test cases. This UI_MAX_WINDOWS-sized side table stays in
// wgpu_linux.c rather than on UiText so mock tests can pass fake or custom-defined UiText * handles
// without linking text_linux.c or touching ui_linux.h.
typedef struct {
    const UiText *owners[UI_MAX_WINDOWS];
    uint64_t      ids[UI_MAX_WINDOWS];
    uint32_t      next_slot;
    uint64_t      next_id;
} MeasureMockOwners;

static MeasureWidthEntry g_mock_widths[MEASURE_WIDTH_CAP] = { 0 };
static MeasureMockOwners g_mock_owners = { 0 };

static uint64_t ui_measure_mock_owner_id(MeasureMockOwners *tab, const UiText *t) {
    for (uint32_t i = 0u; i < UI_MAX_WINDOWS; i++) {
        if (tab->ids[i] != 0uLL && tab->owners[i] == t) return tab->ids[i];
    }
    uint32_t dst = tab->next_slot % UI_MAX_WINDOWS;
    tab->next_slot = (dst + 1u) % UI_MAX_WINDOWS;
    uint64_t id = ++tab->next_id;
    if (id == 0uLL) id = ++tab->next_id;
    tab->owners[dst] = t;
    tab->ids[dst] = id;
    return id;
}

static uint32_t ui_linux_utf8_scalars(const uint8_t *s, uint64_t len) {
    uint32_t n = 0;
    for (uint64_t i = 0; i < len; i++) {
        if ((s[i] & 0xC0u) != 0x80u) n++;
    }
    return n;
}

static bool ui_linux_measure_visible(
    UiText *t, float sc, uint8_t face, uint16_t size_milli,
    const uint8_t *s, uint32_t len, float *out_pt
) {
    // Clamp size_milli >= 384 (6.0 pt, matching text_linux.c's get_font floor) so box_h = 1.5 * real_pt
    // stays strictly below (size_milli / 64.0) * 2.2 even when caller passes size_pt <= 4.09 pt.
    uint16_t eff_sm = size_milli < 384u ? 384u : size_milli;
    float real_pt = (float)eff_sm / 64.0f;
    double need_w = (double)len * (double)real_pt * 2.0 + 512.0;
    float box_w = need_w > 1048576.0 ? 1048576.0f : (float)need_w;
    float box_h = real_pt * 1.5f;
    float q_pt = 0.25f / sc;
    double sum_lead = 0.0;
    double sum_trail = 0.0;
    for (uint32_t k = 0; k < 4u; k++) {
        TextRun tr;
        memset(&tr, 0, sizeof(tr));
        tr.rect = (blood_f32x4){ (float)k * q_pt, 0.0f, box_w, box_h };
        tr.byte_off = 0u;
        tr.byte_len = len;
        tr.size_milli = eff_sm;
        tr.rgba[3] = 255u;
        tr.face = face;
        tr.align = 0u;
        tr.loose = 1.0f;
        GlyphInst gi;
        memset(&gi, 0, sizeof(gi));
        ClipRect dummy_clip;
        uint32_t dummy_cn = 0u;
        uint32_t wrote = ui_text_shape(t, &tr, 1u, s, len, false, &gi, 0u, 1u, &dummy_clip, &dummy_cn, 1u, 0u);
        if (wrote == 0u && k == 0u) {
            ui_text_begin_frame(t);
            dummy_cn = 0u;
            wrote = ui_text_shape(t, &tr, 1u, s, len, false, &gi, 0u, 1u, &dummy_clip, &dummy_cn, 1u, 0u);
        }
        if (wrote == 0u) return false;
        sum_lead += (double)gi.pos[0];

        tr.align = 2u;
        GlyphInst gi_r;
        memset(&gi_r, 0, sizeof(gi_r));
        dummy_cn = 0u;
        if (ui_text_shape(t, &tr, 1u, s, len, false, &gi_r, 0u, 1u, &dummy_clip, &dummy_cn, 1u, 0u) == 0u) return false;
        sum_trail += (double)gi_r.pos[0];
    }
    double tw_px = (double)box_w * (double)sc - 0.25 * (sum_trail - sum_lead);
    double w_pt = tw_px / (double)sc;
    *out_pt = w_pt > 0.0 ? (float)w_pt : 0.0f;
    return true;
}

float ui_text_measure(
    UiText *t, float scale, const uint8_t *text, uint64_t text_len,
    float size_pt, uint32_t weight, const uint8_t *family, uint64_t family_len
) {
    if (!t || !text || text_len == 0 || text_len > 1048576u || !isfinite(size_pt) || !(size_pt > 0.0f)) {
        return 0.0f;
    }
    float sc = (isfinite(scale) && scale >= 0.25f) ? scale : 1.0f;
    uint16_t size_milli = ui_linux_size_milli(size_pt);
    if (size_milli == 0u) return 0.0f;
    if (size_milli < 384u) size_milli = 384u;
    uint8_t face = (uint8_t)(weight < UI_FACE_SLOTS ? weight : 0u);
    if (family && family_len == 9u && memcmp(family, "monospace", 9u) == 0) {
        face = UI_FACE_MONO;
    }
    uint32_t px_q4 = ui_linux_px_q4(size_milli, sc);
    uint32_t scale_bits = ui_measure_scale_bits(sc);
    uint64_t owner_id = 0uLL;
    uint64_t wh = 0uLL;
    uint32_t wslot = 0u;
    if (text_len <= MEASURE_WIDTH_MAX_BYTES) {
        // Assign per-UiText ids even for system faces (unlike the direct-HB path, which shares
        // 0uLL across windows) because mock ui_text_shape callbacks may customize system-face
        // widths per UiText instance.
        owner_id = ui_measure_mock_owner_id(&g_mock_owners, t);
        wh = ui_measure_width_hash(owner_id, text, (size_t)text_len, px_q4, scale_bits, size_milli, face);
        wslot = ui_measure_width_slot(wh);
        const MeasureWidthEntry *we = &g_mock_widths[wslot];
        if (ui_measure_width_matches(we, owner_id, wh, px_q4, scale_bits, size_milli, face, text, (size_t)text_len)) {
            return we->width_pt;
        }
    }
    float out_pt = 0.0f;
    if (!ui_linux_measure_visible(t, sc, face, size_milli, text, (uint32_t)text_len, &out_pt)) {
        static const uint8_t ii[2] = { 'I', 'I' };
        float w_ii = 0.0f;
        if (!ui_linux_measure_visible(t, sc, face, size_milli, ii, 2u, &w_ii)) return 0.0f;
        if (text_len <= 256u) {
            uint8_t bracket[260];
            bracket[0] = 'I';
            memcpy(bracket + 1, text, (size_t)text_len);
            bracket[text_len + 1] = 'I';
            float w_br = 0.0f;
            if (!ui_linux_measure_visible(t, sc, face, size_milli, bracket, (uint32_t)text_len + 2u, &w_br)) return 0.0f;
            out_pt = w_br > w_ii ? (w_br - w_ii) : 0.0f;
        } else {
            static const uint8_t isi[3] = { 'I', ' ', 'I' };
            float w_isi = 0.0f;
            if (!ui_linux_measure_visible(t, sc, face, size_milli, isi, 3u, &w_isi) || !(w_isi > w_ii)) return 0.0f;
            out_pt = (w_isi - w_ii) * (float)ui_linux_utf8_scalars(text, text_len);
        }
    }
    if (text_len <= MEASURE_WIDTH_MAX_BYTES) {
        ui_measure_width_store(
            &g_mock_widths[wslot], owner_id, wh, out_pt,
            px_q4, scale_bits, size_milli, face, text, (size_t)text_len
        );
    }
    return out_pt;
}
#endif
#else
#include <errno.h>

float ui_text_measure(
    UiText *t, float scale, const uint8_t *text, uint64_t text_len,
    float size_pt, uint32_t weight, const uint8_t *family, uint64_t family_len
) {
    (void)t; (void)scale; (void)text; (void)text_len;
    (void)size_pt; (void)weight; (void)family; (void)family_len;
    errno = ENOSYS;
    return 0.0f;
}
#endif

uint64_t ui_gpu_render(
    UiGpu *g,
    const QuadInst *quads, uint32_t quad_count,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    const StrokeInst *strokes, uint32_t stroke_count,
    const ImageInst *images, uint32_t image_count,
    const ClipRect *clips, uint32_t clip_count,
    float sidebar_w_pt
) {
    return ui_gpu_render_scene(g, NULL, 0, quads, quad_count, runs, run_count, text_bytes, text_len,
                               strokes, stroke_count, images, image_count, clips, clip_count, sidebar_w_pt);
}
