// Owned D3D12 renderer for ui on Windows (pkg/ui/win/d3d12_win.c):
// - 1 shared ID3D12Device across windows, selected via IDXGIFactory6::EnumAdapterByGpuPreference
//   (DXGI_GPU_PREFERENCE_MINIMUM_POWER) + IDXGIAdapter1::GetDesc1 before D3D12CreateDevice
//   (zero Optimus dGPU wakes), with clean EnumWarpAdapter fallback for headless CI.
// - Tightly bounded descriptor heaps: shader-visible SRV heap sized from MAX_IMAGES, 8-slot RTV heap,
//   2 static root-signature samplers (0 sampler heap).
// - Triple-buffered persistently mapped UPLOAD ring, 7 instanced scene PSOs
//   (quad, vibrancy, tri, glyph, glyph_ct, stroke, image) plus a DirectComposition premultiplied-alpha
//   resolve PSO from offline-compiled signed DXIL bytecode (0.0 ms startup compile, 0 startup
//   compiler DLLs). Optional async per-window HLSL reload lazily loads inbox d3dcompiler_47.dll
//   from System32 on first request and compiles paired vs_5_1/ps_5_1 DXBC overrides.
// - Odd-width BGRA readback respecting D3D12_TEXTURE_DATA_PITCH_ALIGNMENT (256), live windowed
//   readback/screenshot (direct from DComp scene target or transient replay on HWND), linear-space
//   unpremultiplied PNG export, and DXGI_ERROR_DEVICE_REMOVED recovery.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#include "ui_win.h"
#include "../ui_clips.h"
#include "shaders_dxil.inc"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Exact IID_IDXGIFactory6 from Windows SDK dxgi1_6.h (older Windows 10 SDKs such as
// 10.0.19041.0 may not export it from dxguid.lib).
static const GUID UI_IID_IDXGIFactory6 = {
    0xc1b6694fu, 0xff09u, 0x44a9u, { 0xb0u, 0x3cu, 0x77u, 0x90u, 0x0au, 0x0au, 0x1du, 0x17u }
};

#define RING_COUNT            3u
#define SWAPCHAIN_BUFFERS     3u
#define SWAPCHAIN_MAX_LATENCY 1u
#define FRAME_LATENCY_WAIT_MS  100u
#define FENCE_WAIT_TIMEOUT_MS  5000u
#define MAX_QUADS          4096u
#define MAX_GLYPHS         32768u
#define MAX_CLIPS          16384u
_Static_assert(MAX_CLIPS == UI_CLIP_CAP, "MAX_CLIPS must match ui_clips.h UI_CLIP_CAP");
#define MAX_STROKES        4096u
// Initial triangle/image capacities; each grows per ring slot up to its byte ceiling.
#define INITIAL_TRIS           4096u
#define MAX_TRI_INST_BYTES     (2048uLL * 1024uLL * 1024uLL)
#define INITIAL_IMAGE_INSTS    1024u
#define MAX_IMAGE_INST_BYTES   (2048uLL * 1024uLL * 1024uLL)
// Per-window CPU shadow-copy budget for re-uploading images[] across DXGI_ERROR_DEVICE_REMOVED.
#define MAX_IMAGE_SHADOW_BYTES (64uLL * 1024uLL * 1024uLL)
#define MAX_SHADER_SRC_BYTES   (8uLL << 20)
#define UI_D3DCOMPILE_OPT_L3   (1u << 15) // D3DCOMPILE_OPTIMIZATION_LEVEL3 (no WARNINGS_ARE_ERRORS)
#define MAX_IMAGES         UI_MAX_IMAGES
#define MAX_IMAGE_DIM      16384u
#define UPLOAD_ALLOC_COUNT 4u
#define UPLOAD_FLUSH_BYTES (8uLL * 1024uLL * 1024uLL)
#define UPLOAD_FLUSH_OPS   64u
#define FENCE_PENDING      UINT64_MAX

// Shader-visible SRV descriptor heap layout (0 sampler heap):
//   [0 .. 17]    : RING_COUNT(3) * 6 structured-buffer SRVs (t0..t5 per ring slot)
//   [18]         : glyph atlas R8_UNORM SRV (t6)
//   [19]         : dummy 1x1 transparent RGBA8 SRV (safe fallback for t7/t8)
//   [20 .. 20+SRV_TEX_POOL_CAP-1] : pooled image/external SRVs (t7), (MAX_IMAGES + UI_MAX_EXTERNAL) * 4 slots
//   [SRV_SLOT_TARGET]    : DComp scene target B8G8R8A8_UNORM SRV (t7, presentation resolve pass)
//   [SRV_SLOT_ATLAS_CT]  : lazy ClearType 3x1 glyph atlas R8G8B8A8_UNORM SRV (t8)
#define SRV_RING_STRIDE    6u
#define SRV_SLOT_ATLAS     (RING_COUNT * SRV_RING_STRIDE)
#define SRV_SLOT_DUMMY     (SRV_SLOT_ATLAS + 1u)
#define SRV_SLOT_TEX_POOL  (SRV_SLOT_DUMMY + 1u)
#define SRV_TEX_POOL_CAP   ((MAX_IMAGES + UI_MAX_EXTERNAL) * (RING_COUNT + 1u))
#define SRV_SLOT_TARGET    (SRV_SLOT_TEX_POOL + SRV_TEX_POOL_CAP)
#define SRV_SLOT_ATLAS_CT  (SRV_SLOT_TARGET + 1u)
#define SRV_HEAP_CAP       (SRV_SLOT_ATLAS_CT + 1u)
_Static_assert(SRV_SLOT_TEX_POOL > 0u, "SRV_SLOT_TEX_POOL must be nonzero");
#define RTV_HEAP_CAP       8u
#define RTV_SLOT_HEADLESS  3u

_Static_assert((MAX_GLYPHS % 32u) == 0u, "MAX_GLYPHS must be a multiple of 32 for glyph_ct_bits");

#ifndef FE_FONTSMOOTHINGCLEARTYPE
#define FE_FONTSMOOTHINGCLEARTYPE      0x0002u
#endif
#ifndef SPI_GETFONTSMOOTHING
#define SPI_GETFONTSMOOTHING            0x004Au
#endif
#ifndef SPI_GETFONTSMOOTHINGTYPE
#define SPI_GETFONTSMOOTHINGTYPE        0x200Au
#endif

typedef enum UiBlendMode {
    UI_BLEND_NONE = 0,
    UI_BLEND_PREMUL,
    UI_BLEND_VIBRANCY,
    UI_BLEND_CLEARTYPE,
} UiBlendMode;

enum {
    UI_PSO_QUAD = 0,
    UI_PSO_VIBRANCY,
    UI_PSO_TRI,
    UI_PSO_GLYPH,
    UI_PSO_STROKE,
    UI_PSO_IMAGE,
    UI_PSO_GLYPH_CT,
    UI_PSO_COUNT
};

enum {
    UI_SH_QUAD_VS = 0,
    UI_SH_QUAD_FS,
    UI_SH_VIBRANCY_FS,
    UI_SH_TRI_VS,
    UI_SH_TRI_FS,
    UI_SH_GLYPH_VS,
    UI_SH_GLYPH_FS,
    UI_SH_STROKE_VS,
    UI_SH_STROKE_FS,
    UI_SH_IMAGE_VS,
    UI_SH_IMAGE_FS,
    UI_SH_GLYPH_CT_VS,
    UI_SH_GLYPH_CT_FS,
    UI_SH_COUNT
};

typedef struct UiShaderBlobs {
    ID3DBlob *b[UI_SH_COUNT];
} UiShaderBlobs;

typedef struct UiPsoSet {
    ID3D12PipelineState *pso[UI_PSO_COUNT];
    bool                 owned[UI_PSO_COUNT];
} UiPsoSet;

// 1280 = lcm(256, 80, 64, 32, 16), so every CBV address and StructuredBuffer FirstElement is exact.
#define RING_ALIGN         1280uLL

#define COM_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

static uint64_t align_up(uint64_t v, uint64_t a) {
    return (v + a - 1uLL) & ~(a - 1uLL);
}

static uint64_t align_up_sat(uint64_t v, uint64_t a) {
    if (v > UINT64_MAX - (a - 1uLL)) return UINT64_MAX;
    return align_up(v, a);
}

static uint64_t align_up_any(uint64_t v, uint64_t a) {
    uint64_t rem = v % a;
    return rem == 0uLL ? v : (v + (a - rem));
}

static uint64_t now_us(void) {
    static volatile LONG64 s_freq = 0;
    LONG64 fq = InterlockedCompareExchange64(&s_freq, 0, 0);
    if (fq <= 0) {
        LARGE_INTEGER freq = { 0 };
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            fq = freq.QuadPart;
            (void)InterlockedCompareExchange64(&s_freq, fq, 0);
        }
    }
    LARGE_INTEGER ctr = { 0 };
    if (fq <= 0 || !QueryPerformanceCounter(&ctr) || ctr.QuadPart <= 0) {
        return (uint64_t)GetTickCount64() * 1000uLL;
    }
    uint64_t ticks = (uint64_t)ctr.QuadPart;
    uint64_t f = (uint64_t)fq;
    return (ticks / f) * 1000000uLL + ((ticks % f) * 1000000uLL) / f;
}

// -----------------------------------------------------------------------------
// Process-wide refcounted generation-based ID3D12Device + Root Signature + PSOs
// -----------------------------------------------------------------------------
typedef struct UiWinShared {
    IDXGIFactory6       *factory;
    ID3D12Device        *device;
    ID3D12CommandQueue  *queue;
    ID3D12RootSignature *root_sig;
    ID3D12PipelineState *quad_pso;
    ID3D12PipelineState *vibrancy_pso;
    ID3D12PipelineState *tri_pso;
    ID3D12PipelineState *glyph_pso;
    ID3D12PipelineState *glyph_ct_pso;
    ID3D12PipelineState *stroke_pso;
    ID3D12PipelineState *image_pso;
    ID3D12PipelineState *dcomp_pso;
    bool                 is_warp;
    uint32_t             ref_count;  // Live UiGpu / worker owners; guarded by g_dev_lock
    uint64_t             generation; // Monotonic generation ID (> 0)
} UiWinShared;

static SRWLOCK      g_dev_lock = SRWLOCK_INIT;
static UiWinShared *g_current[2] = { NULL, NULL }; // [0] = default (min-power HW -> WARP), [1] = forced WARP
static uint64_t     g_next_gen[2] = { 1uLL, 1uLL };
static bool         g_debug_layer_init = false;
static bool         g_debug_layer_on = false;

// Process-wide ClearType enablement (SPI_GETFONTSMOOTHING{,TYPE} + BLOOD_UI_CLEARTYPE) and
// generation counter invalidating each UiGpu's cached per-monitor DirectWrite rendering params.
typedef struct UiClearTypeCfg {
    bool              os_enabled;
    int               env_mode; // -1 = unset, 0 = force off, 1 = force on (including headless)
    uint64_t          gen;
#ifdef UI_WIN_TEST
    bool              test_override;
    bool              test_enabled;
    UiClearTypeParams test_params;
#endif
} UiClearTypeCfg;

static SRWLOCK        g_ct_lock = SRWLOCK_INIT;
static UiClearTypeCfg g_ct_cfg = { .env_mode = -1, .gen = 1uLL };

// Packs DirectWrite ClearType params into DrawCB.draw_pad (matches glyph_ct_fs in shaders.hlsl):
//   bits  0..11: gamma * 1000 (1000..3000; <= 0 / non-finite -> 1800)
//   bits 12..19: enhanced_contrast * 64 (0..255, i.e. 0.0..3.984; 0.5 -> 32 exact)
//   bits 20..27: cleartype_level * 255 (0..255, i.e. 0.0..1.0)
//   bit  28    : BGR subpixel order
static uint32_t pack_ct_params(const UiClearTypeParams *p) {
    float g = (p && isfinite(p->gamma) && p->gamma > 0.0f) ? p->gamma : 1.8f;
    if (g < 1.0f) g = 1.0f;
    if (g > 3.0f) g = 3.0f;
    uint32_t gm = (uint32_t)lroundf(g * 1000.0f);

    float ec = (p && isfinite(p->enhanced_contrast) && p->enhanced_contrast > 0.0f)
        ? p->enhanced_contrast : 0.0f;
    if (ec > (255.0f / 64.0f)) ec = 255.0f / 64.0f;
    uint32_t ec_q6 = (uint32_t)lroundf(ec * 64.0f);

    float ctl = (p && isfinite(p->cleartype_level)) ? p->cleartype_level : 1.0f;
    if (ctl < 0.0f) ctl = 0.0f;
    if (ctl > 1.0f) ctl = 1.0f;
    uint32_t ctl_u8 = (uint32_t)lroundf(ctl * 255.0f);

    uint32_t bgr = (p && p->bgr) ? (1u << 28u) : 0u;
    return (gm & 0xFFFu) | ((ec_q6 & 0xFFu) << 12u) | ((ctl_u8 & 0xFFu) << 20u) | bgr;
}

// Bit 29 of DrawCB.draw_pad tells glyph_fs to emit sRGB-space alpha (for non-opaque-backed glyphs
// on DirectComposition, where dcomp_fs outputs gamma-premultiplied bytes for DWM to composite)
// instead of a linear-light *_SRGB blend factor.
#define UI_GRAY_SRGB_ALPHA_BIT (1u << 29u)

static uint32_t pack_gray_params(const UiClearTypeParams *p) {
    float g = (p && isfinite(p->gamma) && p->gamma > 0.0f) ? p->gamma : 1.8f;
    if (g < 1.0f) g = 1.0f;
    if (g > 3.0f) g = 3.0f;
    uint32_t gm = (uint32_t)lroundf(g * 1000.0f);

    float ec = (p && isfinite(p->grayscale_enhanced_contrast) && p->grayscale_enhanced_contrast >= 0.0f)
        ? p->grayscale_enhanced_contrast : 1.0f;
    if (ec > (255.0f / 64.0f)) ec = 255.0f / 64.0f;
    uint32_t ec_q6 = (uint32_t)lroundf(ec * 64.0f);

    return (gm & 0xFFFu) | ((ec_q6 & 0xFFu) << 12u);
}

void ui_gpu_refresh_cleartype(void) {
    BOOL fs = FALSE;
    UINT fst = 0u;
    bool got_fs = SystemParametersInfoW(SPI_GETFONTSMOOTHING, 0u, &fs, 0u) != FALSE;
    bool got_fst = SystemParametersInfoW(SPI_GETFONTSMOOTHINGTYPE, 0u, &fst, 0u) != FALSE;
    char buf[8];
    DWORD en = GetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", buf, (DWORD)sizeof(buf));
    int env_mode = -1;
    if (en == 1u && buf[0] == '0') env_mode = 0;
    else if (en == 1u && buf[0] == '1') env_mode = 1;

    AcquireSRWLockExclusive(&g_ct_lock);
    g_ct_cfg.os_enabled = got_fs && got_fst && (fs != FALSE) && (fst == FE_FONTSMOOTHINGCLEARTYPE);
    g_ct_cfg.env_mode = env_mode;
    g_ct_cfg.gen++;
    if (g_ct_cfg.gen == 0uLL) g_ct_cfg.gen = 1uLL;
    ReleaseSRWLockExclusive(&g_ct_lock);
}

static bool ct_read_cfg(
    bool *out_os_en, int *out_env_mode, uint64_t *out_gen, UiClearTypeParams *out_override
) {
    AcquireSRWLockShared(&g_ct_lock);
    bool os_en = g_ct_cfg.os_enabled;
    int env_mode = g_ct_cfg.env_mode;
    uint64_t gen = g_ct_cfg.gen;
    bool overridden = false;
#ifdef UI_WIN_TEST
    if (g_ct_cfg.test_override) {
        os_en = g_ct_cfg.test_enabled;
        *out_override = g_ct_cfg.test_params;
        overridden = true;
    }
#else
    (void)out_override;
#endif
    ReleaseSRWLockShared(&g_ct_lock);
    *out_os_en = os_en;
    *out_env_mode = env_mode;
    *out_gen = gen;
    return overridden;
}

static void shared_destroy(UiWinShared *s) {
    if (!s) return;
    COM_RELEASE(s->dcomp_pso);
    COM_RELEASE(s->image_pso);
    COM_RELEASE(s->stroke_pso);
    COM_RELEASE(s->glyph_ct_pso);
    COM_RELEASE(s->glyph_pso);
    COM_RELEASE(s->tri_pso);
    COM_RELEASE(s->vibrancy_pso);
    COM_RELEASE(s->quad_pso);
    COM_RELEASE(s->root_sig);
    COM_RELEASE(s->queue);
    COM_RELEASE(s->device);
    COM_RELEASE(s->factory);
    free(s);
}

static ID3D12PipelineState *make_pso_ex(
    ID3D12Device *dev, ID3D12RootSignature *rs,
    const uint8_t *vs, size_t vs_len,
    const uint8_t *ps, size_t ps_len,
    DXGI_FORMAT rtv_fmt, UiBlendMode blend,
    bool log_err, HRESULT *out_hr
) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d;
    memset(&d, 0, sizeof(d));
    d.pRootSignature = rs;
    d.VS = (D3D12_SHADER_BYTECODE){ .pShaderBytecode = vs, .BytecodeLength = vs_len };
    d.PS = (D3D12_SHADER_BYTECODE){ .pShaderBytecode = ps, .BytecodeLength = ps_len };
    d.BlendState.AlphaToCoverageEnable = FALSE;
    d.BlendState.IndependentBlendEnable = FALSE;
    D3D12_RENDER_TARGET_BLEND_DESC *rt = &d.BlendState.RenderTarget[0];
    rt->BlendEnable = (blend != UI_BLEND_NONE) ? TRUE : FALSE;
    rt->LogicOpEnable = FALSE;
    if (blend == UI_BLEND_CLEARTYPE) {
        // Dual-source per-channel subpixel blend; preserves opaque dst.a == 1.0 bit-exact.
        rt->SrcBlend = D3D12_BLEND_ONE;
        rt->DestBlend = D3D12_BLEND_INV_SRC1_COLOR;
        rt->SrcBlendAlpha = D3D12_BLEND_ZERO;
        rt->DestBlendAlpha = D3D12_BLEND_ONE;
    } else if (blend == UI_BLEND_VIBRANCY) {
        rt->SrcBlend = D3D12_BLEND_ZERO;
        rt->DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        rt->SrcBlendAlpha = D3D12_BLEND_ZERO;
        rt->DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    } else {
        rt->SrcBlend = D3D12_BLEND_ONE;
        rt->DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
        rt->SrcBlendAlpha = D3D12_BLEND_ONE;
        rt->DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    }
    rt->BlendOp = D3D12_BLEND_OP_ADD;
    rt->BlendOpAlpha = D3D12_BLEND_OP_ADD;
    rt->LogicOp = D3D12_LOGIC_OP_NOOP;
    rt->RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

    d.SampleMask = UINT_MAX;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.FrontCounterClockwise = FALSE;
    d.RasterizerState.DepthClipEnable = FALSE;
    d.RasterizerState.MultisampleEnable = FALSE;
    d.RasterizerState.AntialiasedLineEnable = FALSE;
    d.DepthStencilState.DepthEnable = FALSE;
    d.DepthStencilState.StencilEnable = FALSE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1u;
    d.RTVFormats[0] = rtv_fmt;
    d.SampleDesc.Count = 1u;
    d.SampleDesc.Quality = 0u;

    ID3D12PipelineState *pso = NULL;
    HRESULT hr = ID3D12Device_CreateGraphicsPipelineState(dev, &d, &IID_ID3D12PipelineState, (void **)&pso);
    if (out_hr) *out_hr = hr;
    if (FAILED(hr)) {
        if (log_err) {
            fprintf(stderr, "ui d3d12: CreateGraphicsPipelineState failed (0x%08lx)\n", (unsigned long)hr);
        }
        return NULL;
    }
    return pso;
}

static ID3D12PipelineState *make_pso(
    ID3D12Device *dev, ID3D12RootSignature *rs,
    const uint8_t *vs, size_t vs_len,
    const uint8_t *ps, size_t ps_len,
    UiBlendMode blend
) {
    return make_pso_ex(
        dev, rs, vs, vs_len, ps, ps_len,
        DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, blend, true, NULL
    );
}

static bool shared_create_pipelines(UiWinShared *s) {
    D3D12_DESCRIPTOR_RANGE range_bufs = {
        .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
        .NumDescriptors = 6u,
        .BaseShaderRegister = 0u, // t0..t5
        .RegisterSpace = 0u,
        .OffsetInDescriptorsFromTableStart = 0u,
    };
    D3D12_DESCRIPTOR_RANGE range_atlas = {
        .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
        .NumDescriptors = 1u,
        .BaseShaderRegister = 6u, // t6
        .RegisterSpace = 0u,
        .OffsetInDescriptorsFromTableStart = 0u,
    };
    D3D12_DESCRIPTOR_RANGE range_img = {
        .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
        .NumDescriptors = 1u,
        .BaseShaderRegister = 7u, // t7
        .RegisterSpace = 0u,
        .OffsetInDescriptorsFromTableStart = 0u,
    };
    D3D12_DESCRIPTOR_RANGE range_atlas_ct = {
        .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
        .NumDescriptors = 1u,
        .BaseShaderRegister = 8u, // t8
        .RegisterSpace = 0u,
        .OffsetInDescriptorsFromTableStart = 0u,
    };

    D3D12_ROOT_PARAMETER params[6];
    memset(params, 0, sizeof(params));
    // [0] Root constants b1: base_instance, clip_count, image_flags, draw_pad (ClearType params).
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 1u;
    params[0].Constants.RegisterSpace = 0u;
    params[0].Constants.Num32BitValues = 4u;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    // [1] Root CBV b0: FrameUniforms.
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor.ShaderRegister = 0u;
    params[1].Descriptor.RegisterSpace = 0u;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    // [2] Structured buffers table t0..t5 (per ring slot).
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1u;
    params[2].DescriptorTable.pDescriptorRanges = &range_bufs;
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    // [3] Glyph atlas SRV t6.
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[3].DescriptorTable.NumDescriptorRanges = 1u;
    params[3].DescriptorTable.pDescriptorRanges = &range_atlas;
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    // [4] Image texture SRV t7.
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[4].DescriptorTable.NumDescriptorRanges = 1u;
    params[4].DescriptorTable.pDescriptorRanges = &range_img;
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    // [5] Companion ClearType 3x1 glyph atlas SRV t8 (bound to dummy_tex until allocated).
    params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[5].DescriptorTable.NumDescriptorRanges = 1u;
    params[5].DescriptorTable.pDescriptorRanges = &range_atlas_ct;
    params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    // 2 static samplers baked into root signature -> 0 sampler descriptor heap.
    D3D12_STATIC_SAMPLER_DESC samps[2];
    memset(samps, 0, sizeof(samps));
    // s0: nearest-neighbor clamp for crisp glyph atlas texels.
    samps[0].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samps[0].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samps[0].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samps[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samps[0].ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samps[0].MaxLOD = D3D12_FLOAT32_MAX;
    samps[0].ShaderRegister = 0u;
    samps[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    // s1: bilinear clamp for images.
    samps[1] = samps[0];
    samps[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samps[1].ShaderRegister = 1u;

    D3D12_ROOT_SIGNATURE_DESC rsd = {
        .NumParameters = 6u,
        .pParameters = params,
        .NumStaticSamplers = 2u,
        .pStaticSamplers = samps,
        .Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE,
    };
    ID3DBlob *blob = NULL, *err = NULL;
    HRESULT hr = D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
    if (FAILED(hr) || !blob) {
        if (err) {
            fprintf(stderr, "ui d3d12: root sig error: %s\n", (const char *)ID3D10Blob_GetBufferPointer(err));
            COM_RELEASE(err);
        }
        COM_RELEASE(blob);
        return false;
    }
    COM_RELEASE(err);
    hr = ID3D12Device_CreateRootSignature(
        s->device, 0u, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
        &IID_ID3D12RootSignature, (void **)&s->root_sig
    );
    COM_RELEASE(blob);
    if (FAILED(hr) || !s->root_sig) return false;

    s->quad_pso     = make_pso(s->device, s->root_sig, ui_dxil_quad_vs, sizeof(ui_dxil_quad_vs), ui_dxil_quad_fs, sizeof(ui_dxil_quad_fs), UI_BLEND_PREMUL);
    s->vibrancy_pso = make_pso(s->device, s->root_sig, ui_dxil_quad_vs, sizeof(ui_dxil_quad_vs), ui_dxil_vibrancy_fs, sizeof(ui_dxil_vibrancy_fs), UI_BLEND_VIBRANCY);
    s->tri_pso      = make_pso(s->device, s->root_sig, ui_dxil_tri_vs, sizeof(ui_dxil_tri_vs), ui_dxil_tri_fs, sizeof(ui_dxil_tri_fs), UI_BLEND_PREMUL);
    s->glyph_pso    = make_pso(s->device, s->root_sig, ui_dxil_glyph_vs, sizeof(ui_dxil_glyph_vs), ui_dxil_glyph_fs, sizeof(ui_dxil_glyph_fs), UI_BLEND_PREMUL);
    s->glyph_ct_pso = make_pso(s->device, s->root_sig, ui_dxil_glyph_ct_vs, sizeof(ui_dxil_glyph_ct_vs), ui_dxil_glyph_ct_fs, sizeof(ui_dxil_glyph_ct_fs), UI_BLEND_CLEARTYPE);
    s->stroke_pso   = make_pso(s->device, s->root_sig, ui_dxil_stroke_vs, sizeof(ui_dxil_stroke_vs), ui_dxil_stroke_fs, sizeof(ui_dxil_stroke_fs), UI_BLEND_PREMUL);
    s->image_pso    = make_pso(s->device, s->root_sig, ui_dxil_image_vs, sizeof(ui_dxil_image_vs), ui_dxil_image_fs, sizeof(ui_dxil_image_fs), UI_BLEND_PREMUL);
    s->dcomp_pso    = make_pso_ex(
        s->device, s->root_sig,
        ui_dxil_dcomp_vs, sizeof(ui_dxil_dcomp_vs),
        ui_dxil_dcomp_fs, sizeof(ui_dxil_dcomp_fs),
        DXGI_FORMAT_B8G8R8A8_UNORM, UI_BLEND_NONE, true, NULL
    );
    return s->quad_pso && s->vibrancy_pso && s->tri_pso && s->glyph_pso && s->glyph_ct_pso &&
           s->stroke_pso && s->image_pso && s->dcomp_pso;
}

static bool env_is_one(const char *name) {
    char buf[8];
    DWORD n = GetEnvironmentVariableA(name, buf, (DWORD)sizeof(buf));
    return n == 1u && buf[0] == '1';
}

static UiWinShared *shared_create_new(bool prefer_warp, uint64_t generation) {
    UiWinShared *s = calloc(1u, sizeof(UiWinShared));
    if (!s) return NULL;
    s->generation = generation;
    s->ref_count = 1u;
    // EnableDebugLayer is process-global and must only be called ONCE (calling it while another
    // ID3D12Device is live triggers device removal in D3D12 SDK Layers).
    if (!g_debug_layer_init) {
        g_debug_layer_init = true;
        if (env_is_one("BLOOD_UI_D3D12_DEBUG")) {
            ID3D12Debug *dbg = NULL;
            if (SUCCEEDED(D3D12GetDebugInterface(&IID_ID3D12Debug, (void **)&dbg)) && dbg) {
                ID3D12Debug_EnableDebugLayer(dbg);
                COM_RELEASE(dbg);
                g_debug_layer_on = true;
            }
        }
    }
    UINT dxgi_flags = g_debug_layer_on ? DXGI_CREATE_FACTORY_DEBUG : 0u;
    if (env_is_one("BLOOD_UI_FORCE_WARP")) prefer_warp = true;

    HRESULT hr = CreateDXGIFactory2(dxgi_flags, &UI_IID_IDXGIFactory6, (void **)&s->factory);
    if (FAILED(hr) || !s->factory) {
        if (dxgi_flags != 0u) {
            hr = CreateDXGIFactory2(0u, &UI_IID_IDXGIFactory6, (void **)&s->factory);
        }
        if (FAILED(hr) || !s->factory) {
            shared_destroy(s);
            return NULL;
        }
    }

    s->is_warp = false;
    if (!prefer_warp) {
        // Select minimum-power adapter and inspect GetDesc1 BEFORE D3D12CreateDevice so Optimus
        // dGPUs are never woken by enumeration or device creation.
        for (UINT idx = 0u;; idx++) {
            IDXGIAdapter1 *adapter = NULL;
            hr = IDXGIFactory6_EnumAdapterByGpuPreference(
                s->factory, idx, DXGI_GPU_PREFERENCE_MINIMUM_POWER,
                &IID_IDXGIAdapter1, (void **)&adapter
            );
            if (hr == DXGI_ERROR_NOT_FOUND || FAILED(hr) || !adapter) break;
            DXGI_ADAPTER_DESC1 desc;
            memset(&desc, 0, sizeof(desc));
            HRESULT hd = IDXGIAdapter1_GetDesc1(adapter, &desc);
            // Skip Microsoft Basic Render Driver (0x1414:0x008c) even when Windows omits
            // DXGI_ADAPTER_FLAG_SOFTWARE on a display-only primary proxy (whose ResizeBuffers
            // leaks 6 Event handles per resize), falling through to EnumWarpAdapter.
            bool is_basic_render = (desc.VendorId == 0x1414u && desc.DeviceId == 0x008cu);
            bool skip = FAILED(hd) || ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0u) || is_basic_render;
            if (!skip) {
                hr = D3D12CreateDevice((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&s->device);
                if (SUCCEEDED(hr) && s->device) {
                    COM_RELEASE(adapter);
                    break;
                }
                COM_RELEASE(s->device);
            }
            COM_RELEASE(adapter);
        }
    }

    if (!s->device) {
        // Headless CI / software fallback: WARP adapter via IDXGIFactory4::EnumWarpAdapter.
        IDXGIAdapter1 *warp = NULL;
        hr = IDXGIFactory6_EnumWarpAdapter(s->factory, &IID_IDXGIAdapter1, (void **)&warp);
        if (SUCCEEDED(hr) && warp) {
            hr = D3D12CreateDevice((IUnknown *)warp, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&s->device);
            COM_RELEASE(warp);
        }
        if (FAILED(hr) || !s->device) {
            shared_destroy(s);
            return NULL;
        }
        s->is_warp = true;
    }

    D3D12_COMMAND_QUEUE_DESC qd = {
        .Type = D3D12_COMMAND_LIST_TYPE_DIRECT,
        .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
        .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
        .NodeMask = 0u,
    };
    hr = ID3D12Device_CreateCommandQueue(s->device, &qd, &IID_ID3D12CommandQueue, (void **)&s->queue);
    if (FAILED(hr) || !s->queue || !shared_create_pipelines(s)) {
        shared_destroy(s);
        return NULL;
    }
    return s;
}

static UiWinShared *shared_acquire(bool prefer_warp) {
    uint32_t idx = prefer_warp ? 1u : 0u;
    AcquireSRWLockExclusive(&g_dev_lock);
    UiWinShared *s = g_current[idx];
    if (!s) {
        uint64_t gen = g_next_gen[idx]++;
        s = shared_create_new(prefer_warp, gen);
        if (!s) {
            ReleaseSRWLockExclusive(&g_dev_lock);
            return NULL;
        }
        g_current[idx] = s;
    } else {
        s->ref_count++;
    }
    ReleaseSRWLockExclusive(&g_dev_lock);
    return s;
}

// Atomically acquires a shared generation strictly newer than 'stale_gen' (reusing one another
// window already created, or allocating a brand-new UiWinShared without mutating the old one).
static UiWinShared *shared_acquire_next(uint64_t stale_gen, bool prefer_warp) {
    uint32_t idx = prefer_warp ? 1u : 0u;
    AcquireSRWLockExclusive(&g_dev_lock);
    UiWinShared *cur = g_current[idx];
    if (cur && cur->generation > stale_gen) {
        cur->ref_count++;
        ReleaseSRWLockExclusive(&g_dev_lock);
        return cur;
    }
    uint64_t gen = g_next_gen[idx]++;
    UiWinShared *fresh = shared_create_new(prefer_warp, gen);
    if (fresh) {
        g_current[idx] = fresh;
    } else if (cur && cur->generation == stale_gen) {
        // Clear dead current slot so subsequent retry attempts allocate cleanly.
        g_current[idx] = NULL;
    }
    ReleaseSRWLockExclusive(&g_dev_lock);
    return fresh;
}

static bool shared_has_newer_gen(uint64_t dev_gen, bool prefer_warp) {
    uint32_t idx = prefer_warp ? 1u : 0u;
    AcquireSRWLockShared(&g_dev_lock);
    bool newer = g_current[idx] && g_current[idx]->generation > dev_gen;
    ReleaseSRWLockShared(&g_dev_lock);
    return newer;
}

// Lock order: UiGpu.pso_mu -> g_dev_lock (never acquire pso_mu while holding g_dev_lock).
static void shared_retain(UiWinShared *s) {
    if (!s) return;
    AcquireSRWLockExclusive(&g_dev_lock);
    s->ref_count++;
    ReleaseSRWLockExclusive(&g_dev_lock);
}

static void shared_release(UiWinShared *s, bool prefer_warp) {
    if (!s) return;
    uint32_t idx = prefer_warp ? 1u : 0u;
    bool destroy_now = false;
    AcquireSRWLockExclusive(&g_dev_lock);
    if (s->ref_count > 0u) s->ref_count--;
    if (s->ref_count == 0u) {
        if (g_current[idx] == s) g_current[idx] = NULL;
        destroy_now = true;
    }
    ReleaseSRWLockExclusive(&g_dev_lock);
    if (destroy_now) {
        shared_destroy(s);
    }
}

// -----------------------------------------------------------------------------
// Per-window D3D12 Renderer State
// -----------------------------------------------------------------------------
typedef struct TexSlot {
    ID3D12Resource *tex;
    uint8_t        *shadow;       // Optional tight RGBA8 CPU copy for TDR re-upload (images[] only)
    size_t          shadow_bytes;
    uint32_t        w;
    uint32_t        h;
    uint32_t        srv_slot;
    uint64_t        upload_batch_id;
    uint64_t        upload_fence;
    uint64_t        draw_fence;
    bool            premul;
} TexSlot;

typedef enum UploadState {
    UPLOAD_IDLE      = 0,
    UPLOAD_RECORDING = 1,
} UploadState;

typedef struct RetiredRes {
    ID3D12Resource *res;
    uint64_t        fence;
} RetiredRes;

typedef struct RetiredSrv {
    uint32_t slot;
    uint64_t fence;
} RetiredSrv;

typedef struct UiGlyphBand {
    uint32_t band;
    uint32_t first;
    uint32_t count;
} UiGlyphBand;

// Metadata for replaying the most recently submitted ring slot into a transient offscreen target
// (live HWND readback/screenshot, or readback after an async shader reload swaps PSOs).
// Compact per-frame quad record for the CPU ClearType opaque-backing containment gate.
typedef struct UiCtQuad {
    float    x0, y0, x1, y1;     // Quad rect (opaque) or clipped outer AABB (kind != 0 occluder)
    float    r[4];               // Corner radii (TL, TR, BR, BL), clamped to min(w, h) * 0.5
    float    cx0, cy0, cx1, cy1; // Clip rect (valid iff has_clip)
    float    cr[4];              // Clip corner radii (unclamped, matching clip_coverage)
    uint32_t q_idx;              // Index in g->quads (draw order)
    bool     opaque;             // true = opaque kind == 0; false = kind != 0 occluder
    bool     has_clip;
} UiCtQuad;

typedef struct UiLastFrame {
    bool        valid;
    bool        theme_light;
    bool        ct_ready;
    bool        bg_opaque;
    uint32_t    ct_params;
    uint32_t    gray_params;
    uint32_t    ri;
    uint32_t    clip_cnt;
    uint32_t    base_max_band;
    uint32_t    ov_max_band;
    uint32_t    base_mask[UI_BAND_MASK_WORDS];
    uint32_t    ov_mask[UI_BAND_MASK_WORDS];
    uint32_t    base_q, ov_q;
    uint32_t    base_t, ov_t;
    uint32_t    base_i, ov_i;
    uint32_t    base_s, ov_s;
    uint32_t    base_g, ov_g;
    uint32_t    base_ig, ov_ig;
    uint32_t    base_s_band_n, ov_s_band_n;
    uint32_t    base_g_band_n, ov_g_band_n;
    uint32_t    base_ig_band_n, ov_ig_band_n;
    UiGlyphBand base_s_bands[UI_MAX_DRAW_BAND + 1u];
    UiGlyphBand ov_s_bands[UI_MAX_DRAW_BAND + 1u];
    UiGlyphBand base_g_bands[UI_MAX_DRAW_BAND + 1u];
    UiGlyphBand ov_g_bands[UI_MAX_DRAW_BAND + 1u];
    UiGlyphBand base_ig_bands[UI_MAX_DRAW_BAND + 1u];
    UiGlyphBand ov_ig_bands[UI_MAX_DRAW_BAND + 1u];
} UiLastFrame;

struct UiGpu {
    UiWinShared                *shared;
    uint64_t                    dev_gen;
    UiWinSurface                surf;
    bool                        headless;
    bool                        theme_light;
    uint32_t                    width_pt, height_pt;
    uint32_t                    px_w, px_h;
    float                       scale;
    uint32_t                    frame_ix;
    uint64_t                    device_removed_count;
    uint64_t                    next_recover_us;
    uint64_t                    recover_backoff_us;
    uint32_t                    healthy_presents;
    bool                        device_lost;
    uint64_t                    swapchain_gen;

    // Descriptor heaps (tightly bounded: SRV_HEAP_CAP SRV + 8 RTV, 0 sampler heap).
    ID3D12DescriptorHeap       *srv_heap;
    ID3D12DescriptorHeap       *rtv_heap;
    uint32_t                    srv_inc;
    uint32_t                    rtv_inc;

    // Command submission & fence synchronization (event-driven, bounded wait).
    ID3D12CommandAllocator     *allocs[RING_COUNT];
    ID3D12GraphicsCommandList  *cmd;
    ID3D12Fence                *fence;
    HANDLE                      fence_ev;
    uint64_t                    fence_next;
    uint64_t                    ring_fence[RING_COUNT];
    uint64_t                    atlas_fence;
    uint32_t                    ring_ix;
    // Per-ring-slot COM refs on override PSOs in flight; released only after ring_fence[ri] retires.
    ID3D12PipelineState        *ring_psos[RING_COUNT][UI_PSO_COUNT];

    // Persistent triple-buffered UPLOAD ring + atlas upload buffer.
    ID3D12Resource             *ring_buf;
    uint8_t                    *ring_ptr;
    D3D12_GPU_VIRTUAL_ADDRESS   ring_gpu;
    uint64_t                    ring_slot_bytes;
    uint64_t                    off_uni;
    uint64_t                    off_quads;
    uint64_t                    off_glyphs;
    uint64_t                    off_clips;
    uint64_t                    off_strokes;

    ID3D12Resource             *atlas_tex;
    ID3D12Resource             *atlas_upload;
    uint8_t                    *atlas_upload_ptr;
    // Lazily allocated R8G8B8A8_UNORM companion ClearType 3x1 atlas (0 B until first CT draw).
    ID3D12Resource             *atlas_ct_tex;
    ID3D12Resource             *atlas_ct_upload;
    uint8_t                    *atlas_ct_upload_ptr;
    ID3D12Resource             *dummy_tex;

    // Uploaded & external image slots.
    TexSlot                     images[MAX_IMAGES];
    uint64_t                    image_shadow_total;
    TexSlot                     externals[UI_MAX_EXTERNAL];

    // Async texture upload command list, allocator ring, SRV pool, and deferred retire lists.
    ID3D12CommandAllocator     *upload_allocs[UPLOAD_ALLOC_COUNT];
    uint64_t                    upload_fence[UPLOAD_ALLOC_COUNT];
    ID3D12GraphicsCommandList  *upload_cmd;
    uint32_t                    upload_ix;
    UploadState                 upload_state;
    uint64_t                    upload_batch_id;
    uint64_t                    upload_pending_bytes;
    uint32_t                    upload_pending_ops;
    uint32_t                    srv_free[SRV_TEX_POOL_CAP];
    uint32_t                    srv_free_len;
    RetiredRes                 *retired_res;
    size_t                      retired_res_len;
    size_t                      retired_res_cap;
    RetiredSrv                  retired_srv[SRV_TEX_POOL_CAP];
    size_t                      retired_srv_len;
    uint64_t                    drawn_img_mask[(MAX_IMAGES + 63u) / 64u];
    uint64_t                    drawn_ext_mask[(UI_MAX_EXTERNAL + 63u) / 64u];

    // Render targets: linear-premul sRGB scene/offscreen target + optional swapchain backbuffers.
    // DComp always renders into target_tex (B8G8R8A8_UNORM_SRGB) and resolves into sc_bufs[bb]
    // (B8G8R8A8_UNORM) with gamma-premultiplied alpha; HWND allocates target_tex only on demand.
    ID3D12Resource             *target_tex;
    D3D12_RESOURCE_STATES       target_state;
    bool                        target_fresh;
    bool                        target_theme_light;
    uint64_t                    target_pso_gen;
    ID3D12Resource             *readback_buf;
    uint64_t                    readback_cap;
    IDXGISwapChain3            *swapchain;
    HANDLE                      frame_waitable;
    bool                        swapchain_waitable;
    bool                        frame_latency_ready;
    ID3D12Resource             *sc_bufs[SWAPCHAIN_BUFFERS];

    // CPU staging buffers + DirectWrite text engine.
    UiText                     *text;
    QuadInst                   *quads;
    TriInst                    *tris;
    uint32_t                    tris_cap;
    uint64_t                    tri_max_bytes;
    ID3D12Resource             *tri_buf[RING_COUNT];
    uint8_t                    *tri_ptr[RING_COUNT];
    uint32_t                    tri_cap[RING_COUNT];
    bool                        tri_short_reported;
    GlyphInst                  *glyphs;
    ClipRect                   *clips;
    StrokeInst                 *strokes;
    ImageInst                  *imgs;
    uint32_t                    imgs_cap;
    uint64_t                    image_max_bytes;
    ID3D12Resource             *img_buf[RING_COUNT];
    uint8_t                    *img_ptr[RING_COUNT];
    uint32_t                    img_cap[RING_COUNT];
    bool                        image_short_reported;
    uint32_t                    prev_clip_count;
    uint32_t                    icon_run_prefix;
    uint32_t                    glyph_ct_bits[MAX_GLYPHS / 32u];
    uint32_t                    glyph_op_bits[MAX_GLYPHS / 32u];
    UiCtQuad                   *ct_quads;
    uint32_t                    ct_quads_cap;
    uint64_t                    ct_cfg_gen;
    HMONITOR                    ct_monitor;
    UiClearTypeParams           ct_params_cached;
    UiLastFrame                 last_frame;

    // Per-window async HLSL shader reload state (guarded by pso_mu; worker spawned lazily).
    SRWLOCK                     pso_mu;
    CONDITION_VARIABLE          shader_cv;
    HANDLE                      shader_thread;
    bool                        shader_shutdown;
    char                       *shader_pending_src;
    size_t                      shader_pending_len;
    uint64_t                    shader_pending_seq;
    uint64_t                    shader_reload_req_seq;
    uint64_t                    shader_reload_gen;
    uint64_t                    active_pso_gen;
    uint32_t                    shader_reload_state; // 0=IDLE, 1=BUSY, 2=OK, 3=ERROR
    uint32_t                    shader_reload_ms;
    char                        shader_reload_msg[512];
    ID3D12PipelineState        *override_psos[UI_PSO_COUNT];
    UiShaderBlobs               override_blobs;
    void                      (*shader_ready_cb)(void *);
    void                       *shader_ready_ctx;

#ifdef UI_WIN_TEST
    ID3D12Resource             *test_bb_readback;
    uint64_t                    test_bb_cap;
    uint32_t                    test_bb_w;
    uint32_t                    test_bb_h;
    bool                        test_capture_bb;
    bool                        test_bb_valid;
#endif
};

// Call the explicit out-parameter vtable slot directly using the Windows COM
// hidden-sret ABI. Newer Windows SDKs and MinGW-w64 (v10+) declare this 2-argument
// signature (while MinGW-w64's COBJMACROS wrapper takes 1 argument without
// WIDL_C_INLINE_WRAPPERS); Windows 10 SDK 10.0.19041.0 declares the C vtable slot
// as 1-argument returning the struct by value, so cast through void * (matching
// GetProcAddress casts in pkg/ui/win) to match the actual ABI cleanly.
static D3D12_CPU_DESCRIPTOR_HANDLE heap_cpu_start(ID3D12DescriptorHeap *heap) {
    typedef D3D12_CPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *UiPfnGetCpuHandle)(
        ID3D12DescriptorHeap *, D3D12_CPU_DESCRIPTOR_HANDLE *);
    D3D12_CPU_DESCRIPTOR_HANDLE h = {0};
    UiPfnGetCpuHandle fn =
        (UiPfnGetCpuHandle)(void *)heap->lpVtbl->GetCPUDescriptorHandleForHeapStart;
    (void)fn(heap, &h);
    return h;
}

static D3D12_GPU_DESCRIPTOR_HANDLE heap_gpu_start(ID3D12DescriptorHeap *heap) {
    typedef D3D12_GPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *UiPfnGetGpuHandle)(
        ID3D12DescriptorHeap *, D3D12_GPU_DESCRIPTOR_HANDLE *);
    D3D12_GPU_DESCRIPTOR_HANDLE h = {0};
    UiPfnGetGpuHandle fn =
        (UiPfnGetGpuHandle)(void *)heap->lpVtbl->GetGPUDescriptorHandleForHeapStart;
    (void)fn(heap, &h);
    return h;
}

static D3D12_RESOURCE_ALLOCATION_INFO device_alloc_info(
    ID3D12Device *dev, const D3D12_RESOURCE_DESC *rd) {
    typedef D3D12_RESOURCE_ALLOCATION_INFO *(STDMETHODCALLTYPE *UiPfnGetAllocInfo)(
        ID3D12Device *, D3D12_RESOURCE_ALLOCATION_INFO *, UINT, UINT, const D3D12_RESOURCE_DESC *);
    D3D12_RESOURCE_ALLOCATION_INFO info = {0};
    UiPfnGetAllocInfo fn = (UiPfnGetAllocInfo)(void *)dev->lpVtbl->GetResourceAllocationInfo;
    (void)fn(dev, &info, 0u, 1u, rd);
    return info;
}

static D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu(UiGpu *g, uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap_cpu_start(g->srv_heap);
    h.ptr += (SIZE_T)slot * (SIZE_T)g->srv_inc;
    return h;
}

static D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu(UiGpu *g, uint32_t slot) {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap_gpu_start(g->srv_heap);
    h.ptr += (UINT64)slot * (UINT64)g->srv_inc;
    return h;
}

static D3D12_CPU_DESCRIPTOR_HANDLE rtv_cpu(UiGpu *g, uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap_cpu_start(g->rtv_heap);
    h.ptr += (SIZE_T)slot * (SIZE_T)g->rtv_inc;
    return h;
}

uint64_t ui_gpu_pending_fence(UiGpu *g, uint64_t token) {
    if (!g || !g->fence || g->device_lost) return 0;
    if (!token) token = g->fence_next;
    return ID3D12Fence_GetCompletedValue(g->fence) < token ? token : 0;
}

static bool device_is_removed(const UiGpu *g) {
    if (!g || !g->shared || !g->shared->device) return true;
    if (g->dev_gen != g->shared->generation) return true;
    return ID3D12Device_GetDeviceRemovedReason(g->shared->device) != S_OK;
}

// Returns true once val has completed on a live device; returns false on
// FENCE_PENDING, device removal, timeout, or event/wait failure.
static bool wait_fence_value(UiGpu *g, uint64_t val) {
    if (!g || !g->fence || val == 0uLL) return true;
    if (val == FENCE_PENDING) return false;
    uint64_t cur = ID3D12Fence_GetCompletedValue(g->fence);
    if (cur == UINT64_MAX) return false;
    if (cur >= val) return true;
    if (device_is_removed(g) || !g->fence_ev) return false;

    uint64_t deadline_us = now_us() + (uint64_t)FENCE_WAIT_TIMEOUT_MS * 1000uLL;
    (void)ResetEvent(g->fence_ev);
    if (FAILED(ID3D12Fence_SetEventOnCompletion(g->fence, val, g->fence_ev))) {
        cur = ID3D12Fence_GetCompletedValue(g->fence);
        return cur != UINT64_MAX && cur >= val;
    }
    for (;;) {
        cur = ID3D12Fence_GetCompletedValue(g->fence);
        if (cur == UINT64_MAX) return false;
        if (cur >= val) return true;
        if (device_is_removed(g)) return false;
        uint64_t now = now_us();
        if (now >= deadline_us) return false;
        uint64_t rem_us = deadline_us - now;
        DWORD rem_ms = (DWORD)((rem_us + 999uLL) / 1000uLL);
        if (rem_ms == 0u) rem_ms = 1u;
        DWORD wr = WaitForSingleObject(g->fence_ev, rem_ms);
        if (wr != WAIT_OBJECT_0) {
            cur = ID3D12Fence_GetCompletedValue(g->fence);
            return cur != UINT64_MAX && cur >= val;
        }
        // Loop to re-verify cur >= val in case a stale signal from an earlier wait woke us.
    }
}

static bool wait_gpu_idle(UiGpu *g) {
    if (!g) return false;
    if (!g->shared || !g->shared->device || !g->shared->queue || !g->fence) {
        g->device_lost = true;
        return false;
    }
    // Never signal/wait on a removed device or a mismatched generation.
    if (device_is_removed(g)) {
        g->device_lost = true;
        return false;
    }
    uint64_t sig = g->fence_next + 1uLL;
    HRESULT hr = ID3D12CommandQueue_Signal(g->shared->queue, g->fence, sig);
    if (FAILED(hr)) {
        g->device_lost = true;
        return false;
    }
    g->fence_next = sig;
    if (!wait_fence_value(g, sig)) {
        g->device_lost = true;
        return false;
    }
    return true;
}

static void release_ring_psos(UiGpu *g, uint32_t ri) {
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
        COM_RELEASE(g->ring_psos[ri][i]);
    }
}

static void pso_set_release(UiPsoSet *ps) {
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
        if (ps->owned[i]) {
            COM_RELEASE(ps->pso[i]);
            ps->owned[i] = false;
        } else {
            ps->pso[i] = NULL;
        }
    }
}

static void shader_blobs_release(UiShaderBlobs *sb) {
    for (uint32_t i = 0u; i < UI_SH_COUNT; i++) {
        COM_RELEASE(sb->b[i]);
    }
}

static bool shader_blobs_any(const UiShaderBlobs *sb) {
    for (uint32_t i = 0u; i < UI_SH_COUNT; i++) {
        if (sb->b[i]) return true;
    }
    return false;
}

static void acquire_frame_psos(UiGpu *g, UiPsoSet *out, uint64_t *out_gen) {
    ID3D12PipelineState *base[UI_PSO_COUNT] = {
        g->shared->quad_pso,
        g->shared->vibrancy_pso,
        g->shared->tri_pso,
        g->shared->glyph_pso,
        g->shared->stroke_pso,
        g->shared->image_pso,
        g->shared->glyph_ct_pso,
    };
    AcquireSRWLockShared(&g->pso_mu);
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
        ID3D12PipelineState *ov = g->override_psos[i];
        if (ov) {
            IUnknown_AddRef((IUnknown *)ov);
            out->pso[i] = ov;
            out->owned[i] = true;
        } else {
            out->pso[i] = base[i];
            out->owned[i] = false;
        }
    }
    if (out_gen) *out_gen = g->active_pso_gen;
    ReleaseSRWLockShared(&g->pso_mu);
}

static bool build_psos_from_blobs(
    ID3D12Device *dev, ID3D12RootSignature *rs,
    const UiShaderBlobs *blobs,
    ID3D12PipelineState *out[UI_PSO_COUNT],
    char *diag, size_t diag_cap
);

static void barrier_transition(
    ID3D12GraphicsCommandList *cmd, ID3D12Resource *res,
    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after
) {
    if (before == after) return;
    D3D12_RESOURCE_BARRIER b;
    memset(&b, 0, sizeof(b));
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(cmd, 1u, &b);
}

static ID3D12Resource *create_buffer(
    ID3D12Device *dev, D3D12_HEAP_TYPE heap_type, uint64_t bytes, D3D12_RESOURCE_STATES init_state
) {
    D3D12_HEAP_PROPERTIES hp = {
        .Type = heap_type,
        .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
        .CreationNodeMask = 1u,
        .VisibleNodeMask = 1u,
    };
    D3D12_RESOURCE_DESC rd = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Alignment = 0uLL,
        .Width = bytes,
        .Height = 1u,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = DXGI_FORMAT_UNKNOWN,
        .SampleDesc = { 1u, 0u },
        .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags = D3D12_RESOURCE_FLAG_NONE,
    };
    ID3D12Resource *res = NULL;
    HRESULT hr = ID3D12Device_CreateCommittedResource(
        dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, init_state, NULL, &IID_ID3D12Resource, (void **)&res
    );
    return SUCCEEDED(hr) ? res : NULL;
}

static D3D12_RESOURCE_DESC make_tex2d_desc(
    uint32_t w, uint32_t h, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS flags
) {
    return (D3D12_RESOURCE_DESC){
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Alignment = 0uLL,
        .Width = w,
        .Height = h,
        .DepthOrArraySize = 1u,
        .MipLevels = 1u,
        .Format = fmt,
        .SampleDesc = { 1u, 0u },
        .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
        .Flags = flags,
    };
}

static ID3D12Resource *create_tex2d(
    ID3D12Device *dev, uint32_t w, uint32_t h, DXGI_FORMAT fmt,
    D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES init_state,
    const D3D12_CLEAR_VALUE *clear_val
) {
    D3D12_HEAP_PROPERTIES hp = {
        .Type = D3D12_HEAP_TYPE_DEFAULT,
        .CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
        .CreationNodeMask = 1u,
        .VisibleNodeMask = 1u,
    };
    D3D12_RESOURCE_DESC rd = make_tex2d_desc(w, h, fmt, flags);
    ID3D12Resource *res = NULL;
    HRESULT hr = ID3D12Device_CreateCommittedResource(
        dev, &hp, D3D12_HEAP_FLAG_NONE, &rd, init_state, clear_val, &IID_ID3D12Resource, (void **)&res
    );
    return SUCCEEDED(hr) ? res : NULL;
}

static void write_buf_srv(ID3D12Device *dev, ID3D12Resource *buf, uint64_t byte_off, uint32_t num_elems, uint32_t stride, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d;
    memset(&d, 0, sizeof(d));
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.FirstElement = byte_off / stride;
    d.Buffer.NumElements = num_elems;
    d.Buffer.StructureByteStride = stride;
    d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_NONE;
    ID3D12Device_CreateShaderResourceView(dev, buf, &d, dst);
}

static void write_tex_srv(ID3D12Device *dev, ID3D12Resource *tex, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d;
    memset(&d, 0, sizeof(d));
    d.Format = fmt;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = 1u;
    ID3D12Device_CreateShaderResourceView(dev, tex, &d, dst);
}

static void fill_target_clear_rgba(const UiGpu *g, bool theme_light, float out[4]) {
    if (g->surf.kind == UI_WIN_SURFACE_DCOMP) {
        out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 0.0f;
    } else if (theme_light) {
        float v = ui_win_srgb_to_lin(236u);
        out[0] = v; out[1] = v; out[2] = v; out[3] = 1.0f;
    } else {
        float d = ui_win_srgb_to_lin(22u);
        out[0] = d; out[1] = d; out[2] = ui_win_srgb_to_lin(24u); out[3] = 1.0f;
    }
}

static void drop_offscreen_target(UiGpu *g) {
    if (g->target_tex && g->dummy_tex && g->srv_heap && g->shared && g->shared->device &&
        g->dev_gen == g->shared->generation &&
        ID3D12Device_GetDeviceRemovedReason(g->shared->device) == S_OK) {
        write_tex_srv(g->shared->device, g->dummy_tex, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, srv_cpu(g, SRV_SLOT_TARGET));
    }
    COM_RELEASE(g->target_tex);
    g->target_state = D3D12_RESOURCE_STATE_COMMON;
    g->target_fresh = false;
    g->target_theme_light = false;
    g->target_pso_gen = 0uLL;
}

static bool ensure_offscreen_target(UiGpu *g, uint32_t pw, uint32_t ph, bool theme_light) {
    bool want_light = (g->surf.kind != UI_WIN_SURFACE_DCOMP) && theme_light;
    if (g->target_tex) {
        if (g->target_theme_light == want_light) return true;
        if (g->fence && g->fence_next > 0uLL && !wait_gpu_idle(g)) return false;
        drop_offscreen_target(g);
    }
    if (!g->shared || !g->shared->device || pw == 0u || ph == 0u) return false;
    ID3D12Device *dev = g->shared->device;
    D3D12_CLEAR_VALUE cv;
    memset(&cv, 0, sizeof(cv));
    cv.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    fill_target_clear_rgba(g, want_light, cv.Color);
    g->target_tex = create_tex2d(
        dev, pw, ph, DXGI_FORMAT_B8G8R8A8_TYPELESS,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv
    );
    if (!g->target_tex) return false;
    D3D12_RENDER_TARGET_VIEW_DESC rtvd;
    memset(&rtvd, 0, sizeof(rtvd));
    rtvd.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    rtvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    g->target_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g->target_fresh = false;
    g->target_theme_light = want_light;
    g->target_pso_gen = 0uLL;
    ID3D12Device_CreateRenderTargetView(dev, g->target_tex, &rtvd, rtv_cpu(g, RTV_SLOT_HEADLESS));
    if (g->surf.kind == UI_WIN_SURFACE_DCOMP) {
        write_tex_srv(dev, g->target_tex, DXGI_FORMAT_B8G8R8A8_UNORM, srv_cpu(g, SRV_SLOT_TARGET));
    }
    return true;
}

static void drop_swapchain_bufs(UiGpu *g) {
    for (uint32_t i = 0u; i < SWAPCHAIN_BUFFERS; i++) COM_RELEASE(g->sc_bufs[i]);
}

static void drop_targets(UiGpu *g) {
    drop_swapchain_bufs(g);
    drop_offscreen_target(g);
    COM_RELEASE(g->readback_buf);
    g->readback_cap = 0uLL;
    g->last_frame.valid = false;
#ifdef UI_WIN_TEST
    COM_RELEASE(g->test_bb_readback);
    g->test_bb_cap = 0uLL;
    g->test_bb_w = 0u;
    g->test_bb_h = 0u;
    g->test_bb_valid = false;
#endif
}

static void release_swapchain(UiGpu *g) {
    if (!g) return;
    if (g->frame_waitable) {
        CloseHandle(g->frame_waitable);
        g->frame_waitable = NULL;
    }
    g->swapchain_waitable = false;
    g->frame_latency_ready = false;
    COM_RELEASE(g->swapchain);
}

static HRESULT create_swapchain_with_flags(
    UiGpu *g, const DXGI_SWAP_CHAIN_DESC1 *scd, IDXGISwapChain1 **out_sc1
) {
    *out_sc1 = NULL;
    if (g->surf.kind == UI_WIN_SURFACE_DCOMP) {
        return IDXGIFactory6_CreateSwapChainForComposition(
            g->shared->factory, (IUnknown *)g->shared->queue, scd, NULL, out_sc1
        );
    }
    if (g->surf.kind == UI_WIN_SURFACE_HWND && g->surf.hwnd) {
        return IDXGIFactory6_CreateSwapChainForHwnd(
            g->shared->factory, (IUnknown *)g->shared->queue, (HWND)g->surf.hwnd,
            scd, NULL, NULL, out_sc1
        );
    }
    return E_FAIL;
}

// Consumes one token from the DXGI frame-latency semaphore before starting an onscreen frame so
// waiting for VSync sleeps in the kernel instead of spin-waiting inside IDXGISwapChain3::Present.
// Bounded timeout ensures occluded, minimized, or unbound composition swapchains cannot hang.
static void wait_frame_latency(UiGpu *g, DWORD timeout_ms) {
    if (!g || !g->frame_waitable || g->frame_latency_ready) return;
    if (WaitForSingleObject(g->frame_waitable, timeout_ms) == WAIT_OBJECT_0) {
        g->frame_latency_ready = true;
    }
}

static bool configure_targets(UiGpu *g) {
    uint32_t pw = (uint32_t)lroundf((float)g->width_pt * g->scale);
    uint32_t ph = (uint32_t)lroundf((float)g->height_pt * g->scale);
    if (pw == 0u) pw = 1u;
    if (ph == 0u) ph = 1u;
    if (pw > MAX_IMAGE_DIM) pw = MAX_IMAGE_DIM;
    if (ph > MAX_IMAGE_DIM) ph = MAX_IMAGE_DIM;

    bool is_dcomp = (g->surf.kind == UI_WIN_SURFACE_DCOMP);
    bool have_target = false;
    if (g->headless) {
        have_target = (g->target_tex != NULL);
    } else if (g->swapchain != NULL && (!is_dcomp || g->target_tex != NULL)) {
        have_target = true;
        for (uint32_t i = 0u; i < SWAPCHAIN_BUFFERS; i++) {
            if (!g->sc_bufs[i]) { have_target = false; break; }
        }
    }
    if (have_target && g->px_w == pw && g->px_h == ph) return true;

    if (!g->shared || !g->shared->device) return false;
    if (g->fence && g->fence_next > 0uLL && !wait_gpu_idle(g)) {
        return false;
    }
    drop_targets(g);
    g->px_w = 0u;
    g->px_h = 0u;

    if (g->headless) {
        if (!ensure_offscreen_target(g, pw, ph, g->theme_light)) return false;
        g->px_w = pw;
        g->px_h = ph;
        return true;
    }

    ID3D12Device *dev = g->shared->device;
    D3D12_RENDER_TARGET_VIEW_DESC rtvd;
    memset(&rtvd, 0, sizeof(rtvd));
    // DComp backbuffers receive gamma-premultiplied UNORM bytes from dcomp_pso;
    // opaque HWND backbuffers are rendered straight through an sRGB RTV.
    rtvd.Format = is_dcomp ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    rtvd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

    // Swapchain path (DirectComposition or HWND).
    if (!g->swapchain) {
        DXGI_SWAP_CHAIN_DESC1 scd;
        memset(&scd, 0, sizeof(scd));
        scd.Width = pw;
        scd.Height = ph;
        scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scd.SampleDesc.Count = 1u;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = SWAPCHAIN_BUFFERS;
        scd.Scaling = DXGI_SCALING_STRETCH;
        scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.AlphaMode = (g->surf.kind == UI_WIN_SURFACE_DCOMP)
            ? DXGI_ALPHA_MODE_PREMULTIPLIED
            : DXGI_ALPHA_MODE_IGNORE;

        if (g->surf.kind != UI_WIN_SURFACE_DCOMP && !(g->surf.kind == UI_WIN_SURFACE_HWND && g->surf.hwnd)) {
            return false;
        }
        scd.Flags = (UINT)DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        bool waitable = true;
        IDXGISwapChain1 *sc1 = NULL;
        HRESULT hr = create_swapchain_with_flags(g, &scd, &sc1);
        if (FAILED(hr) || !sc1) {
            COM_RELEASE(sc1);
            scd.Flags = 0u;
            waitable = false;
            hr = create_swapchain_with_flags(g, &scd, &sc1);
        }
        if (FAILED(hr) || !sc1) { COM_RELEASE(sc1); return false; }
        hr = IDXGISwapChain1_QueryInterface(sc1, &IID_IDXGISwapChain3, (void **)&g->swapchain);
        COM_RELEASE(sc1);
        if (FAILED(hr) || !g->swapchain) return false;
        // Record the creation flag even if querying the handle fails: DXGI requires ResizeBuffers
        // to pass the exact same DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT bit.
        g->swapchain_waitable = waitable;
        g->frame_latency_ready = false;
        if (waitable) {
            HRESULT lhr = IDXGISwapChain3_SetMaximumFrameLatency(g->swapchain, SWAPCHAIN_MAX_LATENCY);
            if (SUCCEEDED(lhr)) {
                HANDLE fh = IDXGISwapChain3_GetFrameLatencyWaitableObject(g->swapchain);
                if (fh != NULL && fh != INVALID_HANDLE_VALUE) {
                    g->frame_waitable = fh;
                }
            }
        }
        g->swapchain_gen++;
    } else {
        UINT sc_flags = g->swapchain_waitable ? (UINT)DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0u;
        HRESULT hr = IDXGISwapChain3_ResizeBuffers(
            g->swapchain, SWAPCHAIN_BUFFERS, pw, ph, DXGI_FORMAT_B8G8R8A8_UNORM, sc_flags
        );
        if (FAILED(hr)) return false;
    }

    for (uint32_t i = 0u; i < SWAPCHAIN_BUFFERS; i++) {
        HRESULT hr = IDXGISwapChain3_GetBuffer(g->swapchain, i, &IID_ID3D12Resource, (void **)&g->sc_bufs[i]);
        if (FAILED(hr) || !g->sc_bufs[i]) {
            drop_swapchain_bufs(g);
            return false;
        }
        ID3D12Device_CreateRenderTargetView(dev, g->sc_bufs[i], &rtvd, rtv_cpu(g, i));
    }
    if (is_dcomp && !ensure_offscreen_target(g, pw, ph, g->theme_light)) {
        drop_swapchain_bufs(g);
        return false;
    }
    g->px_w = pw;
    g->px_h = ph;
    return true;
}

static uint64_t completed_fence(const UiGpu *g) {
    return (g && g->fence) ? ID3D12Fence_GetCompletedValue(g->fence) : UINT64_MAX;
}

static bool fence_done(const UiGpu *g, uint64_t val) {
    return val != FENCE_PENDING && (val == 0uLL || completed_fence(g) >= val);
}

static uint64_t last_upload_fence(const UiGpu *g) {
    return g->upload_fence[(g->upload_ix + UPLOAD_ALLOC_COUNT - 1u) % UPLOAD_ALLOC_COUNT];
}

static bool upload_batch_full(const UiGpu *g, uint64_t extra) {
    return g->upload_state == UPLOAD_RECORDING &&
        (g->upload_pending_ops >= UPLOAD_FLUSH_OPS ||
         g->upload_pending_bytes >= UPLOAD_FLUSH_BYTES ||
         UPLOAD_FLUSH_BYTES - g->upload_pending_bytes < extra);
}

static void free_srv_slot_now(UiGpu *g, uint32_t slot) {
    if (slot >= SRV_SLOT_TEX_POOL && slot < SRV_SLOT_TEX_POOL + SRV_TEX_POOL_CAP &&
        g->srv_free_len < SRV_TEX_POOL_CAP) {
        g->srv_free[g->srv_free_len++] = slot;
    }
}

static void reap_retired(UiGpu *g) {
    if (!g || (g->retired_res_len == 0u && g->retired_srv_len == 0u)) return;
    uint64_t done = completed_fence(g);
    bool removed = (done == UINT64_MAX) || device_is_removed(g);
    if (!removed && done == 0uLL) return;
    size_t wr = 0u, ws = 0u;
    for (size_t i = 0u; i < g->retired_res_len; i++) {
        RetiredRes it = g->retired_res[i];
        if (it.fence != FENCE_PENDING && (removed || it.fence <= done)) COM_RELEASE(it.res);
        else g->retired_res[wr++] = it;
    }
    for (size_t i = 0u; i < g->retired_srv_len; i++) {
        RetiredSrv it = g->retired_srv[i];
        if (removed || it.fence <= done) free_srv_slot_now(g, it.slot);
        else g->retired_srv[ws++] = it;
    }
    g->retired_res_len = wr;
    g->retired_srv_len = ws;
}

static bool reserve_retired_res(UiGpu *g, size_t extra) {
    reap_retired(g);
    size_t len = g->retired_res_len, cap = g->retired_res_cap;
    if (extra == 0u || (len <= cap && extra <= cap - len)) return true;
    if (extra > SIZE_MAX - len) return false;
    size_t need = len + extra, next_cap = cap ? cap : 64u;
    while (next_cap < need) {
        if (next_cap > SIZE_MAX / 2u) { next_cap = need; break; }
        next_cap *= 2u;
    }
    if (next_cap > SIZE_MAX / sizeof(RetiredRes)) return false;
    RetiredRes *next = realloc(g->retired_res, next_cap * sizeof(RetiredRes));
    if (!next) return false;
    g->retired_res = next;
    g->retired_res_cap = next_cap;
    return true;
}

static void stamp_slots_batch(TexSlot *slots, uint32_t n, uint64_t batch_id, uint64_t sig) {
    for (uint32_t i = 0u; i < n; i++) {
        if (slots[i].upload_batch_id != batch_id) continue;
        slots[i].upload_batch_id = 0uLL;
        slots[i].upload_fence = sig;
    }
}

static void stamp_upload_batch_fence(UiGpu *g, uint64_t batch_id, uint64_t sig) {
    for (size_t i = 0u; i < g->retired_res_len; i++) {
        if (g->retired_res[i].fence == FENCE_PENDING) g->retired_res[i].fence = sig;
    }
    stamp_slots_batch(g->images, MAX_IMAGES, batch_id, sig);
    stamp_slots_batch(g->externals, UI_MAX_EXTERNAL, batch_id, sig);
}

static void stamp_mask_fence(
    TexSlot *slots, uint32_t count, const uint64_t *mask, uint64_t sig
) {
    for (uint32_t wi = 0u, words = (count + 63u) / 64u; wi < words; wi++) {
        for (uint64_t m = mask[wi], b = 0u; m != 0uLL; b++, m >>= 1u) {
            if ((m & 1uLL) == 0uLL) continue;
            uint32_t idx = wi * 64u + (uint32_t)b;
            if (idx < count && slots[idx].tex) slots[idx].draw_fence = sig;
        }
    }
}

static void mark_drawn_tex_fence(UiGpu *g, uint64_t sig) {
    if (!g || sig == 0uLL) return;
    stamp_mask_fence(g->images, MAX_IMAGES, g->drawn_img_mask, sig);
    stamp_mask_fence(g->externals, UI_MAX_EXTERNAL, g->drawn_ext_mask, sig);
}

static bool flush_uploads(UiGpu *g) {
    if (!g || g->upload_state != UPLOAD_RECORDING) return true;
    g->upload_state = UPLOAD_IDLE;
    uint64_t batch_id = g->upload_batch_id;
    uint32_t ui = g->upload_ix;
    g->upload_pending_bytes = 0uLL;
    g->upload_pending_ops = 0u;

    if (!g->upload_cmd || !g->shared || !g->shared->queue || !g->fence ||
        g->device_lost || device_is_removed(g)) {
        if (g->upload_cmd) (void)ID3D12GraphicsCommandList_Close(g->upload_cmd);
        g->device_lost = true;
        return false;
    }
    if (FAILED(ID3D12GraphicsCommandList_Close(g->upload_cmd))) {
        g->device_lost = true;
        (void)wait_gpu_idle(g);
        return false;
    }
    ID3D12CommandList *lists[1] = { (ID3D12CommandList *)g->upload_cmd };
    ID3D12CommandQueue_ExecuteCommandLists(g->shared->queue, 1u, lists);
    uint64_t sig = ++g->fence_next;
    if (FAILED(ID3D12CommandQueue_Signal(g->shared->queue, g->fence, sig))) {
        g->fence_next--;
        g->device_lost = true;
        g->upload_fence[ui] = FENCE_PENDING;
        if (wait_gpu_idle(g)) {
            g->upload_fence[ui] = 0uLL;
            stamp_upload_batch_fence(g, batch_id, g->fence_next);
            reap_retired(g);
        }
        return false;
    }
    g->upload_fence[ui] = sig;
    g->upload_ix = (ui + 1u) % UPLOAD_ALLOC_COUNT;
    stamp_upload_batch_fence(g, batch_id, sig);
    reap_retired(g);
    return true;
}

static bool drain_uploads_and_reap(UiGpu *g) {
    if (!g) return true;
    reap_retired(g);
    if (g->upload_state == UPLOAD_RECORDING && !flush_uploads(g)) return false;
    if (!wait_gpu_idle(g)) { g->device_lost = true; return false; }
    reap_retired(g);
    return true;
}

// Returns true when ownership of res was queued or released; returns false (with
// device_lost set) if host OOM and a failed live-device wait left res owned by the caller.
static bool retire_res(
    UiGpu *g, ID3D12Resource *res, uint64_t batch_id, uint64_t upload_fence, uint64_t draw_fence
) {
    if (!res) return true;
    bool in_open = (batch_id != 0uLL && g->upload_state == UPLOAD_RECORDING &&
                    batch_id == g->upload_batch_id);
    uint64_t need = upload_fence > draw_fence ? upload_fence : draw_fence;
    if (!g->device_lost && !in_open && (device_is_removed(g) || fence_done(g, need))) {
        COM_RELEASE(res);
        return true;
    }
    uint64_t tag = (g->device_lost || in_open) ? FENCE_PENDING : need;
    if (reserve_retired_res(g, 1u)) {
        g->retired_res[g->retired_res_len++] = (RetiredRes){ .res = res, .fence = tag };
        return true;
    }
    // Host OOM while growing retire list: only release once the owning work is known idle.
    bool safe = (in_open && !g->device_lost && flush_uploads(g))
        ? wait_fence_value(g, last_upload_fence(g))
        : (tag == FENCE_PENDING ? wait_gpu_idle(g) : wait_fence_value(g, tag));
    reap_retired(g);
    if (safe || device_is_removed(g)) { COM_RELEASE(res); return true; }
    g->device_lost = true;
    return false;
}

static void retire_srv(UiGpu *g, uint32_t slot, uint64_t draw_fence) {
    if (slot < SRV_SLOT_TEX_POOL || g->device_lost) return;
    if (fence_done(g, draw_fence)) {
        free_srv_slot_now(g, slot);
    } else if (g->retired_srv_len < SRV_TEX_POOL_CAP) {
        g->retired_srv[g->retired_srv_len++] = (RetiredSrv){ .slot = slot, .fence = draw_fence };
    }
}

static uint32_t alloc_srv_slot(UiGpu *g) {
    reap_retired(g);
    while (g->srv_free_len == 0u) {
        if (g->retired_srv_len == 0u || g->device_lost || device_is_removed(g)) return 0u;
        uint64_t oldest = UINT64_MAX;
        for (size_t i = 0u; i < g->retired_srv_len; i++) {
            if (g->retired_srv[i].fence < oldest) oldest = g->retired_srv[i].fence;
        }
        if (oldest == UINT64_MAX) return 0u;
        size_t before = g->retired_srv_len;
        if (!wait_fence_value(g, oldest)) { g->device_lost = true; return 0u; }
        reap_retired(g);
        if (g->srv_free_len == 0u && g->retired_srv_len >= before) return 0u;
    }
    return g->srv_free[--g->srv_free_len];
}

static bool ensure_upload_cmd_open(UiGpu *g) {
    if (g->upload_state == UPLOAD_RECORDING) return true;
    uint32_t ui = g->upload_ix;
    if (!g->upload_allocs[ui] || !g->upload_cmd || g->device_lost) return false;
    reap_retired(g);
    if (g->upload_fence[ui] != 0uLL) {
        if (!wait_fence_value(g, g->upload_fence[ui])) { g->device_lost = true; return false; }
        reap_retired(g);
        if (g->device_lost || device_is_removed(g)) { g->device_lost = true; return false; }
    }
    if (FAILED(ID3D12CommandAllocator_Reset(g->upload_allocs[ui])) ||
        FAILED(ID3D12GraphicsCommandList_Reset(g->upload_cmd, g->upload_allocs[ui], NULL))) {
        return false;
    }
    g->upload_state = UPLOAD_RECORDING;
    if (++g->upload_batch_id == 0uLL) g->upload_batch_id = 1uLL;
    g->upload_pending_bytes = 0uLL;
    g->upload_pending_ops = 0u;
    return true;
}

static ID3D12Resource *create_upload_res(
    UiGpu *g, uint32_t w, uint32_t h, DXGI_FORMAT fmt, uint64_t stage_bytes
) {
    for (int attempt = 0; attempt < 2; attempt++) {
        ID3D12Resource *r = stage_bytes
            ? create_buffer(g->shared->device, D3D12_HEAP_TYPE_UPLOAD, stage_bytes,
                            D3D12_RESOURCE_STATE_GENERIC_READ)
            : create_tex2d(g->shared->device, w, h, fmt, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_COPY_DEST, NULL);
        if (r || attempt == 1 || g->device_lost) return r;
        uint64_t done = completed_fence(g);
        bool inflight = g->retired_res_len > 0u || g->retired_srv_len > 0u ||
            g->upload_state == UPLOAD_RECORDING || (done != UINT64_MAX && done < g->fence_next);
        if (!inflight || !drain_uploads_and_reap(g) || device_is_removed(g)) return NULL;
    }
    return NULL;
}

// Accounts for 64 KiB-aligned staging buffer plus driver-reported texture footprint.
static uint64_t upload_commit_bytes(
    ID3D12Device *dev, uint32_t w, uint32_t h, DXGI_FORMAT fmt, uint64_t stage_bytes
) {
    const uint64_t align = (uint64_t)D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    uint64_t stage_commit = align_up_sat(stage_bytes, align);
    D3D12_RESOURCE_DESC rd = make_tex2d_desc(w, h, fmt, D3D12_RESOURCE_FLAG_NONE);
    D3D12_RESOURCE_ALLOCATION_INFO info = device_alloc_info(dev, &rd);
    uint64_t tex_commit = (info.SizeInBytes != 0uLL && info.SizeInBytes != UINT64_MAX)
        ? align_up_sat(info.SizeInBytes, align)
        : stage_commit;
    if (tex_commit < stage_commit) tex_commit = stage_commit;
    if (tex_commit > UINT64_MAX - stage_commit) return UINT64_MAX;
    return stage_commit + tex_commit;
}

static bool upload_rgba_to_tex(
    UiGpu *g, const uint8_t *pixels, uint32_t w, uint32_t h, uint32_t src_row_bytes,
    DXGI_FORMAT tex_fmt, size_t extra_retire, ID3D12Resource **out_tex, uint64_t *out_batch_id
) {
    *out_tex = NULL;
    if (out_batch_id) *out_batch_id = 0uLL;
    if (!g || g->device_lost || device_is_removed(g) || !g->shared->queue || !g->fence ||
        !g->upload_cmd || !pixels || w == 0u || h == 0u ||
        w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM) {
        return false;
    }
    reap_retired(g);

    uint64_t pitch = align_up((uint64_t)w * 4uLL, (uint64_t)D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    uint32_t aligned_pitch = (uint32_t)pitch;
    uint64_t stage_bytes = pitch * (uint64_t)h;
    uint64_t est_bytes = upload_commit_bytes(g->shared->device, w, h, tex_fmt, stage_bytes);

    if (upload_batch_full(g, est_bytes) && !flush_uploads(g)) return false;

    ID3D12Resource *tex = create_upload_res(g, w, h, tex_fmt, 0uLL);
    if (!tex) return false;
    ID3D12Resource *stage = create_upload_res(g, 0u, 0u, DXGI_FORMAT_UNKNOWN, stage_bytes);
    if (!stage) {
        COM_RELEASE(tex);
        return false;
    }

    uint8_t *mapped = NULL;
    D3D12_RANGE zero_r = { 0u, 0u };
    if (FAILED(ID3D12Resource_Map(stage, 0u, &zero_r, (void **)&mapped)) || !mapped) {
        COM_RELEASE(stage);
        COM_RELEASE(tex);
        return false;
    }
    uint32_t tight = w * 4u;
    for (uint32_t y = 0u; y < h; y++) {
        memcpy(mapped + (size_t)y * aligned_pitch, pixels + (size_t)y * src_row_bytes, tight);
    }
    ID3D12Resource_Unmap(stage, 0u, NULL);

    bool reserved = reserve_retired_res(g, 1u + extra_retire) ||
        (drain_uploads_and_reap(g) && reserve_retired_res(g, 1u + extra_retire));
    if (!reserved || !ensure_upload_cmd_open(g)) {
        COM_RELEASE(stage);
        COM_RELEASE(tex);
        return false;
    }

    D3D12_TEXTURE_COPY_LOCATION dst_loc = {
        .pResource = tex,
        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
        .SubresourceIndex = 0u,
    };
    D3D12_TEXTURE_COPY_LOCATION src_loc = {
        .pResource = stage,
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = {
            .Offset = 0uLL,
            .Footprint = {
                .Format = tex_fmt,
                .Width = w,
                .Height = h,
                .Depth = 1u,
                .RowPitch = aligned_pitch,
            },
        },
    };
    ID3D12GraphicsCommandList_CopyTextureRegion(
        g->upload_cmd, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);
    barrier_transition(g->upload_cmd, tex, D3D12_RESOURCE_STATE_COPY_DEST,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    g->retired_res[g->retired_res_len++] = (RetiredRes){ .res = stage, .fence = FENCE_PENDING };
    g->upload_pending_bytes = (est_bytes > UINT64_MAX - g->upload_pending_bytes)
        ? UINT64_MAX : (g->upload_pending_bytes + est_bytes);
    g->upload_pending_ops++;
    *out_tex = tex;
    if (out_batch_id) *out_batch_id = g->upload_batch_id;
    return true;
}

static bool upload_and_bind_slot(
    UiGpu *g, TexSlot *slot, const uint8_t *pixels,
    uint32_t w, uint32_t h, uint32_t row_bytes, DXGI_FORMAT fmt
) {
    if (!g || g->device_lost || device_is_removed(g) || !g->srv_heap || !g->fence) return false;
    reap_retired(g);
    bool reuse_srv = slot->tex != NULL && slot->srv_slot >= SRV_SLOT_TEX_POOL &&
                     fence_done(g, slot->draw_fence);
    uint32_t new_srv = reuse_srv ? slot->srv_slot : alloc_srv_slot(g);
    if (new_srv == 0u) return false;

    ID3D12Resource *tex = NULL;
    uint64_t batch_id = 0uLL, upload_fence = 0uLL;
    if (!upload_rgba_to_tex(g, pixels, w, h, row_bytes, fmt, 1u, &tex, &batch_id)) {
        if (!reuse_srv) free_srv_slot_now(g, new_srv);
        return false;
    }
    if (upload_batch_full(g, 0uLL)) {
        if (!flush_uploads(g)) {
            // Capacity for 1 extra entry was reserved by upload_rgba_to_tex above.
            (void)retire_res(g, tex, batch_id, 0uLL, 0uLL);
            if (!reuse_srv) free_srv_slot_now(g, new_srv);
            return false;
        }
        upload_fence = last_upload_fence(g);
        batch_id = 0uLL;
    }

    TexSlot old = *slot;
    *slot = (TexSlot){
        .tex = tex, .shadow = old.shadow, .shadow_bytes = old.shadow_bytes,
        .w = w, .h = h, .srv_slot = new_srv,
        .upload_batch_id = batch_id, .upload_fence = upload_fence,
    };
    write_tex_srv(g->shared->device, tex, fmt, srv_cpu(g, new_srv));
    // Capacity for 1 extra entry was reserved by upload_rgba_to_tex above.
    if (old.tex)
        (void)retire_res(g, old.tex, old.upload_batch_id, old.upload_fence, old.draw_fence);
    if (!reuse_srv) retire_srv(g, old.srv_slot, old.draw_fence);
    return true;
}

static void release_tex_slot(UiGpu *g, TexSlot *slot) {
    reap_retired(g);
    if (!slot->tex && slot->srv_slot == 0u) return;
    TexSlot old = *slot;
    memset(slot, 0, sizeof(*slot));
    if (old.tex &&
        !retire_res(g, old.tex, old.upload_batch_id, old.upload_fence, old.draw_fence)) {
        // Retain ownership in the slot (device_lost is set) until recovery/teardown drains it.
        slot->tex = old.tex;
        slot->upload_fence = FENCE_PENDING;
        slot->draw_fence = FENCE_PENDING;
        return;
    }
    retire_srv(g, old.srv_slot, old.draw_fence);
}

static void release_ring_buf(ID3D12Resource **buf, uint8_t **ptr, uint32_t *cap) {
    if (*buf && *ptr) ID3D12Resource_Unmap(*buf, 0u, NULL);
    *ptr = NULL;
    COM_RELEASE(*buf);
    *cap = 0u;
}

// Returns false without releasing live GPU objects when draining fails on a live device.
static bool release_gpu_objects(UiGpu *g, bool skip_wait, bool keep_retained) {
    if (g->upload_state == UPLOAD_RECORDING) {
        if (g->upload_cmd) (void)ID3D12GraphicsCommandList_Close(g->upload_cmd);
        g->upload_state = UPLOAD_IDLE;
    }
    g->upload_pending_bytes = 0uLL;
    g->upload_pending_ops = 0u;
    bool can_drain = g->shared && g->shared->device && g->shared->queue && g->fence;
    if (!skip_wait && can_drain && !device_is_removed(g) &&
        !wait_gpu_idle(g) && !device_is_removed(g)) {
        reap_retired(g);
        return false;
    }
    for (uint32_t ri = 0u; ri < RING_COUNT; ri++) release_ring_psos(g, ri);
    ID3D12PipelineState *old_ov[UI_PSO_COUNT] = { 0 };
    UiShaderBlobs old_blobs = { 0 };
    AcquireSRWLockExclusive(&g->pso_mu);
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
        old_ov[i] = g->override_psos[i];
        g->override_psos[i] = NULL;
    }
    if (!keep_retained) {
        old_blobs = g->override_blobs;
        memset(&g->override_blobs, 0, sizeof(g->override_blobs));
    }
    ReleaseSRWLockExclusive(&g->pso_mu);
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) COM_RELEASE(old_ov[i]);
    shader_blobs_release(&old_blobs);

    g->upload_batch_id = 0uLL;
    // Drop upload command list and allocators before releasing queued/unsubmitted resources.
    COM_RELEASE(g->upload_cmd);
    for (uint32_t i = 0u; i < UPLOAD_ALLOC_COUNT; i++) COM_RELEASE(g->upload_allocs[i]);
    memset(g->upload_fence, 0, sizeof(g->upload_fence));
    g->upload_ix = 0u;
    for (size_t i = 0u; i < g->retired_res_len; i++) COM_RELEASE(g->retired_res[i].res);
    free(g->retired_res);
    g->retired_res = NULL;
    g->retired_res_len = g->retired_res_cap = 0u;
    g->retired_srv_len = 0u;
    g->srv_free_len = 0u;
    drop_targets(g);
    release_swapchain(g);
    for (uint32_t i = 0u; i < MAX_IMAGES; i++) {
        COM_RELEASE(g->images[i].tex);
        if (!keep_retained || !g->images[i].shadow) {
            if (g->images[i].shadow) {
                g->image_shadow_total -= (uint64_t)g->images[i].shadow_bytes;
                free(g->images[i].shadow);
            }
            memset(&g->images[i], 0, sizeof(g->images[i]));
        } else {
            g->images[i].srv_slot = 0u;
            g->images[i].upload_batch_id = 0uLL;
            g->images[i].upload_fence = 0uLL;
            g->images[i].draw_fence = 0uLL;
        }
    }
    for (uint32_t i = 0u; i < UI_MAX_EXTERNAL; i++) {
        COM_RELEASE(g->externals[i].tex);
        memset(&g->externals[i], 0, sizeof(g->externals[i]));
    }
    COM_RELEASE(g->dummy_tex);
    if (g->atlas_ct_upload && g->atlas_ct_upload_ptr) {
        ID3D12Resource_Unmap(g->atlas_ct_upload, 0u, NULL);
        g->atlas_ct_upload_ptr = NULL;
    }
    COM_RELEASE(g->atlas_ct_upload);
    COM_RELEASE(g->atlas_ct_tex);
    if (g->atlas_upload && g->atlas_upload_ptr) {
        ID3D12Resource_Unmap(g->atlas_upload, 0u, NULL);
        g->atlas_upload_ptr = NULL;
    }
    COM_RELEASE(g->atlas_upload);
    COM_RELEASE(g->atlas_tex);
    if (g->ring_buf && g->ring_ptr) {
        ID3D12Resource_Unmap(g->ring_buf, 0u, NULL);
        g->ring_ptr = NULL;
    }
    COM_RELEASE(g->ring_buf);
    for (uint32_t i = 0u; i < RING_COUNT; i++) {
        release_ring_buf(&g->tri_buf[i], &g->tri_ptr[i], &g->tri_cap[i]);
        release_ring_buf(&g->img_buf[i], &g->img_ptr[i], &g->img_cap[i]);
    }
    COM_RELEASE(g->cmd);
    for (uint32_t i = 0u; i < RING_COUNT; i++) COM_RELEASE(g->allocs[i]);
    COM_RELEASE(g->fence);
    COM_RELEASE(g->rtv_heap);
    COM_RELEASE(g->srv_heap);
    return true;
}

typedef struct UiInstSpec {
    uint32_t    initial;
    uint32_t    stride;
    uint32_t    srv_off;
    uint64_t    max_bytes;
    const char *label;
} UiInstSpec;

static UiInstSpec tri_inst_spec(const UiGpu *g) {
    return (UiInstSpec){
        .initial = INITIAL_TRIS,
        .stride = (uint32_t)sizeof(TriInst),
        .srv_off = 1u,
        .max_bytes = g->tri_max_bytes,
        .label = "triangles",
    };
}

static UiInstSpec image_inst_spec(const UiGpu *g) {
    return (UiInstSpec){
        .initial = INITIAL_IMAGE_INSTS,
        .stride = (uint32_t)sizeof(ImageInst),
        .srv_off = 5u,
        .max_bytes = g->image_max_bytes,
        .label = "images",
    };
}

static uint32_t next_inst_cap(
    uint32_t cur, uint32_t need, uint32_t initial, uint32_t stride, uint64_t max_bytes
) {
    if (need <= cur || stride == 0u) return cur;
    uint64_t bound = max_bytes < (uint64_t)SIZE_MAX ? max_bytes : (uint64_t)SIZE_MAX;
    uint64_t limit = bound / (uint64_t)stride;
    if (limit > UINT32_MAX) limit = UINT32_MAX;
    if (cur >= limit) return cur;
    uint64_t next = cur > 0u ? (uint64_t)cur : (uint64_t)initial;
    if (next == 0u) return cur;
    while (next < (uint64_t)need && next < limit) next *= 2uLL;
    if (next > limit) next = limit;
    return (uint32_t)next;
}

static void report_inst_short(bool *reported, const char *label, uint32_t cap, uint32_t need) {
    if (*reported) return;
    *reported = true;
    fprintf(
        stderr,
        "ui d3d12: a frame is too large to draw all %s: room for %u of %u\n",
        label, cap, need
    );
}

static void *reserve_inst_scratch(
    void *items, uint32_t *cap, uint32_t need, const UiInstSpec *spec
) {
    uint32_t next = next_inst_cap(*cap, need, spec->initial, spec->stride, spec->max_bytes);
    if (next <= *cap) return items;
    void *grown = calloc((size_t)next, (size_t)spec->stride);
    if (!grown) return items;
    free(items);
    *cap = next;
    return grown;
}

static uint32_t clamp_layer_counts(uint32_t cap, uint32_t *base_n, uint32_t *ov_n) {
    if (*base_n > cap) {
        *base_n = cap;
        *ov_n = 0u;
    } else {
        *ov_n = cap - *base_n;
    }
    return *base_n + *ov_n;
}

// Grows ring slot `ri`'s upload buffer and rewrites its SRV at `ri * SRV_RING_STRIDE + srv_off`.
// Call only while `ri` is idle (from create_gpu_objects or after wait_fence_value on
// ring_fence[ri]). On failure, leaves the previous buffer and SRV intact; returns true iff the
// slot now holds at least `need` items.
static bool grow_inst_ring_buf(
    UiGpu *g, uint32_t ri, uint32_t need, const UiInstSpec *spec,
    ID3D12Resource **buf_slot, uint8_t **ptr_slot, uint32_t *cap_slot
) {
    if (need <= *cap_slot) return true;
    if (!g->shared || !g->shared->device || !g->srv_heap) return false;
    uint32_t next = next_inst_cap(*cap_slot, need, spec->initial, spec->stride, spec->max_bytes);
    if (next <= *cap_slot) return false;
    uint64_t bytes = (uint64_t)next * (uint64_t)spec->stride;
    ID3D12Resource *buf = create_buffer(
        g->shared->device, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ
    );
    if (!buf) return false;
    D3D12_RANGE zero_r = { 0u, 0u };
    uint8_t *ptr = NULL;
    HRESULT mhr = ID3D12Resource_Map(buf, 0u, &zero_r, (void **)&ptr);
    if (FAILED(mhr) || !ptr) {
        if (SUCCEEDED(mhr)) ID3D12Resource_Unmap(buf, 0u, &zero_r);
        COM_RELEASE(buf);
        return false;
    }
    write_buf_srv(
        g->shared->device, buf, 0uLL, next, spec->stride,
        srv_cpu(g, ri * SRV_RING_STRIDE + spec->srv_off)
    );
    release_ring_buf(buf_slot, ptr_slot, cap_slot);
    *buf_slot = buf;
    *ptr_slot = ptr;
    *cap_slot = next;
    return next >= need;
}

static bool create_gpu_objects(UiGpu *g) {
    ID3D12Device *dev = g->shared->device;
    g->dev_gen = g->shared->generation;

    // 1. Tightly bounded SRV heap (SRV_HEAP_CAP slots) & RTV heap (8 slots). 0 sampler heap!
    D3D12_DESCRIPTOR_HEAP_DESC srvd = {
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = SRV_HEAP_CAP,
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
        .NodeMask = 0u,
    };
    if (FAILED(ID3D12Device_CreateDescriptorHeap(dev, &srvd, &IID_ID3D12DescriptorHeap, (void **)&g->srv_heap))) return false;
    g->srv_inc = ID3D12Device_GetDescriptorHandleIncrementSize(dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_DESCRIPTOR_HEAP_DESC rtvd = {
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
        .NumDescriptors = RTV_HEAP_CAP,
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
        .NodeMask = 0u,
    };
    if (FAILED(ID3D12Device_CreateDescriptorHeap(dev, &rtvd, &IID_ID3D12DescriptorHeap, (void **)&g->rtv_heap))) return false;
    g->rtv_inc = ID3D12Device_GetDescriptorHandleIncrementSize(dev, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    // 2. Fence + command allocators + graphics command list.
    if (FAILED(ID3D12Device_CreateFence(dev, 0uLL, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&g->fence))) return false;
    g->fence_next = 0uLL;
    g->atlas_fence = 0uLL;
    memset(g->ring_fence, 0, sizeof(g->ring_fence));
    for (uint32_t i = 0u; i < RING_COUNT; i++) {
        if (FAILED(ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&g->allocs[i]))) {
            return false;
        }
    }
    if (FAILED(ID3D12Device_CreateCommandList(dev, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT, g->allocs[0], NULL, &IID_ID3D12GraphicsCommandList, (void **)&g->cmd))) {
        return false;
    }
    (void)ID3D12GraphicsCommandList_Close(g->cmd);

    // Upload ring counters/fences start zeroed (calloc or release_gpu_objects).
    for (uint32_t i = 0u; i < UPLOAD_ALLOC_COUNT; i++) {
        if (FAILED(ID3D12Device_CreateCommandAllocator(
            dev, D3D12_COMMAND_LIST_TYPE_DIRECT,
            &IID_ID3D12CommandAllocator, (void **)&g->upload_allocs[i]
        ))) return false;
    }
    if (FAILED(ID3D12Device_CreateCommandList(
        dev, 0u, D3D12_COMMAND_LIST_TYPE_DIRECT, g->upload_allocs[0], NULL,
        &IID_ID3D12GraphicsCommandList, (void **)&g->upload_cmd
    ))) return false;
    (void)ID3D12GraphicsCommandList_Close(g->upload_cmd);
    for (uint32_t i = 0u; i < SRV_TEX_POOL_CAP; i++) {
        g->srv_free[i] = SRV_SLOT_TEX_POOL + (SRV_TEX_POOL_CAP - 1u - i);
    }
    g->srv_free_len = SRV_TEX_POOL_CAP;

    // 3. Persistent triple-buffered UPLOAD ring (every section aligned to 1280 bytes).
    uint64_t off = 0uLL;
    g->off_uni     = off; off = align_up_any(off + 256uLL, RING_ALIGN);
    g->off_quads   = off; off = align_up_any(off + (uint64_t)MAX_QUADS * sizeof(QuadInst), RING_ALIGN);
    g->off_glyphs  = off; off = align_up_any(off + (uint64_t)MAX_GLYPHS * sizeof(GlyphInst), RING_ALIGN);
    g->off_clips   = off; off = align_up_any(off + (uint64_t)MAX_CLIPS * sizeof(ClipRect), RING_ALIGN);
    g->off_strokes = off; off = align_up_any(off + (uint64_t)MAX_STROKES * sizeof(StrokeInst), RING_ALIGN);
    g->ring_slot_bytes = off;

    g->ring_buf = create_buffer(dev, D3D12_HEAP_TYPE_UPLOAD, g->ring_slot_bytes * RING_COUNT, D3D12_RESOURCE_STATE_GENERIC_READ);
    if (!g->ring_buf) return false;
    D3D12_RANGE zero_r = { 0u, 0u };
    if (FAILED(ID3D12Resource_Map(g->ring_buf, 0u, &zero_r, (void **)&g->ring_ptr)) || !g->ring_ptr) return false;
    g->ring_gpu = ID3D12Resource_GetGPUVirtualAddress(g->ring_buf);

    UiInstSpec tri_spec = tri_inst_spec(g);
    UiInstSpec img_spec = image_inst_spec(g);
    for (uint32_t ri = 0u; ri < RING_COUNT; ri++) {
        uint64_t base = (uint64_t)ri * g->ring_slot_bytes;
        uint32_t s = ri * SRV_RING_STRIDE;
        write_buf_srv(dev, g->ring_buf, base + g->off_quads,   MAX_QUADS,       sizeof(QuadInst),    srv_cpu(g, s + 0u));
        if (!grow_inst_ring_buf(
            g, ri, INITIAL_TRIS, &tri_spec, &g->tri_buf[ri], &g->tri_ptr[ri], &g->tri_cap[ri]
        )) return false;
        write_buf_srv(dev, g->ring_buf, base + g->off_glyphs,  MAX_GLYPHS,      sizeof(GlyphInst),   srv_cpu(g, s + 2u));
        write_buf_srv(dev, g->ring_buf, base + g->off_clips,   MAX_CLIPS,       sizeof(ClipRect),    srv_cpu(g, s + 3u));
        write_buf_srv(dev, g->ring_buf, base + g->off_strokes, MAX_STROKES,     sizeof(StrokeInst),  srv_cpu(g, s + 4u));
        if (!grow_inst_ring_buf(
            g, ri, INITIAL_IMAGE_INSTS, &img_spec,
            &g->img_buf[ri], &g->img_ptr[ri], &g->img_cap[ri]
        )) return false;
    }
    g->tri_short_reported = false;
    g->image_short_reported = false;

    // 4. R8 2048x2048 glyph atlas texture + upload buffer.
    g->atlas_tex = create_tex2d(dev, UI_ATLAS_DIM, UI_ATLAS_DIM, DXGI_FORMAT_R8_UNORM, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL);
    g->atlas_upload = create_buffer(dev, D3D12_HEAP_TYPE_UPLOAD, (uint64_t)UI_ATLAS_DIM * UI_ATLAS_DIM, D3D12_RESOURCE_STATE_GENERIC_READ);
    if (!g->atlas_tex || !g->atlas_upload) return false;
    if (FAILED(ID3D12Resource_Map(g->atlas_upload, 0u, &zero_r, (void **)&g->atlas_upload_ptr)) || !g->atlas_upload_ptr) return false;
    write_tex_srv(dev, g->atlas_tex, DXGI_FORMAT_R8_UNORM, srv_cpu(g, SRV_SLOT_ATLAS));

    // 5. Dummy 1x1 transparent RGBA8 texture (bound when no image slot is selected).
    static const uint8_t zero_px[4] = { 0u, 0u, 0u, 0u };
    bool prev_lost = g->device_lost;
    g->device_lost = false;
    if (!upload_rgba_to_tex(
        g, zero_px, 1u, 1u, 4u, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 0u, &g->dummy_tex, NULL
    )) {
        g->device_lost = prev_lost;
        return false;
    }
    write_tex_srv(dev, g->dummy_tex, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, srv_cpu(g, SRV_SLOT_DUMMY));
    write_tex_srv(dev, g->dummy_tex, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, srv_cpu(g, SRV_SLOT_TARGET));
    // SRV_SLOT_ATLAS_CT is never bound while atlas_ct_tex == NULL (encode_scene_pass binds
    // SRV_SLOT_DUMMY instead), so lazily writing it later cannot race in-flight command lists.
    write_tex_srv(dev, g->dummy_tex, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, srv_cpu(g, SRV_SLOT_ATLAS_CT));
    if (!flush_uploads(g)) { g->device_lost = true; return false; }
    uint64_t dummy_sig = last_upload_fence(g);
    g->device_lost = prev_lost;

    bool cfg_ok = configure_targets(g);
    bool waited = wait_fence_value(g, dummy_sig);
    reap_retired(g);
    if (!waited) { g->device_lost = true; return false; }
    return cfg_ok;
}

static bool ensure_ct_atlas_gpu(UiGpu *g) {
    if (!g || !g->shared || !g->shared->device || !g->srv_heap) return false;
    if (g->atlas_ct_tex && g->atlas_ct_upload && g->atlas_ct_upload_ptr) return true;
    ID3D12Device *dev = g->shared->device;
    uint64_t bytes = (uint64_t)UI_ATLAS_DIM * UI_ATLAS_DIM * 4uLL;
    ID3D12Resource *tex = create_tex2d(
        dev, UI_ATLAS_DIM, UI_ATLAS_DIM, DXGI_FORMAT_R8G8B8A8_UNORM,
        D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL
    );
    ID3D12Resource *up = tex
        ? create_buffer(dev, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ)
        : NULL;
    uint8_t *ptr = NULL;
    D3D12_RANGE zero_r = { 0u, 0u };
    HRESULT mhr = up ? ID3D12Resource_Map(up, 0u, &zero_r, (void **)&ptr) : E_OUTOFMEMORY;
    if (!tex || !up || FAILED(mhr) || !ptr) {
        if (up && SUCCEEDED(mhr)) ID3D12Resource_Unmap(up, 0u, &zero_r);
        COM_RELEASE(up);
        COM_RELEASE(tex);
        return false;
    }
    write_tex_srv(dev, tex, DXGI_FORMAT_R8G8B8A8_UNORM, srv_cpu(g, SRV_SLOT_ATLAS_CT));
    g->atlas_ct_tex = tex;
    g->atlas_ct_upload = up;
    g->atlas_ct_upload_ptr = ptr;
    return true;
}

UiGpu *ui_gpu_create(const UiWinSurface *surf, uint32_t width_pt, uint32_t height_pt, float scale) {
    UiGpu *g = calloc(1, sizeof(UiGpu));
    if (!g) return NULL;
    InitializeSRWLock(&g->pso_mu);
    InitializeConditionVariable(&g->shader_cv);
    if (surf) g->surf = *surf;
    if (env_is_one("BLOOD_UI_FORCE_WARP")) g->surf.prefer_warp = true;
    ui_gpu_refresh_cleartype();
    g->headless = (!surf || surf->kind == UI_WIN_SURFACE_HEADLESS);
    g->theme_light = g->surf.theme_light;
    g->width_pt = width_pt > 0u ? width_pt : 1u;
    g->height_pt = height_pt > 0u ? height_pt : 1u;
    g->scale = (isfinite(scale) && scale >= 0.5f) ? scale : 1.0f;

    g->fence_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    g->quads    = calloc(MAX_QUADS, sizeof(QuadInst));
    g->tris     = calloc(INITIAL_TRIS, sizeof(TriInst));
    if (g->tris) g->tris_cap = INITIAL_TRIS;
    g->tri_max_bytes = MAX_TRI_INST_BYTES;
    g->glyphs   = calloc(MAX_GLYPHS, sizeof(GlyphInst));
    g->clips    = calloc(MAX_CLIPS, sizeof(ClipRect));
    g->imgs     = calloc(INITIAL_IMAGE_INSTS, sizeof(ImageInst));
    if (g->imgs) g->imgs_cap = INITIAL_IMAGE_INSTS;
    g->image_max_bytes = MAX_IMAGE_INST_BYTES;
    g->text     = ui_text_create(g->scale);
    g->shared   = shared_acquire(g->surf.prefer_warp);

    if (!g->fence_ev || !g->quads || !g->tris || !g->glyphs || !g->clips || !g->imgs || !g->text || !g->shared) {
        ui_gpu_destroy(g);
        return NULL;
    }
    if (!create_gpu_objects(g)) {
        ui_gpu_destroy(g);
        return NULL;
    }
    return g;
}

void ui_gpu_destroy(UiGpu *g) {
    if (!g) return;
    // Stop and join the async shader-reload worker before freeing any GPU objects or returning
    // to a shell that may subsequently destroy its HWND, wake event, or callback context.
    AcquireSRWLockExclusive(&g->pso_mu);
    g->shader_shutdown = true;
    g->shader_ready_cb = NULL;
    g->shader_ready_ctx = NULL;
    free(g->shader_pending_src);
    g->shader_pending_src = NULL;
    g->shader_pending_len = 0u;
    HANDLE worker = g->shader_thread;
    g->shader_thread = NULL;
    WakeAllConditionVariable(&g->shader_cv);
    ReleaseSRWLockExclusive(&g->pso_mu);
    if (worker) {
        (void)WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
    }

    if (release_gpu_objects(g, false, false)) {
        if (g->shared) {
            shared_release(g->shared, g->surf.prefer_warp);
            g->shared = NULL;
        }
    } else {
        // Live device failed to drain: free CPU-only metadata and keep live
        // D3D12 COM references (and the shared queue) alive rather than risking GPU UAF.
        for (uint32_t i = 0u; i < MAX_IMAGES; i++) free(g->images[i].shadow);
        shader_blobs_release(&g->override_blobs);
        free(g->retired_res);
        if (g->frame_waitable) CloseHandle(g->frame_waitable);
    }
    if (g->fence_ev) {
        CloseHandle(g->fence_ev);
        g->fence_ev = NULL;
    }
    if (g->text) {
        ui_text_destroy(g->text);
        g->text = NULL;
    }
    free(g->ct_quads);
    free(g->strokes);
    free(g->imgs);
    free(g->clips);
    free(g->glyphs);
    free(g->tris);
    free(g->quads);
    free(g);
}

void ui_gpu_set_theme(UiGpu *g, bool light) {
    if (!g) return;
    g->theme_light = light;
    g->surf.theme_light = light;
}

bool ui_gpu_resize(UiGpu *g, uint32_t width_pt, uint32_t height_pt, float scale) {
    if (!g) return false;
    g->width_pt = width_pt > 0u ? width_pt : 1u;
    g->height_pt = height_pt > 0u ? height_pt : 1u;
    if (isfinite(scale) && scale >= 0.5f) {
        g->scale = scale;
        ui_text_set_scale(g->text, scale);
    }
    if (g->device_lost) return false;
    return configure_targets(g);
}

#define RECOVER_BACKOFF_MIN_US   50000uLL   // 50 ms
#define RECOVER_BACKOFF_MAX_US   2000000uLL // 2000 ms
#define RECOVER_HEALTHY_PRESENTS 4u

#ifdef UI_WIN_TEST
static bool g_test_force_recover_fail = false;
static bool g_test_force_signal_fail = false;
void ui_gpu_test_force_recover_fail(bool enable) { g_test_force_recover_fail = enable; }
void ui_gpu_test_force_signal_fail(bool enable) { g_test_force_signal_fail = enable; }
void ui_gpu_test_set_capture_backbuffer(UiGpu *g, bool enable) {
    if (g) g->test_capture_bb = enable;
}
void ui_gpu_test_set_cleartype_params(
    bool override_on, bool enabled, bool bgr, uint32_t gamma_milli,
    float enhanced_contrast, float cleartype_level, bool flat
) {
    AcquireSRWLockExclusive(&g_ct_lock);
    g_ct_cfg.test_override = override_on;
    g_ct_cfg.test_enabled = enabled;
    g_ct_cfg.test_params = (UiClearTypeParams){
        .gamma = (gamma_milli == 0u) ? 1.8f : ((float)gamma_milli * 0.001f),
        .enhanced_contrast = enhanced_contrast,
        .grayscale_enhanced_contrast = 1.0f,
        .cleartype_level = cleartype_level,
        .bgr = bgr,
        .flat = flat,
    };
    ReleaseSRWLockExclusive(&g_ct_lock);
}
bool ui_gpu_test_has_ct_atlas(const UiGpu *g) {
    return g && (g->atlas_ct_tex != NULL || g->atlas_ct_upload != NULL);
}
#endif

static void note_recover_failed(UiGpu *g) {
    uint64_t next_bo = (g->recover_backoff_us == 0uLL)
        ? RECOVER_BACKOFF_MIN_US
        : g->recover_backoff_us * 2uLL;
    if (next_bo > RECOVER_BACKOFF_MAX_US) next_bo = RECOVER_BACKOFF_MAX_US;
    g->recover_backoff_us = next_bo;
    g->next_recover_us = now_us() + next_bo;
    g->healthy_presents = 0u;
}

bool ui_gpu_recover_device_removed(UiGpu *g) {
    if (!g) return false;
    g->device_removed_count++;
    g->healthy_presents = 0u;
    UiWinShared *old_shared = g->shared;
    uint64_t stale_gen = g->dev_gen;
    bool old_removed = !old_shared || !old_shared->device ||
                       ID3D12Device_GetDeviceRemovedReason(old_shared->device) != S_OK;

    // Release per-window objects while old_shared is still ref-held (skips fence wait if device is removed).
    // Retain bounded CPU shadow copies of images[] and compiled override DXBC blobs for restore.
    if (!release_gpu_objects(g, old_removed, true)) {
        g->device_lost = true;
        note_recover_failed(g);
        return false;
    }

    // Acquire or create a brand-new refcounted generation without mutating old_shared for other windows.
    UiWinShared *fresh = NULL;
#ifdef UI_WIN_TEST
    if (!g_test_force_recover_fail) {
        fresh = shared_acquire_next(stale_gen, g->surf.prefer_warp);
    }
#else
    fresh = shared_acquire_next(stale_gen, g->surf.prefer_warp);
#endif
    ID3D12PipelineState *stale_ov[UI_PSO_COUNT] = { 0 };
    AcquireSRWLockExclusive(&g->pso_mu);
    g->shared = fresh;
    g->dev_gen = fresh ? fresh->generation : stale_gen;
    // Drop any override PSOs the reload worker published against old_shared during the swap;
    // their retained DXBC blobs will be rebuilt on fresh below.
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
        stale_ov[i] = g->override_psos[i];
        g->override_psos[i] = NULL;
    }
    ReleaseSRWLockExclusive(&g->pso_mu);
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) COM_RELEASE(stale_ov[i]);

    // Drop this window's ref on old_shared AFTER releasing its per-window resources.
    if (old_shared) {
        shared_release(old_shared, g->surf.prefer_warp);
    }
    if (!g->shared) {
        g->device_lost = true;
        note_recover_failed(g);
        return false;
    }

    if (!create_gpu_objects(g)) {
        if (release_gpu_objects(g, device_is_removed(g), true)) {
            ID3D12PipelineState *fail_ov[UI_PSO_COUNT] = { 0 };
            AcquireSRWLockExclusive(&g->pso_mu);
            UiWinShared *drop = g->shared;
            g->shared = NULL;
            for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
                fail_ov[i] = g->override_psos[i];
                g->override_psos[i] = NULL;
            }
            ReleaseSRWLockExclusive(&g->pso_mu);
            for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) COM_RELEASE(fail_ov[i]);
            if (drop) shared_release(drop, g->surf.prefer_warp);
        }
        g->device_lost = true;
        note_recover_failed(g);
        return false;
    }

    // Re-upload retained images[] from their CPU shadow copies.
    g->device_lost = false;
    bool restored_any = false;
    for (uint32_t i = 0u; i < MAX_IMAGES; i++) {
        TexSlot *ts = &g->images[i];
        if (!ts->shadow || ts->w == 0u || ts->h == 0u) continue;
        if (upload_and_bind_slot(
            g, ts, ts->shadow, ts->w, ts->h, ts->w * 4u, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
        )) {
            restored_any = true;
        } else if (g->device_lost) {
            note_recover_failed(g);
            return false;
        }
    }
    if (restored_any && !drain_uploads_and_reap(g)) {
        note_recover_failed(g);
        return false;
    }

    // Rebuild active per-window override PSOs from retained SM 5.1 DXBC blobs on the new device.
    UiShaderBlobs snap = { 0 };
    AcquireSRWLockShared(&g->pso_mu);
    uint64_t snap_gen = g->active_pso_gen;
    for (uint32_t i = 0u; i < UI_SH_COUNT; i++) {
        if (g->override_blobs.b[i]) {
            IUnknown_AddRef((IUnknown *)g->override_blobs.b[i]);
            snap.b[i] = g->override_blobs.b[i];
        }
    }
    ReleaseSRWLockShared(&g->pso_mu);
    if (shader_blobs_any(&snap)) {
        ID3D12PipelineState *rebuilt[UI_PSO_COUNT] = { 0 };
        bool built = build_psos_from_blobs(g->shared->device, g->shared->root_sig, &snap, rebuilt, NULL, 0u);
        shader_blobs_release(&snap);
        if (built) {
            ID3D12PipelineState *drop_psos[UI_PSO_COUNT] = { 0 };
            AcquireSRWLockExclusive(&g->pso_mu);
            if (g->active_pso_gen == snap_gen && g->shared == fresh && g->dev_gen == fresh->generation) {
                for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
                    drop_psos[i] = g->override_psos[i];
                    g->override_psos[i] = rebuilt[i];
                }
            } else {
                for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) drop_psos[i] = rebuilt[i];
            }
            ReleaseSRWLockExclusive(&g->pso_mu);
            for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) COM_RELEASE(drop_psos[i]);
        }
    }

    // Keep recover_backoff_us armed until RECOVER_HEALTHY_PRESENTS consecutive frames present
    // and signal cleanly so persistent immediate device removal backs off instead of spinning.
    g->device_lost = false;
    g->next_recover_us = 0uLL;
    g->healthy_presents = 0u;
    ui_text_mark_all_dirty(g->text);
    return true;
}

static bool check_device_ok(UiGpu *g) {
    if (!g) return false;
    bool need_recover = g->device_lost;
    if (!g->shared || !g->shared->device) {
        need_recover = true;
    } else {
        HRESULT reason = ID3D12Device_GetDeviceRemovedReason(g->shared->device);
        if (reason != S_OK || shared_has_newer_gen(g->dev_gen, g->surf.prefer_warp)) {
            need_recover = true;
        }
    }
    if (!need_recover) {
        return true;
    }
    uint64_t now = now_us();
    if (g->next_recover_us != 0uLL && now < g->next_recover_us) {
        return false;
    }
    return ui_gpu_recover_device_removed(g);
}

// -----------------------------------------------------------------------------
// Async per-window HLSL shader reload (lazy inbox d3dcompiler_47.dll, SM 5.1)
// -----------------------------------------------------------------------------
typedef HRESULT (WINAPI *UiPfnD3DCompile)(
    LPCVOID pSrcData,
    SIZE_T SrcDataSize,
    LPCSTR pSourceName,
    const D3D_SHADER_MACRO *pDefines,
    void *pInclude,
    LPCSTR pEntrypoint,
    LPCSTR pTarget,
    UINT Flags1,
    UINT Flags2,
    ID3DBlob **ppCode,
    ID3DBlob **ppErrorMsgs
);

static SRWLOCK         g_d3dc_lock = SRWLOCK_INIT;
static bool            g_d3dc_tried = false;
static UiPfnD3DCompile g_d3dc_fn = NULL;

static UiPfnD3DCompile load_d3dcompile(void) {
    AcquireSRWLockExclusive(&g_d3dc_lock);
    if (!g_d3dc_tried) {
        g_d3dc_tried = true;
        // Keep the module mapped for process lifetime so ID3DBlob vtables remain valid and
        // concurrent reloads across windows never race with FreeLibrary.
        HMODULE mod = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (mod) {
            g_d3dc_fn = (UiPfnD3DCompile)(void *)GetProcAddress(mod, "D3DCompile");
        }
    }
    UiPfnD3DCompile fn = g_d3dc_fn;
    ReleaseSRWLockExclusive(&g_d3dc_lock);
    return fn;
}

static void copy_shader_diag(const char *raw, char *dst, size_t cap) {
    if (!dst || cap == 0u) return;
    if (!raw || !raw[0]) {
        snprintf(dst, cap, "%s", "unknown shader compile error");
        return;
    }
    const char *hit = strstr(raw, ": error ");
    if (!hit) hit = strstr(raw, ": error:");
    if (!hit) hit = strstr(raw, "error X");
    const char *start = raw;
    if (hit) {
        const char *ls = hit;
        while (ls > raw && ls[-1] != '\n' && ls[-1] != '\r') ls--;
        start = ls;
    }
    size_t w = 0u;
    for (const char *p = start; *p && w + 1u < cap; p++) {
        if (*p == '\n' || *p == '\r') {
            if (hit) break;
            if (w > 0u && dst[w - 1u] != ' ') dst[w++] = ' ';
        } else if (*p == '\t') {
            dst[w++] = ' ';
        } else {
            dst[w++] = *p;
        }
    }
    dst[w] = '\0';
}

// Returns true iff FXC reported only missing-entrypoint errors (X3501) with no other compile error.
static bool is_missing_entrypoint_only(const char *raw) {
    if (!raw) return false;
    bool saw_x3501 = false;
    const char *p = raw;
    while ((p = strstr(p, "error ")) != NULL) {
        if (strncmp(p, "error X3501", 11u) == 0) {
            saw_x3501 = true;
        } else {
            return false;
        }
        p += 6;
    }
    return saw_x3501;
}

static bool shader_req_cancelled(UiGpu *g, uint64_t seq) {
    AcquireSRWLockShared(&g->pso_mu);
    bool cancel = g->shader_shutdown || (seq != g->shader_reload_req_seq);
    ReleaseSRWLockShared(&g->pso_mu);
    return cancel;
}

typedef enum UiCompileRes {
    UI_COMPILE_OK = 0,
    UI_COMPILE_MISSING = 1,
    UI_COMPILE_ERR = 2,
} UiCompileRes;

static UiCompileRes compile_hlsl_entry(
    UiPfnD3DCompile compile_fn,
    const char *src, size_t len,
    const char *entry, const char *target,
    ID3DBlob **out_blob, char *diag, size_t diag_cap
) {
    *out_blob = NULL;
    ID3DBlob *code = NULL;
    ID3DBlob *errs = NULL;
    // pInclude = NULL keeps runtime compilation strictly in-memory (no filesystem reads).
    HRESULT hr = compile_fn(
        src, (SIZE_T)len, "shaders.hlsl", NULL, NULL,
        entry, target, UI_D3DCOMPILE_OPT_L3, 0u, &code, &errs
    );
    if (SUCCEEDED(hr) && code) {
        COM_RELEASE(errs);
        *out_blob = code;
        return UI_COMPILE_OK;
    }
    COM_RELEASE(code);
    const char *msg = NULL;
    char *owned_msg = NULL;
    if (errs) {
        const char *ep = (const char *)ID3D10Blob_GetBufferPointer(errs);
        size_t en = (size_t)ID3D10Blob_GetBufferSize(errs);
        if (ep && en > 0u) {
            owned_msg = malloc(en + 1u);
            if (owned_msg) {
                memcpy(owned_msg, ep, en);
                owned_msg[en] = '\0';
                msg = owned_msg;
            }
        }
    }
    UiCompileRes res = UI_COMPILE_ERR;
    if (msg && is_missing_entrypoint_only(msg)) {
        res = UI_COMPILE_MISSING;
    } else if (msg && msg[0]) {
        copy_shader_diag(msg, diag, diag_cap);
    } else if (diag && diag_cap > 0u) {
        snprintf(diag, diag_cap, "%s (%s) compile failed (0x%08lx)", entry, target, (unsigned long)hr);
    }
    free(owned_msg);
    COM_RELEASE(errs);
    return res;
}

typedef struct UiPsoSpec {
    const char *name;
    const char *vs_name;
    const char *ps_name;
    uint32_t    vs_slot;
    uint32_t    ps_slot;
    UiBlendMode blend;
} UiPsoSpec;

static const UiPsoSpec k_ui_pso_specs[UI_PSO_COUNT] = {
    [UI_PSO_QUAD]     = { "quad",     "quad_vs",     "quad_fs",     UI_SH_QUAD_VS,     UI_SH_QUAD_FS,     UI_BLEND_PREMUL    },
    [UI_PSO_VIBRANCY] = { "vibrancy", "quad_vs",     "vibrancy_fs", UI_SH_QUAD_VS,     UI_SH_VIBRANCY_FS, UI_BLEND_VIBRANCY  },
    [UI_PSO_TRI]      = { "tri",      "tri_vs",      "tri_fs",      UI_SH_TRI_VS,      UI_SH_TRI_FS,      UI_BLEND_PREMUL    },
    [UI_PSO_GLYPH]    = { "glyph",    "glyph_vs",    "glyph_fs",    UI_SH_GLYPH_VS,    UI_SH_GLYPH_FS,    UI_BLEND_PREMUL    },
    [UI_PSO_STROKE]   = { "stroke",   "stroke_vs",   "stroke_fs",   UI_SH_STROKE_VS,   UI_SH_STROKE_FS,   UI_BLEND_PREMUL    },
    [UI_PSO_IMAGE]    = { "image",    "image_vs",    "image_fs",    UI_SH_IMAGE_VS,    UI_SH_IMAGE_FS,    UI_BLEND_PREMUL    },
    [UI_PSO_GLYPH_CT] = { "glyph_ct", "glyph_ct_vs", "glyph_ct_fs", UI_SH_GLYPH_CT_VS, UI_SH_GLYPH_CT_FS, UI_BLEND_CLEARTYPE },
};

static bool compile_hlsl_blobs(
    UiGpu *g, uint64_t seq,
    const char *src, size_t len,
    UiShaderBlobs *out, bool *out_cancelled,
    char *diag, size_t diag_cap
) {
    memset(out, 0, sizeof(*out));
    *out_cancelled = false;
    if (diag && diag_cap > 0u) diag[0] = '\0';

    UiPfnD3DCompile compile_fn = load_d3dcompile();
    if (!compile_fn) {
        copy_shader_diag("d3dcompiler_47.dll unavailable", diag, diag_cap);
        return false;
    }

    static const struct { const char *entry; const char *target; } k_entries[UI_SH_COUNT] = {
        [UI_SH_QUAD_VS]     = { "quad_vs",     "vs_5_1" },
        [UI_SH_QUAD_FS]     = { "quad_fs",     "ps_5_1" },
        [UI_SH_VIBRANCY_FS] = { "vibrancy_fs", "ps_5_1" },
        [UI_SH_TRI_VS]      = { "tri_vs",      "vs_5_1" },
        [UI_SH_TRI_FS]      = { "tri_fs",      "ps_5_1" },
        [UI_SH_GLYPH_VS]    = { "glyph_vs",    "vs_5_1" },
        [UI_SH_GLYPH_FS]    = { "glyph_fs",    "ps_5_1" },
        [UI_SH_STROKE_VS]   = { "stroke_vs",   "vs_5_1" },
        [UI_SH_STROKE_FS]   = { "stroke_fs",   "ps_5_1" },
        [UI_SH_IMAGE_VS]    = { "image_vs",    "vs_5_1" },
        [UI_SH_IMAGE_FS]    = { "image_fs",    "ps_5_1" },
        [UI_SH_GLYPH_CT_VS] = { "glyph_ct_vs", "vs_5_1" },
        [UI_SH_GLYPH_CT_FS] = { "glyph_ct_fs", "ps_5_1" },
    };

    for (uint32_t i = 0u; i < UI_SH_COUNT; i++) {
        if (shader_req_cancelled(g, seq)) {
            shader_blobs_release(out);
            *out_cancelled = true;
            return false;
        }
        UiCompileRes r = compile_hlsl_entry(
            compile_fn, src, len, k_entries[i].entry, k_entries[i].target,
            &out->b[i], diag, diag_cap
        );
        if (r == UI_COMPILE_ERR) {
            shader_blobs_release(out);
            return false;
        }
    }

    // Never mix an embedded SM 6.0 DXIL stage with a runtime SM 5.1 DXBC stage in one PSO:
    // every overridden PSO must supply both its VS and PS in the same HLSL source.
    if (out->b[UI_SH_QUAD_VS] && !out->b[UI_SH_QUAD_FS] && !out->b[UI_SH_VIBRANCY_FS]) {
        copy_shader_diag("quad_vs requires matching quad_fs or vibrancy_fs in the same HLSL source", diag, diag_cap);
        shader_blobs_release(out);
        return false;
    }
    bool any_pso = false;
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
        const UiPsoSpec *sp = &k_ui_pso_specs[i];
        bool has_vs = out->b[sp->vs_slot] != NULL;
        bool has_ps = out->b[sp->ps_slot] != NULL;
        if (has_ps && !has_vs) {
            if (diag && diag_cap > 0u) {
                snprintf(diag, diag_cap, "%s requires matching %s in the same HLSL source", sp->ps_name, sp->vs_name);
            }
            shader_blobs_release(out);
            return false;
        }
        if (has_vs && !has_ps && sp->vs_slot != UI_SH_QUAD_VS) {
            if (diag && diag_cap > 0u) {
                snprintf(diag, diag_cap, "%s requires matching %s in the same HLSL source", sp->vs_name, sp->ps_name);
            }
            shader_blobs_release(out);
            return false;
        }
        if (has_vs && has_ps) any_pso = true;
    }
    if (!any_pso) {
        copy_shader_diag("no supported shader entry points found", diag, diag_cap);
        shader_blobs_release(out);
        return false;
    }
    return true;
}

static bool build_psos_from_blobs(
    ID3D12Device *dev, ID3D12RootSignature *rs,
    const UiShaderBlobs *blobs,
    ID3D12PipelineState *out[UI_PSO_COUNT],
    char *diag, size_t diag_cap
) {
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) out[i] = NULL;
    if (!dev || !rs || !blobs) return false;
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
        const UiPsoSpec *sp = &k_ui_pso_specs[i];
        ID3DBlob *vs = blobs->b[sp->vs_slot];
        ID3DBlob *ps = blobs->b[sp->ps_slot];
        if (!vs || !ps) continue;
        HRESULT hr = S_OK;
        out[i] = make_pso_ex(
            dev, rs,
            (const uint8_t *)ID3D10Blob_GetBufferPointer(vs), (size_t)ID3D10Blob_GetBufferSize(vs),
            (const uint8_t *)ID3D10Blob_GetBufferPointer(ps), (size_t)ID3D10Blob_GetBufferSize(ps),
            DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, sp->blend, false, &hr
        );
        if (!out[i]) {
            if (diag && diag_cap > 0u) {
                snprintf(diag, diag_cap, "CreateGraphicsPipelineState(%s) failed (0x%08lx)",
                         sp->name, (unsigned long)hr);
            }
            for (uint32_t j = 0u; j < UI_PSO_COUNT; j++) COM_RELEASE(out[j]);
            return false;
        }
    }
    return true;
}

static DWORD WINAPI shader_worker_proc(LPVOID param) {
    UiGpu *g = (UiGpu *)param;
    for (;;) {
        AcquireSRWLockExclusive(&g->pso_mu);
        while (!g->shader_shutdown && !g->shader_pending_src) {
            (void)SleepConditionVariableSRW(&g->shader_cv, &g->pso_mu, INFINITE, 0u);
        }
        if (g->shader_shutdown) {
            ReleaseSRWLockExclusive(&g->pso_mu);
            return 0u;
        }
        char *src = g->shader_pending_src;
        size_t len = g->shader_pending_len;
        uint64_t my_seq = g->shader_pending_seq;
        g->shader_pending_src = NULL;
        g->shader_pending_len = 0u;
        bool superseded = (my_seq != g->shader_reload_req_seq);
        ReleaseSRWLockExclusive(&g->pso_mu);

        if (superseded) {
            free(src);
            continue;
        }

        uint64_t t0 = now_us();
        char diag[512] = { 0 };
        UiShaderBlobs blobs = { 0 };
        bool cancelled = false;
        bool ok = compile_hlsl_blobs(g, my_seq, src, len, &blobs, &cancelled, diag, sizeof(diag));
        free(src);
        if (cancelled) continue;

        void (*cb)(void *) = NULL;
        void *cb_ctx = NULL;
        bool committed = false;

        if (ok) {
            // Retry up to twice if TDR swaps g->shared while CreateGraphicsPipelineState runs.
            for (int attempt = 0; attempt < 3; attempt++) {
                AcquireSRWLockShared(&g->pso_mu);
                if (g->shader_shutdown || my_seq != g->shader_reload_req_seq) {
                    ReleaseSRWLockShared(&g->pso_mu);
                    cancelled = true;
                    break;
                }
                UiWinShared *sh = g->shared;
                uint64_t sh_gen = g->dev_gen;
                if (sh) shared_retain(sh);
                ReleaseSRWLockShared(&g->pso_mu);

                if (!sh || !sh->device || !sh->root_sig) {
                    if (sh) shared_release(sh, g->surf.prefer_warp);
                    copy_shader_diag("renderer device unavailable", diag, sizeof(diag));
                    ok = false;
                    break;
                }

                ID3D12PipelineState *cand[UI_PSO_COUNT] = { 0 };
                bool built = build_psos_from_blobs(sh->device, sh->root_sig, &blobs, cand, diag, sizeof(diag));
                uint64_t t1 = now_us();
                uint32_t elapsed_ms = (uint32_t)((t1 >= t0 ? (t1 - t0) : 0uLL) / 1000uLL);

                ID3D12PipelineState *old_psos[UI_PSO_COUNT] = { 0 };
                UiShaderBlobs old_blobs = { 0 };
                bool retry_dev = false;

                AcquireSRWLockExclusive(&g->pso_mu);
                if (g->shader_shutdown || my_seq != g->shader_reload_req_seq) {
                    cancelled = true;
                } else if (g->shared != sh || g->dev_gen != sh_gen) {
                    retry_dev = true;
                } else if (built) {
                    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
                        old_psos[i] = g->override_psos[i];
                        g->override_psos[i] = cand[i];
                        cand[i] = NULL;
                    }
                    old_blobs = g->override_blobs;
                    g->override_blobs = blobs;
                    memset(&blobs, 0, sizeof(blobs));
                    g->active_pso_gen++;
                    g->shader_reload_state = 2u;
                    g->shader_reload_ms = elapsed_ms;
                    snprintf(g->shader_reload_msg, sizeof(g->shader_reload_msg),
                             "Shaders reloaded (%u ms)", elapsed_ms);
                    g->shader_reload_gen++;
                    cb = g->shader_ready_cb;
                    cb_ctx = g->shader_ready_ctx;
                    committed = true;
                } else {
                    g->shader_reload_state = 3u;
                    g->shader_reload_ms = elapsed_ms;
                    snprintf(g->shader_reload_msg, sizeof(g->shader_reload_msg), "%s",
                             diag[0] ? diag : "shader pipeline creation failed");
                    g->shader_reload_gen++;
                    cb = g->shader_ready_cb;
                    cb_ctx = g->shader_ready_ctx;
                    committed = true;
                }
                ReleaseSRWLockExclusive(&g->pso_mu);

                // In-flight frames keep their own AddRef in g->ring_psos[ri], so releasing
                // old_psos here only destroys PSOs with zero active GPU references.
                for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
                    COM_RELEASE(cand[i]);
                    COM_RELEASE(old_psos[i]);
                }
                shader_blobs_release(&old_blobs);
                shared_release(sh, g->surf.prefer_warp);

                if (!retry_dev) break;
            }
            if (!committed && !cancelled && ok) {
                copy_shader_diag("renderer device changed during shader reload", diag, sizeof(diag));
                ok = false;
            }
        }

        shader_blobs_release(&blobs);
        if (!committed && !cancelled && !ok) {
            uint64_t t1 = now_us();
            uint32_t elapsed_ms = (uint32_t)((t1 >= t0 ? (t1 - t0) : 0uLL) / 1000uLL);
            AcquireSRWLockExclusive(&g->pso_mu);
            if (!g->shader_shutdown && my_seq == g->shader_reload_req_seq) {
                g->shader_reload_state = 3u;
                g->shader_reload_ms = elapsed_ms;
                snprintf(g->shader_reload_msg, sizeof(g->shader_reload_msg), "%s",
                         diag[0] ? diag : "shader compile error");
                g->shader_reload_gen++;
                cb = g->shader_ready_cb;
                cb_ctx = g->shader_ready_ctx;
            }
            ReleaseSRWLockExclusive(&g->pso_mu);
        }

        if (cb) cb(cb_ctx);
    }
}

void ui_gpu_set_shader_ready_cb(UiGpu *g, void (*cb)(void *), void *ctx) {
    if (!g) return;
    AcquireSRWLockExclusive(&g->pso_mu);
    g->shader_ready_cb = cb;
    g->shader_ready_ctx = ctx;
    ReleaseSRWLockExclusive(&g->pso_mu);
}

bool ui_gpu_reload_shaders_async(UiGpu *g, const uint8_t *hlsl_src, uint64_t len) {
    if (!g || !hlsl_src || len == 0uLL || len > MAX_SHADER_SRC_BYTES) return false;
    char *copy = malloc((size_t)len + 1u);
    if (!copy) return false;
    memcpy(copy, hlsl_src, (size_t)len);
    copy[len] = '\0';

    AcquireSRWLockExclusive(&g->pso_mu);
    if (g->shader_shutdown || !g->shared || !g->shared->device) {
        ReleaseSRWLockExclusive(&g->pso_mu);
        free(copy);
        return false;
    }
    if (!g->shader_thread) {
        HANDLE th = CreateThread(NULL, 0u, shader_worker_proc, g, 0u, NULL);
        if (!th) {
            ReleaseSRWLockExclusive(&g->pso_mu);
            free(copy);
            return false;
        }
        g->shader_thread = th;
    }
    free(g->shader_pending_src);
    g->shader_pending_src = copy;
    g->shader_pending_len = (size_t)len;
    g->shader_pending_seq = ++g->shader_reload_req_seq;
    g->shader_reload_state = 1u; // BUSY
    WakeConditionVariable(&g->shader_cv);
    ReleaseSRWLockExclusive(&g->pso_mu);
    return true;
}

uint64_t ui_gpu_shader_reload_status(UiGpu *g, uint8_t *msg_out, uint64_t msg_cap) {
    if (!g) return 0uLL;
    AcquireSRWLockShared(&g->pso_mu);
    uint32_t gen = (uint32_t)(g->shader_reload_gen & 0xFFFFFFFFuLL);
    uint64_t st  = (uint64_t)(g->shader_reload_state & 0xFu);
    uint64_t ms  = (uint64_t)(g->shader_reload_ms > 0xFFFFu ? 0xFFFFu : g->shader_reload_ms);
    size_t n = strlen(g->shader_reload_msg);
    if (n > 0xFFFu) n = 0xFFFu;
    if (msg_out && msg_cap > 0uLL) {
        if (n > (size_t)msg_cap) n = (size_t)msg_cap;
        if (n > 0u) memcpy(msg_out, g->shader_reload_msg, n);
    } else {
        n = 0u;
    }
    ReleaseSRWLockShared(&g->pso_mu);
    return (uint64_t)gen | (st << 32) | (ms << 36) | ((uint64_t)n << 52);
}

// -----------------------------------------------------------------------------
// Draw helpers (7 instanced scene PSOs, DrawInstanced(6, count, 0, first))
// -----------------------------------------------------------------------------
static inline bool glyph_ct_get(const uint32_t *bits, uint32_t i) {
    return (bits[i >> 5u] & (1u << (i & 31u))) != 0u;
}

static inline void glyph_ct_clear(uint32_t *bits, uint32_t i) {
    bits[i >> 5u] &= ~(1u << (i & 31u));
}

static inline void glyph_bit_set(uint32_t *bits, uint32_t i) {
    bits[i >> 5u] |= (1u << (i & 31u));
}

static void set_draw_cb(
    ID3D12GraphicsCommandList *cmd, uint32_t base_inst, uint32_t clip_cnt,
    uint32_t img_flags, uint32_t draw_pad
) {
    uint32_t vals[4] = { base_inst, clip_cnt, img_flags, draw_pad };
    ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(cmd, 0u, 4u, vals, 0u);
}

static void draw_quads(
    UiGpu *g, ID3D12GraphicsCommandList *cmd, const UiPsoSet *psos,
    uint32_t first, uint32_t count, uint32_t clip_cnt
) {
    uint32_t i = first, end = first + count;
    while (i < end) {
        bool is_vib = (g->quads[i].kind == 1u);
        uint32_t j = i + 1u;
        while (j < end && (g->quads[j].kind == 1u) == is_vib) j++;
        ID3D12GraphicsCommandList_SetPipelineState(cmd, is_vib ? psos->pso[UI_PSO_VIBRANCY] : psos->pso[UI_PSO_QUAD]);
        set_draw_cb(cmd, i, clip_cnt, 0u, 0u);
        ID3D12GraphicsCommandList_DrawInstanced(cmd, 6u, j - i, 0u, i);
        i = j;
    }
}

static void draw_simple(
    ID3D12GraphicsCommandList *cmd, ID3D12PipelineState *pso,
    uint32_t first, uint32_t count, uint32_t clip_cnt
) {
    if (count == 0u) return;
    ID3D12GraphicsCommandList_SetPipelineState(cmd, pso);
    set_draw_cb(cmd, first, clip_cnt, 0u, 0u);
    ID3D12GraphicsCommandList_DrawInstanced(cmd, 6u, count, 0u, first);
}

static inline uint32_t glyph_draw_mode(const UiGpu *g, uint32_t i, bool use_ct, bool bg_opaque) {
    if (use_ct && glyph_ct_get(g->glyph_ct_bits, i)) return 2u;
    if (bg_opaque || glyph_ct_get(g->glyph_op_bits, i)) return 1u;
    return 0u;
}

static void draw_glyphs(
    const UiGpu *g, ID3D12GraphicsCommandList *cmd, const UiPsoSet *psos,
    uint32_t first, uint32_t count, uint32_t clip_cnt,
    bool use_ct, uint32_t ct_params, bool bg_opaque, uint32_t gray_params
) {
    if (count == 0u) return;
    if (!use_ct && bg_opaque) {
        ID3D12GraphicsCommandList_SetPipelineState(cmd, psos->pso[UI_PSO_GLYPH]);
        set_draw_cb(cmd, first, clip_cnt, 0u, gray_params);
        ID3D12GraphicsCommandList_DrawInstanced(cmd, 6u, count, 0u, first);
        return;
    }
    uint32_t i = first, end = first + count;
    while (i < end) {
        uint32_t mode = glyph_draw_mode(g, i, use_ct, bg_opaque);
        uint32_t j = i + 1u;
        while (j < end && glyph_draw_mode(g, j, use_ct, bg_opaque) == mode) j++;
        ID3D12GraphicsCommandList_SetPipelineState(
            cmd, (mode == 2u) ? psos->pso[UI_PSO_GLYPH_CT] : psos->pso[UI_PSO_GLYPH]
        );
        uint32_t pad = (mode == 2u) ? ct_params
                     : ((mode == 1u) ? gray_params : (gray_params | UI_GRAY_SRGB_ALPHA_BIT));
        set_draw_cb(cmd, i, clip_cnt, 0u, pad);
        ID3D12GraphicsCommandList_DrawInstanced(cmd, 6u, j - i, 0u, i);
        i = j;
    }
}

static void draw_images(
    UiGpu *g, ID3D12GraphicsCommandList *cmd, const UiPsoSet *psos,
    uint32_t first, uint32_t count, uint32_t clip_cnt
) {
    if (count == 0u) return;
    ID3D12GraphicsCommandList_SetPipelineState(cmd, psos->pso[UI_PSO_IMAGE]);
    uint32_t i = first, end = first + count;
    while (i < end) {
        uint32_t raw = g->imgs[i].image;
        uint32_t j = i + 1u;
        while (j < end && g->imgs[j].image == raw) j++;
        uint32_t srv_slot = 0u;
        uint32_t img_flags = 0u;
        if ((raw & UI_IMAGE_EXTERNAL) != 0u) {
            uint32_t es = raw & ~UI_IMAGE_EXTERNAL;
            if (es >= 1u && es <= UI_MAX_EXTERNAL && g->externals[es - 1u].tex) {
                srv_slot = g->externals[es - 1u].srv_slot;
                img_flags = g->externals[es - 1u].premul ? 1u : 0u;
                g->drawn_ext_mask[(es - 1u) >> 6] |= 1uLL << ((es - 1u) & 63u);
            }
        } else if (raw >= 1u && raw <= MAX_IMAGES && g->images[raw - 1u].tex) {
            srv_slot = g->images[raw - 1u].srv_slot;
            g->drawn_img_mask[(raw - 1u) >> 6] |= 1uLL << ((raw - 1u) & 63u);
        }
        if (srv_slot != 0u) {
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cmd, 4u, srv_gpu(g, srv_slot));
            set_draw_cb(cmd, i, clip_cnt, img_flags, 0u);
            ID3D12GraphicsCommandList_DrawInstanced(cmd, 6u, j - i, 0u, i);
        }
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

static uint32_t collect_stroke_bands(
    const StrokeInst *s_src, uint32_t first, uint32_t count,
    uint32_t max_band, UiGlyphBand *out_bands
) {
    if (!s_src || count == 0u || max_band == 0u) return 0u;
    uint32_t si = first, se = first + count, bn = 0u;
    while (si < se && bn <= UI_MAX_DRAW_BAND) {
        uint32_t b = ui_stroke_band(&s_src[si]);
        uint32_t s_end = ui_stroke_band_end(s_src, si, se, b);
        out_bands[bn++] = (UiGlyphBand){ .band = b, .first = si, .count = s_end - si };
        si = s_end;
    }
    return bn;
}

static uint32_t shape_layer_glyphs(
    UiText *text,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    bool overlay, uint32_t max_band, const uint32_t run_mask[UI_BAND_MASK_WORDS],
    GlyphInst *glyphs, uint32_t start,
    ClipRect *clips, uint32_t *clip_count, uint32_t fb_cn,
    UiGlyphBand *out_bands, uint32_t *out_band_n
) {
    *out_band_n = 0u;
    if (max_band == 0u) {
        return ui_text_shape(
            text, runs, run_count, text_bytes, text_len, overlay,
            glyphs, start, MAX_GLYPHS, clips, clip_count, MAX_CLIPS, fb_cn
        );
    }
    uint32_t cur = start;
    uint32_t bn = 0u;
    for (uint32_t b = ui_band_mask_next(run_mask, 0u); b <= max_band; b = ui_band_mask_next(run_mask, b + 1u)) {
        if (cur >= MAX_GLYPHS) break;
        uint32_t n = ui_text_shape_band(
            text, runs, run_count, text_bytes, text_len, overlay, b,
            glyphs, cur, MAX_GLYPHS, clips, clip_count, MAX_CLIPS, fb_cn
        );
        if (n > 0u) {
            out_bands[bn++] = (UiGlyphBand){ .band = b, .first = cur, .count = n };
            cur += n;
        }
    }
    *out_band_n = bn;
    return cur - start;
}

static void draw_layer(
    UiGpu *g, ID3D12GraphicsCommandList *cmd, const UiPsoSet *psos,
    uint32_t max_band, const uint32_t mask[UI_BAND_MASK_WORDS],
    uint32_t q_first, uint32_t q_count,
    uint32_t t_first, uint32_t t_count,
    uint32_t i_first, uint32_t i_count,
    uint32_t s_first, uint32_t s_count,
    const UiGlyphBand *s_bands, uint32_t s_band_n,
    uint32_t ig_first, uint32_t ig_count,
    const UiGlyphBand *ig_bands, uint32_t ig_band_n,
    uint32_t g_first, uint32_t g_count,
    const UiGlyphBand *g_bands, uint32_t g_band_n,
    uint32_t clip_cnt, bool use_ct, uint32_t ct_params, bool bg_opaque, uint32_t gray_params
) {
    if (max_band == 0u) {
        draw_quads(g, cmd, psos, q_first, q_count, clip_cnt);
        draw_simple(cmd, psos->pso[UI_PSO_TRI], t_first, t_count, clip_cnt);
        draw_images(g, cmd, psos, i_first, i_count, clip_cnt);
        draw_simple(cmd, psos->pso[UI_PSO_STROKE], s_first, s_count, clip_cnt);
        draw_glyphs(g, cmd, psos, ig_first, ig_count, clip_cnt, false, 0u, bg_opaque, gray_params);
        draw_glyphs(g, cmd, psos, g_first, g_count, clip_cnt, use_ct, ct_params, bg_opaque, gray_params);
        return;
    }
    uint32_t qi = q_first, qe = q_first + q_count;
    uint32_t ti = t_first, te = t_first + t_count;
    uint32_t ii = i_first, ie = i_first + i_count;
    uint32_t si = 0u, igi = 0u, gi = 0u;
    for (uint32_t b = ui_band_mask_next(mask, 0u); b <= max_band; b = ui_band_mask_next(mask, b + 1u)) {
        if (qi < qe && ui_draw_band(g->quads[qi].flags) == b) {
            uint32_t q_end = ui_quad_band_end(g->quads, qi, qe, b);
            draw_quads(g, cmd, psos, qi, q_end - qi, clip_cnt);
            qi = q_end;
        }
        if (ti < te && ui_tri_band(&g->tris[ti]) == b) {
            uint32_t t_end = ui_tri_band_end(g->tris, ti, te, b);
            draw_simple(cmd, psos->pso[UI_PSO_TRI], ti, t_end - ti, clip_cnt);
            ti = t_end;
        }
        if (ii < ie && ui_draw_band(g->imgs[ii].flags) == b) {
            uint32_t i_end = ui_image_band_end(g->imgs, ii, ie, b);
            draw_images(g, cmd, psos, ii, i_end - ii, clip_cnt);
            ii = i_end;
        }
        if (si < s_band_n && s_bands[si].band == b) {
            draw_simple(cmd, psos->pso[UI_PSO_STROKE], s_bands[si].first, s_bands[si].count, clip_cnt);
            si++;
        }
        if (igi < ig_band_n && ig_bands[igi].band == b) {
            draw_glyphs(g, cmd, psos, ig_bands[igi].first, ig_bands[igi].count, clip_cnt, false, 0u, bg_opaque, gray_params);
            igi++;
        }
        if (gi < g_band_n && g_bands[gi].band == b) {
            draw_glyphs(g, cmd, psos, g_bands[gi].first, g_bands[gi].count, clip_cnt, use_ct, ct_params, bg_opaque, gray_params);
            gi++;
        }
    }
}

static void encode_scene_pass(
    UiGpu *g, ID3D12GraphicsCommandList *cmd,
    D3D12_CPU_DESCRIPTOR_HANDLE rtv,
    const UiLastFrame *f, const UiPsoSet *psos
) {
    float clear_rgba[4];
    fill_target_clear_rgba(g, f->theme_light, clear_rgba);
    ID3D12GraphicsCommandList_OMSetRenderTargets(cmd, 1u, &rtv, FALSE, NULL);
    ID3D12GraphicsCommandList_ClearRenderTargetView(cmd, rtv, clear_rgba, 0u, NULL);

    D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)g->px_w, (float)g->px_h, 0.0f, 1.0f };
    D3D12_RECT scissor = { 0, 0, (LONG)g->px_w, (LONG)g->px_h };
    ID3D12GraphicsCommandList_RSSetViewports(cmd, 1u, &vp);
    ID3D12GraphicsCommandList_RSSetScissorRects(cmd, 1u, &scissor);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    D3D12_GPU_VIRTUAL_ADDRESS slot_gpu = g->ring_gpu + (uint64_t)f->ri * g->ring_slot_bytes;
    ID3D12DescriptorHeap *heaps[1] = { g->srv_heap };
    ID3D12GraphicsCommandList_SetDescriptorHeaps(cmd, 1u, heaps);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(cmd, g->shared->root_sig);
    ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(cmd, 1u, slot_gpu + g->off_uni);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cmd, 2u, srv_gpu(g, f->ri * SRV_RING_STRIDE));
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cmd, 3u, srv_gpu(g, SRV_SLOT_ATLAS));
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cmd, 4u, srv_gpu(g, SRV_SLOT_DUMMY));
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        cmd, 5u, srv_gpu(g, g->atlas_ct_tex ? SRV_SLOT_ATLAS_CT : SRV_SLOT_DUMMY)
    );
    // If a shader reload overrides glyph_vs/glyph_fs without supplying glyph_ct_vs/glyph_ct_fs,
    // route every glyph (including last_frame replays) through the custom glyph_pso.
    bool use_ct = f->ct_ready && g->atlas_ct_tex != NULL
               && (!psos->owned[UI_PSO_GLYPH] || psos->owned[UI_PSO_GLYPH_CT]);

    // Base layer, then modal overlay layer: quads -> tris -> images -> strokes -> glyphs per band.
    memset(g->drawn_img_mask, 0, sizeof(g->drawn_img_mask));
    memset(g->drawn_ext_mask, 0, sizeof(g->drawn_ext_mask));
    draw_layer(
        g, cmd, psos, f->base_max_band, f->base_mask,
        0u, f->base_q, 0u, f->base_t, 0u, f->base_i,
        0u, f->base_s, f->base_s_bands, f->base_s_band_n,
        f->base_g + f->ov_g, f->base_ig, f->base_ig_bands, f->base_ig_band_n,
        0u, f->base_g, f->base_g_bands, f->base_g_band_n, f->clip_cnt,
        use_ct, f->ct_params, f->bg_opaque, f->gray_params
    );
    draw_layer(
        g, cmd, psos, f->ov_max_band, f->ov_mask,
        f->base_q, f->ov_q, f->base_t, f->ov_t, f->base_i, f->ov_i,
        f->base_s, f->ov_s, f->ov_s_bands, f->ov_s_band_n,
        f->base_g + f->ov_g + f->base_ig, f->ov_ig, f->ov_ig_bands, f->ov_ig_band_n,
        f->base_g, f->ov_g, f->ov_g_bands, f->ov_g_band_n, f->clip_cnt,
        use_ct, f->ct_params, f->bg_opaque, f->gray_params
    );
}

// -----------------------------------------------------------------------------
// CPU opaque-quad containment gate for ClearType dual-source blending
// -----------------------------------------------------------------------------
// 254.5 / 255.0 = 0.99804: guarantees 8-bit UNORM dst.a == 255 so dcomp_fs takes its
// bit-exact p.a >= 1.0 pass-through branch (254/255 = 0.99608 stays grayscale on DComp).
#define UI_CT_OPAQUE_ALPHA  0.9985f
// Ignore hairline/tiny opaque quads (< 4 pt) so dividers do not bloat ct_quads; never skip occluders.
#define UI_CT_MIN_OPAQUE_PT 4.0f
// Hard per-frame UiCtQuad probe budget; once exhausted, remaining glyphs fail closed to grayscale.
#define UI_CT_MAX_PROBES    262144u

static inline void unpack_f16x4_cpu(const blood_f16x4 *v, float out[4]) {
    uint16_t b[4];
    memcpy(b, v, sizeof(b));
    out[0] = ui_f16_bits_to_f32(b[0]);
    out[1] = ui_f16_bits_to_f32(b[1]);
    out[2] = ui_f16_bits_to_f32(b[2]);
    out[3] = ui_f16_bits_to_f32(b[3]);
}

static inline void unpack_f16x2_cpu(const blood_f16x2 *v, float out[2]) {
    uint16_t b[2];
    memcpy(b, v, sizeof(b));
    out[0] = ui_f16_bits_to_f32(b[0]);
    out[1] = ui_f16_bits_to_f32(b[1]);
}

static bool has_any_opaque_quad(const QuadInst *qs, uint32_t qn) {
    for (uint32_t i = 0u; i < qn; i++) {
        const QuadInst *q = &qs[i];
        if (q->kind != 0u) continue;
        if (!(q->rect[2] >= UI_CT_MIN_OPAQUE_PT && q->rect[3] >= UI_CT_MIN_OPAQUE_PT)) continue;
        uint16_t fb[4];
        memcpy(fb, &q->fill, sizeof(fb));
        float fa = ui_f16_bits_to_f32(fb[3]);
        if (isfinite(fa) && fa >= UI_CT_OPAQUE_ALPHA) return true;
    }
    return false;
}

static bool build_ct_quads(UiGpu *g, uint32_t qn, uint32_t fb_cn, bool bg_opaque, uint32_t *out_n) {
    *out_n = 0u;
    uint32_t n = 0u;
    bool seen_occluder = false;
    for (uint32_t i = 0u; i < qn; i++) {
        const QuadInst *q = &g->quads[i];
        float rx = q->rect[0], ry = q->rect[1], rw = q->rect[2], rh = q->rect[3];
        if (!isfinite(rx) || !isfinite(ry) || !isfinite(rw) || !isfinite(rh)) continue;

        bool is_opaque = false;
        if (q->kind == 0u) {
            // On opaque-cleared surfaces, opaque quads before the first kind != 0 occluder are
            // redundant (zero-occluder frames produce cq_n == 0 -> O(1) per glyph).
            if (bg_opaque && !seen_occluder) continue;
            if (!(rw >= UI_CT_MIN_OPAQUE_PT && rh >= UI_CT_MIN_OPAQUE_PT)) continue;
            uint16_t fb[4];
            memcpy(fb, &q->fill, sizeof(fb));
            float fa = ui_f16_bits_to_f32(fb[3]);
            // Translucent kind == 0 quads use ONE/INV_SRC_ALPHA and never lower dst.a == 1.0.
            if (!isfinite(fa) || fa < UI_CT_OPAQUE_ALPHA) continue;
            uint16_t bb[4];
            memcpy(bb, &q->border, sizeof(bb));
            float bw = ui_f16_bits_to_f32(bb[0]);
            if (bw > 0.01f) {
                uint16_t ib[4];
                memcpy(ib, &q->second_ink, sizeof(ib));
                float ia = ui_f16_bits_to_f32(ib[3]);
                if (!isfinite(ia) || ia < 0.0f) continue;
            }
            is_opaque = true;
        } else if (rw < 0.0f || rh < 0.0f) {
            continue;
        }

        bool has_clip = false;
        float cx0 = 0.0f, cy0 = 0.0f, cx1 = 0.0f, cy1 = 0.0f;
        float cr[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        if ((q->flags & UI_FLAG_CLIP_INDEX) != 0u) {
            uint32_t cslot = q->flags >> 16u;
            if (cslot >= fb_cn) continue; // Discarded by quad_fs.
            const ClipRect *c = &g->clips[cslot];
            if (c->rect[0] != 0.0f || c->rect[1] != 0.0f || c->rect[2] != 0.0f || c->rect[3] != 0.0f) {
                if (!isfinite(c->rect[0]) || !isfinite(c->rect[1]) ||
                    !(c->rect[2] > 0.0f && c->rect[3] > 0.0f && c->rect[2] < 1e9f && c->rect[3] < 1e9f)) {
                    continue;
                }
                cx0 = c->rect[0]; cy0 = c->rect[1];
                cx1 = cx0 + c->rect[2]; cy1 = cy0 + c->rect[3];
                for (uint32_t k = 0u; k < 4u; k++) {
                    float rv = c->radii[k];
                    cr[k] = (rv > 0.01f && rv < 1e9f) ? rv : 0.0f;
                }
                has_clip = true;
            }
        } else if (q->clip[0] != 0.0f || q->clip[1] != 0.0f || q->clip[2] != 0.0f || q->clip[3] != 0.0f) {
            // Match shaders.hlsl clipped(): only non-positive/NaN extents discard unconditionally;
            // non-finite origins or >= 1e9 extents still draw, so keep occluders unclipped.
            if (!(q->clip[2] > 0.0f && q->clip[3] > 0.0f)) continue;
            bool finite_box = isfinite(q->clip[0]) && isfinite(q->clip[1])
                           && q->clip[2] < 1e9f && q->clip[3] < 1e9f
                           && isfinite(q->clip[0] + q->clip[2]) && isfinite(q->clip[1] + q->clip[3]);
            if (finite_box) {
                cx0 = q->clip[0]; cy0 = q->clip[1];
                cx1 = cx0 + q->clip[2]; cy1 = cy0 + q->clip[3];
                has_clip = true;
            } else if (is_opaque) {
                continue;
            }
        }

        UiCtQuad rec;
        memset(&rec, 0, sizeof(rec));
        rec.q_idx = i;
        rec.opaque = is_opaque;
        rec.has_clip = has_clip;
        if (is_opaque) {
            float r4[4];
            unpack_f16x4_cpu(&q->radii, r4);
            if (!isfinite(r4[0]) || !isfinite(r4[1]) || !isfinite(r4[2]) || !isfinite(r4[3])) continue;
            float min_half = 0.5f * fminf(rw, rh);
            for (uint32_t k = 0u; k < 4u; k++) {
                float rv = r4[k] > 0.0f ? r4[k] : 0.0f;
                rec.r[k] = rv < min_half ? rv : min_half;
            }
            rec.x0 = rx; rec.y0 = ry; rec.x1 = rx + rw; rec.y1 = ry + rh;
            if (has_clip) {
                rec.cx0 = cx0; rec.cy0 = cy0; rec.cx1 = cx1; rec.cy1 = cy1;
                memcpy(rec.cr, cr, sizeof(cr));
                if (rec.x1 <= cx0 || rec.x0 >= cx1 || rec.y1 <= cy0 || rec.y0 >= cy1) continue;
            }
        } else {
            // Match quad_vs's 1.5 pt AA expansion for kind != 0 quads (vibrancy, glass, glow, gradient, custom).
            float ox0 = rx - 1.5f, oy0 = ry - 1.5f, ox1 = rx + rw + 1.5f, oy1 = ry + rh + 1.5f;
            if (has_clip) {
                ox0 = fmaxf(ox0, cx0); oy0 = fmaxf(oy0, cy0);
                ox1 = fminf(ox1, cx1); oy1 = fminf(oy1, cy1);
            }
            if (!(ox1 > ox0 && oy1 > oy0)) continue;
            rec.x0 = ox0; rec.y0 = oy0; rec.x1 = ox1; rec.y1 = oy1;
        }

        if (n >= g->ct_quads_cap) {
            uint32_t next = g->ct_quads_cap ? (g->ct_quads_cap * 2u) : 64u;
            if (next > MAX_QUADS) next = MAX_QUADS;
            if (next <= n) return false;
            UiCtQuad *buf = realloc(g->ct_quads, (size_t)next * sizeof(UiCtQuad));
            if (!buf) return false;
            g->ct_quads = buf;
            g->ct_quads_cap = next;
        }
        if (!is_opaque) seen_occluder = true;
        g->ct_quads[n++] = rec;
    }
    *out_n = n;
    return true;
}

static inline bool corner_inside_arc(float dx, float dy, float r, float pad) {
    float ir = r - pad;
    if (ir <= 0.0f) return false;
    return dx * dx + dy * dy <= ir * ir;
}

// Exact convexity test: an AABB lies inside the full-coverage (fill_cov == 1) interior of a
// rounded rect (and any p >= 2 squircle, which strictly contains the circular arc) iff all four
// of its corners lie inside the inset AABB and each corner's inset circular arc.
static bool rect_inside_rrect(
    float rx0, float ry0, float rx1, float ry1,
    float bx0, float by0, float bx1, float by1,
    const float r[4], float aa_pad
) {
    float max_r = fmaxf(fmaxf(r[0], r[1]), fmaxf(r[2], r[3]));
    float pad = (max_r > 0.01f) ? aa_pad : 0.0f;
    if (!(rx0 >= bx0 + pad && rx1 <= bx1 - pad && ry0 >= by0 + pad && ry1 <= by1 - pad)) {
        return false;
    }
    if (max_r <= 0.01f) return true;
    if (r[0] > 0.01f && rx0 < bx0 + r[0] && ry0 < by0 + r[0] &&
        !corner_inside_arc(bx0 + r[0] - rx0, by0 + r[0] - ry0, r[0], pad)) return false;
    if (r[1] > 0.01f && rx1 > bx1 - r[1] && ry0 < by0 + r[1] &&
        !corner_inside_arc(rx1 - (bx1 - r[1]), by0 + r[1] - ry0, r[1], pad)) return false;
    if (r[2] > 0.01f && rx1 > bx1 - r[2] && ry1 > by1 - r[2] &&
        !corner_inside_arc(rx1 - (bx1 - r[2]), ry1 - (by1 - r[2]), r[2], pad)) return false;
    if (r[3] > 0.01f && rx0 < bx0 + r[3] && ry1 > by1 - r[3] &&
        !corner_inside_arc(bx0 + r[3] - rx0, ry1 - (by1 - r[3]), r[3], pad)) return false;
    return true;
}

static inline bool ct_quad_contains_rect(
    const UiCtQuad *cq, float rx0, float ry0, float rx1, float ry1, float aa_pad
) {
    return rect_inside_rrect(rx0, ry0, rx1, ry1, cq->x0, cq->y0, cq->x1, cq->y1, cq->r, aa_pad) &&
           (!cq->has_clip || rect_inside_rrect(rx0, ry0, rx1, ry1, cq->cx0, cq->cy0, cq->cx1, cq->cy1, cq->cr, aa_pad));
}

static bool rect_is_opaque_backed(
    const UiCtQuad *cqs, uint32_t cq_end, uint32_t last_occ_k,
    float rx0, float ry0, float rx1, float ry1,
    float aa_pad, bool bg_opaque,
    uint32_t *last_hit_k, uint32_t *probes_left, bool *out_none
) {
    if (out_none) *out_none = false;
    if (cq_end == 0u) {
        if (!bg_opaque && out_none) *out_none = true;
        return bg_opaque;
    }
    // O(1) fast path: when no kind != 0 occluder sits above the last containing opaque quad,
    // every quad in (last_hit_k, cq_end) is opaque kind == 0 and cannot reduce dst.a.
    if (*last_hit_k < cq_end && (last_occ_k == UINT32_MAX || *last_hit_k > last_occ_k)) {
        if (*probes_left == 0u) {
            if (out_none) *out_none = true;
            return false;
        }
        (*probes_left)--;
        if (ct_quad_contains_rect(&cqs[*last_hit_k], rx0, ry0, rx1, ry1, aa_pad)) {
            return true;
        }
    }
    // Scan topmost-to-bottommost: an overlapping kind != 0 quad (vibrancy hole, glass, glow,
    // gradient, or custom shader quad) above the opaque backing forces grayscale; an opaque
    // kind == 0 quad fully containing R guarantees dst.a == 1.0 even over earlier holes.
    bool saw_opaque_overlap = false;
    uint32_t k = cq_end;
    while (k > 0u) {
        if (*probes_left == 0u) {
            if (out_none) *out_none = true;
            return false;
        }
        (*probes_left)--;
        const UiCtQuad *cq = &cqs[--k];
        if (!cq->opaque) {
            // Strict < / > treats an inclusive shared clip boundary conservatively as overlapping.
            if (rx1 < cq->x0 || rx0 > cq->x1 || ry1 < cq->y0 || ry0 > cq->y1) continue;
            if (out_none && !saw_opaque_overlap &&
                rx0 >= cq->x0 && rx1 <= cq->x1 && ry0 >= cq->y0 && ry1 <= cq->y1) {
                *out_none = true;
            }
            return false;
        }
        if (rx1 <= cq->x0 || rx0 >= cq->x1 || ry1 <= cq->y0 || ry0 >= cq->y1) continue;
        if (cq->has_clip && (rx1 <= cq->cx0 || rx0 >= cq->cx1 || ry1 <= cq->cy0 || ry0 >= cq->cy1)) continue;
        saw_opaque_overlap = true;
        if (ct_quad_contains_rect(cq, rx0, ry0, rx1, ry1, aa_pad)) {
            *last_hit_k = k;
            return true;
        }
    }
    if (!bg_opaque && !saw_opaque_overlap && out_none) *out_none = true;
    return bg_opaque;
}

static bool classify_glyph_span_ct(
    UiGpu *g, uint32_t first, uint32_t count,
    const UiCtQuad *cqs, uint32_t cq_end, uint32_t last_occ_k,
    uint32_t clip_cnt, float inv_scale, float aa_pad, bool bg_opaque,
    bool check_ct, bool mark_op,
    uint32_t *last_hit_k, uint32_t *probes_left
) {
    bool any = false;
    uint32_t last_slot = UINT32_MAX;
    bool last_slot_ok = false, last_slot_none = false, last_slot_has_rect = false, last_slot_empty = false;
    float lcx0 = 0.0f, lcy0 = 0.0f, lcx1 = 0.0f, lcy1 = 0.0f;
    uint32_t end = first + count;
    for (uint32_t i = first; i < end; i++) {
        bool want_ct = check_ct && glyph_ct_get(g->glyph_ct_bits, i);
        if (!want_ct && !mark_op) continue;
        const GlyphInst *gl = &g->glyphs[i];
        float px = gl->pos[0], py = gl->pos[1];
        if (!isfinite(px) || !isfinite(py)) {
            if (want_ct) glyph_ct_clear(g->glyph_ct_bits, i);
            continue;
        }
        // Subpixel-shifted (spring-animated) glyphs stay grayscale to avoid bilinear RGB fringing,
        // but still record opaque backing so DComp avoids emitting sRGB-space alpha over dst.a == 1.
        if (want_ct && (px != floorf(px) || py != floorf(py))) {
            glyph_ct_clear(g->glyph_ct_bits, i);
            want_ct = false;
            if (!mark_op) continue;
        }
        uint32_t slot = gl->clip_ix & 0xFFFFu;
        bool has_clip = false;
        if (slot < clip_cnt) {
            if (slot != last_slot) {
                last_slot = slot;
                last_slot_ok = false;
                last_slot_none = false;
                last_slot_has_rect = false;
                last_slot_empty = false;
                const ClipRect *cr = &g->clips[slot];
                if (cr->rect[0] != 0.0f || cr->rect[1] != 0.0f || cr->rect[2] != 0.0f || cr->rect[3] != 0.0f) {
                    if (isfinite(cr->rect[0]) && isfinite(cr->rect[1]) &&
                        cr->rect[2] > 0.0f && cr->rect[3] > 0.0f &&
                        cr->rect[2] < 1e9f && cr->rect[3] < 1e9f) {
                        last_slot_has_rect = true;
                        lcx0 = cr->rect[0]; lcy0 = cr->rect[1];
                        lcx1 = lcx0 + cr->rect[2]; lcy1 = lcy0 + cr->rect[3];
                        // Per-run fast path: every glyph in a TextRun shares its clip slot.
                        last_slot_ok = rect_is_opaque_backed(
                            cqs, cq_end, last_occ_k, lcx0, lcy0, lcx1, lcy1,
                            aa_pad, bg_opaque, last_hit_k, probes_left, &last_slot_none
                        );
                    } else {
                        last_slot_empty = true;
                    }
                }
            }
            if (last_slot_empty || last_slot_none) {
                if (want_ct) glyph_ct_clear(g->glyph_ct_bits, i);
                continue;
            }
            if (last_slot_ok) {
                if (mark_op) glyph_bit_set(g->glyph_op_bits, i);
                if (want_ct) any = true;
                continue;
            }
            has_clip = last_slot_has_rect;
        }
        float sz[2];
        unpack_f16x2_cpu(&gl->size, sz);
        if (!(sz[0] > 0.0f && sz[1] > 0.0f)) {
            if (want_ct) glyph_ct_clear(g->glyph_ct_bits, i);
            continue;
        }
        float rx0 = px * inv_scale, ry0 = py * inv_scale;
        float rx1 = (px + sz[0]) * inv_scale, ry1 = (py + sz[1]) * inv_scale;
        if (has_clip) {
            rx0 = fmaxf(rx0, lcx0); ry0 = fmaxf(ry0, lcy0);
            rx1 = fminf(rx1, lcx1); ry1 = fminf(ry1, lcy1);
        }
        if (!(rx1 > rx0 && ry1 > ry0) ||
            !rect_is_opaque_backed(
                cqs, cq_end, last_occ_k, rx0, ry0, rx1, ry1,
                aa_pad, bg_opaque, last_hit_k, probes_left, NULL)) {
            if (want_ct) glyph_ct_clear(g->glyph_ct_bits, i);
            continue;
        }
        if (mark_op) glyph_bit_set(g->glyph_op_bits, i);
        if (want_ct) any = true;
    }
    return any;
}

static bool classify_layer_glyphs_ct(
    UiGpu *g, const UiCtQuad *cqs, uint32_t cq_n,
    uint32_t max_band, uint32_t q_first, uint32_t q_count,
    uint32_t g_first, uint32_t g_count,
    const UiGlyphBand *g_bands, uint32_t g_band_n,
    uint32_t clip_cnt, float inv_scale, float aa_pad, bool bg_opaque,
    bool check_ct, bool mark_op,
    uint32_t *probes_left
) {
    if (g_count == 0u || (!check_ct && !mark_op)) return false;
    uint32_t qe = q_first + q_count;
    uint32_t cq_end = 0u;
    uint32_t last_occ_k = UINT32_MAX;
    uint32_t last_hit_k = UINT32_MAX;
    if (max_band == 0u) {
        while (cq_end < cq_n && cqs[cq_end].q_idx < qe) {
            if (!cqs[cq_end].opaque) last_occ_k = cq_end;
            cq_end++;
        }
        return classify_glyph_span_ct(
            g, g_first, g_count, cqs, cq_end, last_occ_k,
            clip_cnt, inv_scale, aa_pad, bg_opaque, check_ct, mark_op,
            &last_hit_k, probes_left
        );
    }
    bool any = false;
    uint32_t qi = q_first;
    for (uint32_t bi = 0u; bi < g_band_n; bi++) {
        uint32_t b = g_bands[bi].band;
        while (qi < qe && ui_draw_band(g->quads[qi].flags) <= b) qi++;
        while (cq_end < cq_n && cqs[cq_end].q_idx < qi) {
            if (!cqs[cq_end].opaque) last_occ_k = cq_end;
            cq_end++;
        }
        if (classify_glyph_span_ct(
                g, g_bands[bi].first, g_bands[bi].count,
                cqs, cq_end, last_occ_k, clip_cnt, inv_scale, aa_pad, bg_opaque,
                check_ct, mark_op, &last_hit_k, probes_left)) {
            any = true;
        }
    }
    return any;
}

// Snap a thin (< 2 DIP) filled quad's thickness in physical pixels so 1 DIP dividers stay
// uniform (1 px at 100%/125%, 2 px at 150%/175%/200%) across fractional offsets.
static inline float snap_hairline_thick_px(float wp) {
    return wp < 1.35f ? 1.0f : floorf(wp + 0.5f);
}

// Keep an inline AABB clip from trimming a snapped edge that it already fully contained.
// Callers skip all-zero (unclipped) and zero-area (hidden) clips.
static void widen_clip_axis(float *c_pos, float *c_len, float old0, float old1, float new0, float new1) {
    float c0 = *c_pos;
    float cl = *c_len;
    if (!isfinite(c0) || !isfinite(cl) || !(cl > 0.0f)) return;
    float c1 = c0 + cl;
    if (!isfinite(c1)) return;
    const float eps = 1e-4f;
    bool changed = false;
    if (c0 <= old0 + eps && new0 < c0) { c0 = new0; changed = true; }
    if (c1 >= old1 - eps && new1 > c1) { c1 = new1; changed = true; }
    if (changed) {
        *c_pos = c0;
        *c_len = c1 - c0;
    }
}

static const TexSlot *lookup_image_slot(const UiGpu *g, uint32_t raw) {
    if ((raw & UI_IMAGE_EXTERNAL) != 0u) {
        uint32_t es = raw & ~UI_IMAGE_EXTERNAL;
        if (es >= 1u && es <= UI_MAX_EXTERNAL && g->externals[es - 1u].tex) {
            return &g->externals[es - 1u];
        }
        return NULL;
    }
    if (raw >= 1u && raw <= MAX_IMAGES && g->images[raw - 1u].tex) {
        return &g->images[raw - 1u];
    }
    return NULL;
}

// Snap plain, sharp, unbordered, unshadowed < 2 DIP quads along their thin axis before upload.
// Reads raw binary16 bits to avoid compiler-rt __extendhfsf2 libcalls on Windows MSVC.
static void snap_hairline_quads(QuadInst *qs, uint32_t count, float kx, float ky) {
    if (!(kx > 0.0f && ky > 0.0f) || !isfinite(kx) || !isfinite(ky)) return;
    for (uint32_t i = 0u; i < count; i++) {
        QuadInst *q = &qs[i];
        if (q->kind != 0u) continue;
        float rx = q->rect[0], ry = q->rect[1], rw = q->rect[2], rh = q->rect[3];
        if (!isfinite(rx) || !isfinite(ry) || !isfinite(rw) || !isfinite(rh)) continue;
        if (!(rw > 0.0f && rh > 0.0f) || !(rw < 2.0f || rh < 2.0f)) continue;
        uint16_t r[4], b[4], sh[4];
        memcpy(r, &q->radii, sizeof(r));
        if (((r[0] | r[1] | r[2] | r[3]) & 0x7FFFu) != 0u) continue;
        memcpy(b, &q->border, sizeof(b));
        if ((b[0] & 0x7FFFu) != 0u) continue;
        memcpy(sh, &q->shadow, sizeof(sh));
        if ((sh[0] & 0x7FFFu) != 0u && (sh[3] & 0x7FFFu) != 0u) continue;
        bool changed = false;
        if (rw < 2.0f) {
            float wp = rw * kx;
            if (wp >= 0.25f) {
                float nx = floorf(rx * kx + 0.5f) / kx;
                float nw = snap_hairline_thick_px(wp) / kx;
                if (isfinite(nx) && isfinite(nw)) { rx = nx; rw = nw; changed = true; }
            }
        }
        if (rh < 2.0f) {
            float hp = rh * ky;
            if (hp >= 0.25f) {
                float ny = floorf(ry * ky + 0.5f) / ky;
                float nh = snap_hairline_thick_px(hp) / ky;
                if (isfinite(ny) && isfinite(nh)) { ry = ny; rh = nh; changed = true; }
            }
        }
        if (changed) q->rect = (blood_f32x4){ rx, ry, rw, rh };
    }
}

// Snap full-UV 1:1 images onto integer physical pixels so bilinear sampling lands on exact
// texel centers at fractional DPI. Skips reserved flag bits 6..7 (custom image shaders).
static void snap_1to1_images(const UiGpu *g, ImageInst *imgs, uint32_t count, float kx, float ky) {
    if (!(kx > 0.0f && ky > 0.0f) || !isfinite(kx) || !isfinite(ky)) return;
    for (uint32_t i = 0u; i < count; i++) {
        ImageInst *m = &imgs[i];
        if ((m->flags & 0xC0u) != 0u) continue;
        if (m->uv[0] != 0.0f || m->uv[1] != 0.0f || m->uv[2] != 1.0f || m->uv[3] != 1.0f) continue;
        float rx = m->rect[0], ry = m->rect[1], rw = m->rect[2], rh = m->rect[3];
        if (!isfinite(rx) || !isfinite(ry) || !isfinite(rw) || !isfinite(rh)) continue;
        if (!(rw > 0.0f && rh > 0.0f)) continue;
        const TexSlot *ts = lookup_image_slot(g, m->image);
        if (!ts || ts->w == 0u || ts->h == 0u) continue;
        float tw = (float)ts->w, th = (float)ts->h;
        if (!(fabsf(rw * kx - tw) < 0.2f && fabsf(rh * ky - th) < 0.2f)) continue;
        float nx = floorf(rx * kx + 0.5f) / kx;
        float ny = floorf(ry * ky + 0.5f) / ky;
        float nw = tw / kx;
        float nh = th / ky;
        if (!isfinite(nx) || !isfinite(ny) || !isfinite(nw) || !isfinite(nh)) continue;
        if ((m->flags & UI_FLAG_CLIP_INDEX) == 0u && m->clip[2] > 0.0f && m->clip[3] > 0.0f) {
            float cx = m->clip[0], cy = m->clip[1], cw = m->clip[2], ch = m->clip[3];
            widen_clip_axis(&cx, &cw, rx, rx + rw, nx, nx + nw);
            widen_clip_axis(&cy, &ch, ry, ry + rh, ny, ny + nh);
            m->clip = (blood_f32x4){ cx, cy, cw, ch };
        }
        m->rect = (blood_f32x4){ nx, ny, nw, nh };
    }
}

void ui_gpu_set_icon_run_prefix(UiGpu *g, uint32_t count) {
    if (g) g->icon_run_prefix = count;
}

uint64_t ui_gpu_render(
    UiGpu *g,
    const QuadInst *quads, uint32_t quad_count,
    const TriInst *tris, uint32_t tri_count,
    const TextRun *runs, uint32_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    const StrokeInst *strokes, uint32_t stroke_count,
    const ImageInst *images, uint32_t image_count,
    const ClipRect *clips, uint32_t clip_count,
    float sidebar_w_pt,
    uint64_t flags
) {
    if (!g) return 0uLL;
    uint32_t ic_prefix = g->icon_run_prefix;
    g->icon_run_prefix = 0u;
    if (ic_prefix > run_count) ic_prefix = run_count;
    if (!check_device_ok(g) || !configure_targets(g)) return 0uLL;
    bool theme_light = g->theme_light;
    bool use_offscreen = g->headless || ((flags & UI_PRESENT_OFFSCREEN) != 0u);
    if (!use_offscreen) {
        wait_frame_latency(g, FRAME_LATENCY_WAIT_MS);
    }
    UiLastFrame *lf = &g->last_frame;
    lf->valid = false;
    lf->theme_light = theme_light;
    lf->ct_ready = false;
    lf->ct_params = 0u;

    // 1. Partition quads (base then overlay, band-sorted), prepending opaque sidebar backing on
    // opaque/offscreen targets; onscreen DirectComposition stays transparent so DWM Mica shows through.
    uint32_t qn = 0u;
    bool opaque_sidebar = use_offscreen || (g->surf.kind != UI_WIN_SURFACE_DCOMP);
    if (opaque_sidebar && isfinite(sidebar_w_pt) && sidebar_w_pt > 0.0f) {
        QuadInst bg;
        memset(&bg, 0, sizeof(bg));
        bg.rect = (blood_f32x4){ 0.0f, 0.0f, sidebar_w_pt, (float)g->height_pt };
        bg.fill = ui_f16x4(ui_win_srgb_to_lin(24u), ui_win_srgb_to_lin(24u), ui_win_srgb_to_lin(26u), 1.0f);
        g->quads[qn++] = bg;
    }
    // Copy frame clips into slots 0..fb_cn first (text shaping appends after fb_cn).
    uint32_t fb_cn = clips ? (clip_count < MAX_CLIPS ? clip_count : MAX_CLIPS) : 0u;
    if (fb_cn > 0u) memcpy(g->clips, clips, (size_t)fb_cn * sizeof(ClipRect));

    uint32_t base_mask[UI_BAND_MASK_WORDS], ov_mask[UI_BAND_MASK_WORDS];
    uint32_t part_base_m[UI_BAND_MASK_WORDS], part_ov_m[UI_BAND_MASK_WORDS];
    uint32_t part_base_q = 0u, base_q_max = 0u, ov_q = 0u, ov_q_max = 0u;
    uint32_t q_cap = (MAX_QUADS > qn) ? (MAX_QUADS - qn) : 0u;
    ui_partition_quads_banded(quads, quad_count, fb_cn, g->quads + qn, q_cap,
        &part_base_q, &base_q_max, base_mask, &ov_q, &ov_q_max, ov_mask);
    if (qn > 0u) ui_band_mask_set(base_mask, 0u);
    uint32_t base_q = qn + part_base_q;
    qn = base_q + ov_q;

    // 2. Partition images (base then overlay, band-sorted).
    UiInstSpec img_spec = image_inst_spec(g);
    uint32_t img_need = images ? image_count : 0u;
    g->imgs = reserve_inst_scratch(g->imgs, &g->imgs_cap, img_need, &img_spec);
    if (img_need > g->imgs_cap) {
        report_inst_short(&g->image_short_reported, img_spec.label, g->imgs_cap, img_need);
    }
    uint32_t base_i = 0u, base_i_max = 0u, ov_i = 0u, ov_i_max = 0u;
    ui_partition_images_banded(images, img_need, fb_cn, g->imgs, g->imgs_cap,
        &base_i, &base_i_max, part_base_m, &ov_i, &ov_i_max, part_ov_m);
    ui_band_mask_or(base_mask, part_base_m);
    ui_band_mask_or(ov_mask, part_ov_m);
    uint32_t in_n = base_i + ov_i;

    // 3. Partition triangles (base then overlay, band-sorted, dropping out-of-range clip slots).
    UiInstSpec tri_spec = tri_inst_spec(g);
    uint32_t tri_need = tris ? tri_count : 0u;
    g->tris = reserve_inst_scratch(g->tris, &g->tris_cap, tri_need, &tri_spec);
    if (tri_need > g->tris_cap) {
        report_inst_short(&g->tri_short_reported, tri_spec.label, g->tris_cap, tri_need);
    }
    uint32_t base_t = 0u, base_t_max = 0u, ov_t = 0u, ov_t_max = 0u;
    ui_partition_tris_banded(tris, tri_need, fb_cn, g->tris, g->tris_cap,
        &base_t, &base_t_max, part_base_m, &ov_t, &ov_t_max, part_ov_m);
    ui_band_mask_or(base_mask, part_base_m);
    ui_band_mask_or(ov_mask, part_ov_m);
    uint32_t tn = base_t + ov_t;

    // 4. Partition strokes (fast direct path when base-before-overlay, valid clip slots, and
    // non-decreasing bands; otherwise lazy CPU buffer via ui_partition_strokes_banded).
    uint32_t sn = strokes ? (stroke_count < MAX_STROKES ? stroke_count : MAX_STROKES) : 0u;
    uint32_t base_s = 0u, base_s_max = 0u, ov_s = 0u, ov_s_max = 0u;
    bool strokes_sorted = true;
    if (sn > 0u) {
        strokes_sorted = strokes_direct_banded(strokes, sn, stroke_count, MAX_STROKES, fb_cn,
            &base_s, &base_s_max, part_base_m, &ov_s_max, part_ov_m);
        if (strokes_sorted) {
            ov_s = sn - base_s;
            ui_band_mask_or(base_mask, part_base_m);
            ui_band_mask_or(ov_mask, part_ov_m);
        } else {
            if (!g->strokes) g->strokes = calloc(MAX_STROKES, sizeof(StrokeInst));
            if (g->strokes) {
                ui_partition_strokes_banded(strokes, stroke_count, fb_cn, g->strokes, MAX_STROKES,
                    &base_s, &base_s_max, part_base_m, &ov_s, &ov_s_max, part_ov_m);
                ui_band_mask_or(base_mask, part_base_m);
                ui_band_mask_or(ov_mask, part_ov_m);
                sn = base_s + ov_s;
            } else {
                sn = 0u;
                base_s = 0u;
                ov_s = 0u;
            }
        }
    }

    // 5. Pre-scan text runs to populate per-layer band masks and compute max bands.
    uint32_t base_r_mask[UI_BAND_MASK_WORDS] = { 0 }, ov_r_mask[UI_BAND_MASK_WORDS] = { 0 };
    uint32_t base_r_max = 0u, ov_r_max = 0u;
    if (runs && text_bytes) {
        for (uint32_t i = 0u; i < run_count; i++) {
            const TextRun *tr = &runs[i];
            if (tr->size_milli == 0u || tr->byte_len == 0u || tr->rgba[3] == 0u) continue;
            uint32_t rb = ui_run_band(tr);
            if ((tr->align & UI_RUN_OVERLAY) != 0u) {
                ui_band_mask_set(ov_r_mask, rb);
                if (rb > ov_r_max) ov_r_max = rb;
            } else {
                ui_band_mask_set(base_r_mask, rb);
                if (rb > base_r_max) base_r_max = rb;
            }
        }
        ui_band_mask_or(base_mask, base_r_mask);
        ui_band_mask_or(ov_mask, ov_r_mask);
    }

    uint32_t base_max_band = base_q_max;
    if (base_i_max > base_max_band) base_max_band = base_i_max;
    if (base_t_max > base_max_band) base_max_band = base_t_max;
    if (base_s_max > base_max_band) base_max_band = base_s_max;
    if (base_r_max > base_max_band) base_max_band = base_r_max;

    uint32_t ov_max_band = ov_q_max;
    if (ov_i_max > ov_max_band) ov_max_band = ov_i_max;
    if (ov_t_max > ov_max_band) ov_max_band = ov_t_max;
    if (ov_s_max > ov_max_band) ov_max_band = ov_s_max;
    if (ov_r_max > ov_max_band) ov_max_band = ov_r_max;

    // 6. Shape DirectWrite text runs into base + overlay glyphs (ascending by band when banded).
    const TextRun *caller_runs = runs ? (runs + ic_prefix) : NULL;
    uint32_t caller_rn = run_count - ic_prefix;
    bool ct_os_en = false;
    int ct_env = -1;
    uint64_t ct_gen = 0uLL;
    UiClearTypeParams ct_p = {
        .gamma = 1.8f, .enhanced_contrast = 0.5f,
        .grayscale_enhanced_contrast = 1.0f, .cleartype_level = 1.0f,
    };
    bool ct_overridden = ct_read_cfg(&ct_os_en, &ct_env, &ct_gen, &ct_p);
    AcquireSRWLockShared(&g->pso_mu);
    bool shader_allows_ct = (g->override_psos[UI_PSO_GLYPH] == NULL)
                         || (g->override_psos[UI_PSO_GLYPH_CT] != NULL);
    ReleaseSRWLockShared(&g->pso_mu);
    bool ct_candidate = !g->surf.is_overlay && ct_env != 0 && shader_allows_ct
                     && (ct_env == 1 || (!g->headless && ct_os_en));
    if (!ct_overridden && (ct_candidate || (!g->headless && run_count > 0u))) {
        HMONITOR mon = g->surf.hwnd ? MonitorFromWindow((HWND)g->surf.hwnd, MONITOR_DEFAULTTONEAREST) : NULL;
        if (g->ct_cfg_gen != ct_gen || g->ct_monitor != mon) {
            (void)ui_text_query_cleartype_params(g->text, (void *)mon, &g->ct_params_cached);
            g->ct_cfg_gen = ct_gen;
            g->ct_monitor = mon;
        }
        ct_p = g->ct_params_cached;
        // Explicit BLOOD_UI_CLEARTYPE=1 forces subpixel output even on headless/CI hosts where
        // DirectWrite reports clearTypeLevel == 0.
        if (ct_env == 1 && ct_p.cleartype_level <= 0.0f) ct_p.cleartype_level = 1.0f;
    }
    bool ct_allowed = ct_candidate && (ct_env == 1 || (!ct_p.flat && ct_p.cleartype_level > 0.0f));
    bool bg_opaque = (g->surf.kind != UI_WIN_SURFACE_DCOMP);
    bool ct_frame = false;
    if (!ct_allowed) {
        ui_text_set_cleartype(g->text, false);
    } else if (caller_runs && caller_rn > 0u && text_bytes && (bg_opaque || has_any_opaque_quad(g->quads, qn))) {
        ui_text_set_cleartype(g->text, true);
        ct_frame = true;
    }
    ui_text_begin_frame(g->text);

    uint32_t cn = fb_cn;
    lf->base_g_band_n = 0u;
    lf->ov_g_band_n = 0u;
    if (ct_frame) ui_text_set_ct_mask(g->text, g->glyph_ct_bits, MAX_GLYPHS);
    uint32_t base_g = shape_layer_glyphs(
        g->text, caller_runs, caller_rn, text_bytes, text_len, false, base_max_band, base_r_mask,
        g->glyphs, 0u, g->clips, &cn, fb_cn, lf->base_g_bands, &lf->base_g_band_n
    );
    uint32_t ov_g = shape_layer_glyphs(
        g->text, caller_runs, caller_rn, text_bytes, text_len, true, ov_max_band, ov_r_mask,
        g->glyphs, base_g, g->clips, &cn, fb_cn, lf->ov_g_bands, &lf->ov_g_band_n
    );
    if (ct_frame) ui_text_set_ct_mask(g->text, NULL, 0u);
    lf->base_ig_band_n = 0u;
    lf->ov_ig_band_n = 0u;
    uint32_t base_ig = 0u, ov_ig = 0u;
    if (ic_prefix > 0u && runs) {
        base_ig = shape_layer_glyphs(
            g->text, runs, ic_prefix, text_bytes, text_len, false, base_max_band, base_r_mask,
            g->glyphs, base_g + ov_g, g->clips, &cn, fb_cn, lf->base_ig_bands, &lf->base_ig_band_n
        );
        ov_ig = shape_layer_glyphs(
            g->text, runs, ic_prefix, text_bytes, text_len, true, ov_max_band, ov_r_mask,
            g->glyphs, base_g + ov_g + base_ig, g->clips, &cn, fb_cn, lf->ov_ig_bands, &lf->ov_ig_band_n
        );
    }
    uint32_t gn = base_g + ov_g + base_ig + ov_ig;
    uint32_t upload_cn = cn;
    if (cn < g->prev_clip_count) {
        memset(g->clips + cn, 0, (size_t)(g->prev_clip_count - cn) * sizeof(ClipRect));
        upload_cn = g->prev_clip_count;
    }
    g->prev_clip_count = cn;

    // 7. Acquire ring slot (wait for GPU to finish with this slot's previous submission).
    uint64_t t0 = now_us();
    uint32_t ri = g->ring_ix;
    if (!wait_fence_value(g, g->ring_fence[ri])) {
        g->device_lost = true;
        note_recover_failed(g);
        return 0uLL;
    }
    // Slot ri is now GPU-idle: retire any override PSO refs held by its previous submission.
    release_ring_psos(g, ri);
    reap_retired(g);
    if (!flush_uploads(g)) {
        note_recover_failed(g);
        return 0uLL;
    }
    g->ring_ix = (g->ring_ix + 1u) % RING_COUNT;

    // Copy frame data directly into the persistently mapped UPLOAD ring slot.
    uint8_t *slot_cpu = g->ring_ptr + (size_t)ri * (size_t)g->ring_slot_bytes;
    FrameUniforms u = {
        .viewport_pt = { (float)g->width_pt, (float)g->height_pt },
        .scale = g->scale,
        .frame_ix = g->frame_ix++,
    };
    // Snap in cached CPU staging before copying into the write-combined UPLOAD ring so both the
    // initial draw and any last_frame readback replay consume the snapped instances.
    float kx = (g->width_pt > 0u) ? ((float)g->px_w / (float)g->width_pt) : 0.0f;
    float ky = (g->height_pt > 0u) ? ((float)g->px_h / (float)g->height_pt) : 0.0f;
    memcpy(slot_cpu + g->off_uni, &u, sizeof(u));
    if (qn > 0u) {
        snap_hairline_quads(g->quads, qn, kx, ky);
        memcpy(slot_cpu + g->off_quads, g->quads, (size_t)qn * sizeof(QuadInst));
    }
    bool any_ct_glyph = false;
    if (!bg_opaque && gn > 0u) {
        memset(g->glyph_op_bits, 0, (size_t)((gn + 31u) >> 5u) * sizeof(uint32_t));
    }
    if ((ct_frame && (base_g + ov_g) > 0u) || (!bg_opaque && gn > 0u && qn > 0u)) {
        uint32_t cq_n = 0u;
        if (build_ct_quads(g, qn, fb_cn, bg_opaque, &cq_n)) {
            float inv_scale = 1.0f / fmaxf(g->scale, 1e-4f);
            float aa_pad = 1.0f / fmaxf(g->scale, 1.0f);
            uint32_t probes_left = UI_CT_MAX_PROBES;
            bool mark_op = !bg_opaque;
            bool b_any = classify_layer_glyphs_ct(
                g, g->ct_quads, cq_n, base_max_band, 0u, base_q,
                0u, base_g, lf->base_g_bands, lf->base_g_band_n,
                cn, inv_scale, aa_pad, bg_opaque, ct_frame, mark_op, &probes_left
            );
            bool o_any = classify_layer_glyphs_ct(
                g, g->ct_quads, cq_n, ov_max_band, base_q, ov_q,
                base_g, ov_g, lf->ov_g_bands, lf->ov_g_band_n,
                cn, inv_scale, aa_pad, bg_opaque, ct_frame, mark_op, &probes_left
            );
            if (mark_op && (base_ig + ov_ig) > 0u) {
                (void)classify_layer_glyphs_ct(
                    g, g->ct_quads, cq_n, base_max_band, 0u, base_q,
                    base_g + ov_g, base_ig, lf->base_ig_bands, lf->base_ig_band_n,
                    cn, inv_scale, aa_pad, bg_opaque, false, true, &probes_left
                );
                (void)classify_layer_glyphs_ct(
                    g, g->ct_quads, cq_n, ov_max_band, base_q, ov_q,
                    base_g + ov_g + base_ig, ov_ig, lf->ov_ig_bands, lf->ov_ig_band_n,
                    cn, inv_scale, aa_pad, bg_opaque, false, true, &probes_left
                );
            }
            any_ct_glyph = b_any || o_any;
        }
    }
    if (tn > 0u) {
        if (tn > g->tri_cap[ri] && !grow_inst_ring_buf(
            g, ri, tn, &tri_spec, &g->tri_buf[ri], &g->tri_ptr[ri], &g->tri_cap[ri]
        )) {
            uint32_t cap = g->tri_cap[ri];
            report_inst_short(&g->tri_short_reported, tri_spec.label, cap, tn);
            tn = clamp_layer_counts(cap, &base_t, &ov_t);
        }
        if (tn > 0u) memcpy(g->tri_ptr[ri], g->tris, (size_t)tn * sizeof(TriInst));
    }
    if (gn > 0u) memcpy(slot_cpu + g->off_glyphs, g->glyphs, (size_t)gn * sizeof(GlyphInst));
    if (upload_cn > 0u) memcpy(slot_cpu + g->off_clips, g->clips, (size_t)upload_cn * sizeof(ClipRect));
    const StrokeInst *s_src = strokes_sorted ? strokes : g->strokes;
    if (sn > 0u) memcpy(slot_cpu + g->off_strokes, s_src, (size_t)sn * sizeof(StrokeInst));
    lf->base_s_band_n = collect_stroke_bands(s_src, 0u, base_s, base_max_band, lf->base_s_bands);
    lf->ov_s_band_n = collect_stroke_bands(s_src, base_s, ov_s, ov_max_band, lf->ov_s_bands);
    if (in_n > 0u) {
        if (in_n > g->img_cap[ri] && !grow_inst_ring_buf(
            g, ri, in_n, &img_spec, &g->img_buf[ri], &g->img_ptr[ri], &g->img_cap[ri]
        )) {
            uint32_t cap = g->img_cap[ri];
            report_inst_short(&g->image_short_reported, img_spec.label, cap, in_n);
            in_n = clamp_layer_counts(cap, &base_i, &ov_i);
        }
        if (in_n > 0u) {
            snap_1to1_images(g, g->imgs, in_n, kx, ky);
            memcpy(g->img_ptr[ri], g->imgs, (size_t)in_n * sizeof(ImageInst));
        }
    }

    lf->ri = ri;
    lf->clip_cnt = cn;
    lf->base_max_band = base_max_band;
    lf->ov_max_band = ov_max_band;
    memcpy(lf->base_mask, base_mask, sizeof(base_mask));
    memcpy(lf->ov_mask, ov_mask, sizeof(ov_mask));
    lf->base_q = base_q; lf->ov_q = ov_q;
    lf->base_t = base_t; lf->ov_t = ov_t;
    lf->base_i = base_i; lf->ov_i = ov_i;
    lf->base_s = base_s; lf->ov_s = ov_s;
    lf->base_g = base_g; lf->ov_g = ov_g;
    lf->base_ig = base_ig; lf->ov_ig = ov_ig;

    // 8. Record D3D12 command list.
    ID3D12CommandAllocator *alloc = g->allocs[ri];
    if (FAILED(ID3D12CommandAllocator_Reset(alloc)) || FAILED(ID3D12GraphicsCommandList_Reset(g->cmd, alloc, NULL))) {
        return 0uLL;
    }

    // Choose & validate render targets BEFORE consuming dirty atlas rows.
    bool is_dcomp = (g->surf.kind == UI_WIN_SURFACE_DCOMP);
    bool render_to_target = use_offscreen || is_dcomp;
    if (render_to_target && !ensure_offscreen_target(g, g->px_w, g->px_h, theme_light)) {
        (void)ID3D12GraphicsCommandList_Close(g->cmd);
        return 0uLL;
    }
    ID3D12Resource *sc_res = NULL;
    D3D12_CPU_DESCRIPTOR_HANDLE sc_rtv = { 0 };
    if (!use_offscreen) {
        if (!g->swapchain) {
            (void)ID3D12GraphicsCommandList_Close(g->cmd);
            return 0uLL;
        }
        UINT bb = IDXGISwapChain3_GetCurrentBackBufferIndex(g->swapchain);
        if (bb >= SWAPCHAIN_BUFFERS || !g->sc_bufs[bb]) {
            (void)ID3D12GraphicsCommandList_Close(g->cmd);
            return 0uLL;
        }
        sc_res = g->sc_bufs[bb];
        sc_rtv = rtv_cpu(g, bb);
    }

    D3D12_RESOURCE_STATES prev_target_state = g->target_state;
    D3D12_CPU_DESCRIPTOR_HANDLE scene_rtv;
    if (render_to_target) {
        scene_rtv = rtv_cpu(g, RTV_SLOT_HEADLESS);
        barrier_transition(g->cmd, g->target_tex, g->target_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        g->target_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    } else {
        scene_rtv = sc_rtv;
        barrier_transition(g->cmd, sc_res, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }

    // Upload dirty glyph atlas rows (2048 and 2048*4 are multiples of 256B pitch and 512B placement).
    uint32_t dy0 = 0u, dy1 = 0u;
    bool need_r8 = ui_text_take_dirty(g->text, &dy0, &dy1) && dy1 > dy0;
    uint32_t cy0 = 0u, cy1 = 0u;
    bool need_ct = false;
    bool ct_ready = false;
    const uint8_t *ct_rgba = any_ct_glyph ? ui_text_atlas_rgba(g->text) : NULL;
    if (ct_rgba) {
        bool had_ct_tex = (g->atlas_ct_tex != NULL);
        if (ensure_ct_atlas_gpu(g)) {
            need_ct = ui_text_take_dirty_rgba(g->text, &cy0, &cy1) && cy1 > cy0;
            if (!had_ct_tex) {
                cy0 = 0u;
                cy1 = UI_ATLAS_DIM;
                need_ct = true;
            }
            ct_ready = true;
        }
    }
    if (need_r8 || need_ct) {
        if (!wait_fence_value(g, g->atlas_fence)) {
            if (need_r8) ui_text_mark_dirty_range(g->text, dy0, dy1);
            if (need_ct) ui_text_mark_dirty_rgba_range(g->text, cy0, cy1);
            g->target_state = prev_target_state;
            (void)ID3D12GraphicsCommandList_Close(g->cmd);
            g->device_lost = true;
            note_recover_failed(g);
            return 0uLL;
        }
    }
    if (need_r8) {
        uint32_t rows = dy1 - dy0;
        memcpy(g->atlas_upload_ptr + (size_t)dy0 * UI_ATLAS_DIM, ui_text_atlas(g->text) + (size_t)dy0 * UI_ATLAS_DIM, (size_t)rows * UI_ATLAS_DIM);
        barrier_transition(g->cmd, g->atlas_tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dst_loc = {
            .pResource = g->atlas_tex,
            .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
            .SubresourceIndex = 0u,
        };
        D3D12_TEXTURE_COPY_LOCATION src_loc = {
            .pResource = g->atlas_upload,
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {
                .Offset = (uint64_t)dy0 * UI_ATLAS_DIM,
                .Footprint = {
                    .Format = DXGI_FORMAT_R8_UNORM,
                    .Width = UI_ATLAS_DIM,
                    .Height = rows,
                    .Depth = 1u,
                    .RowPitch = UI_ATLAS_DIM,
                },
            },
        };
        ID3D12GraphicsCommandList_CopyTextureRegion(g->cmd, &dst_loc, 0u, dy0, 0u, &src_loc, NULL);
        barrier_transition(g->cmd, g->atlas_tex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    if (need_ct) {
        uint32_t rows = cy1 - cy0;
        const uint32_t pitch = UI_ATLAS_DIM * 4u;
        memcpy(g->atlas_ct_upload_ptr + (size_t)cy0 * pitch, ct_rgba + (size_t)cy0 * pitch, (size_t)rows * pitch);
        barrier_transition(g->cmd, g->atlas_ct_tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dst_loc = {
            .pResource = g->atlas_ct_tex,
            .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
            .SubresourceIndex = 0u,
        };
        D3D12_TEXTURE_COPY_LOCATION src_loc = {
            .pResource = g->atlas_ct_upload,
            .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
            .PlacedFootprint = {
                .Offset = (uint64_t)cy0 * pitch,
                .Footprint = {
                    .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                    .Width = UI_ATLAS_DIM,
                    .Height = rows,
                    .Depth = 1u,
                    .RowPitch = pitch,
                },
            },
        };
        ID3D12GraphicsCommandList_CopyTextureRegion(g->cmd, &dst_loc, 0u, cy0, 0u, &src_loc, NULL);
        barrier_transition(g->cmd, g->atlas_ct_tex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    lf->ct_ready = ct_ready;
    lf->bg_opaque = bg_opaque;
    lf->ct_params = pack_ct_params(&ct_p);
    lf->gray_params = pack_gray_params(&ct_p);

    UiPsoSet psos = { 0 };
    uint64_t pso_gen = 0uLL;
    acquire_frame_psos(g, &psos, &pso_gen);
    encode_scene_pass(g, g->cmd, scene_rtv, lf, &psos);

    if (!use_offscreen) {
        if (is_dcomp) {
            // Convert linear-premultiplied sRGB scene target into gamma-premultiplied UNORM
            // so DirectComposition (DXGI_ALPHA_MODE_PREMULTIPLIED) never sees RGB > A halos.
            barrier_transition(g->cmd, g->target_tex, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            g->target_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            barrier_transition(g->cmd, sc_res, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
            ID3D12GraphicsCommandList_OMSetRenderTargets(g->cmd, 1u, &sc_rtv, FALSE, NULL);
            ID3D12GraphicsCommandList_SetPipelineState(g->cmd, g->shared->dcomp_pso);
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(g->cmd, 4u, srv_gpu(g, SRV_SLOT_TARGET));
            ID3D12GraphicsCommandList_DrawInstanced(g->cmd, 3u, 1u, 0u, 0u);
        }
#ifdef UI_WIN_TEST
        if (g->test_capture_bb && sc_res) {
            uint32_t abpr = (uint32_t)align_up((uint64_t)g->px_w * 4uLL, (uint64_t)D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
            uint64_t need_bb = (uint64_t)abpr * (uint64_t)g->px_h;
            if (!g->test_bb_readback || g->test_bb_cap < need_bb) {
                COM_RELEASE(g->test_bb_readback);
                g->test_bb_cap = 0uLL;
                g->test_bb_readback = create_buffer(g->shared->device, D3D12_HEAP_TYPE_READBACK, need_bb, D3D12_RESOURCE_STATE_COPY_DEST);
                if (g->test_bb_readback) g->test_bb_cap = need_bb;
            }
            if (g->test_bb_readback) {
                barrier_transition(g->cmd, sc_res, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
                D3D12_TEXTURE_COPY_LOCATION sl = {
                    .pResource = sc_res,
                    .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                    .SubresourceIndex = 0u,
                };
                D3D12_TEXTURE_COPY_LOCATION dl = {
                    .pResource = g->test_bb_readback,
                    .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                    .PlacedFootprint = {
                        .Offset = 0uLL,
                        .Footprint = {
                            .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
                            .Width = g->px_w,
                            .Height = g->px_h,
                            .Depth = 1u,
                            .RowPitch = abpr,
                        },
                    },
                };
                ID3D12GraphicsCommandList_CopyTextureRegion(g->cmd, &dl, 0u, 0u, 0u, &sl, NULL);
                barrier_transition(g->cmd, sc_res, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
                g->test_bb_w = g->px_w;
                g->test_bb_h = g->px_h;
                g->test_bb_valid = true;
            } else {
                barrier_transition(g->cmd, sc_res, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
            }
        } else {
            barrier_transition(g->cmd, sc_res, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        }
#else
        barrier_transition(g->cmd, sc_res, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
#endif
    }

    if (FAILED(ID3D12GraphicsCommandList_Close(g->cmd))) {
        if (need_r8) ui_text_mark_dirty_range(g->text, dy0, dy1);
        if (need_ct) ui_text_mark_dirty_rgba_range(g->text, cy0, cy1);
        g->target_state = prev_target_state;
        pso_set_release(&psos);
        return 0uLL;
    }
    ID3D12CommandList *lists[1] = { (ID3D12CommandList *)g->cmd };
    ID3D12CommandQueue_ExecuteCommandLists(g->shared->queue, 1u, lists);
    // Transfer owned override PSO refs to ring slot ri so they outlive GPU execution.
    for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
        g->ring_psos[ri][i] = psos.owned[i] ? psos.pso[i] : NULL;
    }

    if (!use_offscreen && g->swapchain) {
        HRESULT phr = IDXGISwapChain3_Present(g->swapchain, 1u, 0u);
        if (phr == DXGI_ERROR_DEVICE_REMOVED || phr == DXGI_ERROR_DEVICE_RESET) {
            g->frame_latency_ready = false;
            g->device_lost = true;
            g->target_fresh = false;
            note_recover_failed(g);
            return 0uLL;
        }
        if (SUCCEEDED(phr)) {
            g->frame_latency_ready = false;
        }
    }

    uint64_t sig = g->fence_next + 1uLL;
    HRESULT shr;
#ifdef UI_WIN_TEST
    if (g_test_force_signal_fail) {
        shr = E_FAIL;
    } else {
        shr = ID3D12CommandQueue_Signal(g->shared->queue, g->fence, sig);
    }
#else
    shr = ID3D12CommandQueue_Signal(g->shared->queue, g->fence, sig);
#endif
    if (FAILED(shr)) {
        // Never record an unsignaled fence value in ring_fence[ri] or atlas_fence: a later wait
        // would block until timeout or reuse an in-flight allocator. Trigger clean recovery.
        g->device_lost = true;
        g->target_fresh = false;
        if (!wait_gpu_idle(g)) {
            g->ring_fence[ri] = FENCE_PENDING;
            if (need_r8 || need_ct) g->atlas_fence = FENCE_PENDING;
            mark_drawn_tex_fence(g, FENCE_PENDING);
        }
        note_recover_failed(g);
        return 0uLL;
    }
    g->fence_next = sig;
    g->ring_fence[ri] = sig;
    if (need_r8 || need_ct) g->atlas_fence = sig;
    mark_drawn_tex_fence(g, sig);
    lf->valid = true;
    if (render_to_target) {
        g->target_fresh = true;
        g->target_pso_gen = pso_gen;
    } else {
        g->target_fresh = false;
    }

    uint64_t t1 = now_us();
    if (g->headless) {
        if (!wait_fence_value(g, sig)) {
            g->device_lost = true;
            g->target_fresh = false;
            lf->valid = false;
            note_recover_failed(g);
            return 0uLL;
        }
        reap_retired(g);
    }
    if (g->recover_backoff_us != 0uLL) {
        g->healthy_presents++;
        if (g->healthy_presents >= RECOVER_HEALTHY_PRESENTS) {
            g->recover_backoff_us = 0uLL;
            g->next_recover_us = 0uLL;
            g->healthy_presents = 0u;
        }
    }
    return t1 > t0 ? (t1 - t0) : 1uLL;
}

// -----------------------------------------------------------------------------
// Faces, Uploaded Images & External Textures
// -----------------------------------------------------------------------------
bool ui_gpu_register_face(UiGpu *g, uint32_t face, const uint8_t *spec, uint64_t spec_len, uint32_t weight) {
    return g ? ui_text_register_face(g->text, face, spec, spec_len, weight) : false;
}

// last_frame stores only image IDs, so drop replay when a referenced slot changes.
// Leave target_fresh intact so an already-rendered offscreen target stays readable.
static void invalidate_last_frame_for_image(UiGpu *g, uint32_t img) {
    const UiLastFrame *f = &g->last_frame;
    if (!f->valid) return;
    uint64_t total = (uint64_t)f->base_i + (uint64_t)f->ov_i;
    if (total == 0uLL) return;
    if (!g->imgs || total > g->imgs_cap) { g->last_frame.valid = false; return; }
    for (uint64_t i = 0uLL; i < total; i++) {
        if (g->imgs[i].image == img) { g->last_frame.valid = false; return; }
    }
}

uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {
    if (!g || !rgba || w == 0u || h == 0u || w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM) return 0u;
    uint64_t need = (uint64_t)w * (uint64_t)h * 4uLL;
    if (len < need) return 0u;
    if (!check_device_ok(g)) return 0u;
    uint32_t slot = 0u;
    if (image == 0u) {
        for (uint32_t i = 0u; i < MAX_IMAGES; i++) {
            if (!g->images[i].tex) { slot = i + 1u; break; }
        }
        if (slot == 0u) return 0u;
    } else if (image <= MAX_IMAGES) {
        slot = image;
    } else {
        return 0u;
    }

    TexSlot *ts = &g->images[slot - 1u];
    if (!upload_and_bind_slot(g, ts, rgba, w, h, w * 4u, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB))
        return 0u;
    invalidate_last_frame_for_image(g, slot);
    if (ts->shadow) {
        g->image_shadow_total -= (uint64_t)ts->shadow_bytes;
        free(ts->shadow);
        ts->shadow = NULL;
        ts->shadow_bytes = 0u;
    }
    if (need <= MAX_IMAGE_SHADOW_BYTES && need <= (uint64_t)SIZE_MAX &&
        g->image_shadow_total <= MAX_IMAGE_SHADOW_BYTES - need) {
        uint8_t *shadow = malloc((size_t)need);
        if (shadow) {
            memcpy(shadow, rgba, (size_t)need);
            ts->shadow = shadow;
            ts->shadow_bytes = (size_t)need;
            g->image_shadow_total += need;
        }
    }
    return slot;
}

void ui_gpu_release_image(UiGpu *g, uint32_t image) {
    if (!g || image == 0u || image > MAX_IMAGES) return;
    TexSlot *ts = &g->images[image - 1u];
    bool had = ts->tex != NULL || ts->srv_slot != 0u;
    if (ts->shadow) {
        g->image_shadow_total -= (uint64_t)ts->shadow_bytes;
        free(ts->shadow);
        ts->shadow = NULL;
        ts->shadow_bytes = 0u;
    }
    release_tex_slot(g, ts);
    if (had) invalidate_last_frame_for_image(g, image);
}

bool ui_gpu_upload_external_pixels(
    UiGpu *g, uint32_t slot,
    const uint8_t *pixels, uint64_t pixels_len,
    uint32_t w, uint32_t h, uint32_t row_bytes, uint32_t order
) {
    if (!g || slot == 0u || slot > UI_MAX_EXTERNAL || !pixels || w == 0u || h == 0u || w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM) {
        return false;
    }
    uint32_t rb = row_bytes >= w * 4u ? row_bytes : w * 4u;
    uint64_t min_len = (uint64_t)(h - 1u) * (uint64_t)rb + (uint64_t)w * 4uLL;
    if (min_len > pixels_len) return false;
    if (!check_device_ok(g)) return false;
    DXGI_FORMAT fmt = (order == PixelOrder_Bgra8) ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    if (!upload_and_bind_slot(g, &g->externals[slot - 1u], pixels, w, h, rb, fmt))
        return false;
    invalidate_last_frame_for_image(g, UI_IMAGE_EXTERNAL | slot);
    return true;
}

bool ui_gpu_clear_external_texture(UiGpu *g, uint32_t slot) {
    if (!g || slot == 0u || slot > UI_MAX_EXTERNAL) return false;
    TexSlot *ts = &g->externals[slot - 1u];
    bool had = ts->tex != NULL || ts->srv_slot != 0u;
    release_tex_slot(g, ts);
    if (had) invalidate_last_frame_for_image(g, UI_IMAGE_EXTERNAL | slot);
    return true;
}

// -----------------------------------------------------------------------------
// Odd-width BGRA Readback (D3D12_TEXTURE_DATA_PITCH_ALIGNMENT = 256) & PNG
// -----------------------------------------------------------------------------
static void release_transient_readback(UiGpu *g) {
    if (!g || g->headless) return;
    // HWND surfaces allocate target_tex solely for readback/screenshot; DComp keeps its scene target.
    if (g->surf.kind == UI_WIN_SURFACE_HWND) {
        drop_offscreen_target(g);
    }
    COM_RELEASE(g->readback_buf);
    g->readback_cap = 0uLL;
}

static bool ensure_offscreen_rendered(UiGpu *g, bool *out_gpu_idle) {
    *out_gpu_idle = false;
    if (!g || !g->shared || !g->shared->device || g->px_w == 0u || g->px_h == 0u) return false;
    AcquireSRWLockShared(&g->pso_mu);
    uint64_t cur_pso_gen = g->active_pso_gen;
    ReleaseSRWLockShared(&g->pso_mu);
    if (g->target_tex && g->target_fresh && g->target_pso_gen == cur_pso_gen) {
        return true;
    }
    if (!g->last_frame.valid) return false;
    if (!flush_uploads(g)) return false;
    if (!wait_gpu_idle(g)) return false;
    reap_retired(g);
    *out_gpu_idle = true;
    release_ring_psos(g, 0u);
    if (!ensure_offscreen_target(g, g->px_w, g->px_h, g->last_frame.theme_light)) return false;

    ID3D12CommandAllocator *alloc = g->allocs[0];
    if (FAILED(ID3D12CommandAllocator_Reset(alloc)) || FAILED(ID3D12GraphicsCommandList_Reset(g->cmd, alloc, NULL))) {
        return false;
    }
    D3D12_RESOURCE_STATES prev_state = g->target_state;
    barrier_transition(g->cmd, g->target_tex, g->target_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    g->target_state = D3D12_RESOURCE_STATE_RENDER_TARGET;

    UiPsoSet psos = { 0 };
    uint64_t pso_gen = 0uLL;
    acquire_frame_psos(g, &psos, &pso_gen);
    encode_scene_pass(g, g->cmd, rtv_cpu(g, RTV_SLOT_HEADLESS), &g->last_frame, &psos);

    if (FAILED(ID3D12GraphicsCommandList_Close(g->cmd))) {
        g->target_state = prev_state;
        pso_set_release(&psos);
        return false;
    }
    ID3D12CommandList *lists[1] = { (ID3D12CommandList *)g->cmd };
    ID3D12CommandQueue_ExecuteCommandLists(g->shared->queue, 1u, lists);
    *out_gpu_idle = false;
    if (!wait_gpu_idle(g)) {
        // Park owned PSO refs in ring slot 0 so they remain alive until recovery tears down.
        for (uint32_t i = 0u; i < UI_PSO_COUNT; i++) {
            g->ring_psos[0][i] = psos.owned[i] ? psos.pso[i] : NULL;
        }
        g->ring_fence[0] = FENCE_PENDING;
        mark_drawn_tex_fence(g, FENCE_PENDING);
        g->device_lost = true;
        g->target_fresh = false;
        return false;
    }
    *out_gpu_idle = true;
    pso_set_release(&psos);
    g->target_fresh = true;
    g->target_pso_gen = pso_gen;
    return true;
}

uint64_t ui_gpu_read_pixels(UiGpu *g, uint8_t *dst, uint64_t dst_cap) {
    if (!g || g->px_w == 0u || g->px_h == 0u) return 0uLL;
    if (dst == NULL || dst_cap == 0uLL) {
        return ((uint64_t)g->px_w << 32) | (uint64_t)g->px_h;
    }

    uint64_t tight_bpr = (uint64_t)g->px_w * 4uLL;
    if ((uint64_t)g->px_h > UINT64_MAX / tight_bpr) return 0uLL;
    uint64_t tight_total = tight_bpr * (uint64_t)g->px_h;
    if (dst_cap < tight_total || tight_total > (uint64_t)SIZE_MAX) return 0uLL;

    uint32_t aligned_bpr = (uint32_t)align_up(tight_bpr, (uint64_t)D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    uint64_t stage_total = (uint64_t)aligned_bpr * (uint64_t)g->px_h;
    if (stage_total > (uint64_t)SIZE_MAX) return 0uLL;

    if (!check_device_ok(g)) return 0uLL;
    if (!g->allocs[0] || !g->cmd) return 0uLL;
    bool gpu_idle = false;
    if (!ensure_offscreen_rendered(g, &gpu_idle) || !g->target_tex) {
        if (gpu_idle && !g->device_lost) release_transient_readback(g);
        return 0uLL;
    }

    if (!wait_gpu_idle(g)) {
        return 0uLL;
    }
    if (!g->readback_buf || g->readback_cap < stage_total) {
        COM_RELEASE(g->readback_buf);
        g->readback_cap = 0uLL;
        g->readback_buf = create_buffer(g->shared->device, D3D12_HEAP_TYPE_READBACK, stage_total, D3D12_RESOURCE_STATE_COPY_DEST);
        if (!g->readback_buf) {
            release_transient_readback(g);
            return 0uLL;
        }
        g->readback_cap = stage_total;
    }

    ID3D12CommandAllocator *alloc = g->allocs[0];
    if (FAILED(ID3D12CommandAllocator_Reset(alloc)) || FAILED(ID3D12GraphicsCommandList_Reset(g->cmd, alloc, NULL))) {
        release_transient_readback(g);
        return 0uLL;
    }
    D3D12_RESOURCE_STATES prev_state = g->target_state;
    barrier_transition(g->cmd, g->target_tex, g->target_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    g->target_state = D3D12_RESOURCE_STATE_COPY_SOURCE;

    D3D12_TEXTURE_COPY_LOCATION src_loc = {
        .pResource = g->target_tex,
        .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
        .SubresourceIndex = 0u,
    };
    D3D12_TEXTURE_COPY_LOCATION dst_loc = {
        .pResource = g->readback_buf,
        .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        .PlacedFootprint = {
            .Offset = 0uLL,
            .Footprint = {
                .Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
                .Width = g->px_w,
                .Height = g->px_h,
                .Depth = 1u,
                .RowPitch = aligned_bpr,
            },
        },
    };
    ID3D12GraphicsCommandList_CopyTextureRegion(g->cmd, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);
    barrier_transition(g->cmd, g->target_tex, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    g->target_state = D3D12_RESOURCE_STATE_RENDER_TARGET;

    if (FAILED(ID3D12GraphicsCommandList_Close(g->cmd))) {
        g->target_state = prev_state;
        release_transient_readback(g);
        return 0uLL;
    }
    ID3D12CommandList *lists[1] = { (ID3D12CommandList *)g->cmd };
    ID3D12CommandQueue_ExecuteCommandLists(g->shared->queue, 1u, lists);
    if (!wait_gpu_idle(g)) {
        g->device_lost = true;
        return 0uLL;
    }

    const uint8_t *mapped = NULL;
    D3D12_RANGE read_r = { 0u, (SIZE_T)stage_total };
    if (FAILED(ID3D12Resource_Map(g->readback_buf, 0u, &read_r, (void **)&mapped)) || !mapped) {
        release_transient_readback(g);
        return 0uLL;
    }

    if ((uint64_t)aligned_bpr == tight_bpr) {
        memcpy(dst, mapped, (size_t)tight_total);
    } else {
        for (uint32_t y = 0u; y < g->px_h; y++) {
            memcpy(dst + (size_t)y * (size_t)tight_bpr, mapped + (size_t)y * aligned_bpr, (size_t)tight_bpr);
        }
    }
    D3D12_RANGE write_r = { 0u, 0u };
    ID3D12Resource_Unmap(g->readback_buf, 0u, &write_r);
    release_transient_readback(g);
    return tight_total;
}

#ifdef UI_WIN_TEST
uint64_t ui_gpu_test_read_backbuffer(UiGpu *g, uint8_t *dst, uint64_t dst_cap) {
    if (!g || !dst || !g->test_bb_valid || !g->test_bb_readback || g->test_bb_w == 0u || g->test_bb_h == 0u) {
        return 0uLL;
    }
    uint64_t tight_bpr = (uint64_t)g->test_bb_w * 4uLL;
    uint64_t tight_total = tight_bpr * (uint64_t)g->test_bb_h;
    if (dst_cap < tight_total) return 0uLL;
    uint32_t abpr = (uint32_t)align_up(tight_bpr, (uint64_t)D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    uint64_t stage_total = (uint64_t)abpr * (uint64_t)g->test_bb_h;
    if (!wait_gpu_idle(g)) return 0uLL;
    const uint8_t *mapped = NULL;
    D3D12_RANGE rr = { 0u, (SIZE_T)stage_total };
    if (FAILED(ID3D12Resource_Map(g->test_bb_readback, 0u, &rr, (void **)&mapped)) || !mapped) return 0uLL;
    for (uint32_t y = 0u; y < g->test_bb_h; y++) {
        memcpy(dst + (size_t)y * (size_t)tight_bpr, mapped + (size_t)y * abpr, (size_t)tight_bpr);
    }
    D3D12_RANGE wr = { 0u, 0u };
    ID3D12Resource_Unmap(g->test_bb_readback, 0u, &wr);
    return tight_total;
}
#endif

static uint32_t crc32_of(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    for (size_t i = 0u; i < n; i++) {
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
    memcpy(head + 4, type, 4u);
    uint32_t crc = crc32_of(crc32_of(0u, head + 4, 4u), data, len);
    uint8_t tail[4];
    put_be32(tail, crc);
    return fwrite(head, 1u, 8u, fp) == 8u && (len == 0u || fwrite(data, 1u, len, fp) == len) && fwrite(tail, 1u, 4u, fp) == 4u;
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

// Single-block RFC 1950/1951 fixed-Huffman LZ77 deflate; avoids loading WIC (which keeps DLL/COM
// handles open across the first call) and preserves zero extra SDK libs. Returns 0 if cap is hit.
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

static bool write_png_rgba(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    if (!path || !rgba || w == 0u || h == 0u || (size_t)w > (SIZE_MAX - 1u) / 4u) return false;
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (wlen <= 0) return false;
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
    wchar_t *wpath = malloc((size_t)wlen * sizeof(wchar_t));
    if (!raw || !z || !wpath) { free(raw); free(z); free(wpath); return false; }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, wlen) <= 0) {
        free(raw); free(z); free(wpath);
        return false;
    }
    // PNG Sub filter (1): turns flat UI fills and horizontal gradients into zero runs.
    for (uint32_t y = 0u; y < h; y++) {
        uint8_t *dst = raw + (size_t)y * row;
        const uint8_t *src = rgba + (size_t)y * bpr;
        dst[0] = 1u;
        for (size_t x = 0u; x < bpr; x++) dst[1u + x] = (uint8_t)(src[x] - (x >= 4u ? src[x - 4u] : 0u));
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
    FILE *fp = NULL;
    (void)_wfopen_s(&fp, wpath, L"wb");
    free(wpath);
    bool ok = fp != NULL;
    if (ok) {
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
        uint8_t ihdr[13];
        put_be32(ihdr, w);
        put_be32(ihdr + 4, h);
        ihdr[8] = 8u; ihdr[9] = 6u; ihdr[10] = 0u; ihdr[11] = 0u; ihdr[12] = 0u;
        static const uint8_t srgb_intent[1] = { 0u };
        ok = fwrite(sig, 1u, 8u, fp) == 8u && write_chunk(fp, "IHDR", ihdr, 13u) &&
             write_chunk(fp, "sRGB", srgb_intent, 1u) &&
             write_chunk(fp, "IDAT", z, (uint32_t)o) && write_chunk(fp, "IEND", NULL, 0u);
        ok = fclose(fp) == 0 && ok;
    }
    free(z);
    return ok;
}

static inline uint8_t lin_to_srgb_u8(float c) {
    if (!(c > 0.0f)) return 0u;
    if (c >= 1.0f) return 255u;
    float s = c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
    if (!(s > 0.0f)) return 0u;
    if (s >= 1.0f) return 255u;
    return (uint8_t)roundf(s * 255.0f);
}

bool ui_gpu_save_png(UiGpu *g, const char *path) {
    if (!g || !path || !path[0]) return false;
    uint64_t dims = ui_gpu_read_pixels(g, NULL, 0uLL);
    uint32_t w = (uint32_t)(dims >> 32), h = (uint32_t)(dims & 0xFFFFFFFFuLL);
    if (w == 0u || h == 0u || (size_t)w > SIZE_MAX / 4u) return false;
    size_t bpr = (size_t)w * 4u;
    if ((size_t)h > SIZE_MAX / bpr) return false;
    size_t total = bpr * (size_t)h;
    uint8_t *px = malloc(total);
    if (!px) return false;
    bool ok = ui_gpu_read_pixels(g, px, total) == total;
    if (ok) {
        // D3D12 writes linear-premultiplied texels into B8G8R8A8_UNORM_SRGB (srgb(C_lin * a), a).
        // Unpremultiply in linear space and encode straight-alpha RGBA8 gamma-sRGB for PNG.
        for (size_t i = 0u; i < total; i += 4u) {
            uint8_t bl = px[i + 0u];
            uint8_t gr = px[i + 1u];
            uint8_t r  = px[i + 2u];
            uint8_t al = px[i + 3u];
            if (al == 0u) {
                px[i + 0u] = 0u; px[i + 1u] = 0u; px[i + 2u] = 0u; px[i + 3u] = 0u;
            } else if (al == 255u) {
                px[i + 0u] = r; px[i + 1u] = gr; px[i + 2u] = bl; px[i + 3u] = 255u;
            } else {
                float af = (float)al / 255.0f;
                px[i + 0u] = lin_to_srgb_u8(ui_win_srgb_to_lin(r)  / af);
                px[i + 1u] = lin_to_srgb_u8(ui_win_srgb_to_lin(gr) / af);
                px[i + 2u] = lin_to_srgb_u8(ui_win_srgb_to_lin(bl) / af);
                px[i + 3u] = al;
            }
        }
        ok = write_png_rgba(path, px, w, h);
    }
    free(px);
    return ok;
}

UiText *ui_gpu_text(UiGpu *g) { return g ? g->text : NULL; }
void   *ui_gpu_swapchain(UiGpu *g) { return g ? (void *)g->swapchain : NULL; }
uint64_t ui_gpu_swapchain_gen(const UiGpu *g) { return g ? g->swapchain_gen : 0uLL; }

void *ui_gpu_frame_latency_handle(const UiGpu *g) {
    if (!g || g->device_lost || !g->swapchain_waitable || !g->frame_waitable || g->frame_latency_ready) {
        return NULL;
    }
    return (void *)g->frame_waitable;
}

void ui_gpu_note_frame_latency_ready(UiGpu *g) {
    if (!g || g->device_lost || !g->frame_waitable) return;
    g->frame_latency_ready = true;
}
bool    ui_gpu_is_warp(const UiGpu *g) { return g && g->shared && g->shared->is_warp; }
uint64_t ui_gpu_device_removed_count(const UiGpu *g) { return g ? g->device_removed_count : 0uLL; }
uint64_t ui_gpu_recover_backoff_us(const UiGpu *g) { return g ? g->recover_backoff_us : 0uLL; }

uint64_t ui_gpu_debug_error_count(const UiGpu *g) {
    if (!g || !g->shared || !g->shared->device) return 0uLL;
    ID3D12InfoQueue *iq = NULL;
    if (FAILED(ID3D12Device_QueryInterface(g->shared->device, &IID_ID3D12InfoQueue, (void **)&iq)) || !iq) {
        return 0uLL;
    }
    UINT64 n = ID3D12InfoQueue_GetNumStoredMessages(iq);
    uint64_t bad = 0uLL;
    for (UINT64 i = 0uLL; i < n; i++) {
        SIZE_T len = 0u;
        if (FAILED(ID3D12InfoQueue_GetMessage(iq, i, NULL, &len)) || len == 0u) continue;
        D3D12_MESSAGE *msg = malloc(len);
        if (!msg) continue;
        if (SUCCEEDED(ID3D12InfoQueue_GetMessage(iq, i, msg, &len))) {
            if (msg->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
                msg->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
                msg->Severity == D3D12_MESSAGE_SEVERITY_WARNING) {
                bad++;
                fprintf(stderr, "d3d12_debug[%d]: %s\n", (int)msg->Severity, msg->pDescription ? msg->pDescription : "");
            }
        }
        free(msg);
    }
    ID3D12InfoQueue_ClearStoredMessages(iq);
    COM_RELEASE(iq);
    return bad;
}
