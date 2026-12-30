// A headless end-to-end judge of the Mac host (pkg/ui/mac/smoke_mac.m), linked against
// shell_mac.m and metal_mac.m and run by pkg/ui/mac_smoke_tests.blood:
//   smoke_mac --metal-startup (UI_METAL_TEST: compiled library, live reload and staging growth)
//   smoke_mac --headless-render out.png --frames 180
//   smoke_mac --headless-render out.png --large-glyphs (per-glyph ink and bounded cache pressure)
// It drives every blood_ui_* entry the way Window does: the generic input script through
// blood_ui_poll, a registered family and a font file, an uploaded, replaced and released RGBA
// image, a full-screen toggle, a hotkey registered, replaced and dropped (the headless script fires
// the one left once), animated strokes, quads and text runs at 120 Hz through
// blood_ui_present_frame, then blood_ui_close (which writes the PNG). Native glass knobs are set, and
// five external texture slots are bound: uploaded BGRA pixels, an id<MTLTexture>, an IOSurface, a
// CVPixelBuffer, and one cleared again, beside a lit glass quad and a QUAD_FROST overlay over fine
// stripes. It reads the PNG back and exits 0 only when the image, the text, the strokes, each
// external slot's colour, the glass rim and the blur all landed in it. A second host checks text in
// motion: a shifted run moves by whole and by fractional pixels (TextRun.shift, TextRun.loose).
#if !__has_feature(objc_arc)
#error "pkg/ui/mac requires -fobjc-arc"
#endif
#import <Foundation/Foundation.h>
#import <AppKit/NSAccessibilityElement.h>
#import <AppKit/NSCursor.h>
#import <AppKit/NSEvent.h>
#import <AppKit/NSMenuItem.h>
#import <AppKit/NSUserInterfaceValidation.h>
#import <AppKit/NSView.h>
#import <AppKit/NSWindow.h>
#import <Carbon/Carbon.h>
#import <objc/runtime.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <ImageIO/ImageIO.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "ui_abi.h"
#ifdef UI_METAL_TEST
#include "shaders_msl.h"
#include "../ui_clips.h"
#endif

static uint64_t smoke_present_basic(
    uint64_t host,
    const QuadInst *quads, uint64_t quad_count,
    const TextRun *runs, uint64_t run_count,
    const uint8_t *text_bytes, uint64_t text_len,
    const StrokeInst *strokes, uint64_t stroke_count,
    const ImageInst *images, uint64_t image_count,
    uint64_t flags, uint64_t sidebar_w_milli
) {
    return blood_ui_present_frame(
        host, quads, quad_count, NULL, 0, NULL, 0,
        runs, run_count, text_bytes, text_len,
        strokes, stroke_count, images, image_count, NULL, 0,
        flags, sidebar_w_milli
    );
}

#define W_PT 480u
#define H_PT 320u

static QuadInst quad(float x, float y, float w, float h, float r, float g, float b) {
    QuadInst q;
    memset(&q, 0, sizeof(q));
    q.rect = (blood_f32x4){ x, y, w, h };
    q.radii = (blood_f16x4){ 8, 8, 8, 8 };
    q.fill = (blood_f16x4){ (_Float16)r, (_Float16)g, (_Float16)b, 1 };
    return q;
}

static TextRun run(float x, float y, float w, float h, uint32_t off, uint32_t len, uint16_t size_pt, uint8_t face) {
    TextRun t;
    memset(&t, 0, sizeof(t));
    t.rect = (blood_f32x4){ x, y, w, h };
    t.byte_off = off;
    t.byte_len = len;
    t.size_milli = (uint16_t)(size_pt * 64u);
    t.face = face;
    t.rgba[0] = 255; t.rgba[1] = 255; t.rgba[2] = 255; t.rgba[3] = 255;
    return t;
}

// A pulse window [s0, s1] sliding along a Bezier wire, and an arc turned by angle.
static StrokeInst wire(float s0, float s1) {
    StrokeInst s;
    memset(&s, 0, sizeof(s));
    s.ctrl = (blood_f32x4){ 24, 300, 200, 230 };
    s.end_w = (blood_f32x4){ 456, 300, 3, 450 };
    s.arc = (blood_f16x4){ (_Float16)s0, (_Float16)s1, 16, 0 };
    s.ink = (blood_f16x4){ 0.8f, 0.5f, 0.05f, 1 };
    s.meta = (blood_u32x4){ 0xFFFFFFFFu, 255, 1, 1 };
    return s;
}

static StrokeInst arc(float a0) {
    StrokeInst s;
    memset(&s, 0, sizeof(s));
    s.ctrl = (blood_f32x4){ 400, 180, a0, a0 + 2.0f };
    s.end_w = (blood_f32x4){ 30, 0, 3, 60 };
    s.arc = (blood_f16x4){ 0, 1, 0, 0 };
    s.ink = (blood_f16x4){ 0.8f, 0.5f, 0.05f, 1 };
    s.meta = (blood_u32x4){ 0xFFFFFFFFu, 255, 1, 2 };
    return s;
}

// A lit glass surface (QUAD_GLASS) mirroring default GlassRim: flat interior, crisp rim.
static QuadInst glass(float x, float y, float w, float h) {
    QuadInst q = quad(x, y, w, h, 0.03f, 0.03f, 0.04f);
    q.kind = 2u;
    q.fill = (blood_f16x4){ 0.02f, 0.02f, 0.03f, 0.6f };
    q.border = (blood_f16x4){ 1, 4, 0, 0 };
    q.second_ink = (blood_f16x4){ 0.3f, 0.3f, 0.3f, 0.3f };
    q.shadow = (blood_f16x4){ 0.6f, 0.5f, 0, 0 };
    return q;
}

// An external slot's image box.
static ImageInst ext_tile(uint32_t slot, float x) {
    ImageInst t;
    memset(&t, 0, sizeof(t));
    t.rect = (blood_f32x4){ x, 180, 32, 32 };
    t.uv = (blood_f32x4){ 0, 0, 1, 1 };
    t.tint = (blood_f16x4){ 1, 1, 1, 1 };
    t.image = UI_IMAGE_EXTERNAL | slot;
    return t;
}

// 8x8 BGRA texels of one colour into an IOSurface (or the one under a CVPixelBuffer).
static void fill_surface(IOSurfaceRef surf, uint8_t b, uint8_t g, uint8_t r) {
    IOSurfaceLock(surf, 0, NULL);
    uint8_t *base = IOSurfaceGetBaseAddress(surf);
    size_t row = IOSurfaceGetBytesPerRow(surf);
    for (size_t y = 0; y < 8; y++) for (size_t x = 0; x < 8; x++) {
        uint8_t *c = base + y * row + x * 4;
        c[0] = b; c[1] = g; c[2] = r; c[3] = 255;
    }
    IOSurfaceUnlock(surf, 0, NULL);
}

// Binds four slots by every route (pixels red, a Metal texture green, an IOSurface blue, a
// CVPixelBuffer yellow), binds and clears a fifth, and refuses the bad calls; 1 when all of it went right.
static bool bind_externals(uint64_t host) {
    static uint8_t red[8 * 40];
    for (uint32_t y = 0; y < 8; y++) for (uint32_t x = 0; x < 8; x++) {
        uint8_t *c = red + y * 40 + x * 4;
        c[0] = 0; c[1] = 0; c[2] = 255; c[3] = 255;
    }
    bool ok = blood_ui_upload_external_pixels(host, 1, red, sizeof(red), 8, 8, 40, PixelOrder_Bgra8) == 1;

    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB width:8 height:8 mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> green = [dev newTextureWithDescriptor:td];
    static uint8_t gpx[8 * 8 * 4];
    for (uint32_t i = 0; i < 64; i++) { gpx[i * 4] = 0; gpx[i * 4 + 1] = 255; gpx[i * 4 + 2] = 0; gpx[i * 4 + 3] = 255; }
    [green replaceRegion:MTLRegionMake2D(0, 0, 8, 8) mipmapLevel:0 withBytes:gpx bytesPerRow:32];
    ok = ok && green && blood_mac_set_external_texture(host, 2, ExternalSource_MetalTexture, (uint64_t)(uintptr_t)(__bridge void *)green, 0) == 1;

    NSDictionary *props = @{
        (id)kIOSurfaceWidth: @8, (id)kIOSurfaceHeight: @8, (id)kIOSurfaceBytesPerElement: @4,
        (id)kIOSurfacePixelFormat: @((uint32_t)kCVPixelFormatType_32BGRA),
    };
    IOSurfaceRef blue = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    if (blue) fill_surface(blue, 255, 0, 0);
    ok = ok && blue && blood_mac_set_external_texture(host, 3, ExternalSource_Surface, (uint64_t)(uintptr_t)blue, 0) == 1;
    if (blue) CFRelease(blue);

    CVPixelBufferRef yellow = NULL;
    NSDictionary *pb_attrs = @{ (id)kCVPixelBufferIOSurfacePropertiesKey: @{} };
    CVPixelBufferCreate(NULL, 8, 8, kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)pb_attrs, &yellow);
    IOSurfaceRef ysurf = yellow ? CVPixelBufferGetIOSurface(yellow) : NULL;
    if (ysurf) {
        CFRetain(ysurf);
        fill_surface(ysurf, 0, 255, 255);
    }
    ok = ok && yellow && blood_mac_set_external_texture(host, 4, ExternalSource_PixelBuffer, (uint64_t)(uintptr_t)yellow, 0) == 1;
    if (yellow) CVPixelBufferRelease(yellow);
    // Releasing the CVPixelBuffer right after bind must leave its IOSurface marked in-use so a
    // CVPixelBufferPool cannot recycle it while the slot or an in-flight command buffer samples it.
    ok = ok && ysurf && IOSurfaceIsInUse(ysurf);
    if (ysurf) CFRelease(ysurf);

    // Clearing a bound CVPixelBuffer slot before any frame samples it must release the owner and
    // decrement the IOSurface use-count back to idle.
    CVPixelBufferRef temp_pb = NULL;
    CVPixelBufferCreate(NULL, 8, 8, kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)pb_attrs, &temp_pb);
    IOSurfaceRef tsurf = temp_pb ? CVPixelBufferGetIOSurface(temp_pb) : NULL;
    if (tsurf) CFRetain(tsurf);
    ok = ok && temp_pb && blood_mac_set_external_texture(host, 6, ExternalSource_PixelBuffer, (uint64_t)(uintptr_t)temp_pb, 0) == 1;
    if (temp_pb) CVPixelBufferRelease(temp_pb);
    ok = ok && tsurf && IOSurfaceIsInUse(tsurf);
    ok = ok && blood_ui_clear_external_texture(host, 6) == 1;
    ok = ok && tsurf && !IOSurfaceIsInUse(tsurf);
    if (tsurf) CFRelease(tsurf);

    ok = ok && blood_ui_upload_external_pixels(host, 5, red, sizeof(red), 8, 8, 40, PixelOrder_Bgra8) == 1;
    ok = ok && blood_ui_clear_external_texture(host, 5) == 1 && blood_ui_clear_external_texture(host, 5) == 0;

    NSString *not_texture = @"not a texture";
    ok = ok && blood_mac_set_external_texture(host, 6, ExternalSource_MetalTexture, (uint64_t)(uintptr_t)(__bridge void *)not_texture, 0) == 0;
    ok = ok && blood_mac_set_external_texture(host, 0, ExternalSource_MetalTexture, (uint64_t)(uintptr_t)(__bridge void *)green, 0) == 0;
    ok = ok && blood_ui_upload_external_pixels(host, UI_MAX_EXTERNAL + 1, red, sizeof(red), 8, 8, 40, PixelOrder_Rgba8) == 0;
    ok = ok && blood_ui_upload_external_pixels(host, 7, red, 16, 8, 8, 40, PixelOrder_Rgba8) == 0;
    ok = ok && blood_ui_upload_external_pixels(host, 7, red, sizeof(red), 8, 8, 40, 9) == 0;
    // Overflowing row_bytes ((h - 1) * row_bytes wraps 2^64 into <= sizeof(red)) must be rejected.
    uint64_t wrap_stride = (UINT64_MAX / 7u) + 8u;
    ok = ok && blood_ui_upload_external_pixels(host, 7, red, sizeof(red), 8, 8, wrap_stride, PixelOrder_Rgba8) == 0;
    ok = ok && blood_ui_upload_external_pixels(host, 7, red, UINT64_MAX, 8, 8, (1uLL << 28) + 4u, PixelOrder_Rgba8) == 0;
    ok = ok && blood_ui_upload_external_pixels(host, 7, red, sizeof(red), 8, 8, 28, PixelOrder_Rgba8) == 0;
    // Non-4-byte-aligned row_bytes must be rejected even when the buffer is large enough.
    ok = ok && blood_ui_upload_external_pixels(host, 7, red, sizeof(red), 8, 8, 8u * 4u + 1u, PixelOrder_Rgba8) == 0;
    ok = ok && blood_ui_upload_external_pixels(host, 7, red, sizeof(red), 8, 8, 8u * 4u + 2u, PixelOrder_Bgra8) == 0;
    ok = ok && blood_ui_upload_external_pixels(host, 7, red, sizeof(red), 8, 8, 8u * 4u + 3u, PixelOrder_Rgba8) == 0;
    return ok;
}

// Pixel (x, y) of the PNG, as straight 8-bit RGBA in the image's own space.
typedef struct { uint8_t *px; size_t w, h; } Png;

static bool load_png(const char *path, Png *out) {
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CGImageSourceRef src = url ? CGImageSourceCreateWithURL(url, NULL) : NULL;
    CGImageRef img = src ? CGImageSourceCreateImageAtIndex(src, 0, NULL) : NULL;
    bool ok = false;
    if (img) {
        out->w = CGImageGetWidth(img);
        out->h = CGImageGetHeight(img);
        out->px = calloc(out->w * out->h, 4);
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef ctx = out->px ? CGBitmapContextCreate(out->px, out->w, out->h, 8, out->w * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast) : NULL;
        if (ctx) {
            CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)out->w, (CGFloat)out->h), img);
            CGContextRelease(ctx);
            ok = true;
        } else {
            free(out->px);
            out->px = NULL;
            out->w = 0;
            out->h = 0;
        }
        CGColorSpaceRelease(cs);
        CGImageRelease(img);
    }
    if (src) CFRelease(src);
    if (url) CFRelease(url);
    return ok;
}

// How many pixels of the point rect (x, y, w, h) at 2x have channel `hi` (0 r, 1 g, 2 b; 3 r and g)
// above 150 and the rest under 90.
static size_t tinted(const Png *p, float x, float y, float w, float h, int hi) {
    size_t n = 0;
    for (size_t py = (size_t)(y * 2); py < (size_t)((y + h) * 2) && py < p->h; py++) {
        for (size_t px = (size_t)(x * 2); px < (size_t)((x + w) * 2) && px < p->w; px++) {
            const uint8_t *c = p->px + (py * p->w + px) * 4;
            bool r = c[0] > 150, g = c[1] > 150, b = c[2] > 150;
            bool r0 = c[0] < 90, g0 = c[1] < 90, b0 = c[2] < 90;
            if ((hi == 0 && r && g0 && b0) || (hi == 1 && g && r0 && b0) || (hi == 2 && b && r0 && g0) || (hi == 3 && r && g && b0)) n++;
        }
    }
    return n;
}

// The spread (max - min) of the red channel along row y from x0 to x1, in points at 2x.
static int spread(const Png *p, float y, float x0, float x1) {
    int lo = 255, hi = 0;
    size_t py = (size_t)(y * 2);
    for (size_t px = (size_t)(x0 * 2); px < (size_t)(x1 * 2) && px < p->w && py < p->h; px++) {
        int v = p->px[(py * p->w + px) * 4];
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    return hi - lo;
}

// How many pixels of the point rect (x, y, w, h) are lit (any channel above 40), at 2x.
static size_t lit(const Png *p, float x, float y, float w, float h) {
    size_t n = 0;
    for (size_t py = (size_t)(y * 2); py < (size_t)((y + h) * 2) && py < p->h; py++) {
        for (size_t px = (size_t)(x * 2); px < (size_t)((x + w) * 2) && px < p->w; px++) {
            const uint8_t *c = p->px + (py * p->w + px) * 4;
            if (c[0] > 40 || c[1] > 40 || c[2] > 40) n++;
        }
    }
    return n;
}

#ifdef UI_METAL_TEST
extern uint64_t ui_metal_test_device_id(UiMetal *);
extern uint64_t ui_metal_test_glyph_uploads(UiMetal *);
extern uint32_t ui_metal_test_large_glyph_count(UiMetal *);
extern uint32_t ui_metal_test_cached_fallback_count(UiMetal *);
extern bool ui_metal_test_atlas_overflowed(UiMetal *);
extern void ui_metal_test_set_fail_large_glyph_alloc(UiMetal *, bool);
extern uint32_t ui_metal_test_large_glyph_alloc_attempts(UiMetal *);
extern void ui_metal_test_set_fail_glyph_stage(UiMetal *, bool);
extern uint32_t ui_metal_test_glyph_stage_attempts(UiMetal *);
extern void ui_metal_test_set_force_staged_atlas(UiMetal *, bool);
extern bool ui_metal_test_uses_direct_atlas(UiMetal *);
extern uint64_t ui_metal_test_atlas_blit_encoders(UiMetal *);
extern uint64_t ui_metal_test_atlas_stage_bytes(UiMetal *);
extern uint32_t ui_metal_test_atlas_size(UiMetal *);
extern uint32_t ui_metal_test_color_atlas_size(UiMetal *);
extern uint32_t ui_metal_test_icon_atlas_size(UiMetal *);
extern bool ui_metal_test_last_frame_valid(UiMetal *);
extern uint64_t ui_metal_test_icon_uploads(UiMetal *);
extern void ui_metal_test_set_fail_color_atlas(UiMetal *, bool);
extern uint32_t ui_metal_test_color_atlas_attempts(UiMetal *);
extern void ui_metal_test_set_fail_raster_scratch(UiMetal *, bool);
extern uint32_t ui_metal_test_raster_scratch_attempts(UiMetal *);
extern void ui_metal_test_set_fail_color_raster_scratch(UiMetal *, bool);
extern uint32_t ui_metal_test_color_raster_scratch_attempts(UiMetal *);
extern uint64_t ui_metal_test_instance_grows(UiMetal *);
extern bool ui_metal_test_used_metallib(UiMetal *);
extern uint32_t ui_metal_test_pipeline_count(UiMetal *);
extern uint64_t ui_metal_test_frame_builds(UiMetal *);
extern uint64_t ui_metal_test_label_builds(UiMetal *);
extern uint64_t ui_metal_test_label_trunc_builds(UiMetal *);
extern uint32_t ui_metal_test_last_clip_count(UiMetal *);
extern void ui_metal_test_set_cp_fast_path(UiMetal *, bool);
extern uint64_t ui_metal_test_raster_grows(UiMetal *);
extern uint64_t ui_metal_test_cp_ctline_builds(UiMetal *);
extern uint32_t ui_metal_test_last_emitted_glyphs(UiMetal *);
extern void ui_metal_test_set_glyph_budget(UiMetal *, uint32_t min_per_frame, uint64_t budget_ns, bool force);
extern bool ui_metal_test_glyph_budget_short(UiMetal *);
extern uint64_t ui_metal_test_last_atlas_reset_ns(UiMetal *);
extern void ui_metal_test_set_now_ns(UiMetal *, uint64_t);
extern void ui_metal_test_mark_atlas_overflow(UiMetal *);
extern void ui_metal_test_mark_atlas_other(UiMetal *);
extern void ui_metal_test_schedule_atlas_wake(UiMetal *, uint64_t delay_ns);
extern bool ui_metal_test_atlas_wake_armed(UiMetal *);
extern uint64_t ui_metal_test_atlas_wake_gen(UiMetal *);
extern bool ui_metal_test_sim_onscreen_drop(UiMetal *, bool budget_short, bool overflow);
extern void ui_metal_test_set_drop_retry_base_ns(UiMetal *, uint64_t);
extern void ui_metal_test_mark_icon_atlas_full(UiMetal *);
extern bool ui_metal_test_icon_atlas_full(UiMetal *);
extern void ui_metal_test_mark_async_icon_grow_fail(UiMetal *);
extern void ui_metal_test_queue_ready_icon(UiMetal *, uint64_t key, bool urgent);
extern bool ui_metal_test_promote_ready_icon(UiMetal *, uint64_t key);
extern uint8_t ui_metal_test_drop_retry_shift(UiMetal *);
extern bool ui_metal_test_immediate_wake_needed(UiMetal *);
extern void ui_metal_test_set_frame_wait_ns(UiMetal *, uint64_t);
extern bool ui_metal_test_has_async_icon_grow_fail(UiMetal *);
extern bool ui_metal_test_take_inflight(UiMetal *);
extern void ui_metal_test_release_inflight(UiMetal *);
extern void ui_metal_test_reset_icon_atlas_idle(UiMetal *);
extern bool ui_metal_test_budget_active_for_live(UiMetal *);
extern void ui_metal_test_set_offscreen_size(UiMetal *, uint32_t pw, uint32_t ph);
extern bool ui_metal_test_atlas_state(UiMetal *, uint32_t *out_usage, uint32_t *out_storage, bool *out_needs_clear, uint64_t *out_nonzero);
extern bool ui_metal_test_cached_frame_probe(UiMetal *, double *out_trunc_w);
extern uint32_t ui_metal_test_size_milli(float size_pt);
extern bool ui_metal_test_mono_postscript_name(UiMetal *m, float size_pt, char *out, size_t out_cap);
extern bool ui_metal_test_tabular_colon(UiMetal *m, float size_pt, float *colon_center, float *zero_center);
extern uint32_t ui_metal_test_overlay_state(UiMetal *m);

static void signal_reload(void *ctx) {
    dispatch_semaphore_signal((__bridge dispatch_semaphore_t)ctx);
}

// One solid patch and a dark horizontal ramp. Constant columns of the ramp
// need dither, while a constant background must have exactly one colour.
static bool verify_shader_startup(void) {
    UiMetal *m = ui_metal_create(NULL, 64, 32, 1, true);
    if (!m) return false;
    QuadInst q[] = {quad(0, 0, 32, 32, 0.01, 0.01, 0.01), quad(32, 0, 32, 32, 0.01, 0.01, 0.01)};
    q[1].kind = 5;
    q[1].second_ink = (blood_f16x4){0.05, 0.05, 0.05, 1};
    uint8_t before[32][64][4] = {0}, after[32][64][4] = {0};
    bool ok = ui_metal_test_device_id(m) == MTLCreateSystemDefaultDevice().registryID &&
        ui_metal_test_used_metallib(m) && ui_metal_test_instance_grows(m) == 0 &&
        ui_metal_render(m, q, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) > 0 &&
        ui_metal_read_pixels(m, &before[0][0][0], sizeof(before)) == sizeof(before) &&
        ui_metal_test_pipeline_count(m) == 1;
    int lo = 255, hi = 0;
    for (int y = 4; y < 28; y++) {
        for (int x = 4; x < 28; x++) ok = ok && before[y][x][0] == before[16][16][0];
        // Column x=43 sits at a fractional sRGB code (x=42 sits at exact integer 42.0).
        int b = before[y][43][0];
        if (b < lo) lo = b;
        if (b > hi) hi = b;
    }
    // Every column of the dark ramp stays within 1-2 sRGB LSBs (no 12.92x linear amplification).
    int max_span = 0;
    for (int x = 36; x <= 58; x++) {
        int clo = 255, chi = 0;
        for (int y = 4; y < 28; y++) {
            int b = before[y][x][0];
            if (b < clo) clo = b;
            if (b > chi) chi = b;
        }
        if (chi - clo > max_span) max_span = chi - clo;
    }
    ok = ok && before[16][16][0] > 12 && hi > lo && max_span <= 2 && before[16][58][0] > hi;

    // A valid MSL library missing an unused stage must not replace the working set.
    char diag[512];
    NSString *bad = [NSString stringWithFormat:@"#define fs_blur missing_blur\n%s", ui_shaders_msl];
    ok = ok && !ui_metal_reload_shaders_from_source(m, bad.UTF8String, strlen(bad.UTF8String), diag, sizeof(diag)) &&
        strstr(diag, "entrypoint") && ui_metal_test_pipeline_count(m) == 1;

    // Replaying the last submission with the source-compiled shader must match
    // the embedded library. Then an actual edit must change the replay.
    ok = ok && ui_metal_reload_shaders_from_source(m, ui_shaders_msl, sizeof(ui_shaders_msl) - 1, diag, sizeof(diag)) &&
        ui_metal_test_pipeline_count(m) == 9 &&
        ui_metal_read_pixels(m, &after[0][0][0], sizeof(after)) == sizeof(after) &&
        memcmp(before, after, sizeof(before)) == 0;
    NSString *green = [NSString stringWithFormat:@"#define quad_fs old_quad_fs\n%s\n#undef quad_fs\n"
        "fragment QuadFOut quad_fs(QuadVOut in [[stage_in]]) { return quad_over(float4(0, 1, 0, 1)); }\n",
        ui_shaders_msl];
    __attribute__((objc_precise_lifetime)) dispatch_semaphore_t ready = dispatch_semaphore_create(0);
    ui_metal_set_shader_ready_cb(m, signal_reload, (__bridge void *)ready);
    ok = ok && ui_metal_reload_shaders_async(m, (const uint8_t *)green.UTF8String, strlen(green.UTF8String)) &&
        dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC)) == 0 &&
        ((ui_metal_shader_reload_status(m, NULL, 0) >> 32) & 15u) == 2 &&
        ui_metal_read_pixels(m, &after[0][0][0], sizeof(after)) == sizeof(after) &&
        after[16][16][1] == 255 && after[16][16][0] == 0;
    ui_metal_set_shader_ready_cb(m, NULL, NULL);
    ui_metal_destroy(m);
    return ok;
}

// Verify pixel-level shader fixes (#3 AA width, #13 frosted clip/radii, #14 dither,
// #20 single-mask bordered quad AA, #28 quadratic Bezier arc-length parameterization).
static bool verify_shader_fixes(void) {
    UiMetal *m = ui_metal_create(NULL, 128, 64, 1, true);
    if (!m) return false;
    uint8_t px[64][128][4] = {0};
    bool ok = true;

    // 1. #3 (1 px SDF AA) + #20 (single-mask bordered quad & gradient rim, zero fill bleed).
    {
        ClipRect cr = { .rect = { 10, 10, 40, 40 }, .radii = { 10, 10, 10, 10 } };
        QuadInst qs[4];
        memset(qs, 0, sizeof(qs));
        // Sharp white quad inside rounded clip: straight edge (10, 30) must be alpha 255 (not 213).
        qs[0] = quad(10, 10, 40, 40, 1, 1, 1);
        qs[0].radii = (blood_f16x4){ 0, 0, 0, 0 };
        qs[0].flags = 32u | (0u << 16u);
        // Rounded red-filled quad with 2px opaque blue border at (60, 10):
        // straight edge (60, 30) alpha 255; outer AA fringe (62, 13) has R == 0 (no red bleed).
        qs[1] = quad(60, 10, 40, 40, 1, 0, 0);
        qs[1].radii = (blood_f16x4){ 10, 10, 10, 10 };
        qs[1].border = (blood_f16x4){ 2, 0, 0, 0 };
        qs[1].second_ink = (blood_f16x4){ 0, 0, 1, 1 };
        // Rounded 1px opaque white border at (10, 52) height 10: straight edge peaks at alpha 255.
        qs[2] = quad(10, 52, 20, 10, 0, 0, 0);
        qs[2].fill = (blood_f16x4){ 0, 0, 0, 0 };
        qs[2].radii = (blood_f16x4){ 3, 3, 3, 3 };
        qs[2].border = (blood_f16x4){ 1, 0, 0, 0 };
        qs[2].second_ink = (blood_f16x4){ 1, 1, 1, 1 };
        // Gradient quad (kind 5) with pure red fill + opaque white 2px rim at (60, 10) -> check in next pass.
        ok = ok && ui_metal_render_frame(m, qs, 3, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &cr, 1, 0, UI_METAL_FRAME_OFFSCREEN) > 0
                && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        // BGRA byte order: [0]=B, [1]=G, [2]=R, [3]=A.
        bool aa_edge = px[30][10][3] == 255;
        bool aa_hair = px[52][20][3] == 255;
        bool b_edge = px[30][60][3] == 255 && px[30][60][2] == 0 && px[30][60][0] == 255;
        // (62.5, 13.5) is d = hypot(7.5, 6.5) - 10 = -0.0753 -> fill_cov = 0.5753 -> alpha ~147, R == 0.
        bool b_fringe = px[13][62][2] == 0 && px[13][62][0] > 180 && px[13][62][3] >= 140 && px[13][62][3] <= 155;
        if (!(aa_edge && aa_hair && b_edge && b_fringe)) {
            printf("shader_fixes aa/border fail: edge_a=%u hair_a=%u b_edge=(%u,%u,%u,%u) b_fringe=(%u,%u,%u,%u)\n",
                px[30][10][3], px[52][20][3],
                px[30][60][2], px[30][60][1], px[30][60][0], px[30][60][3],
                px[13][62][2], px[13][62][1], px[13][62][0], px[13][62][3]);
            ok = false;
        }
        // Kind 5 gradient (red -> red) with opaque white 2px rim: fringe must be neutral white.
        qs[3] = quad(10, 10, 40, 40, 1, 0, 0);
        qs[3].kind = 5;
        qs[3].radii = (blood_f16x4){ 10, 10, 10, 10 };
        qs[3].border = (blood_f16x4){ 2, 0, 0, 0 };
        qs[3].second_ink = (blood_f16x4){ 1, 0, 0, 1 };
        qs[3].shadow = (blood_f16x4){ 0, 1, 0, 0 };
        ok = ok && ui_metal_render_frame(m, &qs[3], 1, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 0, UI_METAL_FRAME_OFFSCREEN) > 0
                && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        bool g_fringe = px[13][12][2] == px[13][12][0] && px[13][12][1] == px[13][12][0]
                     && px[13][12][3] >= 140 && px[13][12][3] <= 155;
        if (!g_fringe) {
            printf("shader_fixes grad_rim fail: (%u,%u,%u,%u)\n",
                px[13][12][2], px[13][12][1], px[13][12][0], px[13][12][3]);
            ok = false;
        }
    }

    // 2. #13 (frosted backdrop obeys inline AABB clip, rounded ClipRect, and asymmetric radii).
    {
        QuadInst qs[24];
        uint32_t qn = 0;
        QuadInst bg = quad(0, 0, 128, 64, 0, 0, 0);
        bg.radii = (blood_f16x4){ 0, 0, 0, 0 };
        qs[qn++] = bg;
        for (float sx = 0; sx < 128 && qn < 20; sx += 8) {
            QuadInst st = quad(sx, 0, 4, 64, 1, 1, 1);
            st.radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[qn++] = st;
        }
        // Frosted overlay (16, 8, 96, 48), asymmetric radii [20, 0, 20, 0] (TL/BR rounded, TR/BL sharp),
        // clipped inline to x in [16, 80).
        QuadInst fr = quad(16, 8, 96, 48, 0, 0, 0);
        fr.fill = (blood_f16x4){ 0, 0, 0, 0 };
        fr.radii = (blood_f16x4){ (_Float16)20, 0, (_Float16)20, 0 };
        fr.clip = (blood_f32x4){ 16, 8, 64, 48 };
        fr.flags = 4u | 16u;
        fr.border = (blood_f16x4){ 0, 0, 0, 1 };
        qs[qn++] = fr;
        ok = ok && ui_metal_render_frame(m, qs, qn, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 0, UI_METAL_FRAME_OFFSCREEN) > 0
                && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        int in_lo = 255, in_hi = 0, out_lo = 255, out_hi = 0;
        for (int x = 32; x < 64; x++) {
            int v = px[32][x][0];
            if (v < in_lo) in_lo = v;
            if (v > in_hi) in_hi = v;
        }
        for (int x = 88; x < 108; x++) {
            int v = px[32][x][0];
            if (v < out_lo) out_lo = v;
            if (v > out_hi) out_hi = v;
        }
        // Outside rounded TL corner (20, 10) sits on black stripe -> stays 0; inside sharp BL (20, 52) -> blurred > 100.
        bool f_ok = (in_hi - in_lo) < 80 && (out_hi - out_lo) > 220 && px[10][20][0] == 0 && px[52][20][0] > 100;
        if (!f_ok) {
            printf("shader_fixes frost fail: in=[%d,%d] out=[%d,%d] tl=%u bl=%u\n",
                in_lo, in_hi, out_lo, out_hi, px[10][20][0], px[52][20][0]);
            ok = false;
        }
        // Indexed rounded ClipRect (TR r=24) clips a sharp frosted overlay corner at (108, 10) (black stripe).
        ClipRect fcr = { .rect = { 16, 8, 96, 48 }, .radii = { 0, 24, 0, 0 } };
        qs[qn - 1].radii = (blood_f16x4){ 0, 0, 0, 0 };
        qs[qn - 1].clip = (blood_f32x4){ 0, 0, 0, 0 };
        qs[qn - 1].flags = 4u | 16u | 32u | (0u << 16u);
        ok = ok && ui_metal_render_frame(m, qs, qn, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &fcr, 1, 0, UI_METAL_FRAME_OFFSCREEN) > 0
                && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        if (!(px[10][108][0] == 0 && px[52][108][0] > 100)) {
            printf("shader_fixes frost rclip fail: tr=%u br=%u\n", px[10][108][0], px[52][108][0]);
            ok = false;
        }
    }

    // 3. #14 (zero dither on constant-color dark triangle and unfeathered dark stroke) + #28 (Bezier arc length).
    {
        TriInst tri;
        memset(&tri, 0, sizeof(tri));
        tri.a = (blood_f32x2){ 0, 0 }; tri.b = (blood_f32x2){ 40, 0 }; tri.c = (blood_f32x2){ 0, 40 };
        blood_f16x4 dark = (blood_f16x4){ (_Float16)0.005f, (_Float16)0.005f, (_Float16)0.005f, 1 };
        tri.ink_a = dark; tri.ink_b = dark; tri.ink_c = dark;
        tri.meta = (blood_u32x4){ 0xFFFFFFFFu, 0, 0, 0 };

        StrokeInst st[2];
        memset(st, 0, sizeof(st));
        // Unfeathered dark straight stroke.
        st[0].ctrl = (blood_f32x4){ 50, 12, 85, 12 };
        st[0].end_w = (blood_f32x4){ 120, 12, 4, 70 };
        st[0].arc = (blood_f16x4){ 0, 1, 0, 0 };
        st[0].ink = dark;
        st[0].meta = (blood_u32x4){ 0xFFFFFFFFu, 255, 0, 0 };
        // Asymmetric quadratic Bezier p0=(10,50), p1=(15,50), p2=(110,50): B(0.5)=37.5, arc s=0.5 is x=60.
        st[1].ctrl = (blood_f32x4){ 10, 50, 15, 50 };
        st[1].end_w = (blood_f32x4){ 110, 50, 3, 100 };
        st[1].arc = (blood_f16x4){ 0, (_Float16)0.5f, 0, 0 };
        st[1].ink = (blood_f16x4){ 1, 1, 1, 1 };
        st[1].meta = (blood_u32x4){ 0xFFFFFFFFu, 255, 1, 1 };

        ok = ok && ui_metal_render_frame(m, NULL, 0, &tri, 1, NULL, 0, NULL, 0, NULL, 0, st, 2, NULL, 0, NULL, 0, 0, UI_METAL_FRAME_OFFSCREEN) > 0
                && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        bool tri_flat = px[5][5][0] > 0;
        for (int y = 4; y < 14; y++) for (int x = 4; x < 14; x++) if (px[y][x][0] != px[5][5][0]) tri_flat = false;
        bool st_flat = px[12][60][0] > 0;
        for (int x = 54; x < 116; x++) if (px[12][x][0] != px[12][60][0]) st_flat = false;
        bool bez_ok = px[50][50][0] > 200 && px[50][66][0] == 0;
        if (!(tri_flat && st_flat && bez_ok)) {
            printf("shader_fixes flat/bez fail: tri_flat=%d(v=%u) st_flat=%d(v=%u) bez50=%u bez66=%u\n",
                tri_flat, px[5][5][0], st_flat, px[12][60][0], px[50][50][0], px[50][66][0]);
            ok = false;
        }
    }

    // 4. Exterior-only drop shadow: translucent and clear-fill quads keep flat, unshadowed
    //    interiors (including the first pixel inside the edge, with no dark inner ring)
    //    while still casting shadow outside the box.
    {
        QuadInst qs[2];
        qs[0] = quad(0, 0, 128, 64, 0.6f, 0.6f, 0.6f);
        qs[0].radii = (blood_f16x4){ 0, 0, 0, 0 };
        qs[1] = quad(24, 12, 80, 40, 0, 0, 0);
        qs[1].radii = (blood_f16x4){ 10, 10, 10, 10 };
        qs[1].fill = (blood_f16x4){
            (_Float16)0.2f, (_Float16)0.2f, (_Float16)0.2f, (_Float16)0.2f
        };
        bool r0 = ui_metal_render_frame(m, qs, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
            NULL, 0, NULL, 0, NULL, 0, 0, UI_METAL_FRAME_OFFSCREEN) > 0
            && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        uint8_t ref_bg = px[32][2][0];
        uint8_t ref_in = px[32][64][0];

        qs[1].shadow = (blood_f16x4){ 12, 0, 0, (_Float16)0.6f };
        bool r1 = ui_metal_render_frame(m, qs, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
            NULL, 0, NULL, 0, NULL, 0, 0, UI_METAL_FRAME_OFFSCREEN) > 0
            && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        uint8_t sh_out = px[32][22][0];
        uint8_t sh_edge = px[32][24][0];
        uint8_t sh_mid = px[32][64][0];
        // (26.5, 15.5) sits at d = hypot(7.5, 6.5) - 10 = -0.0753 (fill_cov = 0.5753).
        uint8_t sh_corner = px[15][26][0];
        bool in_flat = true;
        for (int y = 22; y < 42; y++) {
            for (int x = 24; x < 104; x++) {
                if (px[y][x][0] != ref_in) in_flat = false;
            }
        }

        // Clear-fill shadow caster (used behind shadowed gradient quads).
        qs[1].fill = (blood_f16x4){ 0, 0, 0, 0 };
        bool r2 = ui_metal_render_frame(m, qs, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
            NULL, 0, NULL, 0, NULL, 0, 0, UI_METAL_FRAME_OFFSCREEN) > 0
            && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        uint8_t clr_out = px[32][22][0];
        uint8_t clr_edge = px[32][24][0];
        uint8_t clr_mid = px[32][64][0];

        // Sharp translucent rect (half-open fill_cov == 0/1 boundary at x = 24).
        qs[1].radii = (blood_f16x4){ 0, 0, 0, 0 };
        qs[1].fill = (blood_f16x4){
            (_Float16)0.2f, (_Float16)0.2f, (_Float16)0.2f, (_Float16)0.2f
        };
        bool r3 = ui_metal_render_frame(m, qs, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
            NULL, 0, NULL, 0, NULL, 0, 0, UI_METAL_FRAME_OFFSCREEN) > 0
            && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        uint8_t sharp_out = px[32][23][0];
        uint8_t sharp_edge = px[32][24][0];

        // Opaque white rounded rect: AA corner stays at 227 (rejects 231 double-attenuated and
        // 235 unshadowed); translucent corner 201 rejects 190 (1 - quad_col.a) and 210 (none).
        qs[1].radii = (blood_f16x4){ 10, 10, 10, 10 };
        qs[1].fill = (blood_f16x4){ 1, 1, 1, 1 };
        bool r4 = ui_metal_render_frame(m, qs, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
            NULL, 0, NULL, 0, NULL, 0, 0, UI_METAL_FRAME_OFFSCREEN) > 0
            && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
        uint8_t op_corner = px[15][26][0];

        bool sh_ok = r0 && r1 && r2 && r3 && r4 && in_flat
            && sh_edge == ref_in && sh_mid == ref_in && (int)sh_out + 20 < (int)ref_bg
            && sh_corner >= 198 && sh_corner <= 204
            && op_corner >= 225 && op_corner <= 229
            && clr_edge == ref_bg && clr_mid == ref_bg && (int)clr_out + 20 < (int)ref_bg
            && sharp_edge == ref_in && (int)sharp_out + 20 < (int)ref_bg;
        if (!sh_ok) {
            printf("shader_fixes shadow fail: r=%d%d%d%d%d ref=%u/%u tr=%u/%u/%u/c%u flat=%d "
                   "clr=%u/%u/%u sharp=%u/%u op_c=%u\n",
                r0, r1, r2, r3, r4, ref_bg, ref_in, sh_out, sh_edge, sh_mid, sh_corner, in_flat,
                clr_out, clr_edge, clr_mid, sharp_out, sharp_edge, op_corner);
            ok = false;
        }
    }

    // 5. Scaled fractional-motion glyphs (zoom=0.25, including sub-pixel sz.x in (0.5, 1.0))
    //    must clamp taps to their own UV rect and not bleed from the adjacent atlas slot.
    {
        const struct { uint8_t ch, nb; uint16_t pt; } cs[2] = {
            { 'H', 'E', 24 }, { 'I', 'F', 20 }, // w=15 (sz.x=3.75), w=3 (sz.x=0.75)
        };
        uint8_t after[64][128][4] = {0};
        const uint32_t no_clip = UI_NO_CLIP;
        for (int i = 0; i < 2; i++) {
            uint64_t up0 = ui_metal_test_glyph_uploads(m);
            TextRun tr = run(16, 8, 96, 48, 0, 1, cs[i].pt, 0);
            tr.align = UI_RUN_BANDED | UI_RUN_CLIP_INDEX;
            memcpy(&tr.clip, &no_clip, sizeof(no_clip));
            tr.clip[2] = 0.25f;
            tr.shift = (blood_f32x2){ 0.375f, 0.0f }; // fractional for any integer bearing
            TextRun nb = run(16, 8, 96, 48, 0, 1, 24, 1);
            bool r0 = ui_metal_render(m, NULL, 0, &tr, 1, &cs[i].ch, 1, NULL, 0, NULL, 0, false, 0)
                   && ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px);
            uint64_t up1 = ui_metal_test_glyph_uploads(m);
            bool r1 = ui_metal_render(m, NULL, 0, &nb, 1, &cs[i].nb, 1, NULL, 0, NULL, 0, false, 0);
            uint64_t up2 = ui_metal_test_glyph_uploads(m);
            bool r2 = ui_metal_render(m, NULL, 0, &tr, 1, &cs[i].ch, 1, NULL, 0, NULL, 0, false, 0)
                   && ui_metal_read_pixels(m, &after[0][0][0], sizeof(after)) == sizeof(after);
            uint32_t lit = 0;
            for (int y = 0; y < 64; y++)
                for (int x = 0; x < 128; x++) lit += px[y][x][3] > 0;
            bool same = memcmp(px, after, sizeof(px)) == 0;
            bool packed = up0 == (uint64_t)(2 * i) && up1 == up0 + 1u && up2 == up0 + 2u
                       && ui_metal_test_glyph_uploads(m) == up2
                       && ui_metal_test_atlas_size(m) == 512u
                       && !ui_metal_test_atlas_overflowed(m)
                       && ui_metal_test_last_atlas_reset_ns(m) == 0u;
            if (!(r0 && r1 && r2 && lit > 0 && same && packed)) {
                printf("shader_fixes glyph_bleed[%d] fail: r=%d%d%d lit=%u same=%d packed=%d\n",
                    i, r0, r1, r2, lit, same, packed);
                ok = false;
            }
        }
    }

    ui_metal_destroy(m);
    return ok;
}

// The same text bytes can be lent at a new address, overwritten in place,
// truncated to a new width or drawn with a different binding of the same face.
static bool label_pixels(UiMetal *m, const TextRun *t, const uint8_t *text, uint8_t *pixels, size_t bytes) {
    return ui_metal_render(m, NULL, 0, t, 1, text, t->byte_len, NULL, 0, NULL, 0, false, 0) > 0 &&
           ui_metal_read_pixels(m, pixels, bytes) == bytes;
}

typedef struct FontRaceArg {
    UiMetal *m;
    uint32_t kind;
    bool ok;
} FontRaceArg;

static void *font_race_worker(void *raw) {
    FontRaceArg *arg = (FontRaceArg *)raw;
    const uint8_t sample[] = "WWWiii Café 0123", mono[] = "Menlo", next[] = "Avenir Next";
    const uint64_t stops[5] = { 0, 3, 6, 12, sizeof(sample) - 1 };
    bool ok = true;
    @autoreleasepool {
        for (uint32_t it = 0; it < 320 && ok; it++) {
            float pt = 9.0f + (float)(it % 300) * 0.125f;
            uint32_t face = (it & 1u) ? 16u : 0u;
            if (arg->kind == 0) {
                const uint8_t *spec = (it & 1u) ? mono : next;
                uint64_t slen = (it & 1u) ? (sizeof(mono) - 1) : (sizeof(next) - 1);
                ok = ui_metal_register_face(arg->m, 16, spec, slen, it & 3u);
            } else if (arg->kind == 1) {
                float w = ui_metal_measure_text(arg->m, sample, sizeof(sample) - 1, pt, face, NULL, 0);
                ok = isfinite(w) && w > 4.0f;
            } else if (arg->kind == 2) {
                float fm[4] = { 0 };
                ok = ui_metal_font_metrics(arg->m, pt, face, fm) &&
                     isfinite(fm[0]) && fm[0] > 0.0f && isfinite(fm[1]) && fm[1] > 0.0f;
            } else {
                float xs[5] = { 0 };
                ok = ui_metal_field_offsets(arg->m, sample, sizeof(sample) - 1, pt, face, stops, 5, xs, 5) == 5 &&
                     isfinite(xs[4]) && xs[4] > xs[0];
            }
        }
    }
    arg->ok = ok;
    return NULL;
}

static bool verify_metal_trace(void) {
    const char *prev_env = getenv("BLOOD_UI_METAL_TRACE");
    char saved_env[64] = { 0 };
    bool had_env = prev_env != NULL;
    if (had_env) snprintf(saved_env, sizeof(saved_env), "%s", prev_env);

    static const char text[] = "SECRET_PIIOVERLAY_PII";
    TextRun runs[2] = {
        run(4, 4, 152, 18, 0, 10, 10, 0),
        run(4, 24, 152, 18, 10, 11, 10, 0),
    };
    runs[1].align = 0x80u;
    uint8_t mid[120], big[220];
    memset(mid, 'a', sizeof(mid));
    memset(big, 'b', sizeof(big));
    uint8_t px_off[160 * 48 * 4] = { 0 }, px_on[160 * 48 * 4] = { 0 };
    char log_off[4096] = { 0 }, log_on[4096] = { 0 };
    bool ok = true;

    for (int mode = 0; mode < 2 && ok; mode++) {
        FILE *cap = tmpfile();
        if (!cap) { ok = false; break; }
        fflush(stderr);
        int saved_fd = dup(STDERR_FILENO);
        if (saved_fd < 0 || dup2(fileno(cap), STDERR_FILENO) < 0) {
            if (saved_fd >= 0) close(saved_fd);
            fclose(cap);
            ok = false;
            break;
        }
        if (mode == 0) {
            unsetenv("BLOOD_UI_METAL_TRACE");
            UiMetal *m = ui_metal_create(NULL, 160, 48, 1.0f, true);
            ok = m && !ui_metal_trace_enabled(m);
            for (int f = 0; f < 2 && ok; f++) {
                ui_metal_render(m, NULL, 0, runs, 2, (const uint8_t *)text, sizeof(text) - 1, NULL, 0, NULL, 0, false, 0);
                ok = ui_metal_dropped_frames(m) == 0;
            }
            if (ok) ok = ui_metal_read_pixels(m, px_off, sizeof(px_off)) == sizeof(px_off);
            ui_metal_destroy(m);
            setenv("BLOOD_UI_METAL_TRACE", "0", 1);
            UiMetal *mz = ui_metal_create(NULL, 64, 32, 1.0f, true);
            ok = ok && mz && !ui_metal_trace_enabled(mz);
            ui_metal_destroy(mz);
        } else {
            setenv("BLOOD_UI_METAL_TRACE", "2", 1);
            UiMetal *m = ui_metal_create(NULL, 160, 48, 1.0f, true);
            ok = m && ui_metal_trace_enabled(m);
            if (ok) {
                float w = 0.0f;
                const uint8_t s[] = "abc", fam[] = "Menlo";
                ok = !ui_metal_measure_text_cached(m, s, 3, 12.0f, 0, &w);
                (void)ui_metal_measure_text(m, s, 3, 12.0f, 0, NULL, 0);
                ok = ok && ui_metal_measure_text_cached(m, s, 3, 12.0f, 0, &w);
                (void)ui_metal_measure_text(m, s, 3, 12.0f, 0, NULL, 0);
                (void)ui_metal_measure_text_cached(m, mid, sizeof(mid), 12.0f, 0, &w);
                (void)ui_metal_measure_text(m, mid, sizeof(mid), 12.0f, 0, NULL, 0);
                (void)ui_metal_measure_text(m, big, sizeof(big), 12.0f, 0, NULL, 0);
                (void)ui_metal_measure_text(m, s, 3, 12.0f, 0, fam, sizeof(fam) - 1);
                ui_metal_render(m, NULL, 0, runs, 2, (const uint8_t *)text, sizeof(text) - 1, NULL, 0, NULL, 0, false, 0);
                ui_metal_trace_sync_tx(m, 1u | 16u, true, 12000uLL);
                ui_metal_render(m, NULL, 0, runs, 2, (const uint8_t *)text, sizeof(text) - 1, NULL, 0, NULL, 0, false, 0);
                ok = ok && ui_metal_dropped_frames(m) == 0 &&
                     ui_metal_read_pixels(m, px_on, sizeof(px_on)) == sizeof(px_on);
            }
            ui_metal_destroy(m);
        }
        fflush(stderr);
        dup2(saved_fd, STDERR_FILENO);
        close(saved_fd);
        rewind(cap);
        char *dst = mode == 0 ? log_off : log_on;
        size_t got = fread(dst, 1, 4095, cap);
        dst[got] = '\0';
        fclose(cap);
    }

    if (had_env) setenv("BLOOD_UI_METAL_TRACE", saved_env, 1);
    else unsetenv("BLOOD_UI_METAL_TRACE");

    ok = ok && memcmp(px_off, px_on, sizeof(px_off)) == 0 &&
         strstr(log_off, "ui metal trace:") == NULL &&
         strstr(log_on, "ui metal trace:") != NULL &&
         strstr(log_on, "offscreen=1 n=2 drops=0 ") != NULL &&
         strstr(log_on, "present_us=") != NULL &&
         strstr(log_on, "permit_us=") != NULL &&
         strstr(log_on, "upload_us=") != NULL &&
         strstr(log_on, "icon_us=") != NULL &&
         strstr(log_on, "glyph_us=") != NULL &&
         strstr(log_on, "drawable_us=") != NULL &&
         strstr(log_on, "encode_commit_us=") != NULL &&
         strstr(log_on, "offscreen_us=") != NULL &&
         strstr(log_on, "base_cand=2 overlay_cand=2 base_runs=2 overlay_runs=2 ") != NULL &&
         strstr(log_on, "emitted_glyphs=0 ") == NULL &&
         strstr(log_on, "line_builds=2 frame_builds=0 ") != NULL &&
         strstr(log_on, "sync_tx=1 sync_flush=1 sync_reasons=1/0/0/0/1 sync_tx_us=12/12/12/12 ") != NULL &&
         strstr(log_on, "width_hit=2 width_miss=1 width_bypass_len_97_192=1 width_bypass_len_193_plus=1 width_bypass_family=1") != NULL &&
         strstr(log_on, "SECRET_PII") == NULL &&
         strstr(log_on, "OVERLAY_PII") == NULL &&
         strstr(log_on, "Menlo") == NULL;
    if (ok) {
        char log_cap[4096] = { 0 };
        FILE *cap = tmpfile();
        if (!cap) return false;
        fflush(stderr);
        int saved_fd = dup(STDERR_FILENO);
        if (saved_fd < 0 || dup2(fileno(cap), STDERR_FILENO) < 0) {
            if (saved_fd >= 0) close(saved_fd);
            fclose(cap);
            return false;
        }
        setenv("BLOOD_UI_METAL_TRACE", "256", 1);
        UiMetal *m = ui_metal_create(NULL, 32, 32, 1.0f, true);
        if (m) {
            for (uint32_t f = 0; f < 256u; f++) {
                bool last = (f == 255u);
                ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, last, 0);
                if (last) ui_metal_trace_sync_tx(m, 8u, true, 5000uLL);
            }
            ui_metal_destroy(m);
        }
        fflush(stderr);
        dup2(saved_fd, STDERR_FILENO);
        close(saved_fd);
        rewind(cap);
        size_t got = fread(log_cap, 1, sizeof(log_cap) - 1, cap);
        log_cap[got] = '\0';
        fclose(cap);
        if (had_env) setenv("BLOOD_UI_METAL_TRACE", saved_env, 1);
        else unsetenv("BLOOD_UI_METAL_TRACE");
        ok = strstr(log_cap, "offscreen=1 n=256 drops=0 ") != NULL &&
             strstr(log_cap, "sync_tx=1 sync_flush=1 sync_reasons=0/0/0/1/0 ") != NULL &&
             strstr(log_cap, "n=0 drops=0 ") == NULL;
    }
    return ok;
}

static bool icon_ink_span(UiMetal *m, uint32_t fb_w, uint32_t fb_h, float slot_w, float slot_h, uint32_t *out_w, uint32_t *out_h) {
    const uint8_t name[] = "star.fill";
    IconRun ir = {
        .rect = { 0.0f, 0.0f, slot_w, slot_h },
        .clip = { 0.0f, 0.0f, slot_w, slot_h },
        .byte_off = 0u,
        .byte_len = (uint32_t)(sizeof(name) - 1u),
        .size_milli = 1024u, // 16 pt
        .kind = UI_ICON_SYMBOL,
        .weight = 0u,
        .rgba = { 255u, 255u, 255u, 255u },
    };
    size_t bytes = (size_t)fb_w * (size_t)fb_h * 4u;
    uint8_t *px = (uint8_t *)calloc(1u, bytes);
    if (!px) return false;
    bool ok = ui_metal_render_frame(m, NULL, 0, NULL, 0, &ir, 1, NULL, 0, name, sizeof(name) - 1u, NULL, 0, NULL, 0, NULL, 0, 0.0f, UI_METAL_FRAME_OFFSCREEN) > 0 &&
              ui_metal_read_pixels(m, px, bytes) == bytes;
    uint32_t min_x = fb_w, max_x = 0, min_y = fb_h, max_y = 0;
    if (ok) {
        for (uint32_t y = 0; y < fb_h; y++) {
            for (uint32_t x = 0; x < fb_w; x++) {
                const uint8_t *p = px + ((size_t)y * fb_w + x) * 4u;
                if (p[0] > 32u || p[1] > 32u || p[2] > 32u || p[3] > 32u) {
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                    if (y < min_y) min_y = y;
                    if (y > max_y) max_y = y;
                }
            }
        }
    }
    free(px);
    if (!ok || max_x < min_x || max_y < min_y) return false;
    *out_w = max_x - min_x + 1u;
    *out_h = max_y - min_y + 1u;
    return true;
}

static bool verify_clamped_symbol_scale(void) {
    // At 2x scale, 32x32 pt is 64x64 px (unclamped), while 128x128 pt (256x256 px) and
    // 128x64 pt (256x128 px) clamp to 128 px in the atlas; a 16 pt SF Symbol must keep its
    // rendered pixel size and aspect ratio instead of stretching with the clamped ratio.
    UiMetal *m = ui_metal_create(NULL, 128, 128, 2.0f, true);
    if (!m) return false;
    uint32_t w0 = 0, h0 = 0, w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    bool ok = icon_ink_span(m, 256, 256, 32.0f, 32.0f, &w0, &h0) &&
              icon_ink_span(m, 256, 256, 128.0f, 128.0f, &w1, &h1) &&
              icon_ink_span(m, 256, 256, 128.0f, 64.0f, &w2, &h2);
    ui_metal_destroy(m);
    if (!ok) return false;
    int dw1 = (int)w1 - (int)w0, dh1 = (int)h1 - (int)h0;
    int dw2 = (int)w2 - (int)w0, dh2 = (int)h2 - (int)h0;
    return w0 >= 16u && h0 >= 16u &&
           dw1 >= -8 && dw1 <= 8 && dh1 >= -8 && dh1 <= 8 &&
           dw2 >= -8 && dw2 <= 8 && dh2 >= -8 && dh2 <= 8;
}

static bool verify_icon_clip_zero(void) {
    UiMetal *m = ui_metal_create(NULL, 64, 32, 1.0f, true);
    if (!m) return false;
    const uint8_t name[] = "star.fill";
    ClipRect clips[2] = {
        { .rect = { 0.0f, 0.0f, 0.0f, 0.0f }, .radii = { 0.0f, 0.0f, 0.0f, 0.0f } },
        { .rect = { 32.0f, 0.0f, 0.0f, 0.0f }, .radii = { 0.0f, 0.0f, 0.0f, 0.0f } },
    };
    IconRun icons[2] = { 0 };
    for (uint32_t i = 0; i < 2u; i++) {
        icons[i].rect = (blood_f32x4){ (float)(i * 32u), 0.0f, 32.0f, 32.0f };
        memcpy(&icons[i].clip, &i, sizeof(i));
        icons[i].byte_off = 0u;
        icons[i].byte_len = (uint32_t)(sizeof(name) - 1u);
        icons[i].size_milli = 1024u;
        icons[i].kind = UI_ICON_SYMBOL | UI_ICON_CLIP_INDEX;
        icons[i].rgba[0] = 255u; icons[i].rgba[1] = 255u; icons[i].rgba[2] = 255u; icons[i].rgba[3] = 255u;
    }
    uint8_t px[64u * 32u * 4u] = { 0 };
    bool ok = ui_metal_render_frame(m, NULL, 0, NULL, 0, icons, 2, NULL, 0, name, sizeof(name) - 1u, NULL, 0, NULL, 0, clips, 2, 0.0f, UI_METAL_FRAME_OFFSCREEN) > 0 &&
              ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px);
    uint32_t left_lit = 0u, right_lit = 0u;
    for (uint32_t y = 0; y < 32u; y++) {
        for (uint32_t x = 0; x < 64u; x++) {
            const uint8_t *p = px + ((size_t)y * 64u + x) * 4u;
            if (p[0] > 32u || p[1] > 32u || p[2] > 32u || p[3] > 32u) {
                if (x < 32u) left_lit++; else right_lit++;
            }
        }
    }
    ui_metal_destroy(m);
    return ok && left_lit > 0u && right_lit == 0u;
}

static bool verify_font_concurrency(void) {
    UiMetal *m = ui_metal_create(NULL, 64, 32, 1, true);
    if (!m) return false;
    const uint8_t mono[] = "Menlo";
    if (!ui_metal_register_face(m, 16, mono, sizeof(mono) - 1, 0)) {
        ui_metal_destroy(m);
        return false;
    }
    pthread_t th[4];
    FontRaceArg args[4];
    for (uint32_t i = 0; i < 4; i++) {
        args[i] = (FontRaceArg){ .m = m, .kind = i, .ok = false };
        if (pthread_create(&th[i], NULL, font_race_worker, &args[i]) != 0) {
            for (uint32_t j = 0; j < i; j++) pthread_join(th[j], NULL);
            ui_metal_destroy(m);
            return false;
        }
    }
    bool ok = true;
    for (uint32_t i = 0; i < 4; i++) {
        pthread_join(th[i], NULL);
        ok = ok && args[i].ok;
    }
    ui_metal_destroy(m);
    return ok;
}

static bool verify_label_changes(void) {
    UiMetal *m = ui_metal_create(NULL, 240, 48, 1, true);
    if (!m) return false;
    const uint8_t original[] = "WWWiii Café", mono[] = "Menlo", next[] = "Avenir Next";
    uint8_t buffer[sizeof(original)], before[240 * 48 * 4], after[sizeof(before)];
    memcpy(buffer, original, sizeof(original));
    TextRun t = run(8, 4, 224, 40, 0, sizeof(buffer) - 1, 22, 16);
    bool ok = ui_metal_register_face(m, 16, mono, sizeof(mono) - 1, 0) &&
              label_pixels(m, &t, buffer, before, sizeof(before));
    memcpy(buffer, "iii", 3);
    ok = ok && label_pixels(m, &t, buffer, after, sizeof(after)) && memcmp(before, after, sizeof(before)) != 0;
    t.rect[2] = 56;
    ok = ok && label_pixels(m, &t, original, after, sizeof(after)) && memcmp(before, after, sizeof(before)) != 0;
    t.rect[2] = 224;
    ok = ok && label_pixels(m, &t, original, after, sizeof(after)) && memcmp(before, after, sizeof(before)) == 0;
    ok = ok && ui_metal_register_face(m, 16, next, sizeof(next) - 1, 0) &&
         label_pixels(m, &t, original, after, sizeof(after)) && memcmp(before, after, sizeof(before)) != 0;
    ok = ok && ui_metal_register_face(m, 16, mono, sizeof(mono) - 1, 0) &&
         label_pixels(m, &t, original, after, sizeof(after)) && memcmp(before, after, sizeof(before)) == 0;
    // Horizontally scrolled field run (shift.x < 0 with non-empty clip) must NOT pre-truncate to rect.w
    // before shifting; scrolling identical prefixes with different tails ("...WWWW" vs "...iiii") must render
    // distinct tail pixels inside the clipped viewport.
    const uint8_t tail_w[] = "0123456789WWWW", tail_i[] = "0123456789iiii";
    TextRun st_run = run(8, 4, 56, 40, 0, sizeof(tail_w) - 1, 22, 16);
    st_run.clip = (blood_f32x4){ 8, 4, 56, 40 };
    st_run.shift = (blood_f32x2){ -132.0f, 0.0f };
    ok = ok && label_pixels(m, &st_run, tail_w, before, sizeof(before)) &&
         label_pixels(m, &st_run, tail_i, after, sizeof(after)) &&
         memcmp(before, after, sizeof(before)) != 0;
    ui_metal_destroy(m);
    return ok;
}

static bool verify_exact_size(void) {
    return ui_metal_test_size_milli(20.3f) == 1299u &&
           ui_metal_test_size_milli(13.0f) == 832u &&
           ui_metal_test_size_milli(0.005f) == 1u &&
           ui_metal_test_size_milli(1023.984375f) == 65535u &&
           ui_metal_test_size_milli(NAN) == 0u &&
           ui_metal_test_size_milli(-1.0f) == 0u;
}

static bool verify_system_mono(void) {
    UiMetal *m = ui_metal_create(NULL, 64, 32, 1, true);
    if (!m) return false;
    char name[128] = { 0 };
    bool named = ui_metal_test_mono_postscript_name(m, 14.0f, name, sizeof(name));
    const uint8_t narrow[] = "iiii", wide[] = "WWWW";
    const uint8_t modifiers[] = "\xE2\x87\xA7\xE2\x8F\x8E";
    float wi = ui_metal_measure_text(m, narrow, sizeof(narrow) - 1u, 14.0f, 4u, NULL, 0);
    float ww = ui_metal_measure_text(m, wide, sizeof(wide) - 1u, 14.0f, 4u, NULL, 0);
    float wm = ui_metal_measure_text(m, modifiers, sizeof(modifiers) - 1u, 14.0f, 4u, NULL, 0);
    bool sf_mono = named && (strcmp(name, ".AppleSystemUIFontMonospaced-Regular") == 0 || strcmp(name, "SFMono-Regular") == 0);
    bool ok = sf_mono &&
              isfinite(wi) && wi > 0.0f && fabsf(wi - ww) <= 0.01f &&
              isfinite(wm) && wm > 0.0f && fabsf(wm * 2.0f - wi) <= 0.01f;
    if (!ok) fprintf(stderr, "system_mono failed: name=%s iiii=%f WWWW=%f modifiers=%f\n", name, wi, ww, wm);
    ui_metal_destroy(m);
    return ok;
}

static bool verify_measure_key_face_mask(void) {
    UiMetal *m = ui_metal_create(NULL, 64, 32, 1, true);
    if (!m) return false;
    static const uint8_t narrow[] = "iiiiiiii";
    static const uint8_t sample[] = "Blood UI measure";
    static const uint8_t fam[] = "Helvetica";
    static const uint8_t missing[] = "/nonexistent/blood-ui-missing.ttf";
    const uint64_t n_len = sizeof(narrow) - 1u;
    const uint64_t s_len = sizeof(sample) - 1u;
    const uint32_t tnum = 512u << 8;
    const uint32_t all_bits = 0x7ff00u;

    // Cold-cache measurement with feature bits must select slot 4 (mono), not slot 0 (sans).
    float w_mono_all = ui_metal_measure_text(m, narrow, n_len, 14.0f, 4u | all_bits, NULL, 0);
    float w_mono_cached = 0.0f;
    bool hit_mono = ui_metal_measure_text_cached(m, narrow, n_len, 14.0f, 4u | tnum,
                                                 &w_mono_cached);
    float w_prop_miss = 0.0f;
    bool miss_prop = !ui_metal_measure_text_cached(m, narrow, n_len, 14.0f, 0u | tnum,
                                                   &w_prop_miss);
    float w_mono = ui_metal_measure_text(m, narrow, n_len, 14.0f, 4u, NULL, 0);
    float w_prop = ui_metal_measure_text(m, narrow, n_len, 14.0f, 0u, NULL, 0);
    float w_prop_cached = 0.0f;
    bool hit_prop = ui_metal_measure_text_cached(m, narrow, n_len, 14.0f, 0u | 0x100u,
                                                 &w_prop_cached);

    // Custom family weight clamping and missing-file fallback must also use the masked slot.
    float w_fam_reg = ui_metal_measure_text(m, sample, s_len, 14.0f, 0u, fam, sizeof(fam) - 1u);
    float w_fam_feat = ui_metal_measure_text(m, sample, s_len, 14.0f, 0u | tnum,
                                             fam, sizeof(fam) - 1u);
    float w_fam_bold = ui_metal_measure_text(m, sample, s_len, 14.0f, 3u, fam, sizeof(fam) - 1u);
    float w_miss_mono = ui_metal_measure_text(m, narrow, n_len, 14.0f, 4u | tnum,
                                              missing, sizeof(missing) - 1u);

    // Field offsets must mask u32 feature bits and reject values above UINT32_MAX.
    static const uint64_t stops[4] = { 0u, 2u, 4u, 8u };
    float xs_mono[4] = { 0 }, xs_mono_feat[4] = { 0 };
    float xs_prop[4] = { 0 }, xs_prop_feat[4] = { 0 }, xs_bad[4] = { 0 };
    bool fo_ok = ui_metal_field_offsets(m, narrow, n_len, 14.0f, 4u, stops, 4u, xs_mono, 4u) == 4u
        && ui_metal_field_offsets(m, narrow, n_len, 14.0f, 4u | all_bits, stops, 4u,
                                  xs_mono_feat, 4u) == 4u
        && ui_metal_field_offsets(m, narrow, n_len, 14.0f, 0u, stops, 4u, xs_prop, 4u) == 4u
        && ui_metal_field_offsets(m, narrow, n_len, 14.0f, 0u | 0x100u, stops, 4u,
                                  xs_prop_feat, 4u) == 4u
        && ui_metal_field_offsets(m, narrow, n_len, 14.0f, (uint64_t)UINT32_MAX + 1uLL,
                                  stops, 4u, xs_bad, 4u) == 0u
        && fabsf(xs_mono[3] - xs_prop[3]) > 1.0f;
    for (size_t i = 0; i < 4u && fo_ok; i++) {
        fo_ok = xs_mono_feat[i] == xs_mono[i] && xs_prop_feat[i] == xs_prop[i];
    }

    bool ok = isfinite(w_mono) && w_mono > 0.0f && fabsf(w_mono - w_prop) > 1.0f
        && w_mono_all == w_mono && hit_mono && w_mono_cached == w_mono
        && miss_prop && hit_prop && w_prop_cached == w_prop
        && isfinite(w_fam_reg) && fabsf(w_fam_bold - w_fam_reg) > 0.5f
        && w_fam_feat == w_fam_reg && w_miss_mono == w_mono && fo_ok;
    if (!ok) {
        fprintf(stderr, "measure_key_face_mask failed: mono=%f all=%f cached=%f(%d) prop=%f "
                "miss=%d hitp=%d(%f) fam=%f/%f/%f miss_mono=%f fo=%d\n",
                w_mono, w_mono_all, w_mono_cached, hit_mono, w_prop, miss_prop, hit_prop,
                w_prop_cached, w_fam_reg, w_fam_feat, w_fam_bold, w_miss_mono, fo_ok);
    }
    ui_metal_destroy(m);
    return ok;
}

static bool verify_tabular_colon(void) {
    UiMetal *m = ui_metal_create(NULL, 64, 64, 1, true);
    if (!m) return false;
    float colon = 0, zero = 0;
    bool ok = ui_metal_test_tabular_colon(m, 32.0f, &colon, &zero);
    ui_metal_destroy(m);
    return ok && fabsf(colon - zero) <= 0.5f;
}

// 64-line multiline text drawn twice: the second frame rebuilds no CTFrame even after the
// caller's lent buffer is scrubbed and freed. A larger glyph grows the persistent raster
// scratch once and never again for repeated frames.
static bool verify_text_caches(void) {
    UiMetal *m = ui_metal_create(NULL, 240, 2000, 1, true);
    if (!m) return false;
    char lines[144];
    memcpy(lines, "iiiiiiiiiiiiiiii\n", 17);
    for (uint32_t i = 0; i < 63; i++) {
        lines[17 + 2 * i] = 'H';
        lines[17 + 2 * i + 1] = i == 62 ? ' ' : '\n';
    }
    size_t text_n = 17 + 63 * 2;
    size_t px_n = 240u * 2000u * 4u;
    char *caller_buf = malloc(text_n);
    uint8_t *px_before = malloc(px_n);
    uint8_t *px_after = malloc(px_n);
    if (!caller_buf || !px_before || !px_after) {
        free(caller_buf); free(px_before); free(px_after);
        ui_metal_destroy(m);
        return false;
    }
    memcpy(caller_buf, lines, text_n);
    TextRun block = run(4, 4, 220, 1980, 0, (uint32_t)text_n, 10, 0);
    double trunc_before = 0.0, trunc_after = 0.0;
    bool ok = ui_metal_render(m, NULL, 0, &block, 1, (const uint8_t *)caller_buf, text_n, NULL, 0, NULL, 0, false, 0) > 0 &&
              ui_metal_read_pixels(m, px_before, px_n) == px_n &&
              ui_metal_test_cached_frame_probe(m, &trunc_before);
    uint64_t built1 = ui_metal_test_frame_builds(m);
    // Scrub and free the caller buffer immediately after presentation returns.
    memset(caller_buf, 'W', text_n);
    free(caller_buf);
    ok = ok && built1 >= 1 &&
         ui_metal_test_cached_frame_probe(m, &trunc_after) &&
         trunc_before == trunc_after &&
         ui_metal_render(m, NULL, 0, &block, 1, (const uint8_t *)lines, text_n, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_frame_builds(m) == built1 &&
         ui_metal_read_pixels(m, px_after, px_n) == px_n &&
         memcmp(px_before, px_after, px_n) == 0;
    free(px_before);
    free(px_after);
    uint64_t raster1 = ui_metal_test_raster_grows(m);
    ok = ok && raster1 >= 1 && ui_metal_render(m, NULL, 0, &block, 1, (const uint8_t *)lines, sizeof(lines), NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_raster_grows(m) == raster1;
    static const uint8_t big[] = "W";
    TextRun large = run(4, 4, 220, 120, 0, 1, 96, 0);
    ok = ok && ui_metal_render(m, NULL, 0, &large, 1, big, 1, NULL, 0, NULL, 0, false, 0) > 0;
    uint64_t raster2 = ui_metal_test_raster_grows(m);
    ok = ok && ui_metal_render(m, NULL, 0, &large, 1, big, 1, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_raster_grows(m) == raster2;
    ui_metal_destroy(m);
    return ok;
}

// A static 300-byte label truncated to its box shapes once: the second frame builds neither its
// CTLine nor its ellipsis cut, and draws the same pixels. A new width cuts again exactly once.
static bool verify_label_cache(void) {
    UiMetal *m = ui_metal_create(NULL, 240, 48, 1, true);
    if (!m) return false;
    uint8_t text[300];
    for (size_t i = 0; i < sizeof(text); i++) text[i] = (uint8_t)(i % 7 == 6 ? ' ' : 'a' + (i % 23));
    uint8_t before[240 * 48 * 4], after[sizeof(before)];
    // 30 pt tall at 16 pt stays a single-line label (the CTFrame path starts above 2.2x size).
    TextRun t = run(8, 4, 200, 30, 0, sizeof(text), 16, 0);
    bool ok = label_pixels(m, &t, text, before, sizeof(before));
    uint64_t lines = ui_metal_test_label_builds(m), cuts = ui_metal_test_label_trunc_builds(m);
    ok = ok && lines == 1 && cuts == 1 &&
         label_pixels(m, &t, text, after, sizeof(after)) && memcmp(before, after, sizeof(before)) == 0 &&
         ui_metal_test_label_builds(m) == lines && ui_metal_test_label_trunc_builds(m) == cuts;
    t.rect[2] = 120;
    ok = ok && label_pixels(m, &t, text, after, sizeof(after)) && memcmp(before, after, sizeof(before)) != 0 &&
         label_pixels(m, &t, text, after, sizeof(after)) &&
         ui_metal_test_label_builds(m) == lines && ui_metal_test_label_trunc_builds(m) == cuts + 1;
    ui_metal_destroy(m);
    return ok;
}

// Single-codepoint + system-mono ASCII fast path matches CTLine pixels byte-for-byte without
// incrementing label_builds; complex runs still route to CTLine; clip elision and deduplication
// let >16,384 TextRuns render while preserving tight-clip cutoff.
static bool verify_fast_text_and_clip_dedup(void) {
    enum { W = 256, H = 256, N = W * H * 4 };
    uint8_t *px_fast = (uint8_t *)calloc(N, 1u);
    uint8_t *px_ref = (uint8_t *)calloc(N, 1u);
    if (!px_fast || !px_ref) { free(px_fast); free(px_ref); return false; }
    bool ok = true;

    UiMetal *mf = ui_metal_create(NULL, W, H, 1.0f, true);
    UiMetal *mr = ui_metal_create(NULL, W, H, 1.0f, true);
    if (!mf || !mr) { ok = false; goto done; }
    ui_metal_test_set_cp_fast_path(mr, false);

    // 1. Single-codepoint samples across scripts + shifted/loose run + system-mono ASCII run.
    const char *samples[] = {
        "A", "g", "@", "\xC3\xA9", "\xCE\xA9", "\xD0\x94",
        "\xE2\x94\x80", "\xE2\x94\xBC", "\xE6\xBC\xA2", "\xED\x95\x9C", "\xF0\x9D\x95\x8F",
        "fi fl -> != === Quick 0123",
    };
    const size_t n_samples = sizeof(samples) / sizeof(samples[0]);
    for (size_t i = 0; i < n_samples && ok; i++) {
        uint8_t face = (i + 1u == n_samples) ? 4u : ((i & 1u) ? 4u : 0u);
        uint8_t align = (uint8_t)(i % 3u);
        TextRun t = run(4.0f, 8.0f, 248.0f, 28.0f, 0u, (uint32_t)strlen(samples[i]), 14u, face);
        t.align = align;
        if (i == 1u) { t.shift = (blood_f32x2){ 0.35f, -0.25f }; t.loose = 0.5f; }
        ok = label_pixels(mf, &t, (const uint8_t *)samples[i], px_fast, N) &&
             label_pixels(mr, &t, (const uint8_t *)samples[i], px_ref, N) &&
             memcmp(px_fast, px_ref, N) == 0;
        if (!ok) fprintf(stderr, "fast_text parity failed at sample %zu\n", i);
    }
    if (ok && ui_metal_test_label_builds(mf) != 0u) {
        fprintf(stderr, "fast_text built unexpected CTLine count=%llu\n",
                (unsigned long long)ui_metal_test_label_builds(mf));
        ok = false;
    }

    // 2. Second pass over the first sample hits both cp_glyphs and glyph_map (0 new uploads/labels).
    uint64_t up_before = ui_metal_test_glyph_uploads(mf);
    {
        TextRun t = run(8.0f, 8.0f, 220.0f, 28.0f, 0u, 1u, 14u, 0u);
        ok = ok && label_pixels(mf, &t, (const uint8_t *)"A", px_fast, N) &&
             ui_metal_test_label_builds(mf) == 0u &&
             ui_metal_test_glyph_uploads(mf) == up_before;
    }

    // 3. Multi-char FACE_MONO truncation (tw > rect.w > 20) still falls back to CTLine cleanly.
    if (ok) {
        const char *long_s = "abcdefghijklmnopqrstuvwxyz0123456789";
        TextRun t = run(8.0f, 8.0f, 48.0f, 24.0f, 0u, (uint32_t)strlen(long_s), 14u, 4u);
        uint64_t lb0 = ui_metal_test_label_builds(mf);
        ok = label_pixels(mf, &t, (const uint8_t *)long_s, px_fast, N) &&
             label_pixels(mr, &t, (const uint8_t *)long_s, px_ref, N) &&
             memcmp(px_fast, px_ref, N) == 0 &&
             ui_metal_test_label_builds(mf) == lb0 + 1u;
        if (!ok) fprintf(stderr, "fast_text mono truncation failed\n");
    }

    // 4. Complex / combining / RTL / emoji / default-ignorable Hangul fillers / proportional / FACE_TABULAR_MONO route to CTLine.
    if (ok) {
        const char *complex[] = { "e\xCC\x81", "\xD7\xA9", "\xE2\x9A\xA1", "Hello", "\xE3\x85\xA4", "\xEF\xBE\xA0" };
        uint64_t lb0 = ui_metal_test_label_builds(mf);
        for (size_t i = 0; i < 6u && ok; i++) {
            TextRun t = run(8.0f, 8.0f, 160.0f, 28.0f, 0u, (uint32_t)strlen(complex[i]), 14u, 0u);
            ok = label_pixels(mf, &t, (const uint8_t *)complex[i], px_fast, N) &&
                 label_pixels(mr, &t, (const uint8_t *)complex[i], px_ref, N) &&
                 memcmp(px_fast, px_ref, N) == 0;
        }
        const char *tabular[] = { "0", "1", ":" };
        for (size_t i = 0; i < 3u && ok; i++) {
            TextRun t = run(8.0f, 8.0f, 120.0f, 56.0f, 0u, 1u, 32u, 6u); // FACE_TABULAR_MONO
            ok = label_pixels(mf, &t, (const uint8_t *)tabular[i], px_fast, N) &&
                 label_pixels(mr, &t, (const uint8_t *)tabular[i], px_ref, N) &&
                 memcmp(px_fast, px_ref, N) == 0;
        }
        ok = ok && ui_metal_test_label_builds(mf) == lb0 + 9u;
        if (!ok) fprintf(stderr, "fast_text complex/tabular fallback failed\n");
    }

    // 5. Face rebind clears cp_glyphs for FACE_USER without leaving stale glyph IDs.
    if (ok) {
        const uint8_t mono[] = "Menlo", next[] = "Avenir Next", ch[] = "g";
        TextRun t = run(8.0f, 8.0f, 64.0f, 36.0f, 0u, 1u, 22u, 16u);
        uint64_t lb0 = ui_metal_test_label_builds(mf);
        ok = ui_metal_register_face(mf, 16u, mono, sizeof(mono) - 1u, 0u) &&
             label_pixels(mf, &t, ch, px_fast, N) &&
             ui_metal_register_face(mf, 16u, next, sizeof(next) - 1u, 0u) &&
             label_pixels(mf, &t, ch, px_ref, N) &&
             memcmp(px_fast, px_ref, N) != 0 &&
             ui_metal_test_label_builds(mf) == lb0;
        if (!ok) fprintf(stderr, "fast_text face rebind failed\n");
    }

    // 5b. FACE_USER faces with default-on morx/GSUB rules resolve once through CTLine and reuse cp_glyphs.
    if (ok) {
        const uint8_t didot[] = "Didot";
        TextRun t = run(8.0f, 8.0f, 120.0f, 44.0f, 0u, 1u, 24u, 17u);
        uint64_t lb0 = ui_metal_test_label_builds(mf);
        uint64_t ct0 = ui_metal_test_cp_ctline_builds(mf);
        ok = ui_metal_register_face(mf, 17u, didot, sizeof(didot) - 1u, 0u) &&
             ui_metal_register_face(mr, 17u, didot, sizeof(didot) - 1u, 0u);
        for (uint32_t d = 0; d < 10u && ok; d++) {
            const uint8_t ch = (uint8_t)('0' + d);
            t.align = (uint8_t)(d % 3u);
            ok = label_pixels(mf, &t, &ch, px_fast, N) &&
                 label_pixels(mr, &t, &ch, px_ref, N) &&
                 memcmp(px_fast, px_ref, N) == 0;
        }
        ok = ok && ui_metal_test_label_builds(mf) == lb0 &&
             ui_metal_test_cp_ctline_builds(mf) == ct0 + 10u;
        if (!ok) fprintf(stderr, "fast_text FACE_USER Didot shaping failed\n");
        if (ok) {
            uint64_t up0 = ui_metal_test_glyph_uploads(mf);
            for (uint32_t d = 0; d < 10u && ok; d++) {
                const uint8_t ch = (uint8_t)('0' + d);
                t.align = (uint8_t)(d % 3u);
                ok = label_pixels(mf, &t, &ch, px_fast, N) &&
                     label_pixels(mr, &t, &ch, px_ref, N) &&
                     memcmp(px_fast, px_ref, N) == 0;
            }
            ok = ok && ui_metal_test_label_builds(mf) == lb0 &&
                 ui_metal_test_cp_ctline_builds(mf) == ct0 + 10u &&
                 ui_metal_test_glyph_uploads(mf) == up0;
            if (!ok) fprintf(stderr, "fast_text FACE_USER Didot cache reuse failed\n");
        }
    }
    if (ok) {
        const uint8_t chancery[] = "Apple Chancery";
        bool reg_f = ui_metal_register_face(mf, 18u, chancery, sizeof(chancery) - 1u, 0u);
        bool reg_r = ui_metal_register_face(mr, 18u, chancery, sizeof(chancery) - 1u, 0u);
        ok = (reg_f == reg_r);
        if (!ok) fprintf(stderr, "fast_text FACE_USER Apple Chancery registration mismatch\n");
        if (ok && reg_f) {
            const char *quotes[] = {
                "'", "\"", "\xE2\x80\x98", "\xE2\x80\x99", "\xE2\x80\x9C", "\xE2\x80\x9D",
            };
            for (size_t i = 0; i < sizeof(quotes) / sizeof(quotes[0]) && ok; i++) {
                uint32_t qlen = (uint32_t)strlen(quotes[i]);
                TextRun t = run(8.0f, 8.0f, 120.0f, 44.0f, 0u, qlen, 24u, 18u);
                for (uint8_t al = 0; al < 3u && ok; al++) {
                    t.align = al;
                    ok = label_pixels(mf, &t, (const uint8_t *)quotes[i], px_fast, N) &&
                         label_pixels(mr, &t, (const uint8_t *)quotes[i], px_ref, N) &&
                         memcmp(px_fast, px_ref, N) == 0;
                }
            }
            if (!ok) fprintf(stderr, "fast_text FACE_USER Apple Chancery quotes failed\n");
        }
    }
    if (ok) {
        const uint8_t rhotic[] = "\xCB\x9E";
        const uint8_t tnr[] = "Times New Roman", arial[] = "Arial";
        const uint8_t *rhotic_faces[2] = { tnr, arial };
        const uint64_t rhotic_specs[2] = { sizeof(tnr) - 1u, sizeof(arial) - 1u };
        const uint8_t rhotic_slots[2] = { 19u, 20u };
        TextRun t = run(8.0f, 8.0f, 120.0f, 44.0f, 0u, 2u, 20u, 0u);
        t.align = 1u;
        uint64_t lb0 = ui_metal_test_label_builds(mf);
        ok = label_pixels(mf, &t, rhotic, px_fast, N) &&
             label_pixels(mr, &t, rhotic, px_ref, N) &&
             memcmp(px_fast, px_ref, N) == 0 &&
             ui_metal_test_label_builds(mf) == lb0 + 1u;
        if (!ok) fprintf(stderr, "fast_text U+02DE system fallback failed\n");
        for (size_t i = 0; i < 2u && ok; i++) {
            uint64_t lb = ui_metal_test_label_builds(mf);
            t.face = rhotic_slots[i];
            ok = ui_metal_register_face(mf, rhotic_slots[i], rhotic_faces[i], rhotic_specs[i], 0u) &&
                 ui_metal_register_face(mr, rhotic_slots[i], rhotic_faces[i], rhotic_specs[i], 0u) &&
                 label_pixels(mf, &t, rhotic, px_fast, N) &&
                 label_pixels(mr, &t, rhotic, px_ref, N) &&
                 memcmp(px_fast, px_ref, N) == 0 &&
                 ui_metal_test_label_builds(mf) == lb + 1u;
        }
        if (!ok) fprintf(stderr, "fast_text U+02DE named-face fallback failed\n");
    }

    // 6. Clip elision: 20,000 fitting runs (> MAX_CLIPS=16384) consume 0 clip slots and draw #19999.
    if (ok) {
        const uint32_t MANY = 20000u;
        TextRun *runs = (TextRun *)calloc(MANY, sizeof(TextRun));
        if (!runs) { ok = false; } else {
            // 20,000 distinct rects (cannot be collapsed by dedup alone — proves elision works).
            for (uint32_t i = 0; i < MANY - 1u; i++) {
                runs[i] = run((float)(i % 160u), (float)((i / 160u) % 125u), 16.0f, 24.0f, 0u, 1u, 14u, 4u);
            }
            runs[MANY - 1u] = run(200.0f, 200.0f, 24.0f, 24.0f, 0u, 1u, 14u, 4u);
            const uint8_t a_ch[] = "A";
            bool ren_ok = ui_metal_render(mf, NULL, 0, runs, MANY, a_ch, 1u, NULL, 0, NULL, 0, false, 0) > 0;
            bool rd_ok = ren_ok && ui_metal_read_pixels(mf, px_fast, N) == N;
            size_t corner = 0;
            if (rd_ok) {
                for (uint32_t y = 200; y < 224; y++)
                    for (uint32_t x = 200; x < 224; x++)
                        if (px_fast[(y * W + x) * 4u + 2u] > 48u) corner++;
            }
            ok = rd_ok && ui_metal_test_last_clip_count(mf) == 0u && corner > 0u;
            if (!ok) fprintf(stderr, "clip_elision failed clips=%u corner=%zu\n", ui_metal_test_last_clip_count(mf), corner);

            // 7. Clip dedup: 19,999 overflowing runs at (10,10,10,24) + 1 at (120,120,10,24) -> 2 clip slots, tight cutoff kept.
            if (ok) {
                const uint8_t wide[] = "WWWWW";
                for (uint32_t i = 0; i < MANY - 1u; i++) runs[i] = run(10.0f, 10.0f, 10.0f, 24.0f, 0u, 5u, 14u, 4u);
                runs[MANY - 1u] = run(120.0f, 120.0f, 10.0f, 24.0f, 0u, 5u, 14u, 4u);
                ok = ui_metal_render(mf, NULL, 0, runs, MANY, wide, 5u, NULL, 0, NULL, 0, false, 0) > 0 &&
                     ui_metal_test_last_clip_count(mf) == 2u &&
                     ui_metal_read_pixels(mf, px_fast, N) == N;
                size_t inside = 0, spill = 0, tail = 0;
                if (ok) {
                    for (uint32_t y = 10; y < 34; y++) {
                        for (uint32_t x = 10; x < 20; x++) if (px_fast[(y * W + x) * 4u + 2u] > 48u) inside++;
                        for (uint32_t x = 22; x < 64; x++) if (px_fast[(y * W + x) * 4u + 2u] > 48u) spill++;
                    }
                    for (uint32_t y = 120; y < 144; y++)
                        for (uint32_t x = 120; x < 130; x++) if (px_fast[(y * W + x) * 4u + 2u] > 48u) tail++;
                    ok = inside > 0u && spill == 0u && tail > 0u;
                }
                if (!ok) fprintf(stderr, "clip_dedup failed clips=%u in=%zu spill=%zu tail=%zu\n",
                                 ui_metal_test_last_clip_count(mf), inside, spill, tail);
            }
            free(runs);
        }
    }

done:
    if (mf) ui_metal_destroy(mf);
    if (mr) ui_metal_destroy(mr);
    free(px_fast);
    free(px_ref);
    return ok;
}

// A 100-line paragraph draws every line: ink lands well past where a 64-line cap stopped.
static bool verify_long_paragraph(void) {
    enum { PW = 120, PH = 1600 };
    UiMetal *m = ui_metal_create(NULL, PW, PH, 1, true);
    if (!m) return false;
    uint8_t text[199];
    for (size_t i = 0; i < sizeof(text); i++) text[i] = (uint8_t)((i % 2) ? '\n' : 'H');
    size_t n = (size_t)PW * PH * 4u;
    uint8_t *px = malloc(n);
    TextRun t = run(4, 4, 100, 1590, 0, sizeof(text), 10, 0);
    bool ok = px && ui_metal_render(m, NULL, 0, &t, 1, text, sizeof(text), NULL, 0, NULL, 0, false, 0) > 0 &&
              ui_metal_read_pixels(m, px, n) == n;
    size_t inked = 0;
    if (ok) {
        const uint8_t *bg = px + ((size_t)(PH - 2) * PW + (PW - 2)) * 4u;
        for (size_t y = 900; y < 1300; y++) {
            for (size_t x = 0; x < PW; x++) {
                const uint8_t *q = px + (y * PW + x) * 4u;
                if (abs(q[0] - bg[0]) + abs(q[1] - bg[1]) + abs(q[2] - bg[2]) > 60) inked++;
            }
        }
    }
    free(px);
    ui_metal_destroy(m);
    return ok && inked > 50;
}

// Mark the start and end of a glyph stream that must grow while shaping. A
// final overlay stroke and quad expose truncation after the old static limits.
static bool verify_instance_growth(void) {
    enum { NQ = 20000, NS = 5000, NR = 66 };
    UiMetal *m = ui_metal_create(NULL, 200, 100, 1, true);
    QuadInst *qs = calloc(NQ, sizeof(*qs));
    StrokeInst *ss = calloc(NS, sizeof(*ss));
    bool ok = m && qs && ss;
    for (unsigned i = 0; ok && i < NQ; i++) {
        qs[i].rect = (blood_f32x4){i % 200, i / 200, 1, 1};
        qs[i].fill = (blood_f16x4){1, 0, 0, 1};
    }
    for (unsigned i = 0; ok && i < NS; i++) {
        ss[i].ctrl = (blood_f32x4){120, 8, 124, 8};
        ss[i].end_w = (blood_f32x4){128, 8, 1, 8};
        ss[i].arc = (blood_f16x4){0, 1, 0, 0};
        ss[i].ink = (blood_f16x4){0, 1, 0, 1};
        ss[i].meta = (blood_u32x4){UINT32_MAX, 255, 0, 1};
    }
    if (ok) {
        qs[NQ - 1].flags = 4;
        qs[NQ - 1].fill = (blood_f16x4){0, 0, 1, 1};
        ss[NS - 1].meta[2] = 4;
        ss[NS - 1].ctrl = (blood_f32x4){4, 8, 16, 8};
        ss[NS - 1].end_w = (blood_f32x4){28, 8, 2, 24};
    }
    uint8_t text[512];
    memset(text, 'H', sizeof(text));
    TextRun runs[NR];
    runs[0] = run(4, 20, 32, 20, 0, 1, 16, 0);
    for (unsigned i = 1; i < NR - 1; i++)
        runs[i] = run(64, 16 + (i % 7) * 10, 4096, 10, 0, sizeof(text), 7, 0);
    runs[NR - 1] = run(4, 56, 32, 20, 0, 1, 16, 0);
    runs[NR - 1].align = 0x80;
    uint64_t grows = 0;
    for (unsigned i = 0; ok && i < 6; i++) {
        ok = ui_metal_render(m, qs, NQ, runs, NR, text, sizeof(text), ss, NS, NULL, 0, false, 0) > 0;
        if (i == 2) grows = ui_metal_test_instance_grows(m);
    }
    uint8_t px[100][200][4];
    ok = ok && ui_metal_dropped_frames(m) == 0 && ui_metal_dropped_quads(m) == 0 &&
        ui_metal_test_pipeline_count(m) == 3 && grows > 0 && grows == ui_metal_test_instance_grows(m) &&
        ui_metal_read_pixels(m, &px[0][0][0], sizeof(px)) == sizeof(px) &&
        px[99][199][0] == 255 && px[8][16][1] > 240;
    unsigned front = 0, back = 0;
    for (int y = 20; ok && y < 40; y++) for (int x = 4; x < 36; x++) {
        front += px[y][x][1] > 128;
        back += px[y + 36][x][1] > 128;
    }
    free(qs);
    free(ss);
    ui_metal_destroy(m);
    return ok && front > 10 && front == back;
}

// Color emoji in TextRun render through the BGRA8 color-glyph atlas and dedicated oversized BGRA8
// textures with their own hues regardless of TextRun.rgba RGB, scale opacity with TextRun.rgba[3],
// and hit glyph_map with zero new uploads on steady frames and recolors.
static bool verify_color_emoji(void) {
    enum { W = 320, H = 140, PW = W * 2, PH = H * 2, N = PW * PH * 4 };
    uint8_t *px_white = (uint8_t *)calloc(N, 1u);
    uint8_t *px_orange = (uint8_t *)calloc(N, 1u);
    uint8_t *px_green = (uint8_t *)calloc(N, 1u);
    uint8_t *px_half = (uint8_t *)calloc(N, 1u);
    UiMetal *m = ui_metal_create(NULL, W, H, 2.0f, true);
    bool ok = px_white && px_orange && px_green && px_half && m;
    if (!ok) goto done;

    static const char s[] = "orange 😀 👍🏽 🇫🇷 🍎 text";
    const uint32_t slen = (uint32_t)(sizeof(s) - 1u);
    TextRun tr = run(10.0f, 16.0f, 300.0f, 32.0f, 0u, slen, 15u, 0u);

    // 1. White text: builds PIPE_GLYPH + PIPE_GLYPH_COLOR (plus startup PIPE_QUAD = 3).
    ok = ui_metal_render(m, NULL, 0, &tr, 1, (const uint8_t *)s, slen, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_read_pixels(m, px_white, N) == N &&
         ui_metal_test_pipeline_count(m) == 3;
    uint64_t up1 = ui_metal_test_glyph_uploads(m);
    ok = ok && up1 >= 14u;

    // 2. Second identical frame hits glyph_map with 0 new uploads.
    ok = ok &&
         ui_metal_render(m, NULL, 0, &tr, 1, (const uint8_t *)s, slen, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_glyph_uploads(m) == up1;

    // 3. Recolor the run to orange (#ff8800) and green (#00dc40): 0 new uploads, ASCII changes hue, emoji stay intact.
    tr.rgba[0] = 255u; tr.rgba[1] = 136u; tr.rgba[2] = 0u; tr.rgba[3] = 255u;
    ok = ok &&
         ui_metal_render(m, NULL, 0, &tr, 1, (const uint8_t *)s, slen, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_read_pixels(m, px_orange, N) == N &&
         ui_metal_test_glyph_uploads(m) == up1;

    tr.rgba[0] = 0u; tr.rgba[1] = 220u; tr.rgba[2] = 64u; tr.rgba[3] = 255u;
    ok = ok &&
         ui_metal_render(m, NULL, 0, &tr, 1, (const uint8_t *)s, slen, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_read_pixels(m, px_green, N) == N &&
         ui_metal_test_glyph_uploads(m) == up1;

    // 4. Half-opacity run (rgba[3] = 128): 0 new uploads, scales emoji alpha linearly.
    tr.rgba[0] = 255u; tr.rgba[1] = 136u; tr.rgba[2] = 0u; tr.rgba[3] = 128u;
    ok = ok &&
         ui_metal_render(m, NULL, 0, &tr, 1, (const uint8_t *)s, slen, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_read_pixels(m, px_half, N) == N &&
         ui_metal_test_glyph_uploads(m) == up1;

    if (ok) {
        // Pixel X bands at 2x: [16, 116) = "orange", [122, 318) = "😀 👍🏽 🇫🇷 🍎", [322, 420) = "text".
        size_t white_l = 0, orange_l = 0, green_l = 0;
        size_t white_r = 0, orange_r = 0, green_r = 0;
        size_t high_chroma = 0, yellow_px = 0, blue_px = 0, red_px = 0;
        size_t opaque_emoji = 0, half_chroma = 0;
        bool emoji_rgb_invariant = true;
        bool emoji_alpha_scaled = true;

        for (uint32_t y = 20u; y < 104u; y++) {
            for (uint32_t x = 16u; x < 420u; x++) {
                const uint8_t *pw = px_white + ((size_t)y * PW + x) * 4u;
                const uint8_t *po = px_orange + ((size_t)y * PW + x) * 4u;
                const uint8_t *pg = px_green + ((size_t)y * PW + x) * 4u;
                const uint8_t *ph = px_half + ((size_t)y * PW + x) * 4u;
                if (x < 116u || x >= 322u) {
                    bool left = x < 116u;
                    if (pw[3] > 80u && abs((int)pw[2] - (int)pw[1]) <= 2 && abs((int)pw[1] - (int)pw[0]) <= 2) {
                        if (left) white_l++; else white_r++;
                    }
                    if (po[2] > 140u && po[1] > 50u && po[0] < 16u) {
                        if (left) orange_l++; else orange_r++;
                    }
                    if (pg[1] > 140u && pg[2] < 24u && pg[0] < 110u) {
                        if (left) green_l++; else green_r++;
                    }
                } else if (x >= 122u && x < 318u) {
                    if (memcmp(pw, po, 4u) != 0 || memcmp(pw, pg, 4u) != 0) emoji_rgb_invariant = false;
                    int b = pw[0], g = pw[1], r = pw[2], a = pw[3];
                    int hi = r > g ? (r > b ? r : b) : (g > b ? g : b);
                    int lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
                    if (a > 128 && hi - lo > 40) high_chroma++;
                    if (a > 180 && r > 180 && g > 140 && b < 90) yellow_px++;
                    if (a > 180 && b > 130 && b > r + 40) blue_px++;
                    if (a > 180 && r > 160 && r > g + 50 && r > b + 50) red_px++;
                    if (a == 255) {
                        opaque_emoji++;
                        if (ph[3] < 127u || ph[3] > 129u) emoji_alpha_scaled = false;
                    }
                    if (abs((int)ph[3] * 255 - a * 128) > 510) emoji_alpha_scaled = false;
                    int hhi = ph[2] > ph[1] ? (ph[2] > ph[0] ? ph[2] : ph[0]) : (ph[1] > ph[0] ? ph[1] : ph[0]);
                    int hlo = ph[2] < ph[1] ? (ph[2] < ph[0] ? ph[2] : ph[0]) : (ph[1] < ph[0] ? ph[1] : ph[0]);
                    if (ph[3] > 64u && hhi - hlo > 25) half_chroma++;
                }
            }
        }
        if (!(white_l > 80u && orange_l > 80u && green_l > 80u &&
              white_r > 40u && orange_r > 40u && green_r > 40u &&
              emoji_rgb_invariant && high_chroma > 300u &&
              yellow_px > 40u && blue_px > 25u && red_px > 40u &&
              opaque_emoji > 200u && emoji_alpha_scaled && half_chroma > 200u)) {
            fprintf(stderr,
                "verify_color_emoji failed: wl=%zu/%zu/%zu wr=%zu/%zu/%zu inv=%d chroma=%zu y=%zu b=%zu r=%zu op=%zu ascale=%d hchroma=%zu\n",
                white_l, orange_l, green_l, white_r, orange_r, green_r,
                emoji_rgb_invariant, high_chroma, yellow_px, blue_px, red_px,
                opaque_emoji, emoji_alpha_scaled, half_chroma);
            ok = false;
        }
    }

    // 5. Oversized color emoji (>124 px at 2x) exercises the dedicated BGRA8 large_glyph_tex path.
    if (ok) {
        static const char flag_s[] = "🇫🇷";
        TextRun big = run(12.0f, 8.0f, 240.0f, 124.0f, 0u, (uint32_t)(sizeof(flag_s) - 1u), 96u, 0u);
        big.rgba[0] = 0u; big.rgba[1] = 220u; big.rgba[2] = 64u; big.rgba[3] = 255u;
        ok = ui_metal_render(m, NULL, 0, &big, 1, (const uint8_t *)flag_s, sizeof(flag_s) - 1u, NULL, 0, NULL, 0, false, 0) > 0 &&
             ui_metal_read_pixels(m, px_green, N) == N &&
             ui_metal_test_large_glyph_count(m) == 1u;
        uint64_t up_big = ui_metal_test_glyph_uploads(m);
        ok = ok && up_big == up1 + 1u &&
             ui_metal_render(m, NULL, 0, &big, 1, (const uint8_t *)flag_s, sizeof(flag_s) - 1u, NULL, 0, NULL, 0, false, 0) > 0 &&
             ui_metal_test_glyph_uploads(m) == up_big;
        size_t big_blue = 0, big_red = 0;
        for (size_t i = 0; ok && i < (size_t)N; i += 4u) {
            int b = px_green[i], g = px_green[i + 1u], r = px_green[i + 2u], a = px_green[i + 3u];
            if (a > 200 && b > 140 && b > r + 40) big_blue++;
            if (a > 200 && r > 160 && r > g + 50 && r > b + 50) big_red++;
        }
        if (ok && !(big_blue > 500u && big_red > 500u)) {
            fprintf(stderr, "verify_color_emoji oversized failed: blue=%zu red=%zu\n", big_blue, big_red);
            ok = false;
        }
    }

done:
    ui_metal_destroy(m);
    free(px_half);
    free(px_green);
    free(px_orange);
    free(px_white);
    return ok;
}

static void count_post_pass(
    void *ctx, void *mtl_device, void *mtl_cmd_buf, void *mtl_target_tex,
    uint32_t w_pt, uint32_t h_pt, float scale
) {
    (void)mtl_device; (void)mtl_cmd_buf; (void)mtl_target_tex;
    (void)w_pt; (void)h_pt; (void)scale;
    uint32_t *calls = (uint32_t *)ctx;
    if (calls) (*calls)++;
}

// Mutating or releasing an image/external slot referenced by last_frame must invalidate deferred
// offscreen replay without discarding an already-fresh offscreen_tex or eagerly replaying.
static bool verify_offscreen_image_invalidation(void) {
    UiMetal *m = ui_metal_create(NULL, 16, 16, 1.0f, true);
    if (!m) return false;
    uint32_t pp = 0u;
    ui_metal_set_post_pass(m, count_post_pass, &pp);

    uint8_t red[4 * 4 * 4], blue[4 * 4 * 4], green[4 * 4 * 4];
    for (uint32_t i = 0; i < 16; i++) {
        red[i * 4 + 0] = 255; red[i * 4 + 1] = 0; red[i * 4 + 2] = 0; red[i * 4 + 3] = 255;
        blue[i * 4 + 0] = 0; blue[i * 4 + 1] = 0; blue[i * 4 + 2] = 255; blue[i * 4 + 3] = 255;
        green[i * 4 + 0] = 0; green[i * 4 + 1] = 255; green[i * 4 + 2] = 0; green[i * 4 + 3] = 255;
    }
    uint8_t px[16 * 16 * 4];
    const size_t ctr = (8u * 16u + 8u) * 4u;
    uint32_t id1 = ui_metal_upload_image(m, 0u, red, sizeof(red), 4, 4);
    uint32_t id2 = ui_metal_upload_image(m, 0u, green, sizeof(green), 4, 4);
    ImageInst tile;
    memset(&tile, 0, sizeof(tile));
    tile.rect = (blood_f32x4){ 0, 0, 16, 16 };
    tile.uv = (blood_f32x4){ 0, 0, 1, 1 };
    tile.tint = (blood_f16x4){ 1, 1, 1, 1 };
    tile.image = id1;

    // 1. Fresh render draws red; unreferenced, empty, and failed image mutations leave replay valid.
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    bool ok = id1 != 0u && id2 != 0u && id1 != id2 && ui_metal_dropped_frames(m) == 0 && pp == 1u &&
        ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) && px[ctr + 2] > 200 && px[ctr + 0] < 40;
    ok = ok && ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u);
    ok = ok && ui_metal_upload_image(m, id2, blue, sizeof(blue), 4, 4) == id2;
    ui_metal_release_image(m, id2);
    ui_metal_release_image(m, 99u);
    ok = ok && ui_metal_upload_image(m, id1, blue, 1u, 4, 4) == 0u;
    ok = ok && pp == 1u &&
        ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) && pp == 2u &&
        px[ctr + 2] > 200 && px[ctr + 0] < 40;

    // 2. Replacing referenced image while stale invalidates replay (no eager replay or blue pixel).
    ok = ok && ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u);
    ok = ok && ui_metal_upload_image(m, id1, blue, sizeof(blue), 4, 4) == id1 && pp == 2u;
    ok = ok && ui_metal_read_pixels(m, NULL, 0u) == ((16uLL << 32) | 16uLL);
    ok = ok && ui_metal_read_pixels(m, px, sizeof(px)) == 0u && pp == 2u;

    // 3. Releasing referenced image while fresh keeps cached pixels until offscreen becomes stale.
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ui_metal_release_image(m, id1);
    ok = ok && pp == 3u &&
        ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) && pp == 3u &&
        px[ctr + 0] > 200 && px[ctr + 2] < 40;
    ok = ok && ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u);
    ok = ok && ui_metal_read_pixels(m, px, sizeof(px)) == 0u && pp == 3u;

    // 4. Binding a slot that was unbound when rendered invalidates replay too.
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && pp == 4u && ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) && px[ctr + 3] == 0;
    ok = ok && ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u);
    ok = ok && ui_metal_upload_image(m, id1, red, sizeof(red), 4, 4) == id1 && pp == 4u;
    ok = ok && ui_metal_read_pixels(m, px, sizeof(px)) == 0u && pp == 4u;

    // 5. Overlay image instances are covered as well.
    tile.flags = 4u;
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && pp == 5u && ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u);
    ui_metal_release_image(m, id1);
    ok = ok && ui_metal_read_pixels(m, px, sizeof(px)) == 0u && pp == 5u;

    // 6. External slots: unreferenced/empty mutations preserve replay; upload/set/clear invalidate.
    tile.flags = 0u;
    tile.image = UI_IMAGE_EXTERNAL | 1u;
    ok = ok && ui_metal_upload_external(m, 1u, red, sizeof(red), 4, 4, 16, PixelOrder_Rgba8);
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && pp == 6u && ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u);
    ok = ok && !ui_metal_clear_external(m, 2u) &&
        ui_metal_upload_external(m, 2u, green, sizeof(green), 4, 4, 16, PixelOrder_Rgba8) &&
        ui_metal_clear_external(m, 2u) &&
        !ui_metal_upload_external(m, 1u, blue, 1u, 4, 4, 16, PixelOrder_Rgba8);
    ok = ok && pp == 6u && ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) && pp == 7u &&
        px[ctr + 2] > 200 && px[ctr + 0] < 40;

    ok = ok && ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u) &&
        ui_metal_upload_external(m, 1u, blue, sizeof(blue), 4, 4, 16, PixelOrder_Rgba8) &&
        pp == 7u && ui_metal_read_pixels(m, px, sizeof(px)) == 0u;

    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB width:4 height:4 mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> ext_tex = dev ? [dev newTextureWithDescriptor:td] : nil;
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && ext_tex != nil && pp == 8u &&
        ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u) &&
        ui_metal_set_external(m, 1u, ExternalSource_MetalTexture, (__bridge void *)ext_tex, 0u) &&
        pp == 8u && ui_metal_read_pixels(m, px, sizeof(px)) == 0u;

    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && pp == 9u && ui_metal_register_material(m, 1u, NULL, 0u, NULL, 0u, NULL, 0u) &&
        ui_metal_clear_external(m, 1u) && pp == 9u &&
        ui_metal_read_pixels(m, px, sizeof(px)) == 0u &&
        ui_metal_dropped_frames(m) == 0;

    // 7. Uploaded-image slot bounds: 257 and UI_MAX_IMAGES upload, draw, and release;
    //    UI_MAX_IMAGES + 1 is rejected and ignored on release.
    ok = ok && ui_metal_upload_image(m, 257u, red, sizeof(red), 4, 4) == 257u &&
        ui_metal_upload_image(m, UI_MAX_IMAGES, green, sizeof(green), 4, 4) == UI_MAX_IMAGES &&
        ui_metal_upload_image(m, UI_MAX_IMAGES + 1u, blue, sizeof(blue), 4, 4) == 0u;
    tile.image = 257u;
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) &&
        px[ctr + 2] > 200 && px[ctr + 1] < 40 && px[ctr + 0] < 40;
    tile.image = UI_MAX_IMAGES;
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) &&
        px[ctr + 1] > 200 && px[ctr + 2] < 40 && px[ctr + 0] < 40;
    ui_metal_release_image(m, 257u);
    ui_metal_release_image(m, UI_MAX_IMAGES);
    ui_metal_release_image(m, UI_MAX_IMAGES + 1u);
    tile.image = 257u;
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) && px[ctr + 3] == 0;
    tile.image = UI_MAX_IMAGES;
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &tile, 1, false, 0);
    ok = ok && ui_metal_read_pixels(m, px, sizeof(px)) == sizeof(px) && px[ctr + 3] == 0 &&
        ui_metal_dropped_frames(m) == 0;

    ui_metal_set_post_pass(m, NULL, NULL);
    ui_metal_destroy(m);
    return ok;
}

// At fractional scale (2.5x), odd integer pt coordinates land on exact
// pixel centers (199.0 * 2.5 = 497.5). A clipped tall quad/glyph and a sharp overlay/gradient
// starting at the same y must agree on clip & rect coverage with no 1-device-pixel leak or
// double-blended seam, including heights where center +/- half rounds away from y in float32.
static bool verify_fractional_scale_clip_seam(void) {
    const uint32_t dims[2][2] = { { 1024u, 656u }, { 1025u, 657u } };
    const float scale = 2.5f;
    const uint32_t odd_ys[] = { 1u, 3u, 5u, 19u, 101u, 199u, 201u, 303u };
    const size_t odd_n = sizeof(odd_ys) / sizeof(odd_ys[0]);
    bool ok = true;

    for (size_t di = 0; di < 2u && ok; di++) {
        uint32_t w_pt = dims[di][0], h_pt = dims[di][1];
        uint32_t pw = (uint32_t)llround((double)w_pt * (double)scale);
        uint32_t ph = (uint32_t)llround((double)h_pt * (double)scale);
        UiMetal *m = ui_metal_create(NULL, w_pt, h_pt, scale, true);
        if (!m) return false;
        size_t nbytes = (size_t)pw * ph * 4u;
        uint8_t *px = malloc(nbytes);
        if (!px) { ui_metal_destroy(m); return false; }

        // Case 1: clipped tall white quad covered by a sharp black overlay (h=11.4f on the left)
        // and an opaque-top vertical gradient (h=11.52f on the right) across odd-pt seams, with
        // an uncovered white control at x=4 pt (10 px) proving the underlying quad actually drew.
        for (size_t yi = 0; yi < odd_n && ok; yi++) {
            float yf = (float)odd_ys[yi];
            uint32_t py = (odd_ys[yi] * 5u) / 2u;
            QuadInst qs[4];
            memset(qs, 0, sizeof(qs));
            qs[0] = quad(0.0f, 0.0f, (float)w_pt, (float)h_pt, 0.0f, 0.0f, 0.0f);
            qs[0].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[1] = quad(0.0f, yf - 15.0f, 300.0f, 40.0f, 1.0f, 1.0f, 1.0f);
            qs[1].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[1].clip = (blood_f32x4){ 0.0f, yf, 300.0f, 300.0f };
            qs[2] = quad(12.0f, yf, 112.0f, 11.4f, 0.0f, 0.0f, 0.0f);
            qs[2].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[2].clip = (blood_f32x4){ 12.0f, yf, 112.0f, 300.0f };
            qs[3] = quad(124.0f, yf, 112.0f, 11.52f, 0.0f, 0.0f, 0.0f);
            qs[3].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[3].kind = 5u;
            qs[3].second_ink = (blood_f16x4){ 0, 0, 0, (_Float16)0.52f };
            qs[3].shadow = (blood_f16x4){ 1, 0, 0, 0 };
            qs[3].clip = (blood_f32x4){ 124.0f, yf, 112.0f, 300.0f };
            if (ui_metal_render(m, qs, 4, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) <= 0 ||
                ui_metal_read_pixels(m, px, nbytes) != nbytes) {
                ok = false;
                break;
            }
            const uint8_t *ctrl = px + ((size_t)(py + 2u) * pw + 10u) * 4u;
            if (ctrl[0] < 240u || ctrl[1] < 240u || ctrl[2] < 240u) {
                fprintf(stderr, "frac_clip case1 dim=%ux%u y=%u missing white ctrl: %u,%u,%u\n",
                        w_pt, h_pt, odd_ys[yi], ctrl[0], ctrl[1], ctrl[2]);
                ok = false;
                break;
            }
            for (uint32_t x = 40u; x < 560u; x++) {
                const uint8_t *p = px + ((size_t)py * pw + x) * 4u;
                if (p[0] > 4u || p[1] > 4u || p[2] > 4u) {
                    fprintf(stderr, "frac_clip case1 dim=%ux%u y=%u (%u,%u): bgra=%u,%u,%u,%u\n",
                            w_pt, h_pt, odd_ys[yi], x, py, p[0], p[1], p[2], p[3]);
                    ok = false;
                    break;
                }
            }
            // On rounded 1025x657, py sits strictly above yf; also confirm py+1 under opaque qs[2].
            if (ok && di == 1u) {
                for (uint32_t x = 40u; x < 280u; x++) {
                    const uint8_t *p = px + ((size_t)(py + 1u) * pw + x) * 4u;
                    if (p[0] > 4u || p[1] > 4u || p[2] > 4u) {
                        fprintf(stderr, "frac_clip case1b dim=%ux%u y=%u (%u,%u): bgra=%u,%u,%u,%u\n",
                                w_pt, h_pt, odd_ys[yi], x, py + 1u, p[0], p[1], p[2], p[3]);
                        ok = false;
                        break;
                    }
                }
            }
        }

        // Case 2: adjacent half-alpha sharp quads [187, 199) red and [199, 211) green.
        // Half-open [y0, y1) gives pure red at y=496 and pure green at y=497 (lower quad owns
        // exact 199.0 pt) with zero gap and zero double-blending across both viewports.
        if (ok) {
            QuadInst qs[3];
            memset(qs, 0, sizeof(qs));
            qs[0] = quad(0.0f, 0.0f, (float)w_pt, (float)h_pt, 0.0f, 0.0f, 0.0f);
            qs[0].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[1] = quad(0.0f, 187.0f, 256.0f, 12.0f, 0.0f, 0.0f, 0.0f);
            qs[1].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[1].fill = (blood_f16x4){ (_Float16)0.5f, 0, 0, (_Float16)0.5f };
            qs[2] = quad(0.0f, 199.0f, 256.0f, 12.0f, 0.0f, 0.0f, 0.0f);
            qs[2].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[2].fill = (blood_f16x4){ 0, (_Float16)0.5f, 0, (_Float16)0.5f };
            if (ui_metal_render(m, qs, 3, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) <= 0 ||
                ui_metal_read_pixels(m, px, nbytes) != nbytes) {
                ok = false;
            } else {
                uint8_t ref_r = px[(485u * pw + 100u) * 4u + 2u];
                for (uint32_t y = 495u; y <= 500u && ok; y++) {
                    for (uint32_t x = 8u; x < 632u; x += 4u) {
                        const uint8_t *p = px + ((size_t)y * pw + x) * 4u;
                        bool pure_r = abs((int)p[2] - (int)ref_r) <= 2 && p[1] == 0u;
                        bool pure_g = abs((int)p[1] - (int)ref_r) <= 2 && p[2] == 0u;
                        if (ref_r < 100u || (!pure_r && !pure_g)) {
                            fprintf(stderr, "frac_clip case2 dim=%ux%u (%u,%u): r=%u g=%u ref=%u\n",
                                    w_pt, h_pt, x, y, p[2], p[1], ref_r);
                            ok = false;
                            break;
                        }
                    }
                }
                if (ok && di == 0u) {
                    const uint8_t *above = px + (496u * pw + 100u) * 4u;
                    const uint8_t *on = px + (497u * pw + 100u) * 4u;
                    if (!(above[2] >= 100u && above[1] == 0u && on[1] >= 100u && on[2] == 0u)) {
                        fprintf(stderr, "frac_clip case2 owner: 496=(%u,%u) 497=(%u,%u)\n",
                                above[2], above[1], on[2], on[1]);
                        ok = false;
                    }
                }
            }
        }

        // Case 3 (exact viewport): half-open lower AND upper bounds for inline clip_reject
        // (bottom y1=199.0, right x1=101.0 -> px=252) and indexed TextRun clip_coverage.
        if (ok && di == 0u) {
            QuadInst qs[2];
            memset(qs, 0, sizeof(qs));
            qs[0] = quad(0.0f, 0.0f, (float)w_pt, (float)h_pt, 0.0f, 0.0f, 0.0f);
            qs[0].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[1] = quad(0.0f, 180.0f, 150.0f, 40.0f, 1.0f, 1.0f, 1.0f);
            qs[1].radii = (blood_f16x4){ 0, 0, 0, 0 };
            qs[1].clip = (blood_f32x4){ 0.0f, 180.0f, 101.0f, 19.0f }; // [0, 101) x [180, 199)
            const uint8_t txt[] = "MMMMMMMM";
            TextRun trs[2];
            // Upper-bound clip_coverage: [120, 300) x [180, 199) -> row 496 inked, row 497 empty.
            trs[0] = run(124.0f, 190.0f, 160.0f, 24.0f, 0u, (uint32_t)(sizeof(txt) - 1u), 16u, 0u);
            trs[0].clip = (blood_f32x4){ 120.0f, 180.0f, 180.0f, 19.0f };
            // Lower-bound clip_coverage: [320, 500) x [199, 599) -> row 496 empty, row 497 inked.
            trs[1] = run(324.0f, 190.0f, 160.0f, 24.0f, 0u, (uint32_t)(sizeof(txt) - 1u), 16u, 0u);
            trs[1].clip = (blood_f32x4){ 320.0f, 199.0f, 180.0f, 400.0f };
            if (ui_metal_render(m, qs, 2, trs, 2, txt, sizeof(txt) - 1u, NULL, 0, NULL, 0, false, 0) <= 0 ||
                ui_metal_read_pixels(m, px, nbytes) != nbytes) {
                ok = false;
            } else {
                uint8_t q_in = px[(496u * pw + 251u) * 4u + 2u];
                uint8_t q_bot = px[(497u * pw + 251u) * 4u + 2u];
                uint8_t q_right = px[(496u * pw + 252u) * 4u + 2u];
                uint8_t tu_in = 0u, tu_out = 0u, tl_out = 0u, tl_in = 0u;
                for (uint32_t x = 305u; x < 740u; x++) {
                    if (px[(496u * pw + x) * 4u + 2u] > tu_in) tu_in = px[(496u * pw + x) * 4u + 2u];
                    if (px[(497u * pw + x) * 4u + 2u] > tu_out) tu_out = px[(497u * pw + x) * 4u + 2u];
                }
                for (uint32_t x = 805u; x < 1240u; x++) {
                    if (px[(496u * pw + x) * 4u + 2u] > tl_out) tl_out = px[(496u * pw + x) * 4u + 2u];
                    if (px[(497u * pw + x) * 4u + 2u] > tl_in) tl_in = px[(497u * pw + x) * 4u + 2u];
                }
                if (q_in < 240u || q_bot != 0u || q_right != 0u ||
                    tu_in < 200u || tu_out != 0u || tl_out != 0u || tl_in < 200u) {
                    fprintf(stderr, "frac_clip case3: q=(%u,%u,%u) tu=(%u,%u) tl=(%u,%u)\n",
                            q_in, q_bot, q_right, tu_in, tu_out, tl_out, tl_in);
                    ok = false;
                }
            }
        }

        free(px);
        ui_metal_destroy(m);
    }

    // Case 4: mismatched render-target pixel dimensions (simulating live sync_metal_scale where
    // panel drawableSize is 2 * round(602 * 1.25) = 1506 while round(602 * 2.5) = 1505) and
    // double-vs-float rounding (95 * 0.9f -> 85 in double vs 86 in float32). Rightmost column must
    // stay filled with no 1px clear slit.
    if (ok) {
        const struct { uint32_t w, h, ow, oh; float sc; } cases[2] = {
            { 602u, 128u, 1506u, 320u, 2.5f },
            { 95u,  32u,  0u,    0u,   0.9f },
        };
        for (size_t ci = 0; ci < 2u && ok; ci++) {
            UiMetal *m = ui_metal_create(NULL, cases[ci].w, cases[ci].h, cases[ci].sc, true);
            if (!m) { ok = false; break; }
            if (cases[ci].ow > 0u) ui_metal_test_set_offscreen_size(m, cases[ci].ow, cases[ci].oh);
            uint32_t pw = cases[ci].ow > 0u ? cases[ci].ow : (uint32_t)llround((double)cases[ci].w * (double)cases[ci].sc);
            uint32_t ph = cases[ci].oh > 0u ? cases[ci].oh : (uint32_t)llround((double)cases[ci].h * (double)cases[ci].sc);
            if (ui_metal_read_pixels(m, NULL, 0) != (((uint64_t)pw << 32) | (uint64_t)ph)) { ok = false; ui_metal_destroy(m); break; }
            size_t nb = (size_t)pw * ph * 4u;
            uint8_t *px = malloc(nb);
            QuadInst q = quad(0.0f, 0.0f, (float)cases[ci].w, (float)cases[ci].h, 1.0f, 1.0f, 1.0f);
            q.radii = (blood_f16x4){ 0, 0, 0, 0 };
            q.clip = (blood_f32x4){ 0.0f, 0.0f, (float)cases[ci].w, (float)cases[ci].h };
            if (!px || ui_metal_render(m, &q, 1, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) <= 0 ||
                ui_metal_read_pixels(m, px, nb) != nb) {
                ok = false;
            } else {
                const uint8_t *edge = px + ((size_t)(ph / 2u) * pw + (pw - 1u)) * 4u;
                const uint8_t *bot = px + ((size_t)(ph - 1u) * pw + (pw / 2u)) * 4u;
                if (edge[2] < 245u || bot[2] < 245u) {
                    fprintf(stderr, "frac_clip case4[%zu] w=%u pw=%u: right=%u bot=%u\n",
                            ci, cases[ci].w, pw, edge[2], bot[2]);
                    ok = false;
                }
                if (ok && ci == 1u) {
                    // Distinguish target_px=85 (x=84 -> 94.44 pt) from float32 round=86 (93.34 pt).
                    QuadInst qs2[2];
                    memset(qs2, 0, sizeof(qs2));
                    qs2[0] = quad(0.0f, 0.0f, 95.0f, 32.0f, 0.0f, 0.0f, 0.0f);
                    qs2[0].radii = (blood_f16x4){ 0, 0, 0, 0 };
                    qs2[1] = quad(0.0f, 0.0f, 95.0f, 32.0f, 1.0f, 1.0f, 1.0f);
                    qs2[1].radii = (blood_f16x4){ 0, 0, 0, 0 };
                    qs2[1].clip = (blood_f32x4){ 0.0f, 0.0f, 94.0f, 32.0f };
                    if (ui_metal_render(m, qs2, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) <= 0 ||
                        ui_metal_read_pixels(m, px, nb) != nb) {
                        ok = false;
                    } else {
                        uint8_t c83 = px[((size_t)(ph / 2u) * pw + 83u) * 4u + 2u];
                        uint8_t c84 = px[((size_t)(ph / 2u) * pw + 84u) * 4u + 2u];
                        if (pw != 85u || c83 < 245u || c84 != 0u) {
                            fprintf(stderr, "frac_clip case4[1] clip94 pw=%u c83=%u c84=%u\n", pw, c83, c84);
                            ok = false;
                        }
                    }
                }
            }
            free(px);
            ui_metal_destroy(m);
        }
    }
    return ok;
}
static bool expect_direct_atlas_device(void) {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    return dev && dev.hasUnifiedMemory && [dev supportsFamily:MTLGPUFamilyApple1];
}

static bool verify_glyph_atlas_clear_mode(bool force_staged) {
    UiMetal *m = ui_metal_create(NULL, 64, 32, 1.0f, true);
    if (!m) return false;
    if (force_staged) ui_metal_test_set_force_staged_atlas(m, true);
    bool direct = ui_metal_test_uses_direct_atlas(m);
    bool want_direct = force_staged ? false : expect_direct_atlas_device();
    uint32_t usage = 0u, storage = 0u;
    bool needs_clear = true;
    uint64_t nz = 1uLL;
    bool ok = (direct == want_direct) &&
              ui_metal_test_atlas_size(m) == 0u &&
              ui_metal_test_color_atlas_size(m) == 0u &&
              !ui_metal_test_atlas_state(m, &usage, &storage, &needs_clear, &nz);

    TextRun tr;
    memset(&tr, 0, sizeof(tr));
    tr.rect = (blood_f32x4){ 2.0f, 2.0f, 60.0f, 28.0f };
    tr.size_milli = 13u * 64u;
    tr.rgba[0] = tr.rgba[1] = tr.rgba[2] = tr.rgba[3] = 255u;

    // First text frame with no rasterized glyphs still clears the newly created atlas.
    tr.byte_len = 1u;
    ok = ok && ui_metal_render(m, NULL, 0, &tr, 1, (const uint8_t *)" ", 1, NULL, 0, NULL, 0, false, 0) > 0;
    const uint32_t want_usage = (uint32_t)(direct
        ? MTLTextureUsageShaderRead
        : (MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget));
    const uint32_t want_storage = (uint32_t)(direct ? MTLStorageModeShared : MTLStorageModePrivate);
    ok = ok && ui_metal_test_atlas_state(m, &usage, &storage, &needs_clear, &nz) &&
         (direct ? (usage == want_usage) : ((usage & want_usage) == want_usage)) &&
         storage == want_storage &&
         ui_metal_test_atlas_size(m) == 512u &&
         ui_metal_test_color_atlas_size(m) == 0u &&
         !needs_clear && nz == 0uLL;

    // Populate mono and color atlas texels, then trigger an atlas reset via backing-scale change.
    tr.byte_len = 9u;
    const uint8_t hello_em[] = "Hello\xF0\x9F\x98\x80";
    ok = ok && ui_metal_render(m, NULL, 0, &tr, 1, hello_em, 9, NULL, 0, NULL, 0, false, 0) > 0;
    ok = ok && ui_metal_test_atlas_size(m) == 512u &&
         ui_metal_test_color_atlas_size(m) == 256u &&
         ui_metal_test_atlas_state(m, NULL, NULL, &needs_clear, &nz) && !needs_clear && nz > 0uLL;

    ui_metal_resize(m, 64, 32, 2.0f);
    ok = ok && ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) > 0;
    ok = ok && ui_metal_test_atlas_state(m, NULL, NULL, &needs_clear, &nz) && !needs_clear && nz == 0uLL;

    // Re-populating after reset works without drops.
    tr.byte_len = 2u;
    ok = ok && ui_metal_render(m, NULL, 0, &tr, 1, (const uint8_t *)"Hi", 2, NULL, 0, NULL, 0, false, 0) > 0;
    ok = ok && ui_metal_test_atlas_state(m, NULL, NULL, &needs_clear, &nz) && !needs_clear && nz > 0uLL &&
         ui_metal_dropped_frames(m) == 0uLL;
    if (direct) {
        ok = ok && ui_metal_test_atlas_blit_encoders(m) == 0uLL &&
             ui_metal_test_atlas_stage_bytes(m) == 0uLL;
    } else {
        ok = ok && ui_metal_test_atlas_blit_encoders(m) >= 2uLL;
    }

    ui_metal_destroy(m);
    return ok;
}

@interface SmokeNilDrawableLayer : CAMetalLayer
@property (nonatomic, assign) BOOL allowDrawable;
@end

@implementation SmokeNilDrawableLayer
- (id<CAMetalDrawable>)nextDrawable {
    return self.allowDrawable ? [super nextDrawable] : nil;
}
@end

static uint32_t count_lit_bgra_rect(const uint8_t *px, uint32_t stride_w,
                                    uint32_t x0, uint32_t w, uint32_t h) {
    uint32_t n = 0u;
    for (uint32_t y = 0u; y < h; y++) {
        const uint8_t *row = px + ((size_t)y * stride_w + x0) * 4u;
        for (uint32_t x = 0u; x < w; x++) {
            if (row[x * 4u] > 64u || row[x * 4u + 1u] > 64u || row[x * 4u + 2u] > 64u) n++;
        }
    }
    return n;
}

// Exercises unified-memory direct icon atlas growth (256 -> 512 -> 1024 -> 2048, including saving
// a rasterized icon out of icon_raster_buf), the 256-icon per-frame cap, zero blit encoders /
// staging bytes, and dropped-frame invariants.
static bool verify_direct_atlas_grow_and_drop(void) {
    UiMetal *m = ui_metal_create(NULL, 128, 64, 2.0f, true);
    if (!m) return false;
    bool want_direct = expect_direct_atlas_device();
    if (ui_metal_test_uses_direct_atlas(m) != want_direct) {
        ui_metal_destroy(m);
        return false;
    }
    if (!want_direct) {
        ui_metal_destroy(m);
        return true;
    }
    const uint8_t sym[] = "star.fill";
    const uint32_t sym_len = (uint32_t)(sizeof(sym) - 1u);
    IconRun batch[20];
    bool ok = true;
    // 128x128 icons (4 px gutter) grow 256 -> 512 -> 1024 in batch 0 (20 icons), stay at 1024
    // in batch 1 (40 icons, all 7x7 = 49 fit via reclaimed strips), and grow to 2048 in batch 2.
    // In batch 2, keep icon 40 (uploaded earlier in the growth frame) alone in the left half.
    ok = ui_metal_test_icon_atlas_size(m) == 0u;
    const uint32_t want_sz[3] = { 1024u, 1024u, 2048u };
    for (uint32_t b = 0u; b < 3u && ok; b++) {
        memset(batch, 0, sizeof(batch));
        for (uint32_t i = 0u; i < 20u; i++) {
            uint32_t idx = b * 20u + i;
            float rx = (b == 2u && i > 0u) ? 64.0f : 0.0f;
            batch[i].rect = (blood_f32x4){ rx, 0.0f, 64.0f, 64.0f };
            batch[i].byte_len = sym_len;
            batch[i].size_milli = (uint16_t)((12u + idx) * 64u);
            batch[i].kind = UI_ICON_SYMBOL;
            batch[i].rgba[0] = batch[i].rgba[1] = batch[i].rgba[2] = batch[i].rgba[3] = 255u;
        }
        ok = ui_metal_render_frame(m, NULL, 0, NULL, 0, batch, 20u, NULL, 0, sym, sym_len,
                                   NULL, 0, NULL, 0, NULL, 0, 0.0f,
                                   UI_METAL_FRAME_OFFSCREEN) > 0u &&
             ui_metal_test_icon_atlas_size(m) == want_sz[b];
    }
    const uint32_t pw = 256u, ph = 128u;
    const size_t px_bytes = (size_t)pw * ph * 4u;
    uint8_t *px = calloc(px_bytes, 1u);
    ok = ok && px != NULL &&
         ui_metal_test_icon_atlas_size(m) == 2048u &&
         ui_metal_test_icon_uploads(m) == 60uLL &&
         ui_metal_test_atlas_blit_encoders(m) == 0uLL &&
         ui_metal_test_atlas_stage_bytes(m) == 0uLL &&
         ui_metal_read_pixels(m, px, px_bytes) == px_bytes &&
         count_lit_bgra_rect(px, pw, 0u, 128u, ph) > 50u;
    // Verify pre-grow icon 0 (copied from 256) and grow-triggering icons 1, 9, and 49 (saved
    // from icon_raster_buf) render from the grown 2048x2048 atlas with zero new uploads.
    const uint32_t probe_idx[4] = { 0u, 1u, 9u, 49u };
    for (int k = 0; k < 4 && ok; k++) {
        IconRun one = { 0 };
        one.rect = (blood_f32x4){ 0.0f, 0.0f, 64.0f, 64.0f };
        one.byte_len = sym_len;
        one.size_milli = (uint16_t)((12u + probe_idx[k]) * 64u);
        one.kind = UI_ICON_SYMBOL;
        one.rgba[0] = one.rgba[1] = one.rgba[2] = one.rgba[3] = 255u;
        ok = ui_metal_render_frame(m, NULL, 0, NULL, 0, &one, 1u, NULL, 0, sym, sym_len,
                                   NULL, 0, NULL, 0, NULL, 0, 0.0f,
                                   UI_METAL_FRAME_OFFSCREEN) > 0u &&
             ui_metal_read_pixels(m, px, px_bytes) == px_bytes &&
             count_lit_bgra_rect(px, pw, 0u, 128u, ph) > 50u &&
             ui_metal_test_icon_uploads(m) == 60uLL;
    }
    // Direct uploads still enforce the 256-icon per-frame cap on small icons under the byte cap.
    IconRun small[257];
    memset(small, 0, sizeof(small));
    for (uint32_t i = 0u; i < 257u; i++) {
        small[i].rect = (blood_f32x4){ 0.0f, 0.0f, 8.0f, 8.0f };
        small[i].byte_len = sym_len;
        small[i].size_milli = (uint16_t)(512u + i);
        small[i].kind = UI_ICON_SYMBOL;
        small[i].rgba[0] = small[i].rgba[1] = small[i].rgba[2] = small[i].rgba[3] = 255u;
    }
    ok = ok && ui_metal_render_frame(m, NULL, 0, NULL, 0, small, 257u, NULL, 0, sym, sym_len,
                                     NULL, 0, NULL, 0, NULL, 0, 0.0f,
                                     UI_METAL_FRAME_OFFSCREEN) > 0u &&
         ui_metal_test_icon_uploads(m) == 60uLL + 256uLL &&
         ui_metal_render_frame(m, NULL, 0, NULL, 0, small, 257u, NULL, 0, sym, sym_len,
                               NULL, 0, NULL, 0, NULL, 0, 0.0f,
                               UI_METAL_FRAME_OFFSCREEN) > 0u &&
         ui_metal_test_icon_uploads(m) == 60uLL + 257uLL &&
         ui_metal_test_atlas_blit_encoders(m) == 0uLL;
    free(px);
    ui_metal_destroy(m);

    // Direct dropped frame keeps already-written glyphs without re-uploading, and a dropped frame
    // that grows the icon atlas invalidates last_frame so stale 1024-scale UVs cannot replay.
    SmokeNilDrawableLayer *layer = [SmokeNilDrawableLayer layer];
    UiMetal *md = ui_metal_create((__bridge void *)layer, 64, 64, 2.0f, false);
    if (!md) return false;
    TextRun tr = { 0 };
    tr.rect = (blood_f32x4){ 2.0f, 2.0f, 60.0f, 28.0f };
    tr.size_milli = 14u * 64u;
    tr.byte_len = 2u;
    tr.rgba[0] = tr.rgba[1] = tr.rgba[2] = tr.rgba[3] = 255u;
    ok = ok && ui_metal_render_frame(md, NULL, 0, NULL, 0, NULL, 0, &tr, 1u,
                                     (const uint8_t *)"Hi", 2u, NULL, 0, NULL, 0, NULL, 0,
                                     0.0f, 0u) == 0u;
    uint64_t up_after_drop = ui_metal_test_glyph_uploads(md);
    layer.allowDrawable = YES;
    ok = ok && up_after_drop == 2uLL &&
         ui_metal_render_frame(md, NULL, 0, NULL, 0, NULL, 0, &tr, 1u,
                               (const uint8_t *)"Hi", 2u, NULL, 0, NULL, 0, NULL, 0,
                               0.0f, 0u) > 0u &&
         ui_metal_test_glyph_uploads(md) == up_after_drop &&
         ui_metal_test_last_frame_valid(md);
    for (uint32_t b = 0u; b < 3u && ok; b++) {
        memset(batch, 0, sizeof(batch));
        for (uint32_t i = 0u; i < 20u; i++) {
            uint32_t idx = b * 20u + i;
            batch[i].rect = (blood_f32x4){ 0.0f, 0.0f, 64.0f, 64.0f };
            batch[i].byte_len = sym_len;
            batch[i].size_milli = (uint16_t)((12u + idx) * 64u);
            batch[i].kind = UI_ICON_SYMBOL;
            batch[i].rgba[0] = batch[i].rgba[1] = batch[i].rgba[2] = batch[i].rgba[3] = 255u;
        }
        if (b == 2u) layer.allowDrawable = NO;
        uint64_t r = ui_metal_render_frame(md, NULL, 0, NULL, 0, batch, 20u, NULL, 0, sym, sym_len,
                                           NULL, 0, NULL, 0, NULL, 0, 0.0f, 0u);
        ok = (b == 2u) ? (r == 0u) : (r > 0u);
    }
    ok = ok && ui_metal_test_icon_atlas_size(md) == 2048u &&
         !ui_metal_test_last_frame_valid(md) &&
         ui_metal_test_immediate_wake_needed(md) &&
         ui_metal_test_atlas_blit_encoders(md) == 0uLL &&
         ui_metal_test_atlas_stage_bytes(md) == 0uLL;
    ui_metal_destroy(md);
    return ok;
}

static bool bgra_rect_equal(const uint8_t *a, const uint8_t *b, uint32_t stride_w,
                            uint32_t x0, uint32_t w, uint32_t h) {
    for (uint32_t y = 0u; y < h; y++) {
        size_t off = ((size_t)y * stride_w + x0) * 4u;
        if (memcmp(a + off, b + off, (size_t)w * 4u) != 0) return false;
    }
    return true;
}

// Covers single-frame multi-step growth for mono (512 -> 1024 -> 2048), color (256 -> 512 -> 1024),
// and icon (256 -> 512 -> 1024) atlases, exact same-frame pre-grow UV rescaling, zero re-upload,
// oversized dedicated glyphs leaving the initial atlas small, and dropped-frame invalidation.
static bool verify_atlas_growth_mode(bool force_staged) {
    UiMetal *m = ui_metal_create(NULL, 128, 128, 2.0f, true);
    if (!m) return false;
    if (force_staged) ui_metal_test_set_force_staged_atlas(m, true);
    bool direct = ui_metal_test_uses_direct_atlas(m);
    const uint32_t pw = 256u, ph = 256u;
    const size_t px_bytes = (size_t)pw * ph * 4u;
    uint8_t *ref_px = calloc(px_bytes, 1u);
    uint8_t *got_px = calloc(px_bytes, 1u);
    bool ok = ref_px && got_px;

    // Frame 1: one mono glyph + one color emoji in the left half; verify initial sizes (512, 256).
    const uint8_t text[] =
        "MABCDEFGHJKLMNPQRSTUVWXYZ"
        "\xF0\x9F\x98\x80\xF0\x9F\x98\x81\xF0\x9F\x98\x82\xF0\x9F\x98\x83"
        "\xF0\x9F\x98\x84\xF0\x9F\x98\x85\xF0\x9F\x98\x86\xF0\x9F\x98\x87";
    const uint32_t text_len = (uint32_t)(sizeof(text) - 1u);
    const uint32_t em_off = 25u;
    TextRun runs[2 + 12 + 6];
    memset(runs, 0, sizeof(runs));
    runs[0].rect = (blood_f32x4){ 2.0f, 2.0f, 60.0f, 60.0f };
    runs[0].clip = (blood_f32x4){ 0.0f, 0.0f, 64.0f, 64.0f };
    runs[0].byte_off = 0u; runs[0].byte_len = 1u; runs[0].size_milli = 40u * 64u;
    runs[0].rgba[0] = runs[0].rgba[1] = runs[0].rgba[2] = runs[0].rgba[3] = 255u;
    runs[1] = runs[0];
    runs[1].rect = (blood_f32x4){ 2.0f, 66.0f, 60.0f, 60.0f };
    runs[1].clip = (blood_f32x4){ 0.0f, 64.0f, 64.0f, 64.0f };
    runs[1].byte_off = em_off; runs[1].byte_len = 4u; runs[1].size_milli = 32u * 64u;

    // An oversized glyph (> 124 px) uses a dedicated texture and must not grow the 512 atlas.
    TextRun big = runs[0];
    big.size_milli = 160u * 64u;
    ok = ok && ui_metal_render(m, NULL, 0, &big, 1, text, text_len,
                               NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_large_glyph_count(m) == 1u &&
         ui_metal_test_atlas_size(m) == 512u &&
         ui_metal_test_color_atlas_size(m) == 0u;

    ok = ok && ui_metal_render(m, NULL, 0, runs, 2, text, text_len,
                               NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_atlas_size(m) == 512u &&
         ui_metal_test_color_atlas_size(m) == 256u &&
         ui_metal_read_pixels(m, ref_px, px_bytes) == px_bytes &&
         count_lit_bgra_rect(ref_px, pw, 0u, 128u, 128u) > 50u &&
         count_lit_bgra_rect(ref_px + (size_t)128u * pw * 4u, pw, 0u, 128u, 128u) > 50u;

    // Frame 2: emit runs[0..1] first (left half), then force 512 -> 1024 -> 2048 (mono) and
    // 256 -> 512 -> 1024 (color) in the same frame, clipped strictly to the right half.
    for (uint32_t i = 0u; i < 12u; i++) {
        TextRun *r = &runs[2u + i];
        *r = runs[0];
        r->rect = (blood_f32x4){ 64.0f, 0.0f, 2000.0f, 80.0f };
        r->clip = (blood_f32x4){ 64.0f, 0.0f, 64.0f, 128.0f };
        r->byte_off = 1u; r->byte_len = 24u;
        r->size_milli = (uint16_t)((46u + i) * 64u);
    }
    for (uint32_t i = 0u; i < 6u; i++) {
        TextRun *r = &runs[14u + i];
        *r = runs[1];
        r->rect = (blood_f32x4){ 64.0f, 64.0f, 2000.0f, 80.0f };
        r->clip = (blood_f32x4){ 64.0f, 0.0f, 64.0f, 128.0f };
        r->byte_off = em_off; r->byte_len = 32u;
        r->size_milli = (uint16_t)((42u + i) * 64u);
    }
    ok = ok && ui_metal_render(m, NULL, 0, runs, 20, text, text_len,
                               NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_atlas_size(m) == 2048u &&
         ui_metal_test_color_atlas_size(m) == 1024u &&
         ui_metal_read_pixels(m, got_px, px_bytes) == px_bytes &&
         bgra_rect_equal(ref_px, got_px, pw, 0u, 128u, ph);

    // Frame 3: probe both early (placed inside the old 512/256 quadrant during Frame 2, catching
    // a misordered prev-atlas copy) and late post-grow mono/color glyphs with zero new uploads.
    uint64_t up_after = ui_metal_test_glyph_uploads(m);
    const uint16_t mono_pt[2] = { 46u, 57u };
    const uint16_t col_pt[2] = { 42u, 47u };
    for (int k = 0; k < 2 && ok; k++) {
        TextRun probe[2] = { runs[0], runs[1] };
        probe[0].byte_off = 1u; probe[0].size_milli = (uint16_t)(mono_pt[k] * 64u);
        probe[1].byte_off = em_off; probe[1].size_milli = (uint16_t)(col_pt[k] * 64u);
        ok = ui_metal_render(m, NULL, 0, probe, 2, text, text_len,
                             NULL, 0, NULL, 0, false, 0) > 0 &&
             ui_metal_test_glyph_uploads(m) == up_after &&
             ui_metal_read_pixels(m, got_px, px_bytes) == px_bytes &&
             count_lit_bgra_rect(got_px, pw, 0u, 128u, 128u) > 50u &&
             count_lit_bgra_rect(got_px + (size_t)128u * pw * 4u, pw, 0u, 128u, 128u) > 50u;
    }

    // Icon atlas: 1 icon stays at 256, then 20 icons multi-grow 256 -> 512 -> 1024 in one frame
    // while keeping icon 0 in the left half pixel-identical and cached.
    const uint8_t sym[] = "star.fill";
    const uint32_t sym_len = (uint32_t)(sizeof(sym) - 1u);
    IconRun ics[20];
    memset(ics, 0, sizeof(ics));
    for (uint32_t i = 0u; i < 20u; i++) {
        ics[i].rect = (blood_f32x4){ i == 0u ? 0.0f : 64.0f, 0.0f, 64.0f, 64.0f };
        ics[i].byte_len = sym_len;
        ics[i].size_milli = (uint16_t)((16u + i) * 64u);
        ics[i].kind = UI_ICON_SYMBOL;
        ics[i].rgba[0] = ics[i].rgba[1] = ics[i].rgba[2] = ics[i].rgba[3] = 255u;
    }
    ok = ok && ui_metal_render_frame(m, NULL, 0, NULL, 0, ics, 1u, NULL, 0, sym, sym_len,
                                     NULL, 0, NULL, 0, NULL, 0, 0.0f,
                                     UI_METAL_FRAME_OFFSCREEN) > 0u &&
         ui_metal_test_icon_atlas_size(m) == 256u &&
         ui_metal_read_pixels(m, ref_px, px_bytes) == px_bytes &&
         count_lit_bgra_rect(ref_px, pw, 0u, 128u, 128u) > 50u;
    ok = ok && ui_metal_render_frame(m, NULL, 0, NULL, 0, ics, 20u, NULL, 0, sym, sym_len,
                                     NULL, 0, NULL, 0, NULL, 0, 0.0f,
                                     UI_METAL_FRAME_OFFSCREEN) > 0u &&
         ui_metal_test_icon_atlas_size(m) == 1024u &&
         ui_metal_test_icon_uploads(m) == 20uLL &&
         ui_metal_read_pixels(m, got_px, px_bytes) == px_bytes &&
         bgra_rect_equal(ref_px, got_px, pw, 0u, 128u, 128u);
    if (direct) {
        ok = ok && ui_metal_test_atlas_blit_encoders(m) == 0uLL &&
             ui_metal_test_atlas_stage_bytes(m) == 0uLL;
    } else {
        ok = ok && ui_metal_test_atlas_blit_encoders(m) >= 2uLL;
    }
    if (!ok) {
        fprintf(stderr, "atlas_growth failed (staged=%d): mono=%u color=%u icon=%u blits=%llu\n",
                force_staged ? 1 : 0, ui_metal_test_atlas_size(m),
                ui_metal_test_color_atlas_size(m), ui_metal_test_icon_atlas_size(m),
                (unsigned long long)ui_metal_test_atlas_blit_encoders(m));
    }
    ui_metal_destroy(m);

    // First-frame grow (staged: atlas_needs_clear already true, no stale prev copy) and
    // dropped-frame glyph-atlas grow invalidating last_frame and arming an immediate wake.
    SmokeNilDrawableLayer *layer = [SmokeNilDrawableLayer layer];
    layer.allowDrawable = YES;
    UiMetal *md = ui_metal_create((__bridge void *)layer, 128, 128, 2.0f, false);
    if (md) {
        if (force_staged) ui_metal_test_set_force_staged_atlas(md, true);
        bool r0 = ui_metal_render_frame(md, NULL, 0, NULL, 0, NULL, 0, runs, 2u, text, text_len,
                                        NULL, 0, NULL, 0, NULL, 0, 0.0f, 0u) > 0u;
        layer.allowDrawable = NO;
        bool r1 = ui_metal_render_frame(md, NULL, 0, NULL, 0, NULL, 0, runs, 20u, text, text_len,
                                        NULL, 0, NULL, 0, NULL, 0, 0.0f, 0u) == 0u;
        ok = ok && r0 && r1 &&
             ui_metal_test_atlas_size(md) == 2048u &&
             ui_metal_test_color_atlas_size(md) == 1024u &&
             !ui_metal_test_last_frame_valid(md) &&
             ui_metal_test_immediate_wake_needed(md);
        layer.allowDrawable = YES;
        ok = ok && ui_metal_render_frame(md, NULL, 0, NULL, 0, NULL, 0, runs, 2u, text, text_len,
                                         NULL, 0, NULL, 0, NULL, 0, 0.0f, 0u) > 0u &&
             ui_metal_test_last_frame_valid(md);
        ui_metal_destroy(md);
    } else {
        ok = false;
    }

    UiMetal *mf = ui_metal_create(NULL, 128, 128, 2.0f, true);
    if (mf) {
        if (force_staged) ui_metal_test_set_force_staged_atlas(mf, true);
        ok = ok && ui_metal_render(mf, NULL, 0, runs, 20, text, text_len,
                                   NULL, 0, NULL, 0, false, 0) > 0 &&
             ui_metal_test_atlas_size(mf) == 2048u &&
             ui_metal_test_color_atlas_size(mf) == 1024u &&
             ui_metal_read_pixels(mf, got_px, px_bytes) == px_bytes &&
             count_lit_bgra_rect(got_px, pw, 0u, 128u, 128u) > 50u &&
             count_lit_bgra_rect(got_px + (size_t)128u * pw * 4u, pw, 0u, 128u, 128u) > 50u;
        ui_metal_destroy(mf);
    } else {
        ok = false;
    }

    free(ref_px);
    free(got_px);
    return ok;
}

static bool verify_glyph_atlas_clear(void) {
    return verify_glyph_atlas_clear_mode(false) &&
           verify_glyph_atlas_clear_mode(true) &&
           verify_direct_atlas_grow_and_drop() &&
           verify_atlas_growth_mode(false) &&
           verify_atlas_growth_mode(true);
}

typedef struct {
    atomic_int count;
    __unsafe_unretained dispatch_semaphore_t sem;
} GlyphBudgetWakeProbe;

static void glyph_budget_wake_cb(void *ctx) {
    GlyphBudgetWakeProbe *probe = (GlyphBudgetWakeProbe *)ctx;
    atomic_fetch_add_explicit(&probe->count, 1, memory_order_acq_rel);
    if (probe->sem) dispatch_semaphore_signal(probe->sem);
}

static void promote_ready_post_pass(void *ctx, void *mtl_device, void *mtl_cmd_buf,
                                    void *mtl_target_tex, uint32_t w_pt, uint32_t h_pt, float scale) {
    (void)mtl_device; (void)mtl_cmd_buf; (void)mtl_target_tex; (void)w_pt; (void)h_pt; (void)scale;
    ui_metal_test_queue_ready_icon((UiMetal *)ctx, 99u, false);
    (void)ui_metal_test_promote_ready_icon((UiMetal *)ctx, 99u);
}

static bool verify_glyph_budget_and_atlas_wake(void) {
    bool ok = true;

    // 1-2. Non-overflow resets do not stamp last_atlas_reset_ns; overflow resets do.
    UiMetal *m = ui_metal_create(NULL, 64, 32, 1.0f, true);
    if (!m) return false;
    TextRun tr;
    memset(&tr, 0, sizeof(tr));
    tr.rect = (blood_f32x4){ 2.0f, 2.0f, 60.0f, 28.0f };
    tr.size_milli = 13u * 64u;
    tr.rgba[0] = tr.rgba[1] = tr.rgba[2] = tr.rgba[3] = 255u;
    tr.byte_len = 2u;
    const uint8_t hi[] = "Hi";
    ok = ok && ui_metal_render(m, NULL, 0, &tr, 1, hi, 2, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_last_atlas_reset_ns(m) == 0uLL;
    ui_metal_resize(m, 64, 32, 2.0f);
    ok = ok && ui_metal_render(m, NULL, 0, &tr, 1, hi, 2, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_last_atlas_reset_ns(m) == 0uLL;
    ui_metal_test_mark_atlas_overflow(m);
    ok = ok && ui_metal_render(m, NULL, 0, &tr, 1, hi, 2, NULL, 0, NULL, 0, false, 0) > 0 &&
         ui_metal_test_last_atlas_reset_ns(m) != 0uLL;

    // 3. Cold-glyph budget is gated on a live icon-ready callback; combined OTHER+OVERFLOW never stamps cooldown.
    ok = ok && !ui_metal_test_budget_active_for_live(m);
    {
        UiMetal *mc = ui_metal_create(NULL, 64, 32, 1.0f, true);
        if (!mc) { ui_metal_destroy(m); return false; }
        __attribute__((objc_precise_lifetime)) dispatch_semaphore_t cbsem = dispatch_semaphore_create(0);
        GlyphBudgetWakeProbe cbprobe;
        atomic_init(&cbprobe.count, 0);
        cbprobe.sem = cbsem;
        bool gate_ok = !ui_metal_test_budget_active_for_live(mc);
        ui_metal_set_icon_ready_cb(mc, glyph_budget_wake_cb, &cbprobe);
        gate_ok = gate_ok && ui_metal_test_budget_active_for_live(mc);
        ui_metal_set_icon_ready_cb(mc, NULL, NULL);
        gate_ok = gate_ok && !ui_metal_test_budget_active_for_live(mc);
        ui_metal_test_mark_atlas_overflow(mc);
        ui_metal_test_mark_atlas_other(mc);
        bool combined_ok = ui_metal_render(mc, NULL, 0, &tr, 1, hi, 2, NULL, 0, NULL, 0, false, 0) > 0 &&
                           ui_metal_test_last_atlas_reset_ns(mc) == 0uLL;
        ok = ok && gate_ok && combined_ok;
        if (!(gate_ok && combined_ok)) {
            fprintf(stderr, "glyph_budget failed: gate=%d combined=%d reset_ns=%llu\n",
                    gate_ok ? 1 : 0, combined_ok ? 1 : 0,
                    (unsigned long long)ui_metal_test_last_atlas_reset_ns(mc));
        }
        ui_metal_destroy(mc);
    }

    // 4. Two schedules coalesce into one armed one-shot timer (deterministic gen check).
    __attribute__((objc_precise_lifetime)) dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    GlyphBudgetWakeProbe probe;
    atomic_init(&probe.count, 0);
    probe.sem = sem;
    ui_metal_set_icon_ready_cb(m, glyph_budget_wake_cb, &probe);
    ok = ok && ui_metal_test_budget_active_for_live(m);
    uint64_t gen0 = ui_metal_test_atlas_wake_gen(m);
    ui_metal_test_schedule_atlas_wake(m, 10000uLL * 1000000uLL);
    ui_metal_test_schedule_atlas_wake(m, 10000uLL * 1000000uLL);
    ok = ok && ui_metal_test_atlas_wake_armed(m) &&
         ui_metal_test_atlas_wake_gen(m) == gen0 + 1u;
    if (!(ui_metal_test_atlas_wake_armed(m) && ui_metal_test_atlas_wake_gen(m) == gen0 + 1u)) {
        fprintf(stderr, "glyph_budget failed: atlas wake schedule gen0=%llu gen=%llu\n",
                (unsigned long long)gen0, (unsigned long long)ui_metal_test_atlas_wake_gen(m));
    }

    // 5. A non-overflow reset cancels an armed wake timer without stamping last_atlas_reset_ns.
    {
        CAMetalLayer *layer = [CAMetalLayer layer];
        UiMetal *ml = ui_metal_create((__bridge void *)layer, 64, 32, 1.0f, false);
        if (!ml) { ui_metal_destroy(m); return false; }
        GlyphBudgetWakeProbe lprobe;
        atomic_init(&lprobe.count, 0);
        lprobe.sem = nil;
        ui_metal_set_icon_ready_cb(ml, glyph_budget_wake_cb, &lprobe);
        ui_metal_test_schedule_atlas_wake(ml, 10000uLL * 1000000uLL);
        uint64_t g_armed = ui_metal_test_atlas_wake_gen(ml);
        bool step5_armed = ui_metal_test_atlas_wake_armed(ml);
        uint64_t stamped = ui_metal_test_last_atlas_reset_ns(ml);
        ui_metal_resize(ml, 64, 32, 2.0f);
        bool step5_frame = ui_metal_render(ml, NULL, 0, &tr, 1, hi, 2, NULL, 0, NULL, 0, false, 0) > 0;
        // The onscreen commit cancels the armed wake once; the pre-commit reset must not bump gen.
        bool step5_ok = step5_armed && step5_frame &&
                        !ui_metal_test_atlas_wake_armed(ml) &&
                        atomic_load_explicit(&lprobe.count, memory_order_acquire) == 0 &&
                        ui_metal_test_last_atlas_reset_ns(ml) == stamped &&
                        ui_metal_test_atlas_wake_gen(ml) == g_armed + 1u;
        ok = ok && step5_ok;
        if (!step5_ok) {
            fprintf(stderr, "glyph_budget failed: non-overflow reset armed=%d frame=%d wake=%d count=%d stamped=%llu gen=%llu/%llu\n",
                    step5_armed ? 1 : 0, step5_frame ? 1 : 0,
                    ui_metal_test_atlas_wake_armed(ml) ? 1 : 0, atomic_load(&lprobe.count),
                    (unsigned long long)ui_metal_test_last_atlas_reset_ns(ml),
                    (unsigned long long)ui_metal_test_atlas_wake_gen(ml),
                    (unsigned long long)(g_armed + 1u));
        }
        ui_metal_set_icon_ready_cb(ml, NULL, NULL);
        ui_metal_destroy(ml);
    }

    // 6. A real one-shot wake fires the callback once and disarms.
    {
        ui_metal_set_icon_ready_cb(m, NULL, NULL);
        ui_metal_set_icon_ready_cb(m, glyph_budget_wake_cb, &probe);
        uint64_t g6 = ui_metal_test_atlas_wake_gen(m);
        ui_metal_test_schedule_atlas_wake(m, 20uLL * 1000000uLL);
        bool sched6 = ui_metal_test_atlas_wake_gen(m) != g6;
        ok = ok && sched6;
        bool step6_ok = false;
        if (sched6) {
            bool fired6 = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC))) == 0;
            bool dup6 = dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(50 * NSEC_PER_MSEC))) == 0;
            step6_ok = fired6 && !dup6 &&
                       atomic_load_explicit(&probe.count, memory_order_acquire) == 1 &&
                       !ui_metal_test_atlas_wake_armed(m);
            ok = ok && step6_ok;
        }
        if (!sched6 || !step6_ok) {
            fprintf(stderr, "glyph_budget failed: atlas wake fire sched=%d count=%d\n",
                    sched6 ? 1 : 0, atomic_load(&probe.count));
        }
    }

    // 7. Onscreen drops arm a 10 s retry wake with bounded backoff; coalesced or callback-free
    //    schedule attempts must not advance drop_retry_shift. urgent ready icons wake; prewarm ones do not.
    {
        UiMetal *mr = ui_metal_create(NULL, 64, 32, 1.0f, true);
        if (!mr) { ui_metal_destroy(m); return false; }
        GlyphBudgetWakeProbe rprobe;
        atomic_init(&rprobe.count, 0);
        rprobe.sem = nil;
        ui_metal_set_icon_ready_cb(mr, glyph_budget_wake_cb, &rprobe);
        ui_metal_test_set_drop_retry_base_ns(mr, 10000uLL * 1000000uLL);
        ui_metal_test_schedule_atlas_wake(mr, 30000uLL * 1000000uLL);
        uint64_t g_before = ui_metal_test_atlas_wake_gen(mr);
        bool first_armed = ui_metal_test_sim_onscreen_drop(mr, true, false);
        uint64_t g_first = ui_metal_test_atlas_wake_gen(mr);
        bool earlier = first_armed && g_first == g_before + 1u;
        // Four back-to-back coalesced drops while the 10 s wake is armed keep both gen and shift.
        bool burst_kept = true;
        for (int d = 0; d < 4; d++) {
            bool drop_armed = ui_metal_test_sim_onscreen_drop(mr, true, false);
            burst_kept = burst_kept && drop_armed &&
                         ui_metal_test_atlas_wake_gen(mr) == g_first &&
                         ui_metal_test_drop_retry_shift(mr) == 1u;
        }
        ui_metal_set_icon_ready_cb(mr, NULL, NULL);
        bool cancelled = !ui_metal_test_atlas_wake_armed(mr) &&
                         !ui_metal_test_budget_active_for_live(mr) &&
                         ui_metal_test_atlas_wake_gen(mr) == g_first + 1u;
        ui_metal_set_icon_ready_cb(mr, glyph_budget_wake_cb, &rprobe);
        // shift == 1 (20 s): a 15 s wake must not be replaced.
        ui_metal_test_schedule_atlas_wake(mr, 15000uLL * 1000000uLL);
        uint64_t g15 = ui_metal_test_atlas_wake_gen(mr);
        bool kept_15 = ui_metal_test_sim_onscreen_drop(mr, true, false) &&
                       ui_metal_test_atlas_wake_gen(mr) == g15;
        // shift == 1 (20 s): a 25 s wake must be replaced, proving the burst did not bump shift.
        ui_metal_set_icon_ready_cb(mr, NULL, NULL);
        ui_metal_set_icon_ready_cb(mr, glyph_budget_wake_cb, &rprobe);
        ui_metal_test_schedule_atlas_wake(mr, 25000uLL * 1000000uLL);
        uint64_t g25 = ui_metal_test_atlas_wake_gen(mr);
        bool replaced_25 = ui_metal_test_sim_onscreen_drop(mr, true, false) &&
                           ui_metal_test_atlas_wake_gen(mr) == g25 + 1u;
        ui_metal_set_icon_ready_cb(mr, NULL, NULL);
        // A drop without a callback never arms a wake and must not advance shift either.
        UiMetal *mx = ui_metal_create(NULL, 64, 32, 1.0f, true);
        bool no_cb_ok = false;
        if (mx) {
            ui_metal_test_set_drop_retry_base_ns(mx, 10000uLL * 1000000uLL);
            (void)ui_metal_test_sim_onscreen_drop(mx, true, false);
            (void)ui_metal_test_sim_onscreen_drop(mx, true, false);
            bool shift_zero = ui_metal_test_drop_retry_shift(mx) == 0u;
            ui_metal_set_icon_ready_cb(mx, glyph_budget_wake_cb, &rprobe);
            ui_metal_test_schedule_atlas_wake(mx, 15000uLL * 1000000uLL);
            uint64_t g_mx = ui_metal_test_atlas_wake_gen(mx);
            bool drop_10 = ui_metal_test_sim_onscreen_drop(mx, true, false) &&
                           ui_metal_test_atlas_wake_gen(mx) == g_mx + 1u &&
                           ui_metal_test_drop_retry_shift(mx) == 1u;
            no_cb_ok = shift_zero && drop_10;
            ui_metal_set_icon_ready_cb(mx, NULL, NULL);
            ui_metal_destroy(mx);
        }
        // Offscreen-only reset keeps the wake; the following onscreen reset cancels it.
        CAMetalLayer *layer = [CAMetalLayer layer];
        UiMetal *ml = ui_metal_create((__bridge void *)layer, 64, 32, 1.0f, false);
        bool offscreen_preserved = false;
        if (ml) {
            GlyphBudgetWakeProbe lprobe;
            atomic_init(&lprobe.count, 0);
            lprobe.sem = nil;
            ui_metal_set_icon_ready_cb(ml, glyph_budget_wake_cb, &lprobe);
            ui_metal_test_set_glyph_budget(ml, 2u, 1uLL, false);
            ui_metal_test_schedule_atlas_wake(ml, 30000uLL * 1000000uLL);
            ui_metal_test_mark_atlas_other(ml);
            uint64_t g_off = ui_metal_test_atlas_wake_gen(ml);
            bool off_frame = ui_metal_render_frame(ml, NULL, 0, NULL, 0, NULL, 0, &tr, 1,
                                                   (const uint8_t *)"Hi", 2, NULL, 0, NULL, 0, NULL, 0,
                                                   0.0f, UI_METAL_FRAME_OFFSCREEN) > 0;
            // Offscreen glyph-atlas reset wakes once while keeping the armed 30 s retry timer.
            bool off_kept = off_frame && ui_metal_test_atlas_wake_armed(ml) &&
                            ui_metal_test_atlas_wake_gen(ml) == g_off &&
                            ui_metal_test_immediate_wake_needed(ml) &&
                            atomic_load_explicit(&lprobe.count, memory_order_acquire) == 1;
            ui_metal_test_mark_atlas_other(ml);
            bool on_frame = ui_metal_render_frame(ml, NULL, 0, NULL, 0, NULL, 0, &tr, 1,
                                                  (const uint8_t *)"Hi", 2, NULL, 0, NULL, 0, NULL, 0,
                                                  0.0f, 0u) > 0;
            // The onscreen commit cancels the kept wake once; the wake count stays 1.
            offscreen_preserved = off_kept && on_frame &&
                                  !ui_metal_test_atlas_wake_armed(ml) &&
                                  ui_metal_test_atlas_wake_gen(ml) == g_off + 1u &&
                                  atomic_load_explicit(&lprobe.count, memory_order_acquire) == 1;
            ui_metal_set_icon_ready_cb(ml, NULL, NULL);
            ui_metal_destroy(ml);
        }
        // Prewarm-only ready icons do not wake on drop; an urgent ready icon does.
        UiMetal *mq = ui_metal_create(NULL, 64, 32, 1.0f, true);
        bool ready_ok = false;
        if (mq) {
            GlyphBudgetWakeProbe qprobe;
            atomic_init(&qprobe.count, 0);
            qprobe.sem = nil;
            ui_metal_set_icon_ready_cb(mq, glyph_budget_wake_cb, &qprobe);
            ui_metal_test_set_drop_retry_base_ns(mq, 10000uLL * 1000000uLL);
            ui_metal_test_queue_ready_icon(mq, 1u, false);
            bool prewarm_armed = ui_metal_test_sim_onscreen_drop(mq, false, false);
            bool prewarm_quiet = !prewarm_armed && !ui_metal_test_immediate_wake_needed(mq) &&
                                 ui_metal_test_drop_retry_shift(mq) == 0u;
            ui_metal_test_queue_ready_icon(mq, 2u, true);
            uint64_t gq = ui_metal_test_atlas_wake_gen(mq);
            bool urgent_armed = ui_metal_test_sim_onscreen_drop(mq, false, false);
            bool urgent_woke = urgent_armed &&
                               ui_metal_test_atlas_wake_gen(mq) == gq + 1u &&
                               ui_metal_test_immediate_wake_needed(mq) &&
                               ui_metal_test_drop_retry_shift(mq) == 1u;
            // Promoting an already-ready prewarm icon to urgent (an urgent re-ask of the same key)
            // marks urgent_ready_promoted and wakes a following drop.
            bool promoted_woke = false;
            UiMetal *mp = ui_metal_create(NULL, 64, 32, 1.0f, true);
            if (mp) {
                GlyphBudgetWakeProbe pprobe;
                atomic_init(&pprobe.count, 0);
                pprobe.sem = nil;
                ui_metal_set_icon_ready_cb(mp, glyph_budget_wake_cb, &pprobe);
                ui_metal_test_set_drop_retry_base_ns(mp, 10000uLL * 1000000uLL);
                ui_metal_test_queue_ready_icon(mp, 1u, false);
                bool quiet = !ui_metal_test_sim_onscreen_drop(mp, false, false);
                uint64_t gp = ui_metal_test_atlas_wake_gen(mp);
                bool promoted = ui_metal_test_promote_ready_icon(mp, 1u);
                promoted_woke = quiet && promoted &&
                                ui_metal_test_sim_onscreen_drop(mp, false, false) &&
                                ui_metal_test_atlas_wake_gen(mp) == gp + 1u &&
                                ui_metal_test_immediate_wake_needed(mp);
                ui_metal_set_icon_ready_cb(mp, NULL, NULL);
                ui_metal_destroy(mp);
            }
            ready_ok = prewarm_quiet && urgent_woke && promoted_woke;
            ui_metal_set_icon_ready_cb(mq, NULL, NULL);
            ui_metal_destroy(mq);
        }
        // An icon_atlas_full reset consumed by a frame that then drops still arms a retry wake.
        SmokeNilDrawableLayer *nil_layer = [SmokeNilDrawableLayer layer];
        UiMetal *mf = ui_metal_create((__bridge void *)nil_layer, 64, 32, 1.0f, false);
        bool full_reset_ok = false;
        if (mf) {
            GlyphBudgetWakeProbe fprobe;
            atomic_init(&fprobe.count, 0);
            fprobe.sem = nil;
            ui_metal_set_icon_ready_cb(mf, glyph_budget_wake_cb, &fprobe);
            ui_metal_test_set_drop_retry_base_ns(mf, 10000uLL * 1000000uLL);
            ui_metal_test_mark_icon_atlas_full(mf);
            uint64_t gf = ui_metal_test_atlas_wake_gen(mf);
            uint64_t dropped = ui_metal_render_frame(mf, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                     NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                     0.0f, 0u);
            full_reset_ok = dropped == 0u &&
                            ui_metal_test_immediate_wake_needed(mf) &&
                            ui_metal_test_atlas_wake_armed(mf) &&
                            ui_metal_test_atlas_wake_gen(mf) == gf + 1u &&
                            ui_metal_test_drop_retry_shift(mf) == 1u;
            ui_metal_set_icon_ready_cb(mf, NULL, NULL);
            ui_metal_destroy(mf);
        }
        // A text drop burst through SmokeNilDrawableLayer must arm one retry wake on the first
        // drop (via frame_direct_upload in direct mode, or glyph_blit_n -> ATLAS_RESET_OTHER in
        // staged mode), neither cancel it nor advance backoff on repeat drops, and cancel it once
        // on commit. Direct mode also keeps the uploaded glyphs cached without re-uploading.
        bool burst_drop_ok = true;
        for (int mode = 0; mode < 2; mode++) {
            bool force_staged = (mode == 1);
            SmokeNilDrawableLayer *burst_layer = [SmokeNilDrawableLayer layer];
            UiMetal *mb = ui_metal_create((__bridge void *)burst_layer, 128, 64, 1.0f, false);
            if (!mb) { burst_drop_ok = false; break; }
            if (mb) {
                if (force_staged) ui_metal_test_set_force_staged_atlas(mb, true);
                bool direct = ui_metal_test_uses_direct_atlas(mb);
                GlyphBudgetWakeProbe bprobe;
                atomic_init(&bprobe.count, 0);
                bprobe.sem = nil;
                ui_metal_set_icon_ready_cb(mb, glyph_budget_wake_cb, &bprobe);
                ui_metal_test_set_drop_retry_base_ns(mb, 10000uLL * 1000000uLL);
                TextRun btr;
                memset(&btr, 0, sizeof(btr));
                btr.rect = (blood_f32x4){ 2.0f, 2.0f, 120.0f, 48.0f };
                btr.size_milli = 16u * 64u;
                btr.rgba[0] = btr.rgba[1] = btr.rgba[2] = btr.rgba[3] = 255u;
                btr.byte_len = 2u;
                const uint8_t bh[] = "Hi";
                uint64_t gb0 = ui_metal_test_atlas_wake_gen(mb);
                bool first_drop = ui_metal_render_frame(mb, NULL, 0, NULL, 0, NULL, 0, &btr, 1,
                                                       bh, 2, NULL, 0, NULL, 0, NULL, 0,
                                                       0.0f, 0u) == 0u;
                bool first_ok = first_drop && ui_metal_test_atlas_wake_armed(mb) &&
                                ui_metal_test_atlas_wake_gen(mb) == gb0 + 1u &&
                                ui_metal_test_drop_retry_shift(mb) == 1u &&
                                ui_metal_test_immediate_wake_needed(mb);
                uint64_t gb_first = ui_metal_test_atlas_wake_gen(mb);
                bool burst_drops_ok = true;
                for (int d = 0; d < 4; d++) {
                    bool dropped_d = ui_metal_render_frame(mb, NULL, 0, NULL, 0, NULL, 0, &btr, 1,
                                                           bh, 2, NULL, 0, NULL, 0, NULL, 0,
                                                           0.0f, 0u) == 0u;
                    burst_drops_ok = burst_drops_ok && dropped_d &&
                                     ui_metal_test_atlas_wake_armed(mb) &&
                                     ui_metal_test_atlas_wake_gen(mb) == gb_first &&
                                     ui_metal_test_drop_retry_shift(mb) == 1u;
                }
                burst_layer.allowDrawable = YES;
                bool commit_frame = ui_metal_render_frame(mb, NULL, 0, NULL, 0, NULL, 0, &btr, 1,
                                                          bh, 2, NULL, 0, NULL, 0, NULL, 0,
                                                          0.0f, 0u) > 0u;
                bool commit_ok = commit_frame &&
                                 !ui_metal_test_atlas_wake_armed(mb) &&
                                 ui_metal_test_atlas_wake_gen(mb) == gb_first + 1u &&
                                 ui_metal_test_drop_retry_shift(mb) == 0u &&
                                 atomic_load_explicit(&bprobe.count, memory_order_acquire) == 0;
                bool cache_ok = !direct || (ui_metal_test_glyph_uploads(mb) == 2uLL &&
                                            ui_metal_test_atlas_blit_encoders(mb) == 0uLL);
                bool mode_ok = first_ok && burst_drops_ok && commit_ok && cache_ok;
                burst_drop_ok = burst_drop_ok && mode_ok;
                if (!mode_ok) {
                    fprintf(stderr, "glyph_budget failed: burst drop mode=%d first=%d/%d drops=%d "
                            "commit=%d cache=%d armed=%d shift=%u gen=%llu/%llu count=%d\n",
                            mode, first_drop ? 1 : 0, first_ok ? 1 : 0, burst_drops_ok ? 1 : 0,
                            commit_ok ? 1 : 0, cache_ok ? 1 : 0,
                            ui_metal_test_atlas_wake_armed(mb) ? 1 : 0,
                            (unsigned)ui_metal_test_drop_retry_shift(mb),
                            (unsigned long long)ui_metal_test_atlas_wake_gen(mb),
                            (unsigned long long)(gb_first + 1u),
                            atomic_load(&bprobe.count));
                }
                ui_metal_set_icon_ready_cb(mb, NULL, NULL);
                ui_metal_destroy(mb);
            }
        }
        // A committing frame that wakes immediately for deferred glyphs (with no overflow
        // cooldown) must still cancel an armed retry wake.
        bool wake_cancel_ok = false;
        {
            CAMetalLayer *wake_layer = [CAMetalLayer layer];
            UiMetal *mw = ui_metal_create((__bridge void *)wake_layer, 256, 64, 1.0f, false);
            if (mw) {
                GlyphBudgetWakeProbe wprobe;
                atomic_init(&wprobe.count, 0);
                wprobe.sem = nil;
                ui_metal_set_icon_ready_cb(mw, glyph_budget_wake_cb, &wprobe);
                ui_metal_test_set_glyph_budget(mw, 2u, 1uLL, false);
                TextRun wtr;
                memset(&wtr, 0, sizeof(wtr));
                wtr.rect = (blood_f32x4){ 2.0f, 2.0f, 240.0f, 48.0f };
                wtr.size_milli = 20u * 64u;
                wtr.rgba[0] = wtr.rgba[1] = wtr.rgba[2] = wtr.rgba[3] = 255u;
                wtr.byte_len = 6u;
                const uint8_t wl[] = "ABCDEF";
                ui_metal_test_schedule_atlas_wake(mw, 10000uLL * 1000000uLL);
                uint64_t gw = ui_metal_test_atlas_wake_gen(mw);
                bool wframe = ui_metal_render(mw, NULL, 0, &wtr, 1, wl, 6, NULL, 0, NULL, 0, false, 0) > 0;
                wake_cancel_ok = wframe && ui_metal_test_glyph_budget_short(mw) &&
                                 ui_metal_test_immediate_wake_needed(mw) &&
                                 !ui_metal_test_atlas_wake_armed(mw) &&
                                 ui_metal_test_atlas_wake_gen(mw) == gw + 1u &&
                                 atomic_load_explicit(&wprobe.count, memory_order_acquire) == 1;
                if (!wake_cancel_ok) {
                    fprintf(stderr, "glyph_budget failed: wake cancel frame=%d short=%d immediate=%d armed=%d gen=%llu/%llu count=%d\n",
                            wframe ? 1 : 0, ui_metal_test_glyph_budget_short(mw) ? 1 : 0,
                            ui_metal_test_immediate_wake_needed(mw) ? 1 : 0,
                            ui_metal_test_atlas_wake_armed(mw) ? 1 : 0,
                            (unsigned long long)ui_metal_test_atlas_wake_gen(mw),
                            (unsigned long long)(gw + 1u),
                            atomic_load(&wprobe.count));
                }
                ui_metal_set_icon_ready_cb(mw, NULL, NULL);
                ui_metal_destroy(mw);
            }
        }
        // An idle windowed offscreen reset clears the full atlas and delivers an icon-ready wake
        // while keeping the immediate-wake latch set until a clean onscreen commit clears it.
        // Headless resets stay silent, a missing callback leaves the latch set, and a windowed
        // UI_METAL_FRAME_OFFSCREEN reset wakes immediately without clearing the latch.
        bool idle_reset_ok = false;
        {
            CAMetalLayer *idle_layer = [CAMetalLayer layer];
            UiMetal *mn = ui_metal_create((__bridge void *)idle_layer, 64, 32, 1.0f, false);
            UiMetal *mh = ui_metal_create(NULL, 64, 32, 1.0f, true);
            if (mn && mh) {
                // A real idle offscreen reset with no callback clears the full atlas and leaves
                // the latch set; installing a callback lets a dropped frame arm the retry wake.
                bool before_n = !ui_metal_test_immediate_wake_needed(mn);
                ui_metal_test_mark_async_icon_grow_fail(mn);
                uint8_t null_px[64 * 32 * 4];
                (void)ui_metal_read_pixels(mn, null_px, sizeof(null_px));
                bool null_reset_ok = before_n &&
                                     !ui_metal_test_icon_atlas_full(mn) &&
                                     ui_metal_test_immediate_wake_needed(mn);
                GlyphBudgetWakeProbe nprobe;
                atomic_init(&nprobe.count, 0);
                nprobe.sem = nil;
                ui_metal_set_icon_ready_cb(mn, glyph_budget_wake_cb, &nprobe);
                ui_metal_test_set_drop_retry_base_ns(mn, 10000uLL * 1000000uLL);
                uint64_t g_null = ui_metal_test_atlas_wake_gen(mn);
                bool null_drop_retry = ui_metal_test_sim_onscreen_drop(mn, false, false) &&
                                       ui_metal_test_atlas_wake_armed(mn) &&
                                       ui_metal_test_atlas_wake_gen(mn) == g_null + 1u &&
                                       ui_metal_test_immediate_wake_needed(mn) &&
                                       atomic_load_explicit(&nprobe.count, memory_order_acquire) == 0;
                ui_metal_set_icon_ready_cb(mn, NULL, NULL);
                ui_metal_set_icon_ready_cb(mn, glyph_budget_wake_cb, &nprobe);
                bool null_cb_ok = null_reset_ok && null_drop_retry;

                bool frame_ok = ui_metal_render(mn, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                               NULL, 0, false, 0.0f) > 0;
                ui_metal_test_mark_async_icon_grow_fail(mn);
                uint8_t idle_px[64 * 32 * 4];
                (void)ui_metal_read_pixels(mn, idle_px, sizeof(idle_px));
                bool latched_ok = frame_ok &&
                                  atomic_load_explicit(&nprobe.count, memory_order_acquire) == 1 &&
                                  !ui_metal_test_icon_atlas_full(mn) &&
                                  ui_metal_test_immediate_wake_needed(mn);
                bool clean_ok = ui_metal_render(mn, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                NULL, 0, false, 0.0f) > 0 &&
                                !ui_metal_test_immediate_wake_needed(mn) &&
                                atomic_load_explicit(&nprobe.count, memory_order_acquire) == 1;
                bool windowed_wake_ok = latched_ok && clean_ok;

                ui_metal_test_mark_icon_atlas_full(mn);
                bool off_frame = ui_metal_render_frame(mn, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                       NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                       0.0f, UI_METAL_FRAME_OFFSCREEN) > 0;
                bool off_latched = off_frame &&
                                   atomic_load_explicit(&nprobe.count, memory_order_acquire) == 2 &&
                                   !ui_metal_test_icon_atlas_full(mn) &&
                                   ui_metal_test_immediate_wake_needed(mn);
                bool off_clean = ui_metal_render(mn, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                 NULL, 0, false, 0.0f) > 0 &&
                                 !ui_metal_test_immediate_wake_needed(mn) &&
                                 atomic_load_explicit(&nprobe.count, memory_order_acquire) == 2;
                bool offscreen_reset_wake_ok = off_latched && off_clean;

                // A windowed offscreen frame that resets the glyph atlas wakes the icon-ready
                // callback once; a clean onscreen commit clears the latch without a second wake.
                ui_metal_test_mark_atlas_other(mn);
                bool glyph_off_frame = ui_metal_render_frame(mn, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                             NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                             0.0f, UI_METAL_FRAME_OFFSCREEN) > 0;
                bool glyph_off_latched = glyph_off_frame &&
                                         atomic_load_explicit(&nprobe.count, memory_order_acquire) == 3 &&
                                         ui_metal_test_immediate_wake_needed(mn);
                bool glyph_off_clean = ui_metal_render(mn, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                       NULL, 0, false, 0.0f) > 0 &&
                                       !ui_metal_test_immediate_wake_needed(mn) &&
                                       atomic_load_explicit(&nprobe.count, memory_order_acquire) == 3;
                bool glyph_reset_wake_ok = glyph_off_latched && glyph_off_clean;

                // A drain timeout restores UI_ASYNC_FAIL_ICON_GROW, latches the wake, and wakes once.
                ui_metal_test_set_frame_wait_ns(mn, 1000000uLL);
                ui_metal_test_mark_async_icon_grow_fail(mn);
                bool held_ok = ui_metal_test_take_inflight(mn);
                bool drain_frame = ui_metal_render_frame(mn, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                         NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                         0.0f, UI_METAL_FRAME_OFFSCREEN) > 0;
                bool drain_timed_out = held_ok && !drain_frame &&
                                       ui_metal_test_has_async_icon_grow_fail(mn) &&
                                       ui_metal_test_icon_atlas_full(mn) &&
                                       ui_metal_test_immediate_wake_needed(mn) &&
                                       atomic_load_explicit(&nprobe.count, memory_order_acquire) == 4;
                ui_metal_test_release_inflight(mn);
                ui_metal_test_set_frame_wait_ns(mn, 0uLL);
                uint8_t drain_px[64 * 32 * 4];
                (void)ui_metal_read_pixels(mn, drain_px, sizeof(drain_px));
                bool drain_clean = ui_metal_render(mn, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                   NULL, 0, false, 0.0f) > 0 &&
                                   !ui_metal_test_icon_atlas_full(mn) &&
                                   !ui_metal_test_has_async_icon_grow_fail(mn) &&
                                   !ui_metal_test_immediate_wake_needed(mn);
                bool drain_recover_ok = drain_timed_out && drain_clean;
                ui_metal_set_icon_ready_cb(mn, NULL, NULL);

                GlyphBudgetWakeProbe hprobe;
                atomic_init(&hprobe.count, 0);
                hprobe.sem = nil;
                ui_metal_set_icon_ready_cb(mh, glyph_budget_wake_cb, &hprobe);
                ui_metal_test_mark_async_icon_grow_fail(mh);
                uint8_t headless_px[64 * 32 * 4];
                (void)ui_metal_read_pixels(mh, headless_px, sizeof(headless_px));
                bool headless_reset_ok = atomic_load_explicit(&hprobe.count, memory_order_acquire) == 0 &&
                                         !ui_metal_test_icon_atlas_full(mh) &&
                                         !ui_metal_test_immediate_wake_needed(mh);
                // Headless stays quiet on a glyph-atlas reset and on a drain timeout, while the
                // timeout still restores UI_ASYNC_FAIL_ICON_GROW for ensure_offscreen_rendered.
                ui_metal_test_mark_atlas_other(mh);
                bool headless_glyph_frame = ui_metal_render_frame(mh, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                                  NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                                  0.0f, UI_METAL_FRAME_OFFSCREEN) > 0;
                ui_metal_test_set_frame_wait_ns(mh, 1000000uLL);
                ui_metal_test_mark_async_icon_grow_fail(mh);
                bool headless_held_ok = ui_metal_test_take_inflight(mh);
                bool headless_drain_frame = ui_metal_render_frame(mh, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                                  NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                                  0.0f, UI_METAL_FRAME_OFFSCREEN) > 0;
                bool headless_timeout_ok = headless_glyph_frame && headless_held_ok && !headless_drain_frame &&
                                           ui_metal_test_has_async_icon_grow_fail(mh) &&
                                           ui_metal_test_icon_atlas_full(mh);
                ui_metal_test_release_inflight(mh);
                ui_metal_test_set_frame_wait_ns(mh, 0uLL);
                uint8_t headless_drain_px[64 * 32 * 4];
                (void)ui_metal_read_pixels(mh, headless_drain_px, sizeof(headless_drain_px));
                bool headless_flush = ui_metal_render(mh, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                      NULL, 0, false, 0.0f) > 0 &&
                                      !ui_metal_test_icon_atlas_full(mh) &&
                                      !ui_metal_test_has_async_icon_grow_fail(mh);
                bool headless_quiet_ok = headless_reset_ok && headless_timeout_ok && headless_flush &&
                                         atomic_load_explicit(&hprobe.count, memory_order_acquire) == 0 &&
                                         !ui_metal_test_immediate_wake_needed(mh);
                ui_metal_set_icon_ready_cb(mh, NULL, NULL);

                idle_reset_ok = null_cb_ok && windowed_wake_ok && offscreen_reset_wake_ok &&
                                glyph_reset_wake_ok && drain_recover_ok && headless_quiet_ok;
                if (!idle_reset_ok) {
                    fprintf(stderr, "glyph_budget failed: idle reset null=%d wake=%d off=%d glyph=%d drain=%d count=%d full=%d imm=%d quiet=%d hcount=%d htimeout=%d\n",
                            null_cb_ok ? 1 : 0, windowed_wake_ok ? 1 : 0,
                            offscreen_reset_wake_ok ? 1 : 0, glyph_reset_wake_ok ? 1 : 0,
                            drain_recover_ok ? 1 : 0,
                            atomic_load(&nprobe.count), ui_metal_test_icon_atlas_full(mn) ? 1 : 0,
                            ui_metal_test_immediate_wake_needed(mn) ? 1 : 0,
                            headless_quiet_ok ? 1 : 0, atomic_load(&hprobe.count),
                            headless_timeout_ok ? 1 : 0);
                }
            }
            SmokeNilDrawableLayer *idle_nil = [SmokeNilDrawableLayer layer];
            UiMetal *md = ui_metal_create((__bridge void *)idle_nil, 64, 32, 1.0f, false);
            bool null_drop_ok = false;
            if (md) {
                ui_metal_test_mark_async_icon_grow_fail(md);
                uint8_t drop_px[64 * 32 * 4];
                (void)ui_metal_read_pixels(md, drop_px, sizeof(drop_px));
                bool null_reset_ok = !ui_metal_test_icon_atlas_full(md) &&
                                     ui_metal_test_immediate_wake_needed(md);
                GlyphBudgetWakeProbe dprobe;
                atomic_init(&dprobe.count, 0);
                dprobe.sem = nil;
                ui_metal_set_icon_ready_cb(md, glyph_budget_wake_cb, &dprobe);
                ui_metal_test_set_drop_retry_base_ns(md, 10000uLL * 1000000uLL);
                uint64_t gd = ui_metal_test_atlas_wake_gen(md);
                bool dropped = ui_metal_render_frame(md, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                     NULL, 0, NULL, 0, NULL, 0, NULL, 0,
                                                     0.0f, 0u) == 0u;
                null_drop_ok = null_reset_ok && dropped &&
                               ui_metal_test_atlas_wake_armed(md) &&
                               ui_metal_test_atlas_wake_gen(md) == gd + 1u &&
                               atomic_load_explicit(&dprobe.count, memory_order_acquire) == 0;
                ui_metal_set_icon_ready_cb(md, NULL, NULL);
            }
            idle_reset_ok = idle_reset_ok && null_drop_ok;
            if (!null_drop_ok) {
                fprintf(stderr, "glyph_budget failed: idle null callback drop armed=%d gen=%llu\n",
                        md ? (ui_metal_test_atlas_wake_armed(md) ? 1 : 0) : -1,
                        md ? (unsigned long long)ui_metal_test_atlas_wake_gen(md) : 0uLL);
            }
            if (mn) ui_metal_destroy(mn);
            if (mh) ui_metal_destroy(mh);
            if (md) ui_metal_destroy(md);
        }
        bool drop_ok = earlier && burst_kept && cancelled && kept_15 && replaced_25 &&
                       no_cb_ok && offscreen_preserved && ready_ok && full_reset_ok &&
                       burst_drop_ok && wake_cancel_ok && idle_reset_ok;
        ok = ok && drop_ok;
        if (!drop_ok) {
            fprintf(stderr, "glyph_budget failed: drop backoff earlier=%d burst=%d cancelled=%d kept15=%d replaced25=%d nocb=%d offscreen=%d ready=%d full=%d burstdrop=%d wakecancel=%d idlereset=%d gen=%llu count=%d\n",
                    earlier ? 1 : 0, burst_kept ? 1 : 0, cancelled ? 1 : 0, kept_15 ? 1 : 0,
                    replaced_25 ? 1 : 0, no_cb_ok ? 1 : 0, offscreen_preserved ? 1 : 0,
                    ready_ok ? 1 : 0, full_reset_ok ? 1 : 0,
                    burst_drop_ok ? 1 : 0, wake_cancel_ok ? 1 : 0, idle_reset_ok ? 1 : 0,
                    (unsigned long long)ui_metal_test_atlas_wake_gen(mr),
                    atomic_load(&rprobe.count));
        }
        ui_metal_set_icon_ready_cb(mr, NULL, NULL);
        ui_metal_destroy(mr);
        ok = ok && atomic_load_explicit(&rprobe.count, memory_order_acquire) == 0;
    }

    // 8. Destroy cancels an armed wake timer promptly and runs no callback.
    ui_metal_test_schedule_atlas_wake(m, 10000uLL * 1000000uLL);
    ok = ok && ui_metal_test_atlas_wake_armed(m);
    ui_metal_destroy(m);
    ok = ok && atomic_load_explicit(&probe.count, memory_order_acquire) == 1;

    // 9. Per-frame cold-glyph raster budget: deferred glyphs stay blank for a frame (no tofu), then fill in.
    UiMetal *bg = ui_metal_create(NULL, 256, 64, 1.0f, true);
    if (!bg) return false;
    TextRun bt;
    memset(&bt, 0, sizeof(bt));
    bt.rect = (blood_f32x4){ 2.0f, 2.0f, 240.0f, 48.0f };
    bt.size_milli = 20u * 64u;
    bt.rgba[0] = bt.rgba[1] = bt.rgba[2] = bt.rgba[3] = 255u;
    bt.byte_len = 6u;
    const uint8_t letters[] = "ABCDEF";
    ui_metal_test_set_glyph_budget(bg, 2u, 1uLL, true);
    bool f1 = ui_metal_render(bg, NULL, 0, &bt, 1, letters, 6, NULL, 0, NULL, 0, false, 0) > 0;
    bool ok1 = ui_metal_test_glyph_uploads(bg) == 2u && ui_metal_test_glyph_budget_short(bg) &&
               ui_metal_test_last_emitted_glyphs(bg) == 2u;
    bool f2 = ui_metal_render(bg, NULL, 0, &bt, 1, letters, 6, NULL, 0, NULL, 0, false, 0) > 0;
    bool ok2 = ui_metal_test_glyph_uploads(bg) == 4u && ui_metal_test_glyph_budget_short(bg) &&
               ui_metal_test_last_emitted_glyphs(bg) == 4u;
    bool f3 = ui_metal_render(bg, NULL, 0, &bt, 1, letters, 6, NULL, 0, NULL, 0, false, 0) > 0;
    bool ok3 = ui_metal_test_glyph_uploads(bg) == 6u && !ui_metal_test_glyph_budget_short(bg) &&
               ui_metal_test_last_emitted_glyphs(bg) == 6u;
    bool f4 = ui_metal_render(bg, NULL, 0, &bt, 1, letters, 6, NULL, 0, NULL, 0, false, 0) > 0;
    bool ok4 = ui_metal_test_glyph_uploads(bg) == 6u && !ui_metal_test_glyph_budget_short(bg) &&
               ui_metal_test_last_emitted_glyphs(bg) == 6u;
    ok = ok && f1 && ok1 && f2 && ok2 && f3 && ok3 && f4 && ok4;
    if (!(f1 && ok1 && f2 && ok2 && f3 && ok3 && f4 && ok4)) {
        fprintf(stderr, "glyph_budget failed: frames=%d/%d/%d/%d uploads=%llu short=%d emitted=%u\n",
                f1, f2, f3, f4, (unsigned long long)ui_metal_test_glyph_uploads(bg),
                ui_metal_test_glyph_budget_short(bg) ? 1 : 0, ui_metal_test_last_emitted_glyphs(bg));
    }
    ui_metal_destroy(bg);

    UiMetal *bd = ui_metal_create(NULL, 256, 64, 1.0f, true);
    if (!bd) return false;
    bool fd = ui_metal_render(bd, NULL, 0, &bt, 1, letters, 6, NULL, 0, NULL, 0, false, 0) > 0;
    bool okd = ui_metal_test_glyph_uploads(bd) == 6u && !ui_metal_test_glyph_budget_short(bd) &&
               ui_metal_test_last_emitted_glyphs(bd) == 6u;
    ok = ok && fd && okd;
    if (!(fd && okd)) {
        fprintf(stderr, "glyph_budget default failed: uploads=%llu short=%d emitted=%u\n",
                (unsigned long long)ui_metal_test_glyph_uploads(bd),
                ui_metal_test_glyph_budget_short(bd) ? 1 : 0, ui_metal_test_last_emitted_glyphs(bd));
    }
    ui_metal_destroy(bd);

    // 10. On a real windowed renderer (headless = false), cold-glyph budgeting still runs only
    //     on async onscreen presents, and post-commit wakes/cancels match the present path.
    {
        CAMetalLayer *layer = [CAMetalLayer layer];
        UiMetal *live = ui_metal_create((__bridge void *)layer, 256, 64, 1.0f, false);
        if (!live) return false;
        GlyphBudgetWakeProbe lprobe;
        atomic_init(&lprobe.count, 0);
        lprobe.sem = nil;
        TextRun ltr;
        memset(&ltr, 0, sizeof(ltr));
        ltr.rect = (blood_f32x4){ 2.0f, 2.0f, 240.0f, 48.0f };
        ltr.size_milli = 20u * 64u;
        ltr.rgba[0] = ltr.rgba[1] = ltr.rgba[2] = ltr.rgba[3] = 255u;
        ltr.byte_len = 6u;
        const uint8_t abc[] = "ABCDEF";
        const uint8_t ghi[] = "GHIJKL";
        const uint8_t mno[] = "MNOPQR";
        const uint8_t stu[] = "STUVWX";
        ui_metal_test_set_glyph_budget(live, 2u, 1uLL, false);

        // (a) No icon-ready callback: the budget is off even on an async onscreen frame.
        bool live_a = ui_metal_render(live, NULL, 0, &ltr, 1, abc, 6, NULL, 0, NULL, 0, false, 0) > 0;
        bool live_a_ok = live_a && ui_metal_test_glyph_uploads(live) == 6u &&
                         ui_metal_test_last_emitted_glyphs(live) == 6u &&
                         !ui_metal_test_glyph_budget_short(live);

        // (b) With a callback, an offscreen-only present still emits every glyph.
        ui_metal_set_icon_ready_cb(live, glyph_budget_wake_cb, &lprobe);
        bool live_b = ui_metal_render_frame(live, NULL, 0, NULL, 0, NULL, 0, &ltr, 1, ghi, 6,
                                            NULL, 0, NULL, 0, NULL, 0, 0.0f,
                                            UI_METAL_FRAME_OFFSCREEN) > 0;
        bool live_b_ok = live_b && ui_metal_test_glyph_uploads(live) == 12u &&
                         ui_metal_test_last_emitted_glyphs(live) == 6u &&
                         !ui_metal_test_glyph_budget_short(live);

        // (c) A synchronous onscreen present must not defer cold glyphs either.
        bool live_c = ui_metal_render_frame(live, NULL, 0, NULL, 0, NULL, 0, &ltr, 1, mno, 6,
                                            NULL, 0, NULL, 0, NULL, 0, 0.0f,
                                            UI_METAL_FRAME_SYNC) > 0;
        bool live_c_ok = live_c && ui_metal_test_glyph_uploads(live) == 18u &&
                         ui_metal_test_last_emitted_glyphs(live) == 6u &&
                         !ui_metal_test_glyph_budget_short(live);

        // (c2) With a callback, NO_GLYPH_BUDGET alone (no sync, no offscreen) emits every glyph.
        const uint8_t yz[] = "YZabcd";
        bool live_c2 = ui_metal_render_frame(live, NULL, 0, NULL, 0, NULL, 0, &ltr, 1, yz, 6,
                                             NULL, 0, NULL, 0, NULL, 0, 0.0f,
                                             UI_METAL_FRAME_NO_GLYPH_BUDGET) > 0;
        bool live_c2_ok = live_c2 && ui_metal_test_glyph_uploads(live) == 24u &&
                          ui_metal_test_last_emitted_glyphs(live) == 6u &&
                          !ui_metal_test_glyph_budget_short(live);

        // (d) Seed a nonzero retry shift, then an async onscreen frame that defers glyphs resets
        //     the shift, arms immediate_wake_needed, and fires the wake once.
        ui_metal_test_set_drop_retry_base_ns(live, 10000uLL * 1000000uLL);
        (void)ui_metal_test_sim_onscreen_drop(live, true, false);
        bool seeded_shift = ui_metal_test_drop_retry_shift(live) > 0u;
        ui_metal_set_icon_ready_cb(live, NULL, NULL);
        ui_metal_set_icon_ready_cb(live, glyph_budget_wake_cb, &lprobe);
        int before_d1 = atomic_load_explicit(&lprobe.count, memory_order_acquire);
        bool live_d1 = ui_metal_render(live, NULL, 0, &ltr, 1, stu, 6, NULL, 0, NULL, 0, false, 0) > 0;
        bool live_d1_ok = live_d1 && seeded_shift &&
                          ui_metal_test_glyph_uploads(live) == 26u &&
                          ui_metal_test_last_emitted_glyphs(live) == 2u &&
                          ui_metal_test_glyph_budget_short(live) &&
                          ui_metal_test_drop_retry_shift(live) == 0u &&
                          ui_metal_test_immediate_wake_needed(live) &&
                          atomic_load_explicit(&lprobe.count, memory_order_acquire) == before_d1 + 1;
        bool live_d2 = ui_metal_render(live, NULL, 0, &ltr, 1, stu, 6, NULL, 0, NULL, 0, false, 0) > 0;
        bool live_d2_ok = live_d2 &&
                          ui_metal_test_glyph_uploads(live) == 28u &&
                          ui_metal_test_last_emitted_glyphs(live) == 4u &&
                          ui_metal_test_glyph_budget_short(live) &&
                          ui_metal_test_immediate_wake_needed(live);
        ui_metal_test_schedule_atlas_wake(live, 10000uLL * 1000000uLL);
        bool armed_before_clean = ui_metal_test_atlas_wake_armed(live);
        bool live_d3 = ui_metal_render(live, NULL, 0, &ltr, 1, stu, 6, NULL, 0, NULL, 0, false, 0) > 0;
        bool live_d3_ok = live_d3 && armed_before_clean &&
                          ui_metal_test_glyph_uploads(live) == 30u &&
                          ui_metal_test_last_emitted_glyphs(live) == 6u &&
                          !ui_metal_test_glyph_budget_short(live) &&
                          !ui_metal_test_immediate_wake_needed(live) &&
                          !ui_metal_test_atlas_wake_armed(live);

        // (e) Overflow cooldown schedules a wake instead of firing immediately; a non-overflow
        //     reset then cancels it without restamping the overflow timestamp.
        ui_metal_test_mark_atlas_overflow(live);
        (void)ui_metal_render(live, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0);
        uint64_t overflow_stamp = ui_metal_test_last_atlas_reset_ns(live);
        int before_e = atomic_load_explicit(&lprobe.count, memory_order_acquire);
        ui_metal_test_mark_atlas_overflow(live);
        bool live_e1 = ui_metal_render(live, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) > 0;
        bool live_e1_ok = live_e1 && overflow_stamp != 0uLL &&
                          ui_metal_test_atlas_wake_armed(live) &&
                          atomic_load_explicit(&lprobe.count, memory_order_acquire) == before_e;
        ui_metal_test_mark_atlas_other(live);
        bool live_e2 = ui_metal_render(live, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) > 0;
        bool live_e2_ok = live_e2 && !ui_metal_test_atlas_wake_armed(live) &&
                          ui_metal_test_last_atlas_reset_ns(live) == overflow_stamp &&
                          atomic_load_explicit(&lprobe.count, memory_order_acquire) == before_e;

        // (f) A clean onscreen commit wakes when post-pass promotes a ready prewarm icon to urgent.
        ui_metal_set_post_pass(live, promote_ready_post_pass, live);
        int before_f = atomic_load_explicit(&lprobe.count, memory_order_acquire);
        bool live_f = ui_metal_render(live, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0) > 0;
        ui_metal_set_post_pass(live, NULL, NULL);
        bool live_f_ok = live_f &&
                         atomic_load_explicit(&lprobe.count, memory_order_acquire) == before_f + 1 &&
                         ui_metal_test_immediate_wake_needed(live);

        bool live_ok = live_a_ok && live_b_ok && live_c_ok && live_c2_ok &&
                       live_d1_ok && live_d2_ok && live_d3_ok && live_e1_ok && live_e2_ok && live_f_ok;
        ok = ok && live_ok;
        if (!live_ok) {
            fprintf(stderr, "glyph_budget failed: live a=%d b=%d c=%d c2=%d d1=%d d2=%d d3=%d e1=%d e2=%d f=%d uploads=%llu emitted=%u short=%d shift=%u immediate=%d armed=%d count=%d\n",
                    live_a_ok ? 1 : 0, live_b_ok ? 1 : 0, live_c_ok ? 1 : 0, live_c2_ok ? 1 : 0,
                    live_d1_ok ? 1 : 0, live_d2_ok ? 1 : 0, live_d3_ok ? 1 : 0,
                    live_e1_ok ? 1 : 0, live_e2_ok ? 1 : 0, live_f_ok ? 1 : 0,
                    (unsigned long long)ui_metal_test_glyph_uploads(live),
                    ui_metal_test_last_emitted_glyphs(live),
                    ui_metal_test_glyph_budget_short(live) ? 1 : 0,
                    (unsigned)ui_metal_test_drop_retry_shift(live),
                    ui_metal_test_immediate_wake_needed(live) ? 1 : 0,
                    ui_metal_test_atlas_wake_armed(live) ? 1 : 0,
                    atomic_load(&lprobe.count));
        }
        ui_metal_set_icon_ready_cb(live, NULL, NULL);
        ui_metal_destroy(live);
    }
    return ok;
}
#endif

static bool glyph_frame(UiMetal *m, const TextRun *runs, uint32_t n, const uint8_t *text, size_t len, const char *png, Png *p) {
    ui_metal_render(m, NULL, 0, runs, n, text, len, NULL, 0, NULL, 0, false, 0);
    return ui_metal_save_png(m, png) && load_png(png, p);
}

static size_t count_alpha_lit(const uint8_t *bgra, uint32_t stride_px,
                              uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
    size_t n = 0u;
    for (uint32_t y = y0; y < y0 + h; y++) {
        const uint8_t *row = bgra + ((size_t)y * stride_px + x0) * 4u;
        for (uint32_t x = 0u; x < w; x++) {
            if (row[x * 4u + 3u] > 40u) n++;
        }
    }
    return n;
}

typedef struct {
    uint64_t ovf, drop;
    uint32_t frames;
    size_t   min_ink;
    double   ms;
    bool     cooldown_ok;
} RapidAtlasStats;

static bool verify_offscreen_atlas_rapid(bool force_staged, const uint8_t *chars,
                                         RapidAtlasStats *st) {
    const uint32_t nchars = 10u, nbins = 4u, per_frame = nchars * nbins;
    const uint32_t w = 360u, h = 160u;
    const size_t px_bytes = (size_t)w * h * 4u;
    uint8_t *px = calloc(px_bytes, 1u);
    UiMetal *m = ui_metal_create(NULL, w, h, 1.0f, true);
    if (!px || !m) {
        free(px);
        ui_metal_destroy(m);
        return false;
    }
#ifdef UI_METAL_TEST
    if (force_staged) ui_metal_test_set_force_staged_atlas(m, true);
    bool rapid_ok = !force_staged || !ui_metal_test_uses_direct_atlas(m);
#else
    (void)force_staged;
    bool rapid_ok = true;
#endif
    TextRun runs[40];
    uint64_t prev_ovf = 0uLL;
    uint32_t frames_run = 0u;
    size_t min_probe_ink = SIZE_MAX;
    double t0 = CACurrentMediaTime();
    for (uint32_t f = 0u; f < 80u && prev_ovf < 2uLL; f++) {
        uint16_t sm = (uint16_t)(92u * 64u + f * 16u);
        for (uint32_t c = 0u; c < nchars; c++) {
            for (uint32_t b = 0u; b < nbins; b++) {
                uint32_t ix = c * nbins + b;
                bool is_probe = (ix == per_frame - 1u);
                float x = (is_probe ? 200.0f : 4.0f) + 0.25f * (float)b;
                float rw = is_probe ? 150.0f : 180.0f;
                TextRun tr = run(x, 0.0f, rw, (float)h, c, 1u, 92u, 0u);
                tr.size_milli = sm;
                runs[ix] = tr;
            }
        }
        uint64_t r = ui_metal_render(m, NULL, 0, runs, per_frame, chars, nchars,
                                     NULL, 0, NULL, 0, false, 0);
        frames_run++;
        if (r == 0uLL && ui_metal_dropped_frames(m) > 0uLL) {
            rapid_ok = false;
            break;
        }
        uint64_t ovf = ui_metal_atlas_overflows(m);
        if (ovf > prev_ovf) {
            prev_ovf = ovf;
            memset(px, 0, px_bytes);
            if (ui_metal_read_pixels(m, px, (uint64_t)px_bytes) != (uint64_t)px_bytes) {
                rapid_ok = false;
                break;
            }
            // A 16x24 fallback box has < 384 lit px; a real 92..112 pt 'M' has > 1000 lit px.
            size_t ink = count_alpha_lit(px, w, 200u, 0u, 160u, h);
            if (ink < min_probe_ink) min_probe_ink = ink;
            if (ink <= 1000u) rapid_ok = false;
        }
    }
    double elapsed_ms = (CACurrentMediaTime() - t0) * 1000.0;
    if (min_probe_ink == SIZE_MAX) min_probe_ink = 0u;
    uint64_t rapid_ovf = ui_metal_atlas_overflows(m);
    uint64_t rapid_drop = ui_metal_dropped_glyphs(m);
    rapid_ok = rapid_ok && rapid_ovf >= 2uLL && rapid_drop == 0uLL &&
               ui_metal_dropped_frames(m) == 0uLL;
    bool cooldown_ok = true;
#ifdef UI_METAL_TEST
    bool needs_clear = true;
    rapid_ok = rapid_ok && ui_metal_test_atlas_size(m) == 2048u &&
               !ui_metal_test_atlas_overflowed(m) &&
               ui_metal_test_cached_fallback_count(m) == 0u &&
               ui_metal_test_atlas_state(m, NULL, NULL, &needs_clear, NULL) && !needs_clear &&
               (!force_staged || ui_metal_test_atlas_blit_encoders(m) > 0uLL);
    // Frame-start overflow reset also bypasses the 1s cooldown when offscreen (1 ms later).
    uint64_t rs0 = ui_metal_test_last_atlas_reset_ns(m);
    uint64_t fake_t1 = rs0 + 1000000uLL;
    ui_metal_test_set_now_ns(m, fake_t1);
    ui_metal_test_mark_atlas_overflow(m);
    (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0);
    uint64_t rs1 = ui_metal_test_last_atlas_reset_ns(m);
    ui_metal_test_set_now_ns(m, 0uLL);
    cooldown_ok = rs0 != 0uLL && rs1 == fake_t1 && !ui_metal_test_atlas_overflowed(m);
    if (force_staged) ui_metal_test_set_force_staged_atlas(m, false);
#endif
    if (st) {
        *st = (RapidAtlasStats){
            rapid_ovf, rapid_drop, frames_run, min_probe_ink, elapsed_ms, cooldown_ok,
        };
    }
    free(px);
    ui_metal_destroy(m);
    return rapid_ok && cooldown_ok;
}

#ifdef UI_METAL_TEST
static bool fill_large_glyph_pool(UiMetal *m, const uint8_t *chars, uint32_t nchars) {
    TextRun fill[128];
    for (uint32_t i = 0u; i < 128u; i++) {
        fill[i] = run(4.0f, 0.0f, 240.0f, 240.0f, 1u, 1u, 200u, 0u);
        fill[i].size_milli = (uint16_t)(200u * 64u + i * 16u);
    }
    (void)ui_metal_render(m, NULL, 0, fill, 128u, chars, nchars, NULL, 0, NULL, 0, false, 0);
    return ui_metal_dropped_frames(m) == 0uLL && ui_metal_test_large_glyph_count(m) == 128u &&
           !ui_metal_test_atlas_overflowed(m) && ui_metal_dropped_glyphs(m) == 0uLL;
}

static bool verify_atlas_retry_timeout(const uint8_t *chars, uint32_t nchars) {
    UiMetal *m = ui_metal_create(NULL, 200u, 240u, 1.0f, true);
    if (!m) return false;
    bool ok = fill_large_glyph_pool(m, chars, nchars);
    TextRun extra = run(4.0f, 0.0f, 240.0f, 240.0f, 0u, 1u, 200u, 0u);
    ui_metal_test_set_frame_wait_ns(m, 1000000uLL);
    bool held = ui_metal_test_take_inflight(m);
    if (ok && held) {
        (void)ui_metal_render(m, NULL, 0, &extra, 1u, chars, nchars, NULL, 0, NULL, 0, false, 0);
        ok = ui_metal_dropped_frames(m) == 0uLL &&
             ui_metal_test_last_atlas_reset_ns(m) == 0uLL &&
             ui_metal_test_large_glyph_count(m) == 128u &&
             ui_metal_test_atlas_overflowed(m) &&
             ui_metal_atlas_overflows(m) == 1uLL &&
             ui_metal_dropped_glyphs(m) == 1uLL;
    } else {
        ok = false;
    }
    if (held) ui_metal_test_release_inflight(m);
    ui_metal_test_set_frame_wait_ns(m, 0uLL);
    if (ok) {
        (void)ui_metal_render(m, NULL, 0, &extra, 1u, chars, nchars, NULL, 0, NULL, 0, false, 0);
        ok = ui_metal_dropped_frames(m) == 0uLL &&
             ui_metal_test_last_atlas_reset_ns(m) != 0uLL &&
             !ui_metal_test_atlas_overflowed(m) &&
             ui_metal_test_large_glyph_count(m) == 1u &&
             ui_metal_dropped_glyphs(m) == 1uLL;
    }
    ui_metal_destroy(m);
    return ok;
}

static bool verify_atlas_retry_clips(const uint8_t *chars, uint32_t nchars) {
    // 1. Clipped-run retry: probe's 16x24 fallback fits inside clip on pass 1 (elided) while the
    //    real 200pt 'W' overflows it on pass 2, shifting every later clip slot by +1 so stale
    //    pass-1 clip_dedup entries would fail to match and inflate retry_clips vs clean_clips.
    const uint32_t w = 200u, h = 240u, nuniq = 1024u, nruns = 1u + 2u * nuniq;
    const size_t px_bytes = (size_t)w * h * 4u;
    uint8_t *px = calloc(px_bytes, 1u);
    TextRun *runs = calloc(nruns, sizeof(TextRun));
    UiMetal *m = ui_metal_create(NULL, w, h, 1.0f, true);
    bool dedup_ok = px && runs && m && fill_large_glyph_pool(m, chars, nchars);
    if (dedup_ok) {
        runs[0] = run(14.0f, 0.0f, 240.0f, 240.0f, 0u, 1u, 200u, 0u);
        runs[0].clip = (blood_f32x4){ 10.0f, 0.0f, 40.0f, 240.0f };
        for (uint32_t i = 0u; i < nuniq; i++) {
            TextRun tr = run(64.0f + (float)(i % 64u), (float)(i / 64u) * 2.0f,
                             4.0f, 24.0f, 0u, 1u, 14u, 0u);
            runs[1u + i] = tr;
            runs[1u + nuniq + i] = tr;
        }
        ClipRect fb_clip = { { 0.0f, 0.0f, (float)w, (float)h }, { 0.0f, 0.0f, 0.0f, 0.0f } };
        (void)ui_metal_render_frame(m, NULL, 0, NULL, 0, NULL, 0, runs, nruns, chars, nchars,
                                    NULL, 0, NULL, 0, &fb_clip, 1u, 0.0f, UI_METAL_FRAME_OFFSCREEN);
        uint32_t retry_clips = ui_metal_test_last_clip_count(m);
        bool rd = ui_metal_read_pixels(m, px, (uint64_t)px_bytes) == (uint64_t)px_bytes;
        size_t inside = rd ? count_alpha_lit(px, w, 14u, 0u, 36u, h) : 0u;
        size_t spill = rd ? count_alpha_lit(px, w, 52u, 0u, 10u, h) : 1u;
        uint64_t ovf = ui_metal_atlas_overflows(m);
        uint64_t drop = ui_metal_dropped_glyphs(m);
        (void)ui_metal_render_frame(m, NULL, 0, NULL, 0, NULL, 0, runs, nruns, chars, nchars,
                                    NULL, 0, NULL, 0, &fb_clip, 1u, 0.0f, UI_METAL_FRAME_OFFSCREEN);
        uint32_t clean_clips = ui_metal_test_last_clip_count(m);
        dedup_ok = rd && inside > 200u && spill == 0u &&
                   ui_metal_dropped_frames(m) == 0uLL && ovf == 1uLL && drop == 0uLL &&
                   retry_clips == clean_clips && retry_clips >= 2u + nuniq &&
                   retry_clips < 2u + 2u * nuniq;
    }
    free(px);
    free(runs);
    ui_metal_destroy(m);

    // 2. MAX_CLIPS exhaustion rolls back frame_dropped_glyphs for the discarded run only.
    ClipRect *full = calloc(UI_CLIP_CAP, sizeof(ClipRect));
    UiMetal *mc = ui_metal_create(NULL, 128u, 128u, 1.0f, true);
    bool cap_ok = full && mc;
    if (cap_ok) {
        ui_metal_test_set_fail_large_glyph_alloc(mc, true);
        TextRun clipped = run(10.0f, 10.0f, 10.0f, 240.0f, 0u, 1u, 200u, 0u);
        TextRun fitting = run(10.0f, 10.0f, 240.0f, 240.0f, 0u, 1u, 200u, 0u);
        (void)ui_metal_render_frame(mc, NULL, 0, NULL, 0, NULL, 0, &clipped, 1u, chars, nchars,
                                    NULL, 0, NULL, 0, full, UI_CLIP_CAP, 0.0f,
                                    UI_METAL_FRAME_OFFSCREEN);
        cap_ok = ui_metal_dropped_frames(mc) == 0uLL &&
                 ui_metal_test_last_clip_count(mc) == UI_CLIP_CAP &&
                 ui_metal_test_last_emitted_glyphs(mc) == 0u &&
                 ui_metal_test_large_glyph_alloc_attempts(mc) == 1u &&
                 ui_metal_dropped_glyphs(mc) == 0uLL;
        TextRun pair[2] = { fitting, clipped };
        (void)ui_metal_render_frame(mc, NULL, 0, NULL, 0, NULL, 0, pair, 2u, chars, nchars,
                                    NULL, 0, NULL, 0, full, UI_CLIP_CAP, 0.0f,
                                    UI_METAL_FRAME_OFFSCREEN);
        cap_ok = cap_ok && ui_metal_dropped_frames(mc) == 0uLL &&
                 ui_metal_test_last_emitted_glyphs(mc) == 1u &&
                 ui_metal_dropped_glyphs(mc) == 1uLL;
        ui_metal_test_set_fail_large_glyph_alloc(mc, false);
    }
    free(full);
    ui_metal_destroy(mc);
    return dedup_ok && cap_ok;
}

static bool verify_skipped_overlay_dropped_glyphs(const uint8_t *chars, uint32_t nchars) {
    CAMetalLayer *base = [CAMetalLayer layer];
    SmokeNilDrawableLayer *ov = [SmokeNilDrawableLayer layer];
    ov.allowDrawable = NO;
    UiMetal *m = ui_metal_create((__bridge void *)base, 64u, 64u, 1.0f, false);
    if (!m) return false;
    ui_metal_set_overlay_layer(m, (__bridge void *)ov);
    ui_metal_test_set_fail_large_glyph_alloc(m, true);
    TextRun base_r = run(4.0f, 0.0f, 240.0f, 240.0f, 0u, 1u, 200u, 0u);
    TextRun ov_r = run(4.0f, 0.0f, 240.0f, 240.0f, 1u, 1u, 200u, 0u);
    ov_r.align = 0x80u;
    TextRun trio[3] = { base_r, ov_r, ov_r };
    const uint32_t flags = UI_METAL_FRAME_NO_GLYPH_BUDGET;

    (void)ui_metal_render_frame(m, NULL, 0, NULL, 0, NULL, 0, &trio[1], 2u, chars, nchars,
                                NULL, 0, NULL, 0, NULL, 0, 0.0f, flags);
    bool ov_only_ok = ui_metal_dropped_frames(m) == 0uLL &&
                      ui_metal_test_last_emitted_glyphs(m) == 2u &&
                      ui_metal_dropped_glyphs(m) == 0uLL;

    (void)ui_metal_render_frame(m, NULL, 0, NULL, 0, NULL, 0, trio, 3u, chars, nchars,
                                NULL, 0, NULL, 0, NULL, 0, 0.0f, flags);
    bool mixed_nil_ok = ui_metal_dropped_frames(m) == 0uLL &&
                        ui_metal_test_last_emitted_glyphs(m) == 3u &&
                        ui_metal_dropped_glyphs(m) == 1uLL;

    ov.allowDrawable = YES;
    (void)ui_metal_render_frame(m, NULL, 0, NULL, 0, NULL, 0, trio, 3u, chars, nchars,
                                NULL, 0, NULL, 0, NULL, 0, 0.0f, flags);
    bool mixed_live_ok = ui_metal_dropped_frames(m) == 0uLL &&
                         (ui_metal_test_overlay_state(m) & 4u) != 0u &&
                         ui_metal_test_last_emitted_glyphs(m) == 3u &&
                         ui_metal_dropped_glyphs(m) == 4uLL;

    ui_metal_test_set_fail_large_glyph_alloc(m, false);
    ui_metal_set_overlay_layer(m, NULL);
    ui_metal_destroy(m);
    return ov_only_ok && mixed_nil_ok && mixed_live_ok;
}
#endif

// Rapid offscreen frames that fill the 2048x2048 mono atlas must bypass the 1s reset cooldown and
// recover the overflow frame itself via the one-shot reset-and-retry, while a single frame larger
// than an empty atlas terminates without retrying and counts its committed fallback boxes.
static bool verify_offscreen_atlas_reset(void) {
    bool null_ok = ui_metal_atlas_overflows(NULL) == 0uLL &&
                   ui_metal_dropped_glyphs(NULL) == 0uLL;

    static const uint8_t chars[] = "WQOHNGDBRM";
    const uint32_t nchars = 10u, nbins = 4u, per_frame = nchars * nbins, h = 160u;
    RapidAtlasStats rs = { 0 };
    bool rapid_ok = verify_offscreen_atlas_rapid(false, chars, &rs);
    bool staged_ok = true, timeout_ok = true, clips_ok = true, ov_skip_ok = true;
#ifdef UI_METAL_TEST
    staged_ok = verify_offscreen_atlas_rapid(true, chars, NULL);
    timeout_ok = verify_atlas_retry_timeout(chars, nchars);
    clips_ok = verify_atlas_retry_clips(chars, nchars);
    ov_skip_ok = verify_skipped_overlay_dropped_glyphs(chars, nchars);
#endif

    // Single frame exceeding an empty 2048x2048 mono atlas plus the 128-slot spill pool.
    const uint32_t nsizes = 32u;
    const uint32_t total = nsizes * per_frame;
    TextRun *big = calloc(total, sizeof(TextRun));
    UiMetal *ms = ui_metal_create(NULL, 200u, h, 1.0f, true);
    if (!big || !ms) {
        free(big);
        ui_metal_destroy(ms);
        return false;
    }
    for (uint32_t s = 0u; s < nsizes; s++) {
        uint16_t sm = (uint16_t)(96u * 64u + s * 32u);
        for (uint32_t c = 0u; c < nchars; c++) {
            for (uint32_t b = 0u; b < nbins; b++) {
                TextRun tr = run(4.0f + 0.25f * (float)b, 0.0f, 180.0f, (float)h,
                                 c, 1u, 96u, 0u);
                tr.size_milli = sm;
                big[s * per_frame + c * nbins + b] = tr;
            }
        }
    }
    (void)ui_metal_render(ms, NULL, 0, big, total, chars, nchars, NULL, 0, NULL, 0, false, 0);
    uint64_t single_ovf = ui_metal_atlas_overflows(ms);
    uint64_t single_drop = ui_metal_dropped_glyphs(ms);
    bool single_ok = ui_metal_dropped_frames(ms) == 0uLL &&
                     single_ovf == 1uLL && single_drop > 0uLL;
#ifdef UI_METAL_TEST
    single_ok = single_ok && ui_metal_test_atlas_size(ms) == 2048u &&
                ui_metal_test_last_atlas_reset_ns(ms) == 0uLL &&
                ui_metal_test_cached_fallback_count(ms) == 0u;
#endif
    free(big);
    ui_metal_destroy(ms);

    bool spill_ok = true;
    uint32_t spilled = 0u;
    size_t spill_ink = 0u;
#ifdef UI_METAL_TEST
    // Fill the mono atlas until a batch of small glyphs spills into dedicated slots without
    // overflowing, then reuse that entire batch (keeping every spilled slot live) ahead of 128
    // genuinely large glyphs so only spill provenance triggers the one-shot reset-and-retry.
    const uint32_t mw = 600u, mh = 300u;
    const size_t mpx_bytes = (size_t)mw * mh * 4u;
    uint8_t *mpx = calloc(mpx_bytes, 1u);
    UiMetal *mm = ui_metal_create(NULL, mw, mh, 1.0f, true);
    spill_ok = mpx != NULL && mm != NULL;
    TextRun mixed[40 + 128];
    for (uint32_t f = 0u; spill_ok && f < 80u && spilled == 0u; f++) {
        uint16_t sm = (uint16_t)(88u * 64u + f * 8u);
        for (uint32_t c = 0u; c < nchars; c++) {
            for (uint32_t b = 0u; b < nbins; b++) {
                TextRun tr = run(4.0f + 0.25f * (float)b, 0.0f, 280.0f, (float)mh,
                                 c, 1u, 88u, 0u);
                tr.size_milli = sm;
                mixed[c * nbins + b] = tr;
            }
        }
        (void)ui_metal_render(mm, NULL, 0, mixed, per_frame, chars, nchars,
                              NULL, 0, NULL, 0, false, 0);
        spilled = ui_metal_test_large_glyph_count(mm);
    }
    spill_ok = spill_ok && spilled > 0u && spilled <= per_frame &&
               ui_metal_test_atlas_size(mm) == 2048u &&
               ui_metal_atlas_overflows(mm) == 0uLL &&
               !ui_metal_test_atlas_overflowed(mm);
    if (spill_ok) {
        for (uint32_t i = 0u; i < 128u; i++) {
            float x = (i == 127u) ? 320.0f : 4.0f;
            float rw = (i == 127u) ? 270.0f : 280.0f;
            TextRun tr = run(x, 0.0f, rw, (float)mh, 1u, 1u, 200u, 0u);
            tr.size_milli = (uint16_t)(200u * 64u + i * 16u);
            mixed[per_frame + i] = tr;
        }
        (void)ui_metal_render(mm, NULL, 0, mixed, per_frame + 128u, chars, nchars,
                              NULL, 0, NULL, 0, false, 0);
        bool rd = ui_metal_read_pixels(mm, mpx, (uint64_t)mpx_bytes) == (uint64_t)mpx_bytes;
        spill_ink = rd ? count_alpha_lit(mpx, mw, 320u, 0u, 280u, mh) : 0u;
        spill_ok = rd && spill_ink > 1000u &&
                   ui_metal_dropped_frames(mm) == 0uLL &&
                   ui_metal_atlas_overflows(mm) == 1uLL &&
                   ui_metal_dropped_glyphs(mm) == 0uLL &&
                   ui_metal_test_large_glyph_count(mm) == 128u &&
                   ui_metal_test_cached_fallback_count(mm) == 0u &&
                   !ui_metal_test_atlas_overflowed(mm);
    }
    free(mpx);
    ui_metal_destroy(mm);
#endif

    bool ok = null_ok && rapid_ok && staged_ok && timeout_ok && clips_ok && ov_skip_ok &&
              single_ok && spill_ok;
    printf("large_glyphs: offscreen_atlas=%s null=%s rapid_ovf=%llu rapid_drop=%llu "
           "frames=%u min_ink=%zu ms=%.1f cooldown=%s single_ovf=%llu single_drop=%llu "
           "spill_recover=%s spilled=%u spill_ink=%zu staged=%s timeout=%s clips=%s "
           "ov_skip=%s\n",
           ok ? "ok" : "FAILED", null_ok ? "ok" : "FAILED",
           (unsigned long long)rs.ovf, (unsigned long long)rs.drop,
           rs.frames, rs.min_ink, rs.ms, rs.cooldown_ok ? "ok" : "FAILED",
           (unsigned long long)single_ovf, (unsigned long long)single_drop,
           spill_ok ? "ok" : "FAILED", spilled, spill_ink,
           staged_ok ? "ok" : "FAILED", timeout_ok ? "ok" : "FAILED",
           clips_ok ? "ok" : "FAILED", ov_skip_ok ? "ok" : "FAILED");
    return ok;
}

// Each letter owns a cell: total ink alone would miss holes in a title. A tiny fallback box
// cannot satisfy these thresholds. Small-text pixels must also survive the first big upload.
static bool verify_large_glyphs(const char *png) {
    const uint8_t text[] = "How(jQ|)work";
    bool ok = true;
    for (uint32_t si = 0; si < 3; si++) {
        uint16_t size = (uint16_t[]){76, 200, 512}[si];
        uint32_t cell = size + 48, row = size + 96;
        UiMetal *m = ui_metal_create(NULL, cell * 4, row * 3 + 40, 2, true);
        if (!m) return false;
        TextRun runs[13];
        runs[0] = run(8.125f, 0, 300, 36, 0, sizeof(text) - 1, 16, 0);
        Png small = {0}, big = {0}, shifted = {0};
        bool drawn = glyph_frame(m, runs, 1, text, sizeof(text) - 1, png, &small);
        for (uint32_t i = 0; i < 12; i++) {
            runs[i + 1] = run((i % 4) * cell + 16, 40 + (i / 4) * row, cell - 32, row, i, 1, size, 0);
            if (i & 1) runs[i + 1].align = 0x80; // Exercise the overlay glyph draw as well.
        }
        drawn = glyph_frame(m, runs, 13, text, sizeof(text) - 1, png, &big) && drawn;
        bool ink = drawn;
        if (drawn) {
            for (uint32_t i = 0; i < 12; i++) {
                size_t pixels = lit(&big, (i % 4) * cell, 40 + (i / 4) * row, cell, row);
                if (pixels < (size_t)size * 4) {
                    fprintf(stderr, "large glyph %c at %u pt: only %zu ink pixels\n", text[i], size, pixels);
                    ink = false;
                }
            }
            ink = ink && memcmp(small.px, big.px, small.w * 80 * 4) == 0;
        }
#ifdef UI_METAL_TEST
        uint64_t uploads = ui_metal_test_glyph_uploads(m);
        uint32_t textures = ui_metal_test_large_glyph_count(m);
#endif
        // All these sizes exceed 128 pixels/em. A quarter-pixel move must hit the same bin and
        // still draw at the same integer origin, not add a quarter-pixel twice.
        for (uint32_t i = 1; i < 13; i++) runs[i].rect[0] += 0.125f;
        bool stable = glyph_frame(m, runs, 13, text, sizeof(text) - 1, png, &shifted);
        stable = stable && drawn && big.w == shifted.w && big.h == shifted.h &&
                 memcmp(big.px, shifted.px, big.w * big.h * 4) == 0;
#ifdef UI_METAL_TEST
        stable = stable && uploads == ui_metal_test_glyph_uploads(m) &&
                 textures == ui_metal_test_large_glyph_count(m);
#endif
        printf("large_glyphs: size=%u scale=2 every_glyph=%s small_pixels=%s single_bin=%s\n",
               size, ink ? "ok" : "FAILED", drawn && memcmp(small.px, big.px, small.w * 80 * 4) == 0 ? "ok" : "FAILED", stable ? "ok" : "FAILED");
        ok = ok && ink && stable;
        free(small.px); free(big.px); free(shifted.px);
        ui_metal_destroy(m);
    }

    // More distinct large glyphs than fit, all requested in one frame. The 140th sits in its own
    // half so its visible fallback box can be measured, and repeating this overfull frame must
    // neither rebuild nor upload again.
    UiMetal *m = ui_metal_create(NULL, 800, 500, 2, true);
    if (!m) return false;
    TextRun pressure[140];
    for (uint32_t i = 0; i < 140; i++) {
        float x = (i == 139u) ? 400.0f : 0.0f;
        pressure[i] = run(x, 0, 400, 500, 0, 1, (uint16_t)(200 + i), 0);
    }
    Png first = {0}, again = {0};
    const uint8_t q[] = "Q";
    bool stable = glyph_frame(m, pressure, 140, q, 1, png, &first);
    size_t pixels = stable ? lit(&first, 400, 0, 400, 500) : 0;
    bool fallback = stable && pixels > 40 && pixels < 384 &&
                    ui_metal_dropped_glyphs(m) == 12uLL;
#ifdef UI_METAL_TEST
    uint64_t uploads = ui_metal_test_glyph_uploads(m);
    stable = stable && ui_metal_test_large_glyph_count(m) == 128 &&
             ui_metal_test_cached_fallback_count(m) == 0u &&
             !ui_metal_test_atlas_overflowed(m);
#endif
    for (uint32_t frame = 0; frame < 5; frame++) {
        free(again.px); again = (Png){0};
        bool rendered = glyph_frame(m, pressure, 140, q, 1, png, &again);
        stable = stable && rendered && first.w == again.w && first.h == again.h &&
                 memcmp(first.px, again.px, first.w * first.h * 4) == 0 &&
                 ui_metal_dropped_glyphs(m) == 12uLL * (uint64_t)(frame + 2u);
#ifdef UI_METAL_TEST
        stable = stable && uploads == ui_metal_test_glyph_uploads(m) &&
                 ui_metal_test_cached_fallback_count(m) == 0u &&
                 !ui_metal_test_atlas_overflowed(m);
#endif
    }
    // Drawing only the previously missing 140th glyph finds all 128 earlier slots stale and
    // recovers in place on the same offscreen frame via the one-shot reset-and-retry.
    uint64_t dropped_before = ui_metal_dropped_glyphs(m);
    uint64_t ovf_before = ui_metal_atlas_overflows(m);
    Png recovered = {0};
    bool did_recover = glyph_frame(m, &pressure[139], 1, q, 1, png, &recovered);
    size_t rec_pixels = did_recover ? lit(&recovered, 400, 0, 400, 500) : 0;
    did_recover = did_recover && rec_pixels >= 339u * 4u &&
                  ui_metal_dropped_glyphs(m) == dropped_before &&
                  ui_metal_atlas_overflows(m) == ovf_before + 1uLL;
#ifdef UI_METAL_TEST
    did_recover = did_recover && ui_metal_test_large_glyph_count(m) == 1u &&
                  ui_metal_test_cached_fallback_count(m) == 0u &&
                  !ui_metal_test_atlas_overflowed(m);
#endif
    printf("large_glyphs: pressure=%s fallback=%s ink=%zu recover=%s rec_ink=%zu\n",
           stable ? "ok" : "FAILED", fallback ? "ok" : "FAILED", pixels,
           did_recover ? "ok" : "FAILED", rec_pixels);
    ok = ok && stable && fallback && did_recover;
    free(first.px); free(again.px); free(recovered.px);
    ui_metal_destroy(m);

    // Sweeping 6 large glyphs across 22 sizes (120..141 pt, 132 > 128) fills the dedicated pool on
    // the final frame and recovers in place via the one-shot offscreen reset-and-retry.
    m = ui_metal_create(NULL, 6 * 200, 260, 2, true);
    if (!m) return false;
    const uint8_t abc[] = "ABCDEF";
    TextRun sweep_runs[6];
    Png sweep_img = {0};
    bool sweep_ok = true;
    for (uint16_t pt = 120; pt <= 141; pt++) {
        for (uint32_t i = 0; i < 6; i++) {
            sweep_runs[i] = run((float)(i * 200 + 8), 0, 184, 260, i, 1, pt, 0);
        }
        free(sweep_img.px); sweep_img = (Png){0};
        sweep_ok = glyph_frame(m, sweep_runs, 6, abc, 6, png, &sweep_img) && sweep_ok;
    }
    sweep_ok = sweep_ok && ui_metal_atlas_overflows(m) == 1uLL &&
               ui_metal_dropped_glyphs(m) == 0uLL;
    if (sweep_ok) {
        for (uint32_t i = 0; i < 6; i++) {
            size_t cell_ink = lit(&sweep_img, i * 200, 0, 200, 260);
            if (cell_ink < 141u * 4u) {
                fprintf(stderr, "large_glyphs sweep: %c at 141 pt only %zu ink px\n",
                        abc[i], cell_ink);
                sweep_ok = false;
            }
        }
    }
#ifdef UI_METAL_TEST
    sweep_ok = sweep_ok && ui_metal_test_large_glyph_count(m) == 6u &&
               ui_metal_test_cached_fallback_count(m) == 0u &&
               !ui_metal_test_atlas_overflowed(m);
#endif
    printf("large_glyphs: sweep_recover=%s\n", sweep_ok ? "ok" : "FAILED");
    ok = ok && sweep_ok;
    free(sweep_img.px);
    ui_metal_destroy(m);

#ifdef UI_METAL_TEST
    // Persistent dedicated texture allocation failure retries at most once per frame, does not
    // consume the raster budget to starve later small glyphs or trigger glyph_budget_short, and
    // recovers on the next frame once allocation succeeds again.
    m = ui_metal_create(NULL, 400, 420, 2, true);
    if (!m) return false;
    const uint8_t oom_text[] = "Qa";
    TextRun oom_runs[41];
    for (uint32_t i = 0; i < 40; i++) {
        oom_runs[i] = run(8, 40, 380, 360, 0, 1, 200, 0);
    }
    oom_runs[40] = run(8, 0, 200, 36, 1, 1, 16, 0);
    ui_metal_test_set_glyph_budget(m, 1u, 1uLL, true);
    ui_metal_test_set_fail_large_glyph_alloc(m, true);
    Png oom_img = {0}, oom_rec = {0};
    bool oom_ok = glyph_frame(m, oom_runs, 41, oom_text, 2, png, &oom_img);
    size_t oom_small_ink = oom_ok ? lit(&oom_img, 0, 0, 200, 36) : 0;
    size_t oom_box_ink = oom_ok ? lit(&oom_img, 0, 40, 400, 380) : 0;
    oom_ok = oom_ok && oom_small_ink > 0 && oom_box_ink > 40 && oom_box_ink < 384 &&
             ui_metal_test_large_glyph_alloc_attempts(m) == 1u &&
             ui_metal_test_glyph_uploads(m) == 1u &&
             ui_metal_test_large_glyph_count(m) == 0u &&
             ui_metal_test_cached_fallback_count(m) == 0u &&
             !ui_metal_test_glyph_budget_short(m);
    ui_metal_test_set_fail_large_glyph_alloc(m, false);
    ui_metal_test_set_glyph_budget(m, 0u, 0uLL, false);
    bool oom_recovered = glyph_frame(m, &oom_runs[0], 1, oom_text, 2, png, &oom_rec);
    size_t oom_rec_ink = oom_recovered ? lit(&oom_rec, 0, 40, 400, 380) : 0;
    oom_ok = oom_ok && oom_recovered && oom_rec_ink >= 200u * 4u &&
             ui_metal_test_glyph_uploads(m) == 2u &&
             ui_metal_test_large_glyph_count(m) == 1u &&
             ui_metal_test_cached_fallback_count(m) == 0u;
    printf("large_glyphs: alloc_fail=%s small_ink=%zu box_ink=%zu rec_ink=%zu\n",
           oom_ok ? "ok" : "FAILED", oom_small_ink, oom_box_ink, oom_rec_ink);
    ok = ok && oom_ok;
    free(oom_img.px); free(oom_rec.px);
    ui_metal_destroy(m);
    // Failed atlas staging still charges the per-frame raster budget so repeated staging OOM stops
    // rasterizing after the budget instead of rasterizing every uncached shelf glyph in the frame.
    m = ui_metal_create(NULL, 400, 80, 2, true);
    if (!m) return false;
    ui_metal_test_set_force_staged_atlas(m, true);
    const uint8_t stage_text[] = "abcdefghij";
    TextRun stage_runs[10];
    for (uint32_t i = 0; i < 10; i++) {
        stage_runs[i] = run((float)(8u + i * 32u), 8, 28, 40, i, 1, 16, 0);
    }
    ui_metal_test_set_glyph_budget(m, 2u, 1uLL, true);
    ui_metal_test_set_fail_glyph_stage(m, true);
    Png stage_img = {0}, stage_rec = {0};
    bool stage_ok = glyph_frame(m, stage_runs, 10, stage_text, 10, png, &stage_img);
    uint32_t stage_attempts = ui_metal_test_glyph_stage_attempts(m);
    stage_ok = stage_ok && stage_attempts == 2u &&
               ui_metal_test_glyph_uploads(m) == 0u &&
               ui_metal_test_glyph_budget_short(m) &&
               ui_metal_test_cached_fallback_count(m) == 0u;
    ui_metal_test_set_fail_glyph_stage(m, false);
    ui_metal_test_set_glyph_budget(m, 0u, 0uLL, false);
    bool stage_recovered = glyph_frame(m, stage_runs, 10, stage_text, 10, png, &stage_rec);
    size_t stage_rec_ink = stage_recovered ? lit(&stage_rec, 0, 0, 400, 80) : 0;
    stage_ok = stage_ok && stage_recovered && stage_rec_ink > 200u &&
               ui_metal_test_glyph_uploads(m) == 10u &&
               ui_metal_test_cached_fallback_count(m) == 0u;
    printf("large_glyphs: stage_fail=%s attempts=%u rec_ink=%zu\n",
           stage_ok ? "ok" : "FAILED", stage_attempts, stage_rec_ink);
    ok = ok && stage_ok;
    free(stage_img.px); free(stage_rec.px);
    ui_metal_destroy(m);
    // Color-atlas and mono/color raster-scratch allocation failures retry at most once per frame,
    // still reuse an already-allocated smaller scratch buffer, and recover on the next frame.
    m = ui_metal_create(NULL, 400, 320, 2, true);
    if (!m) return false;
    const uint8_t emoji_text[] = "\xF0\x9F\x98\x80\xF0\x9F\x98\x81";
    TextRun emoji_runs[11];
    for (uint32_t i = 0; i < 10; i++) {
        emoji_runs[i] = run((float)(8u + i * 32u), 8, 30, 36, 0, 4, 24, 0);
    }
    ui_metal_test_set_fail_color_atlas(m, true);
    bool ca_r0 = ui_metal_render(
        m, NULL, 0, emoji_runs, 10, emoji_text, 8, NULL, 0, NULL, 0, false, 0);
    bool ca_ok = ca_r0 && ui_metal_test_color_atlas_attempts(m) == 1u &&
                 ui_metal_test_glyph_uploads(m) == 0u &&
                 ui_metal_test_cached_fallback_count(m) == 0u;
    ui_metal_test_set_fail_color_atlas(m, false);
    bool ca_r1 = ui_metal_render(
        m, NULL, 0, &emoji_runs[0], 1, emoji_text, 8, NULL, 0, NULL, 0, false, 0);
    ca_ok = ca_ok && ca_r1 && ui_metal_test_glyph_uploads(m) == 1u &&
            ui_metal_test_cached_fallback_count(m) == 0u;

    // Color raster scratch is now sized for 24 pt U+1F600: failing growth for 10x 120 pt U+1F600
    // attempts once while 12 pt U+1F601 still reuses the existing scratch and uploads.
    uint32_t cs_before = ui_metal_test_color_raster_scratch_attempts(m);
    for (uint32_t i = 0; i < 10; i++) {
        emoji_runs[i] = run(8, 48, 240, 240, 0, 4, 120, 0);
    }
    emoji_runs[10] = run(8, 8, 30, 36, 4, 4, 12, 0);
    ui_metal_test_set_fail_color_raster_scratch(m, true);
    bool cs_r0 = ui_metal_render(
        m, NULL, 0, emoji_runs, 11, emoji_text, 8, NULL, 0, NULL, 0, false, 0);
    bool cs_ok = cs_r0 && (ui_metal_test_color_raster_scratch_attempts(m) - cs_before) == 1u &&
                 ui_metal_test_glyph_uploads(m) == 2u &&
                 ui_metal_test_cached_fallback_count(m) == 0u;
    ui_metal_test_set_fail_color_raster_scratch(m, false);
    bool cs_r1 = ui_metal_render(
        m, NULL, 0, &emoji_runs[0], 1, emoji_text, 8, NULL, 0, NULL, 0, false, 0);
    cs_ok = cs_ok && cs_r1 && ui_metal_test_glyph_uploads(m) == 3u &&
            ui_metal_test_cached_fallback_count(m) == 0u;

    // Mono raster scratch: warm with 24 pt 'M', fail growth for 10x 200 pt 'Q' (1 attempt), keep
    // reusing the existing scratch for 12 pt 'i', then recover on the next frame.
    const uint8_t mono_text[] = "MQi";
    TextRun mono_warm = run(8, 8, 40, 40, 0, 1, 24, 0);
    bool ms_rw = ui_metal_render(
        m, NULL, 0, &mono_warm, 1, mono_text, 3, NULL, 0, NULL, 0, false, 0);
    uint64_t mu_before = ui_metal_test_glyph_uploads(m);
    uint32_t ms_before = ui_metal_test_raster_scratch_attempts(m);
    TextRun mono_runs[11];
    for (uint32_t i = 0; i < 10; i++) {
        mono_runs[i] = run(8, 48, 300, 260, 1, 1, 200, 0);
    }
    mono_runs[10] = run(8, 8, 40, 40, 2, 1, 12, 0);
    ui_metal_test_set_fail_raster_scratch(m, true);
    bool ms_r0 = ui_metal_render(
        m, NULL, 0, mono_runs, 11, mono_text, 3, NULL, 0, NULL, 0, false, 0);
    bool ms_ok = ms_rw && ms_r0 && mu_before == 4u &&
                 (ui_metal_test_raster_scratch_attempts(m) - ms_before) == 1u &&
                 ui_metal_test_glyph_uploads(m) == 5u &&
                 ui_metal_test_cached_fallback_count(m) == 0u;
    ui_metal_test_set_fail_raster_scratch(m, false);
    bool ms_r1 = ui_metal_render(
        m, NULL, 0, &mono_runs[0], 1, mono_text, 3, NULL, 0, NULL, 0, false, 0);
    ms_ok = ms_ok && ms_r1 && ui_metal_test_glyph_uploads(m) == 6u &&
            ui_metal_test_cached_fallback_count(m) == 0u;
    printf("large_glyphs: color_atlas_fail=%s color_scratch_fail=%s mono_scratch_fail=%s\n",
           ca_ok ? "ok" : "FAILED", cs_ok ? "ok" : "FAILED", ms_ok ? "ok" : "FAILED");
    ok = ok && ca_ok && cs_ok && ms_ok;
    ui_metal_destroy(m);
#endif

    // A raster taller than the supported path still produces a box, never an empty or cached entry.
    // A narrow clip avoids allocating a giant target; width <= 20 disables line truncation.
    m = ui_metal_create(NULL, 40, 1200, 4, true);
    if (!m) return false;
    TextRun huge = run(4, 0, 10, 1200, 0, 1, 1000, 0);
    Png oversized = {0};
    bool visible = glyph_frame(m, &huge, 1, (const uint8_t *)"|", 1, png, &oversized);
    pixels = visible ? lit(&oversized, 0, 0, 80, 2400) : 0;
    visible = visible && pixels > 40 && pixels < 384;
#ifdef UI_METAL_TEST
    visible = visible && ui_metal_test_cached_fallback_count(m) == 0u &&
              !ui_metal_test_atlas_overflowed(m);
#endif
    printf("large_glyphs: oversized=%s ink=%zu\n", visible ? "ok" : "FAILED", pixels);
    free(oversized.px);
    ui_metal_destroy(m);
    bool atlas_reset_ok = verify_offscreen_atlas_reset();
    return ok && visible && atlas_reset_ok;
}

typedef struct {
    uint32_t calls;
    bool     args_ok;
} PostPassProbe;

static void smoke_post_pass(
    void *ctx,
    void *mtl_device,
    void *mtl_cmd_buf,
    void *mtl_target_tex,
    uint32_t w_pt,
    uint32_t h_pt,
    float scale
) {
    PostPassProbe *p = (PostPassProbe *)ctx;
    if (!p) return;
    p->calls++;
    if (!mtl_device || !mtl_cmd_buf || !mtl_target_tex || w_pt != W_PT || h_pt != H_PT || fabsf(scale - 2.0f) > 0.01f) {
        p->args_ok = false;
        return;
    }
    id<MTLDevice> dev = (__bridge id<MTLDevice>)mtl_device;
    id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)mtl_cmd_buf;
    id<MTLTexture> tex = (__bridge id<MTLTexture>)mtl_target_tex;
    // Blit a 32x32 px magenta patch at (800, 520) px = (400, 260) pt @ 2x onto the target texture.
    uint8_t patch[32 * 32 * 4];
    for (size_t i = 0; i < 32 * 32; i++) {
        patch[i * 4 + 0] = 240; // B
        patch[i * 4 + 1] = 20;  // G
        patch[i * 4 + 2] = 240; // R
        patch[i * 4 + 3] = 255; // A
    }
    id<MTLBuffer> stage = [dev newBufferWithBytes:patch length:sizeof(patch) options:MTLResourceStorageModeShared];
    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
    if (stage && blit && tex.width >= 832 && tex.height >= 552) {
        [blit copyFromBuffer:stage
                sourceOffset:0
           sourceBytesPerRow:32 * 4
         sourceBytesPerImage:sizeof(patch)
                  sourceSize:MTLSizeMake(32, 32, 1)
                   toTexture:tex
            destinationSlice:0
            destinationLevel:0
           destinationOrigin:MTLOriginMake(800, 520, 0)];
    }
    [blit endEncoding];
}

typedef struct {
    uint64_t host;
    uint32_t calls;
    uint32_t max_depth;
    uint32_t cur_depth;
    bool     guard_ok;
    int32_t  last_a;
    int32_t  last_b;
} LiveResizeProbe;

static uint64_t smoke_on_live_resize(uint64_t target_host, const HostEvent *ev, uint64_t raw) {
    LiveResizeProbe *p = (LiveResizeProbe *)(uintptr_t)raw;
    if (!p || !ev) return 0u;
    p->calls++;
    p->cur_depth++;
    if (p->cur_depth > p->max_depth) p->max_depth = p->cur_depth;
    if (target_host != p->host || ev->kind != 2u) p->guard_ok = false;
    p->last_a = ev->a;
    p->last_b = ev->b;

    // Re-entrant poll / poll_live inside a live-resize callback must short-circuit to 0;
    // a nested EV_RESIZE post must queue for the next turn rather than re-entering synchronously.
    HostEvent nested[2];
    if (blood_ui_poll(target_host, 0, nested, 2) != 0u) p->guard_ok = false;
    if (blood_ui_poll_live(target_host, 0, nested, 2, smoke_on_live_resize, raw) != 0u) p->guard_ok = false;
    if (p->calls == 1u) {
        if (blood_ui_post_event(target_host, 2u, 0, 260 * 16, 150 * 16) != 1u) p->guard_ok = false;
        if (p->calls != 1u) p->guard_ok = false;
    }

    float w_pt = (float)ev->a / 16.0f;
    float h_pt = (float)ev->b / 16.0f;
    QuadInst qs[2];
    qs[0] = quad(0, 0, w_pt, h_pt, 0.01f, 0.01f, 0.01f);
    qs[0].radii = (blood_f16x4){ 0, 0, 0, 0 };
    // Capsule pill (80x28, r=14) with QUAD_SQUIRCLE (bit 0): sdf_rrect must render a true circular
    // capsule rather than a squared-off p=4.4 box.
    qs[1] = quad(20.0f, 20.0f, 80.0f, 28.0f, 0.1f, 0.9f, 0.3f);
    qs[1].flags = 1u;
    qs[1].radii = (blood_f16x4){ 14, 14, 14, 14 };
    smoke_present_basic(target_host, qs, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 2u | UI_PRESENT_OFFSCREEN, 0);

    p->cur_depth--;
    return 1u;
}

typedef struct {
    uint64_t host;
    bool     ok;
} PosterArg;

static void smoke_close_in_post_pass(
    void *ctx, void *mtl_device, void *mtl_cmd_buf, void *mtl_target_tex,
    uint32_t w_pt, uint32_t h_pt, float scale
) {
    (void)mtl_device; (void)mtl_cmd_buf; (void)mtl_target_tex;
    (void)w_pt; (void)h_pt; (void)scale;
    uint64_t *hp = (uint64_t *)ctx;
    if (hp && *hp != 0uLL) {
        uint64_t h = *hp;
        blood_ui_close(h);
        // Repeat close while deferred is idempotent and borrows reject immediately.
        blood_ui_close(h);
        if (blood_ui_post_event(h, 1u, 0, 0, 0) != 0uLL) *hp = 0uLL;
    }
}

static uint64_t smoke_close_in_live_cb(uint64_t target_host, const HostEvent *ev, uint64_t raw) {
    (void)ev;
    uint32_t *calls = (uint32_t *)(uintptr_t)raw;
    if (calls) (*calls)++;
    blood_ui_close(target_host);
    return 0u;
}

static UiA11yNode make_ax_node(
    uint64_t id, uint64_t parent, uint8_t role, uint8_t flags,
    uint32_t lat, uint32_t llen, uint32_t vat, uint32_t vlen,
    uint32_t pos, uint32_t sz
) {
    return (UiA11yNode){
        .id = id, .parent = parent,
        .x = 0.0f, .y = 0.0f, .w = 40.0f, .h = 20.0f,
        .label_at = lat, .label_len = llen,
        .value_at = vat, .value_len = vlen,
        .pos_in_set = pos, .set_size = sz,
        .role = role, .flags = flags,
    };
}

static bool ax_parent_chain_acyclic(id el, int max_steps) {
    id cur = el;
    for (int i = 0; i < max_steps && cur; i++) {
        cur = [(NSAccessibilityElement *)cur accessibilityParent];
    }
    return cur == nil;
}

// Removing a row must preserve the identity and order of the other rows, even
// when its parent disappears for one partial update and then arrives late.
static bool verify_a11y_row_updates(void) {
    UiMacA11y *ax = ui_mac_a11y_create(NULL, NULL, NULL);
    if (!ax) return false;
    UiA11yNode tree[] = {
        {.id = 1, .role = UI_A11Y_ROLE_GROUP},
        {.id = 2, .parent = 1, .role = UI_A11Y_ROLE_LIST},
        {.id = 3, .parent = 2, .role = UI_A11Y_ROLE_LIST_ITEM},
        {.id = 4, .parent = 2, .role = UI_A11Y_ROLE_LIST_ITEM, .flags = UI_A11Y_FLAG_SELECTED},
        {.id = 5, .parent = 1, .role = UI_A11Y_ROLE_BUTTON},
        {.id = 6, .role = UI_A11Y_ROLE_GROUP}
    };
    bool ok = ui_mac_a11y_update(ax, tree, 6, NULL, 0, NULL, 0, 4, true);
    NSArray *roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
    NSAccessibilityElement *group = roots.firstObject;
    NSArray *children = group.accessibilityChildren;
    NSAccessibilityElement *list = children.firstObject;
    NSAccessibilityElement *button = children.lastObject;
    NSAccessibilityElement *focused = (__bridge id)ui_mac_a11y_focused_element(ax);
    ok = ok && roots.count == 2 && children.count == 2 && list.accessibilityChildren.count == 2 &&
        focused && list.accessibilityChildren.lastObject == focused && focused.accessibilityParent == list;

    // Non-contiguous deletion, duplicate removal, missing id, plus a new row before focus.
    uint64_t gone[] = {6, 3, 3, 99};
    UiA11yNode next[] = {{.id = 7, .parent = 2, .role = UI_A11Y_ROLE_LIST_ITEM}, tree[3]};
    ok = ok && ui_mac_a11y_update(ax, next, 2, gone, 4, NULL, 0, 0, false);
    roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
    ok = ok && roots.count == 1 && roots.firstObject == group && group.accessibilityChildren.lastObject == button &&
        list.accessibilityChildren.count == 2 && list.accessibilityChildren.lastObject == focused &&
        ui_mac_a11y_focused_element(ax) == (__bridge void *)focused;
    NSAccessibilityElement *first = list.accessibilityChildren.firstObject;

    uint64_t orphan = 2;
    ok = ok && ui_mac_a11y_update(ax, NULL, 0, &orphan, 1, NULL, 0, 0, false);
    roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
    ok = ok && roots.count == 3 && roots[1] == first && roots[2] == focused && !focused.accessibilityParent &&
        list.accessibilityChildren.count == 0 && ![list accessibilityPerformPress];
    ok = ok && ui_mac_a11y_update(ax, &tree[1], 1, NULL, 0, NULL, 0, 0, false);
    roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
    NSAccessibilityElement *late = focused.accessibilityParent;
    ok = ok && roots.count == 1 && late && late != list && late.accessibilityParent == group &&
        late.accessibilityChildren.count == 2 && late.accessibilityChildren.firstObject == first &&
        late.accessibilityChildren.lastObject == focused;

    // A complete reordered declaration restores preorder. No duplicate after fallback.
    UiA11yNode full[] = {tree[0], tree[1], tree[3], next[0], tree[4]};
    ok = ok && ui_mac_a11y_update(ax, full, 5, NULL, 0, NULL, 0, 0, false) &&
        group.accessibilityChildren.count == 2 && group.accessibilityChildren.firstObject == late &&
        late.accessibilityChildren.count == 2 && late.accessibilityChildren.firstObject == focused;
    // Replace the focused object with a new generation of the same id.
    uint64_t old = 4;
    ok = ok && [focused isAccessibilitySelected] && [focused isAccessibilityFocused] &&
        ui_mac_a11y_update(ax, full, 5, &old, 1, NULL, 0, 4, true);
    NSAccessibilityElement *replacement = (__bridge id)ui_mac_a11y_focused_element(ax);
    ok = ok && replacement && replacement != focused && [replacement isAccessibilityFocused] &&
        ![focused isAccessibilitySelected] && ![focused isAccessibilityFocused] &&
        ![focused accessibilityPerformPress] && !focused.accessibilityParent;
    uint64_t rest[] = {4, 5, 2, 1, 7};
    ok = ok && ui_mac_a11y_update(ax, NULL, 0, rest, 5, NULL, 0, 0, false) &&
        ui_mac_a11y_node_count(ax) == 0 && !ui_mac_a11y_focused_element(ax) &&
        [(__bridge NSArray *)ui_mac_a11y_root_children(ax) count] == 0 &&
        ![button accessibilityPerformPress] && ![replacement isAccessibilityFocused] &&
        ![replacement accessibilityPerformPress] && group.accessibilityChildren.count == 0 &&
        !ui_mac_a11y_announce(ax, (const uint8_t *)"Hi", 2, true);
    ui_mac_a11y_destroy(ax);
    return ok;
}

// Exercises a11y_mac.m strictly headless (hostView == NULL): declaration order (no hash sort),
// cycle parentId clearing, focus guard on deleted/unknown ids, row count, and single label speech.
static bool verify_a11y_headless(void) {
    @autoreleasepool {
        UiMacA11y *ax = ui_mac_a11y_create(NULL, NULL, NULL);
        if (!ax) return false;
        static const char txt[] = "Flag" "Hello" "Title" "Status" "Online" "Same" "Row";
        const uint8_t *tb = (const uint8_t *)txt;
        uint64_t tl = sizeof(txt) - 1u;

        // 1. Declaration order preserved despite non-monotonic hash-like node IDs.
        UiA11yNode init_nodes[3] = {
            make_ax_node(0x9000uLL, 0uLL, UI_A11Y_ROLE_BUTTON, 0u, 0u, 4u, 0u, 0u, 0u, 0u),
            make_ax_node(0x1000uLL, 0uLL, UI_A11Y_ROLE_LABEL,  0u, 4u, 5u, 0u, 0u, 0u, 0u),
            make_ax_node(0x5000uLL, 0uLL, UI_A11Y_ROLE_HEADING, 0u, 9u, 5u, 0u, 0u, 0u, 0u),
        };
        bool ok = ui_mac_a11y_update(ax, init_nodes, 3u, NULL, 0u, tb, tl, 0x9000uLL, true);
        NSArray<NSAccessibilityElement *> *roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
        ok = ok && roots.count == 3
            && [[roots[0] accessibilityTitle] isEqualToString:@"Flag"]
            && [roots[0] accessibilityLabel] == nil
            && [roots[0] accessibilityValue] == nil
            && [[roots[1] accessibilityValue] isEqualToString:@"Hello"]
            && [roots[1] accessibilityLabel] == nil
            && [roots[1] accessibilityTitle] == nil
            && [[roots[2] accessibilityValue] isEqualToString:@"Title"]
            && [roots[2] accessibilityLabel] == nil
            && [roots[2] accessibilityTitle] == nil;

        // 2. Single-node property update preserves its declaration slot (middle stays middle).
        UiA11yNode upd_mid[1] = {
            make_ax_node(0x1000uLL, 0uLL, UI_A11Y_ROLE_LABEL, 0u, 14u, 6u, 20u, 6u, 0u, 0u),
        };
        ok = ok && ui_mac_a11y_update(ax, upd_mid, 1u, NULL, 0u, tb, tl, 0uLL, false);
        roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
        ok = ok && roots.count == 3
            && [[roots[0] accessibilityTitle] isEqualToString:@"Flag"]
            && [[roots[1] accessibilityLabel] isEqualToString:@"Status"]
            && [[roots[1] accessibilityValue] isEqualToString:@"Online"]
            && [[roots[2] accessibilityValue] isEqualToString:@"Title"];

        // 3. Matching label == value speaks only once (for LABEL and BUTTON).
        UiA11yNode dup_speech[3] = {
            make_ax_node(0x1000uLL, 0uLL, UI_A11Y_ROLE_LABEL, 0u, 26u, 4u, 26u, 4u, 0u, 0u),
            make_ax_node(0x9000uLL, 0uLL, UI_A11Y_ROLE_BUTTON, 0u, 0u, 4u, 0u, 4u, 0u, 0u),
            make_ax_node(0x2000uLL, 0uLL, UI_A11Y_ROLE_LIST_ITEM, 0u, 30u, 3u, 0u, 0u, 1u, 19u),
        };
        ok = ok && ui_mac_a11y_update(ax, dup_speech, 3u, NULL, 0u, tb, tl, 0uLL, false);
        roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
        // Existing nodes 0x1000 and 0x9000 swapped into slots {0, 1}; 0x5000 stays at 2; new 0x2000 at 3.
        ok = ok && roots.count == 4
            && [roots[0] accessibilityLabel] == nil && [[roots[0] accessibilityValue] isEqualToString:@"Same"]
            && [[roots[1] accessibilityTitle] isEqualToString:@"Flag"] && [roots[1] accessibilityValue] == nil
            && [[roots[2] accessibilityValue] isEqualToString:@"Title"]
            && [[roots[3] accessibilityLabel] isEqualToString:@"Row"] && [roots[3] accessibilityValue] == nil;

        // 4. Insert new node before existing node in same batch anchors it before that node.
        UiA11yNode ins_before[2] = {
            make_ax_node(0x7000uLL, 0uLL, UI_A11Y_ROLE_HEADING, 0u, 4u, 5u, 0u, 0u, 0u, 0u),
            make_ax_node(0x5000uLL, 0uLL, UI_A11Y_ROLE_HEADING, 0u, 9u, 5u, 0u, 0u, 0u, 0u),
        };
        ok = ok && ui_mac_a11y_update(ax, ins_before, 2u, NULL, 0u, tb, tl, 0uLL, false);
        roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
        ok = ok && roots.count == 5
            && [[roots[2] accessibilityValue] isEqualToString:@"Hello"]
            && [[roots[3] accessibilityValue] isEqualToString:@"Title"];

        // 5. Focus guard: live focus returns element; unknown/removed focus clears to NULL.
        ok = ok && ui_mac_a11y_focused_element(ax) != NULL;
        ok = ok && ui_mac_a11y_update(ax, NULL, 0u, NULL, 0u, NULL, 0u, 0xDEADBEEFuLL, true);
        ok = ok && ui_mac_a11y_focused_element(ax) == NULL;
        ok = ok && ui_mac_a11y_update(ax, NULL, 0u, NULL, 0u, NULL, 0u, 0x7000uLL, true);
        ok = ok && ui_mac_a11y_focused_element(ax) != NULL;
        uint64_t rem_focus = 0x7000uLL;
        ok = ok && ui_mac_a11y_update(ax, NULL, 0u, &rem_focus, 1u, NULL, 0u, 0uLL, false);
        ok = ok && ui_mac_a11y_focused_element(ax) == NULL;

        // 6. List row count skips leading Heading (set_size == 0).
        UiA11yNode list_nodes[3] = {
            make_ax_node(0xA000uLL, 0uLL, UI_A11Y_ROLE_LIST, 0u, 0u, 0u, 0u, 0u, 0u, 0u),
            make_ax_node(0xA001uLL, 0xA000uLL, UI_A11Y_ROLE_HEADING, 0u, 9u, 5u, 0u, 0u, 0u, 0u),
            make_ax_node(0xA002uLL, 0xA000uLL, UI_A11Y_ROLE_LIST_ITEM, 0u, 30u, 3u, 0u, 0u, 3u, 19u),
        };
        ok = ok && ui_mac_a11y_update(ax, list_nodes, 3u, NULL, 0u, tb, tl, 0uLL, false);
        roots = (__bridge NSArray *)ui_mac_a11y_root_children(ax);
        ok = ok && roots.count > 0 && [roots.lastObject accessibilityRowCount] == 19;

        ui_mac_a11y_destroy(ax);

        // 7. Parent cycles (2-node, 3-node + lasso, self-loop) clear parentId so accessibilityParent terminates.
        UiMacA11y *cax = ui_mac_a11y_create(NULL, NULL, NULL);
        if (!cax) return false;
        UiA11yNode cyc[7] = {
            make_ax_node(3uLL, 5uLL, UI_A11Y_ROLE_GROUP, 0u, 0u, 0u, 0u, 0u, 0u, 0u),
            make_ax_node(5uLL, 3uLL, UI_A11Y_ROLE_GROUP, 0u, 0u, 0u, 0u, 0u, 0u, 0u),
            make_ax_node(40uLL, 10uLL, UI_A11Y_ROLE_GROUP, 0u, 0u, 0u, 0u, 0u, 0u, 0u),
            make_ax_node(10uLL, 20uLL, UI_A11Y_ROLE_GROUP, 0u, 0u, 0u, 0u, 0u, 0u, 0u),
            make_ax_node(20uLL, 30uLL, UI_A11Y_ROLE_GROUP, 0u, 0u, 0u, 0u, 0u, 0u, 0u),
            make_ax_node(30uLL, 10uLL, UI_A11Y_ROLE_GROUP, 0u, 0u, 0u, 0u, 0u, 0u, 0u),
            make_ax_node(7uLL, 7uLL, UI_A11Y_ROLE_GROUP, 0u, 0u, 0u, 0u, 0u, 0u, 0u),
        };
        ok = ok && ui_mac_a11y_update(cax, cyc, 7u, NULL, 0u, NULL, 0u, 0uLL, false);
        NSArray<NSAccessibilityElement *> *croots = (__bridge NSArray *)ui_mac_a11y_root_children(cax);
        // 3 disjoint cyclic components -> exactly 3 roots; traverse entire tree and verify parent chains end at nil.
        ok = ok && croots.count == 3;
        NSMutableArray<NSAccessibilityElement *> *stack = [croots mutableCopy];
        NSUInteger visited = 0;
        while (stack.count > 0 && visited <= 16) {
            NSAccessibilityElement *cur = stack.lastObject;
            [stack removeLastObject];
            visited++;
            if (!ax_parent_chain_acyclic(cur, 10)) ok = false;
            NSArray *kids = [cur accessibilityChildren];
            if (kids) [stack addObjectsFromArray:kids];
        }
        ok = ok && visited == 7;
        ui_mac_a11y_destroy(cax);

        // 8. Switch accessibilityValue reports @0 (off), @1 (on), and @2 (indeterminate "mixed").
        UiMacA11y *sax = ui_mac_a11y_create(NULL, NULL, NULL);
        if (!sax) return false;
        const uint8_t stb[] = "Allmixed";
        UiA11yNode sw[3] = {
            make_ax_node(1uLL, 0uLL, UI_A11Y_ROLE_SWITCH, 0u, 0u, 3u, 0u, 0u, 0u, 0u),
            make_ax_node(2uLL, 0uLL, UI_A11Y_ROLE_SWITCH, UI_A11Y_FLAG_CHECKED, 0u, 3u, 0u, 0u, 0u, 0u),
            make_ax_node(3uLL, 0uLL, UI_A11Y_ROLE_SWITCH, 0u, 0u, 3u, 3u, 5u, 0u, 0u),
        };
        ok = ok && ui_mac_a11y_update(sax, sw, 3u, NULL, 0u, stb, sizeof(stb) - 1u, 0uLL, false);
        NSArray<NSAccessibilityElement *> *sroots = (__bridge NSArray *)ui_mac_a11y_root_children(sax);
        ok = ok && sroots.count == 3
            && [[sroots[0] accessibilityValue] isEqual:@0]
            && [[sroots[1] accessibilityValue] isEqual:@1]
            && [[sroots[2] accessibilityValue] isEqual:@2];
        // Checked takes precedence if both CHECKED and "mixed" are ever set.
        sw[2].flags = UI_A11Y_FLAG_CHECKED;
        ok = ok && ui_mac_a11y_update(sax, sw, 3u, NULL, 0u, stb, sizeof(stb) - 1u, 0uLL, false);
        ok = ok && [[sroots[2] accessibilityValue] isEqual:@1];
        ui_mac_a11y_destroy(sax);
        return ok && verify_a11y_row_updates();
    }
}

static void *poster_thread(void *raw) {
    PosterArg *arg = (PosterArg *)raw;
    usleep(5000);
    bool ok = blood_ui_post_event(arg->host, UI_EV_FOCUS, 0, 0, 0) == 1;
    ok = ok && blood_ui_post_event(arg->host, UI_EV_BLUR, 0, 0, 0) == 1;
    ok = ok && blood_ui_post_event(arg->host, 200u, 5u, -42, 1234) == 1;
    ok = ok && blood_ui_post_event(arg->host, 10u, 0, 0, 0) == 1;
    arg->ok = ok;
    return NULL;
}

@protocol SmokeUiWinDelegate <NSWindowDelegate>
@property (nonatomic, assign) uint64_t shellHandle;
@end

@interface SmokeFakeWindow : NSObject
@property (nonatomic, assign) BOOL inLiveResize;
@property (nonatomic, assign) NSWindowStyleMask styleMask;
#ifdef UI_METAL_TEST
@property (nonatomic, strong) NSToolbar *toolbar;
@property (nonatomic, assign) NSRect frame;
@property (nonatomic, assign) CGFloat toolbarFrameDelta;
@property (nonatomic, assign) BOOL rejectNilToolbar;
@property (nonatomic, assign) uint32_t setFrameCount;
@property (nonatomic, assign) BOOL lastSetFrameDisplay;
#endif
@end

@implementation SmokeFakeWindow
#ifdef UI_METAL_TEST
- (void)setToolbar:(NSToolbar *)toolbar {
    if (!toolbar && self.rejectNilToolbar) return;
    if ((_toolbar != nil) != (toolbar != nil) && self.toolbarFrameDelta != 0.0) {
        CGFloat d = toolbar ? self.toolbarFrameDelta : -self.toolbarFrameDelta;
        _frame.origin.y -= d;
        _frame.size.height += d;
    }
    _toolbar = toolbar;
}
- (void)setFrame:(NSRect)frame display:(BOOL)flag {
    _frame = frame;
    self.setFrameCount++;
    self.lastSetFrameDisplay = flag;
}
#endif
@end

#ifdef UI_METAL_TEST
extern void ui_shell_test_seed_flags(uint64_t host, uint8_t drag_owner, bool in_live_resize, bool sync_next, bool shadow_dirty);
extern uint32_t ui_shell_test_flags(uint64_t host);
extern uint32_t ui_shell_test_pack_wheel_mods(uint64_t flags, uint64_t phase, uint64_t momentum_phase, bool precise);
extern void ui_shell_test_set_cursor_view(uint64_t host, void *window_or_null, void *view_or_null, UiMacA11y *a11y_or_null);
extern uint32_t ui_shell_test_cursor_kind(uint64_t host);
extern void *ui_shell_test_nscursor(uint32_t kind);
extern bool ui_shell_test_async_wakes(void);
extern bool ui_shell_test_icon_ready_wake(void);
extern bool ui_shell_test_ime_repeat(void);
extern bool ui_shell_test_modal_present_no_glyph_budget(void);
#endif

#ifdef UI_METAL_TEST
@interface SmokeFakeToolbar : NSObject
@property (nonatomic, copy) NSString *identifier;
@property (nonatomic, weak) id delegate;
@property (nonatomic, copy) NSArray *items;
@end

@implementation SmokeFakeToolbar
@end

// Exercises UiWinDelegate's empty unified-toolbar detach/restore across full screen without WindowServer.
static bool verify_fullscreen_toolbar_delegate(void) {
    @autoreleasepool {
        Class cls = NSClassFromString(@"UiWinDelegate");
        if (!cls) return false;
        id<SmokeUiWinDelegate> del = [[cls alloc] init];
        if (![del respondsToSelector:@selector(windowWillEnterFullScreen:)]) return false;
        if (![del respondsToSelector:@selector(windowDidExitFullScreen:)]) return false;

        static const char title[] = "FsTb";
        uint64_t h = blood_ui_open(64u, 64u, (const uint8_t *)title, sizeof(title) - 1,
            UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_UNIFIED_TOOLBAR);
        if (h == 0uLL) return false;
        bool ok = true;

        SmokeFakeWindow *win = [[SmokeFakeWindow alloc] init];
        NSRect base = NSMakeRect(100.0, 200.0, 800.0, 600.0);
        win.frame = base;
        win.toolbarFrameDelta = 24.0;
        SmokeFakeToolbar *tb = [[SmokeFakeToolbar alloc] init];
        tb.identifier = @"blood.unified";
        tb.items = @[];
        win.toolbar = (NSToolbar *)(id)tb;
        win.frame = base;
        win.setFrameCount = 0u;

        NSNotification *enterNote = [NSNotification notificationWithName:NSWindowWillEnterFullScreenNotification object:win];
        NSNotification *exitNote = [NSNotification notificationWithName:NSWindowDidExitFullScreenNotification object:win];
        del.shellHandle = h;

        // 1. Mismatched or unattached window is ignored.
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && (id)win.toolbar == tb;

        ui_shell_test_set_cursor_view(h, (__bridge void *)win, NULL, NULL);
        SmokeFakeWindow *other = [[SmokeFakeWindow alloc] init];
        other.toolbar = (NSToolbar *)(id)tb;
        NSNotification *otherNote = [NSNotification notificationWithName:NSWindowWillEnterFullScreenNotification object:other];
        [del windowWillEnterFullScreen:otherNote];
        ok = ok && (id)other.toolbar == tb && (id)win.toolbar == tb;

        // 2. Non-unified window, custom identifier, delegate-backed, or non-empty toolbars stay attached.
        tb.identifier = @"custom.toolbar";
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && (id)win.toolbar == tb;
        tb.identifier = @"blood.unified";
        NSObject *tbDel = [[NSObject alloc] init];
        tb.delegate = tbDel;
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && (id)win.toolbar == tb;
        tb.delegate = nil;
        tb.items = @[@"item"];
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && (id)win.toolbar == tb;
        tb.items = @[];

        // 3. Enter full screen detaches empty blood.unified toolbar and preserves frame; repeat is idempotent.
        win.setFrameCount = 0u;
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && win.toolbar == nil && NSEqualRects(win.frame, base) && win.setFrameCount == 1u && !win.lastSetFrameDisplay;
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && win.toolbar == nil;

        // 4. Failed exit while still fullscreen keeps toolbar detached; exit while flag still set also keeps it detached.
        win.styleMask = NSWindowStyleMaskFullScreen;
        [del windowDidFailToExitFullScreen:(NSWindow *)(id)win];
        ok = ok && win.toolbar == nil;
        [del windowDidExitFullScreen:exitNote];
        ok = ok && win.toolbar == nil;

        // 5. Exit full screen restores the exact toolbar and preserves frame; repeat is idempotent.
        win.styleMask = 0;
        win.setFrameCount = 0u;
        [del windowDidExitFullScreen:exitNote];
        ok = ok && (id)win.toolbar == tb && NSEqualRects(win.frame, base) && win.setFrameCount == 1u && !win.lastSetFrameDisplay;
        [del windowDidExitFullScreen:exitNote];
        ok = ok && (id)win.toolbar == tb && win.setFrameCount == 1u;

        // 6. Failed enter restores toolbar BEFORE notifying observers, and an observer may close synchronously.
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        __block BOOL restoredBeforeNotify = NO;
        __block uint32_t failCount = 0u;
        id obs = [nc addObserverForName:@UI_MAC_WINDOW_DID_FAIL_TO_ENTER_FULLSCREEN_NOTIFICATION
                                 object:win
                                  queue:nil
                             usingBlock:^(NSNotification *note) {
            (void)note;
            failCount++;
            restoredBeforeNotify = ((id)win.toolbar == tb && NSEqualRects(win.frame, base));
        }];
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && win.toolbar == nil;
        [del windowDidFailToEnterFullScreen:(NSWindow *)(id)win];
        ok = ok && failCount == 1u && restoredBeforeNotify && (id)win.toolbar == tb;
        [nc removeObserver:obs];

        uint64_t hClose = blood_ui_open(64u, 64u, (const uint8_t *)title, sizeof(title) - 1,
            UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_UNIFIED_TOOLBAR);
        ok = ok && hClose != 0uLL;
        if (hClose != 0uLL) {
            SmokeFakeWindow *cw = [[SmokeFakeWindow alloc] init];
            cw.frame = base;
            cw.toolbar = (NSToolbar *)(id)tb;
            ui_shell_test_set_cursor_view(hClose, (__bridge void *)cw, NULL, NULL);
            del.shellHandle = hClose;
            __block BOOL closeSawRestored = NO;
            __block uint64_t pendingClose = hClose;
            id cobs = [nc addObserverForName:@UI_MAC_WINDOW_DID_FAIL_TO_ENTER_FULLSCREEN_NOTIFICATION
                                      object:cw
                                       queue:nil
                                  usingBlock:^(NSNotification *note) {
                (void)note;
                closeSawRestored = ((id)cw.toolbar == tb);
                uint64_t target = pendingClose;
                pendingClose = 0uLL;
                ui_shell_test_set_cursor_view(target, NULL, NULL, NULL);
                blood_ui_close(target);
            }];
            [del windowWillEnterFullScreen:[NSNotification notificationWithName:NSWindowWillEnterFullScreenNotification object:cw]];
            ok = ok && cw.toolbar == nil;
            [del windowDidFailToEnterFullScreen:(NSWindow *)(id)cw];
            [nc removeObserver:cobs];
            ok = ok && closeSawRestored && pendingClose == 0uLL && (id)cw.toolbar == tb
                && blood_ui_post_event(hClose, 1u, 0, 0, 0) == 0uLL;
            del.shellHandle = h;
        }

        // 7. External toolbar installed while in full screen is not clobbered and stashed toolbar is dropped.
        SmokeFakeToolbar *replacement = [[SmokeFakeToolbar alloc] init];
        replacement.identifier = @"external";
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && win.toolbar == nil;
        win.toolbar = (NSToolbar *)(id)replacement;
        [del windowDidExitFullScreen:exitNote];
        ok = ok && (id)win.toolbar == replacement;
        win.toolbar = nil;
        [del windowDidExitFullScreen:exitNote];
        ok = ok && win.toolbar == nil;
        win.toolbar = (NSToolbar *)(id)tb;
        win.frame = base;

        // 8. Non-unified shell ignores even an empty blood.unified toolbar.
        uint64_t hPlain = blood_ui_open(64u, 64u, (const uint8_t *)title, sizeof(title) - 1,
            UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON);
        ok = ok && hPlain != 0uLL;
        if (hPlain != 0uLL) {
            ui_shell_test_set_cursor_view(hPlain, (__bridge void *)other, NULL, NULL);
            del.shellHandle = hPlain;
            [del windowWillEnterFullScreen:otherNote];
            ok = ok && (id)other.toolbar == tb;
            ui_shell_test_set_cursor_view(hPlain, NULL, NULL, NULL);
            blood_ui_close(hPlain);
        }

        // 8b. Rejected detach (toolbar stayed non-nil) does not retain a stale stashed toolbar.
        del.shellHandle = h;
        win.rejectNilToolbar = YES;
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && (id)win.toolbar == tb;
        win.rejectNilToolbar = NO;
        win.toolbar = nil;
        [del windowDidExitFullScreen:exitNote];
        ok = ok && win.toolbar == nil;
        win.toolbar = (NSToolbar *)(id)tb;

        // 8c. Floating panel with UI_WINDOW_UNIFIED_TOOLBAR ignores empty blood.unified toolbar.
        uint64_t hPanel = blood_ui_open(64u, 64u, (const uint8_t *)title, sizeof(title) - 1,
            UI_WINDOW_FLOATING_PANEL | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_UNIFIED_TOOLBAR);
        ok = ok && hPanel != 0uLL;
        if (hPanel != 0uLL) {
            ui_shell_test_set_cursor_view(hPanel, (__bridge void *)other, NULL, NULL);
            del.shellHandle = hPanel;
            [del windowWillEnterFullScreen:otherNote];
            ok = ok && (id)other.toolbar == tb;
            ui_shell_test_set_cursor_view(hPanel, NULL, NULL, NULL);
            blood_ui_close(hPanel);
        }

        // 8d. Becoming key mid-enter does not restore early; background tab / direct fullscreen syncs on becomeKey and didEnter;
        //     zero toolbarFrameDelta skips setFrame:display:.
        NSNotification *didEnterNote = [NSNotification notificationWithName:NSWindowDidEnterFullScreenNotification object:win];
        NSNotification *keyNote = [NSNotification notificationWithName:NSWindowDidBecomeKeyNotification object:win];
        win.toolbarFrameDelta = 0.0;
        win.setFrameCount = 0u;
        win.styleMask = 0;
        del.shellHandle = h;
        [del windowWillEnterFullScreen:enterNote];
        ok = ok && win.toolbar == nil && win.setFrameCount == 0u;
        // Mid-enter (before NSWindowStyleMaskFullScreen is set): didBecomeKey must keep toolbar stashed.
        [del windowDidBecomeKey:keyNote];
        ok = ok && win.toolbar == nil;
        // Complete enter, then simulate exiting full screen from another tab (didExit skipped on this tab).
        win.styleMask = NSWindowStyleMaskFullScreen;
        [del windowDidEnterFullScreen:didEnterNote];
        ok = ok && win.toolbar == nil;
        win.styleMask = 0;
        [del windowDidBecomeKey:keyNote];
        ok = ok && (id)win.toolbar == tb && win.setFrameCount == 0u;
        // Background tab enters full screen via another tab (willEnter skipped): becomeKey stashes.
        win.styleMask = NSWindowStyleMaskFullScreen;
        [del windowDidBecomeKey:keyNote];
        ok = ok && win.toolbar == nil;
        win.styleMask = 0;
        [del windowDidExitFullScreen:exitNote];
        ok = ok && (id)win.toolbar == tb;
        // Direct restore into full screen (didEnter without prior willEnter): didEnter stashes.
        win.styleMask = NSWindowStyleMaskFullScreen;
        [del windowDidEnterFullScreen:didEnterNote];
        ok = ok && win.toolbar == nil;
        win.styleMask = 0;
        [del windowDidExitFullScreen:exitNote];
        ok = ok && (id)win.toolbar == tb;
        win.toolbarFrameDelta = 24.0;

        // 9. Closing while in full screen releases the stashed toolbar without restoring or leaking.
        __weak SmokeFakeToolbar *weakTb = nil;
        @autoreleasepool {
            SmokeFakeToolbar *ephemeral = [[SmokeFakeToolbar alloc] init];
            ephemeral.identifier = @"blood.unified";
            ephemeral.items = @[];
            weakTb = ephemeral;
            other.toolbar = nil;
            win.toolbar = (NSToolbar *)(id)ephemeral;
            del.shellHandle = h;
            [del windowWillEnterFullScreen:enterNote];
            ok = ok && win.toolbar == nil;
            del.shellHandle = 0uLL;
            ui_shell_test_set_cursor_view(h, NULL, NULL, NULL);
            blood_ui_close(h);
        }
        ok = ok && win.toolbar == nil && weakTb == nil;
        return ok;
    }
}
#endif


// Exercises UiWinDelegate's failed full-screen transition callbacks without touching WindowServer.
static bool verify_fullscreen_fail_delegate(void) {
    @autoreleasepool {
        Class cls = NSClassFromString(@"UiWinDelegate");
        if (!cls) return false;
        id<SmokeUiWinDelegate> del = [[cls alloc] init];
        if (![del respondsToSelector:@selector(windowDidFailToEnterFullScreen:)]) return false;
        if (![del respondsToSelector:@selector(windowDidFailToExitFullScreen:)]) return false;

        SmokeFakeWindow *fake = [[SmokeFakeWindow alloc] init];
        NSWindow *win = (NSWindow *)(id)fake;
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        __block uint32_t enter_n = 0u;
        __block uint32_t exit_n = 0u;
        __block __unsafe_unretained id last_obj = nil;
        __block uint64_t close_on_enter = 0uLL;
        id enter_obs = [nc addObserverForName:@UI_MAC_WINDOW_DID_FAIL_TO_ENTER_FULLSCREEN_NOTIFICATION
                                       object:nil
                                        queue:nil
                                   usingBlock:^(NSNotification *note) {
            enter_n++;
            last_obj = note.object;
            if (close_on_enter != 0uLL) {
                uint64_t target = close_on_enter;
                close_on_enter = 0uLL;
                blood_ui_close(target);
            }
        }];
        id exit_obs = [nc addObserverForName:@UI_MAC_WINDOW_DID_FAIL_TO_EXIT_FULLSCREEN_NOTIFICATION
                                      object:nil
                                       queue:nil
                                  usingBlock:^(NSNotification *note) {
            exit_n++;
            last_obj = note.object;
        }];

        static const char title[] = "FsFail";
        uint64_t h = blood_ui_open(64u, 64u, (const uint8_t *)title, sizeof(title) - 1,
            UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON);
        bool ok = (h != 0uLL);
        if (ok) {
            // Detached delegate (shellHandle == 0) ignores callbacks.
            del.shellHandle = 0uLL;
            [del windowDidFailToEnterFullScreen:win];
            [del windowDidFailToExitFullScreen:win];
            ok = ok && enter_n == 0u && exit_n == 0u;

            // nil window is a safe no-op even when attached.
            del.shellHandle = h;
            id nil_win = nil;
            [del windowDidFailToEnterFullScreen:nil_win];
            [del windowDidFailToExitFullScreen:nil_win];
            ok = ok && enter_n == 0u && exit_n == 0u;

            // Active live resize stays set while drag owner clears and sync/shadow mark dirty.
            fake.inLiveResize = YES;
            fake.styleMask = 0;
#ifdef UI_METAL_TEST
            ui_shell_test_seed_flags(h, 1u, true, false, false);
#endif
            [del windowDidFailToEnterFullScreen:win];
            ok = ok && enter_n == 1u && exit_n == 0u && last_obj == fake;
#ifdef UI_METAL_TEST
            ok = ok && ui_shell_test_flags(h) == (2u | 4u | 8u);
#endif

            // Stale live resize clears when the window is no longer in live resize.
            fake.inLiveResize = NO;
            fake.styleMask = 0;
            last_obj = nil;
#ifdef UI_METAL_TEST
            ui_shell_test_seed_flags(h, 2u, true, false, false);
#endif
            [del windowDidFailToEnterFullScreen:win];
            ok = ok && enter_n == 2u && exit_n == 0u && last_obj == fake;
#ifdef UI_METAL_TEST
            ok = ok && ui_shell_test_flags(h) == (4u | 8u);
#endif

            // Failed exit while still fullscreen clears drag/live-resize and skips shadow_dirty.
            fake.inLiveResize = NO;
            fake.styleMask = NSWindowStyleMaskFullScreen;
            last_obj = nil;
#ifdef UI_METAL_TEST
            ui_shell_test_seed_flags(h, 1u, true, false, false);
#endif
            [del windowDidFailToExitFullScreen:win];
            ok = ok && enter_n == 2u && exit_n == 1u && last_obj == fake;
#ifdef UI_METAL_TEST
            ok = ok && ui_shell_test_flags(h) == 4u;
#endif

            // Observer may close the shell synchronously without deferring or deadlocking.
            close_on_enter = h;
            [del windowDidFailToEnterFullScreen:win];
            ok = ok && enter_n == 3u && close_on_enter == 0uLL
                && blood_ui_post_event(h, 1u, 0, 0, 0) == 0uLL;
            h = 0uLL;

            // Closed shell handle no longer posts notifications.
            [del windowDidFailToExitFullScreen:win];
            ok = ok && exit_n == 1u;
        }
        del.shellHandle = 0uLL;
        if (h != 0uLL) blood_ui_close(h);
        [nc removeObserver:enter_obs];
        [nc removeObserver:exit_obs];
#ifdef UI_METAL_TEST
        ok = ok && verify_fullscreen_toolbar_delegate();
#endif
        return ok;
    }
}

// Exercises NSEventPhase -> UI_WHEEL_* bit packing, disjointness from UI_MOD_*, and inbox
// preservation (no coalescing or zero-delta drops across trackpad scroll phase transitions).
static bool verify_scroll_phase_encoding(void) {
    _Static_assert((UI_WHEEL_PHASE_MASK & UI_WHEEL_MOMENTUM_MASK) == 0u, "phase/momentum overlap");
    _Static_assert((UI_WHEEL_PHASE_MASK & UI_WHEEL_PRECISE) == 0u, "phase/precise overlap");
    _Static_assert((UI_WHEEL_MOMENTUM_MASK & UI_WHEEL_PRECISE) == 0u, "momentum/precise overlap");
    _Static_assert(((UI_WHEEL_PHASE_MASK | UI_WHEEL_MOMENTUM_MASK | UI_WHEEL_PRECISE)
        & (UI_MOD_CMD | UI_MOD_SHIFT | UI_MOD_OPT | UI_MOD_CTRL | UI_MOD_REPEAT)) == 0u, "wheel/mod overlap");

    bool ok = true;
#ifdef UI_METAL_TEST
    const NSEventPhase ns_phases[7] = {
        NSEventPhaseNone, NSEventPhaseMayBegin, NSEventPhaseBegan, NSEventPhaseChanged,
        NSEventPhaseStationary, NSEventPhaseEnded, NSEventPhaseCancelled,
    };
    const uint32_t wire_phases[7] = {
        UI_WHEEL_PHASE_NONE, UI_WHEEL_PHASE_MAY_BEGIN, UI_WHEEL_PHASE_BEGAN, UI_WHEEL_PHASE_CHANGED,
        UI_WHEEL_PHASE_STATIONARY, UI_WHEEL_PHASE_ENDED, UI_WHEEL_PHASE_CANCELLED,
    };
    const NSEventModifierFlags ns_mods[4] = {
        NSEventModifierFlagCommand, NSEventModifierFlagShift,
        NSEventModifierFlagOption, NSEventModifierFlagControl,
    };
    const uint32_t all_used = UI_MOD_CMD | UI_MOD_SHIFT | UI_MOD_OPT | UI_MOD_CTRL
        | UI_WHEEL_PHASE_MASK | UI_WHEEL_MOMENTUM_MASK | UI_WHEEL_PRECISE | UI_WHEEL_NOTCH;
    for (int pi = 0; pi < 7 && ok; pi++) {
        for (int mi = 0; mi < 7 && ok; mi++) {
            for (int pr = 0; pr < 2 && ok; pr++) {
                for (uint32_t mb = 0u; mb < 16u && ok; mb++) {
                    NSEventModifierFlags flags = 0;
                    for (uint32_t b = 0u; b < 4u; b++) {
                        if ((mb & (1u << b)) != 0u) flags |= ns_mods[b];
                    }
                    uint32_t packed = ui_shell_test_pack_wheel_mods(
                        (uint64_t)flags, (uint64_t)ns_phases[pi], (uint64_t)ns_phases[mi], pr != 0
                    );
                    uint32_t want = mb
                        | (wire_phases[pi] << UI_WHEEL_PHASE_SHIFT)
                        | (wire_phases[mi] << UI_WHEEL_MOMENTUM_SHIFT)
                        | (pr != 0 ? UI_WHEEL_PRECISE : UI_WHEEL_NOTCH);
                    ok = ok && packed == want && (packed & ~all_used) == 0u;
                }
            }
        }
    }
    // Unknown future phase bit maps to None; multi-bit NS_OPTIONS masks prefer terminal phases.
    ok = ok && ui_shell_test_pack_wheel_mods(0uLL, (1uLL << 12), (1uLL << 15), false) == UI_WHEEL_NOTCH;
    ok = ok && ((ui_shell_test_pack_wheel_mods(0uLL, NSEventPhaseEnded | NSEventPhaseChanged, 0uLL, false)
        & UI_WHEEL_PHASE_MASK) >> UI_WHEEL_PHASE_SHIFT) == UI_WHEEL_PHASE_ENDED;
    ok = ok && ((ui_shell_test_pack_wheel_mods(0uLL, NSEventPhaseCancelled | NSEventPhaseEnded, 0uLL, false)
        & UI_WHEEL_PHASE_MASK) >> UI_WHEEL_PHASE_SHIFT) == UI_WHEEL_PHASE_CANCELLED;
#endif

    static const char stitle[] = "ScrollPhase";
    uint64_t hs = blood_ui_open(64u, 64u, (const uint8_t *)stitle, sizeof(stitle) - 1,
        UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON);
    if (!hs) return false;
    const uint32_t mods_seq[7] = {
        (UI_WHEEL_PHASE_MAY_BEGIN << UI_WHEEL_PHASE_SHIFT) | UI_WHEEL_PRECISE,
        (UI_WHEEL_PHASE_BEGAN << UI_WHEEL_PHASE_SHIFT) | UI_WHEEL_PRECISE | UI_MOD_SHIFT,
        (UI_WHEEL_PHASE_CHANGED << UI_WHEEL_PHASE_SHIFT) | UI_WHEEL_PRECISE | UI_MOD_SHIFT,
        (UI_WHEEL_PHASE_CHANGED << UI_WHEEL_PHASE_SHIFT) | UI_WHEEL_PRECISE | UI_MOD_SHIFT,
        (UI_WHEEL_PHASE_ENDED << UI_WHEEL_PHASE_SHIFT) | UI_WHEEL_PRECISE,
        (UI_WHEEL_PHASE_BEGAN << UI_WHEEL_MOMENTUM_SHIFT) | UI_WHEEL_PRECISE | UI_MOD_CMD,
        (UI_WHEEL_PHASE_CANCELLED << UI_WHEEL_PHASE_SHIFT) | UI_WHEEL_PRECISE,
    };
    const int32_t dy_seq[7] = { 0, -16, -32, -8, 0, -24, 0 };
    for (int i = 0; i < 7 && ok; i++) {
        ok = ok && blood_ui_post_event(hs, 6u, mods_seq[i], 0, dy_seq[i]) == 1uLL;
    }
    HostEvent got[8] = { 0 };
    uint64_t n = blood_ui_poll(hs, 0, got, 8);
    ok = ok && n == 7uLL;
    for (int i = 0; i < 7 && ok; i++) {
        ok = ok && got[i].kind == 6u && got[i].mods == mods_seq[i] && got[i].a == 0 && got[i].b == dy_seq[i];
    }
    blood_ui_close(hs);
    return ok;
}

@interface SmokeFakeCursorWindow : NSObject
@property (nonatomic, assign) uint32_t invalidations;
@property (nonatomic, unsafe_unretained) id lastView;
- (void)invalidateCursorRectsForView:(NSView *)view;
@end

@implementation SmokeFakeCursorWindow
- (void)invalidateCursorRectsForView:(NSView *)view {
    self.invalidations++;
    self.lastView = view;
}
@end

@interface SmokeFakeCursorView : NSView
@property (nonatomic, strong) SmokeFakeCursorWindow *fakeWindow;
@property (nonatomic, assign) NSRect fakeVisibleRect;
@property (nonatomic, assign) uint32_t rectCount;
@property (nonatomic, assign) NSRect lastRect;
@property (nonatomic, unsafe_unretained) NSCursor *lastCursor;
- (void)clearRecordedRects;
@end

@implementation SmokeFakeCursorView
- (BOOL)isFlipped { return YES; }
- (NSWindow *)window { return (NSWindow *)(id)self.fakeWindow; }
- (NSRect)visibleRect { return self.fakeVisibleRect; }
- (void)clearRecordedRects {
    self.rectCount = 0u;
    self.lastRect = NSZeroRect;
    self.lastCursor = nil;
}
- (void)addCursorRect:(NSRect)rect cursor:(NSCursor *)object {
    self.rectCount++;
    self.lastRect = rect;
    self.lastCursor = object;
}
@end

@interface NSView (SmokeCursorMetalHandle)
@property (nonatomic, assign) uint64_t shellHandle;
@end

#ifdef UI_METAL_TEST
typedef struct {
    __unsafe_unretained SmokeFakeCursorWindow *win;
    NSRect visible;
    uint32_t rect_count;
    NSRect last_rect;
    __unsafe_unretained NSCursor *last_cursor;
} SmokeMetalCursorProbe;

static SmokeMetalCursorProbe g_smoke_mv_probe;

static id smoke_mv_window(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    return g_smoke_mv_probe.win;
}

static NSRect smoke_mv_visible_rect(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    return g_smoke_mv_probe.visible;
}

static void smoke_mv_add_cursor_rect(id self, SEL _cmd, NSRect rect, NSCursor *cursor) {
    (void)self; (void)_cmd;
    g_smoke_mv_probe.rect_count++;
    g_smoke_mv_probe.last_rect = rect;
    g_smoke_mv_probe.last_cursor = cursor;
}

static void smoke_mv_discard_cursor_rects(id self, SEL _cmd) {
    (void)self; (void)_cmd;
}

static Class smoke_cursor_metal_view_class(void) {
    static Class sub = Nil;
    if (sub) return sub;
    Class base = NSClassFromString(@"UiMetalView");
    if (!base) return Nil;
    Class cls = objc_allocateClassPair(base, "SmokeCursorMetalView", 0);
    if (!cls) return NSClassFromString(@"SmokeCursorMetalView");
    class_addMethod(cls, @selector(window), (IMP)smoke_mv_window, "@@:");
    class_addMethod(cls, @selector(visibleRect), (IMP)smoke_mv_visible_rect, "{CGRect={CGPoint=dd}{CGSize=dd}}@:");
    class_addMethod(cls, @selector(addCursorRect:cursor:), (IMP)smoke_mv_add_cursor_rect, "v@:{CGRect={CGPoint=dd}{CGSize=dd}}@");
    class_addMethod(cls, @selector(discardCursorRects), (IMP)smoke_mv_discard_cursor_rects, "v@:");
    objc_registerClassPair(cls);
    sub = cls;
    return sub;
}

typedef struct {
    uint64_t host;
    uint32_t kind;
    uint64_t rc;
} CursorThreadArg;

static void *cursor_setter_thread(void *raw) {
    CursorThreadArg *arg = (CursorThreadArg *)raw;
    arg->rc = blood_ui_set_cursor(arg->host, arg->kind);
    return NULL;
}

static Class smoke_cursor_overlay_view_class(void) {
    static Class sub = Nil;
    if (sub) return sub;
    Class base = NSClassFromString(@"UiOverlayMetalView");
    if (!base) return Nil;
    Class cls = objc_allocateClassPair(base, "SmokeCursorOverlayView", 0);
    if (!cls) return NSClassFromString(@"SmokeCursorOverlayView");
    class_addMethod(cls, @selector(addCursorRect:cursor:), (IMP)smoke_mv_add_cursor_rect, "v@:{CGRect={CGPoint=dd}{CGSize=dd}}@");
    class_addMethod(cls, @selector(discardCursorRects), (IMP)smoke_mv_discard_cursor_rects, "v@:");
    objc_registerClassPair(cls);
    sub = cls;
    return sub;
}

typedef struct {
    uint64_t host;
    ClipRect rect;
    uint64_t count;
    uint64_t blocking_len;
    uint64_t rc;
} OverlayThreadArg;

static void *overlay_setter_thread(void *raw) {
    OverlayThreadArg *arg = (OverlayThreadArg *)raw;
    arg->rc = blood_ui_set_overlay_hits(arg->host, arg->count > 0uLL ? &arg->rect : NULL, arg->count, arg->blocking_len);
    return NULL;
}

void ui_shell_test_set_overlay_view(uint64_t host, void *overlay_or_null);
uint32_t ui_shell_test_overlay_state(uint64_t host);
bool ui_shell_test_overlay_blocks_view(uint64_t host, bool overlay_active, void *view_or_null);
bool ui_shell_test_sync_overlay(uint64_t host, void *root_or_null, void *metal_view_or_null, bool want_ov, void **out_overlay);
#endif

static UiA11yNode make_ax_box(uint64_t id, uint64_t parent, uint8_t role, uint8_t flags,
                              float x, float y, float w, float h) {
    return (UiA11yNode){
        .id = id, .parent = parent,
        .x = x, .y = y, .w = w, .h = h,
        .role = role, .flags = flags,
    };
}

// Exercises pointer cursor mapping, idempotency, UiMetalView resetCursorRects/cursorUpdate:,
// and a11y_mac cursor-rect churn filtering without touching WindowServer.
static bool verify_pointer_cursor_and_a11y_rects(void) {
    @autoreleasepool {
        bool ok = true;

        // 1. a11y_mac quantized visible cursor-rect churn filtering.
        SmokeFakeCursorWindow *win = [[SmokeFakeCursorWindow alloc] init];
        SmokeFakeCursorView *view = [[SmokeFakeCursorView alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
        view.fakeWindow = nil;
        view.fakeVisibleRect = NSMakeRect(0, 0, 200, 100);
        UiMacA11y *ax = ui_mac_a11y_create((__bridge void *)view, NULL, NULL);
        if (!ax) return false;

        // Detached (window == nil) never invalidates, and when a window attaches later it starts fresh.
        UiA11yNode field = make_ax_box(10, 0, UI_A11Y_ROLE_TEXT_FIELD, 0u, 10.0f, 20.0f, 80.0f, 24.0f);
        ok = ok && ui_mac_a11y_update(ax, &field, 1, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 0u;
        uint64_t rem10 = 10;
        ok = ok && ui_mac_a11y_update(ax, NULL, 0, &rem10, 1, NULL, 0, 0, false);
        ok = ok && win.invalidations == 0u;

        view.fakeWindow = win;
        // Non-field, empty field, off-screen field, off-screen move, disabled field: 0 invalidations.
        UiA11yNode noise[] = {
            make_ax_box(1, 0, UI_A11Y_ROLE_GROUP, 0u, 0.0f, 0.0f, 200.0f, 100.0f),
            make_ax_box(2, 1, UI_A11Y_ROLE_BUTTON, 0u, 5.0f, 5.0f, 40.0f, 20.0f),
            make_ax_box(3, 1, UI_A11Y_ROLE_TEXT_FIELD, 0u, 10.0f, 10.0f, 0.0f, 20.0f),
            make_ax_box(4, 1, UI_A11Y_ROLE_TEXT_FIELD, 0u, 10.0f, -100.0f, 80.0f, 20.0f),
            make_ax_box(5, 1, UI_A11Y_ROLE_TEXT_FIELD, UI_A11Y_FLAG_DISABLED, 10.0f, 50.0f, 80.0f, 20.0f),
        };
        ok = ok && ui_mac_a11y_update(ax, noise, 5, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 0u;

        UiA11yNode off_moved = make_ax_box(4, 1, UI_A11Y_ROLE_TEXT_FIELD, 0u, 10.0f, -200.0f, 80.0f, 20.0f);
        ok = ok && ui_mac_a11y_update(ax, &off_moved, 1, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 0u;

        // Visible enabled field added: 1 invalidation.
        UiA11yNode vis = make_ax_box(6, 1, UI_A11Y_ROLE_TEXT_FIELD, 0u, 10.0f, 20.0f, 80.0f, 24.0f);
        ok = ok && ui_mac_a11y_update(ax, &vis, 1, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 1u && win.lastView == view;

        // Repeat identical rect with label/flag (non-disabled) changes: still 1 invalidation.
        const uint8_t txt[] = "hello";
        UiA11yNode vis_meta = make_ax_box(6, 1, UI_A11Y_ROLE_TEXT_FIELD, UI_A11Y_FLAG_SELECTED | UI_A11Y_FLAG_CHECKED,
                                          10.0f, 20.0f, 80.0f, 24.0f);
        vis_meta.value_at = 0u;
        vis_meta.value_len = 5u;
        ok = ok && ui_mac_a11y_update(ax, &vis_meta, 1, NULL, 0, txt, 5, 0, false);
        ok = ok && win.invalidations == 1u;

        // Sub-pixel jitter snapping to the exact same integral rect (10, 20, 80, 24): still 1.
        UiA11yNode vis_jitter = make_ax_box(6, 1, UI_A11Y_ROLE_TEXT_FIELD, 0u, 10.1f, 20.2f, 80.0f, 23.9f);
        ok = ok && ui_mac_a11y_update(ax, &vis_jitter, 1, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 1u;

        // Unrelated sibling button move: still 1.
        UiA11yNode btn_moved = make_ax_box(2, 1, UI_A11Y_ROLE_BUTTON, 0u, 12.0f, 5.0f, 40.0f, 20.0f);
        ok = ok && ui_mac_a11y_update(ax, &btn_moved, 1, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 1u;

        // Visible move by 4pt: 2 invalidations.
        UiA11yNode vis_moved = make_ax_box(6, 1, UI_A11Y_ROLE_TEXT_FIELD, 0u, 14.0f, 20.0f, 80.0f, 24.0f);
        ok = ok && ui_mac_a11y_update(ax, &vis_moved, 1, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 2u;

        // Explicit cursor override suppresses invalidations while fields move/are added.
        ui_mac_a11y_set_cursor_override(ax, true);
        UiA11yNode ov_nodes[] = {
            make_ax_box(6, 1, UI_A11Y_ROLE_TEXT_FIELD, 0u, 30.0f, 20.0f, 80.0f, 24.0f),
            make_ax_box(7, 1, UI_A11Y_ROLE_TEXT_FIELD, 0u, 30.0f, 60.0f, 60.0f, 20.0f),
        };
        ok = ok && ui_mac_a11y_update(ax, ov_nodes, 2, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 2u;

        // Clearing override + syncing snapshots the new rects without bumping invalidations.
        ui_mac_a11y_set_cursor_override(ax, false);
        ui_mac_a11y_sync_cursor_rects(ax);
        ok = ok && win.invalidations == 2u;
        ok = ok && ui_mac_a11y_update(ax, ov_nodes, 2, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 2u;

        [view clearRecordedRects];
        ui_mac_a11y_reset_cursor_rects(ax);
        ok = ok && view.rectCount == 2u && view.lastCursor == [NSCursor IBeamCursor]
            && NSEqualRects(view.lastRect, NSMakeRect(30, 60, 60, 20));

        // Parent group scroll shifts child fields visibly: 3 invalidations.
        UiA11yNode grp_moved = make_ax_box(1, 0, UI_A11Y_ROLE_GROUP, 0u, 0.0f, 10.0f, 200.0f, 100.0f);
        ok = ok && ui_mac_a11y_update(ax, &grp_moved, 1, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 3u;

        // Disabling a visible field invalidates (4); removing the disabled field does not (still 4).
        UiA11yNode f7_dis = make_ax_box(7, 1, UI_A11Y_ROLE_TEXT_FIELD, UI_A11Y_FLAG_DISABLED, 30.0f, 60.0f, 60.0f, 20.0f);
        ok = ok && ui_mac_a11y_update(ax, &f7_dis, 1, NULL, 0, NULL, 0, 0, false);
        ok = ok && win.invalidations == 4u;
        uint64_t rem7 = 7;
        ok = ok && ui_mac_a11y_update(ax, NULL, 0, &rem7, 1, NULL, 0, 0, false);
        ok = ok && win.invalidations == 4u;

        // Removing the remaining visible field invalidates (5).
        uint64_t rem6 = 6;
        ok = ok && ui_mac_a11y_update(ax, NULL, 0, &rem6, 1, NULL, 0, 0, false);
        ok = ok && win.invalidations == 5u;

        ui_mac_a11y_destroy(ax);
        view.fakeWindow = nil;

#ifdef UI_METAL_TEST
        // 2. NSCursor mapping, invalid-value rejection/clamping, idempotency, and UiMetalView resetCursorRects.
        ok = ok && ui_shell_test_nscursor(UI_CURSOR_DEFAULT) == (__bridge void *)[NSCursor arrowCursor];
        ok = ok && ui_shell_test_nscursor(UI_CURSOR_POINTER) == (__bridge void *)[NSCursor pointingHandCursor];
        ok = ok && ui_shell_test_nscursor(UI_CURSOR_TEXT) == (__bridge void *)[NSCursor IBeamCursor];
        ok = ok && ui_shell_test_nscursor(UI_CURSOR_RESIZE_EW) == (__bridge void *)[NSCursor resizeLeftRightCursor];
        ok = ok && ui_shell_test_nscursor(UI_CURSOR_RESIZE_NS) == (__bridge void *)[NSCursor resizeUpDownCursor];
        ok = ok && ui_shell_test_nscursor(5u) == (__bridge void *)[NSCursor arrowCursor];
        ok = ok && ui_shell_test_nscursor(999u) == (__bridge void *)[NSCursor arrowCursor];

        static const char ctitle[] = "Cursor";
        uint64_t h = blood_ui_open(200u, 100u, (const uint8_t *)ctitle, sizeof(ctitle) - 1,
            UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X);
        Class mvCls = smoke_cursor_metal_view_class();
        ok = ok && h != 0uLL && mvCls != Nil;
        if (h != 0uLL && mvCls != Nil) {
            SmokeFakeCursorWindow *mwin = [[SmokeFakeCursorWindow alloc] init];
            g_smoke_mv_probe = (SmokeMetalCursorProbe){ 0 };
            NSView *mv = [[mvCls alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
            g_smoke_mv_probe.win = mwin;
            g_smoke_mv_probe.visible = NSMakeRect(0, 0, 200, 100);
            mv.shellHandle = h;
            UiMacA11y *mv_ax = ui_mac_a11y_create((__bridge void *)mv, NULL, NULL);
            ui_shell_test_set_cursor_view(h, (__bridge void *)mwin, (__bridge void *)mv, mv_ax);

            UiA11yNode mf = make_ax_box(1, 0, UI_A11Y_ROLE_TEXT_FIELD, 0u, 12.0f, 16.0f, 70.0f, 22.0f);
            ok = ok && blood_ui_a11y_update(h, &mf, 1, NULL, 0, NULL, 0, 0, 0uLL) == 1uLL;
            ok = ok && mwin.invalidations == 1u;
            mwin.invalidations = 0u;

            // Default -> Default: no-op (0 invalidations); invalid handle / kind rejected without state change.
            ok = ok && blood_ui_set_cursor(0uLL, UI_CURSOR_POINTER) == 0uLL;
            ok = ok && blood_ui_set_cursor(h, UI_CURSOR_DEFAULT) == 1uLL && mwin.invalidations == 0u;
            ok = ok && blood_ui_set_cursor(h, 5u) == 0uLL && ui_shell_test_cursor_kind(h) == UI_CURSOR_DEFAULT && mwin.invalidations == 0u;
            ok = ok && blood_ui_set_cursor(h, UINT32_MAX) == 0uLL && mwin.invalidations == 0u;

            // Default -> Pointer (1), repeated Pointer (still 1), invalid keeps Pointer (still 1).
            ok = ok && blood_ui_set_cursor(h, UI_CURSOR_POINTER) == 1uLL && mwin.invalidations == 1u;
            ok = ok && ui_shell_test_cursor_kind(h) == UI_CURSOR_POINTER;
            ok = ok && blood_ui_set_cursor(h, UI_CURSOR_POINTER) == 1uLL && mwin.invalidations == 1u;
            ok = ok && blood_ui_set_cursor(h, 77u) == 0uLL && ui_shell_test_cursor_kind(h) == UI_CURSOR_POINTER && mwin.invalidations == 1u;

            // While Pointer is active, moving the text field does NOT invalidate cursor rects.
            UiA11yNode mf2 = make_ax_box(1, 0, UI_A11Y_ROLE_TEXT_FIELD, 0u, 40.0f, 30.0f, 70.0f, 22.0f);
            ok = ok && blood_ui_a11y_update(h, &mf2, 1, NULL, 0, NULL, 0, 0, 0uLL) == 1uLL;
            ok = ok && mwin.invalidations == 1u;

            // resetCursorRects installs pointingHandCursor over bounds (not a11y IBeamCursor).
            g_smoke_mv_probe.rect_count = 0u;
            g_smoke_mv_probe.last_cursor = nil;
            [mv resetCursorRects];
            ok = ok && g_smoke_mv_probe.rect_count == 1u
                && g_smoke_mv_probe.last_cursor == [NSCursor pointingHandCursor]
                && NSEqualRects(g_smoke_mv_probe.last_rect, NSMakeRect(0, 0, 200, 100));

            // cursorUpdate: applies pointingHandCursor without crashing headless.
            id nil_ev = nil;
            [mv cursorUpdate:nil_ev];

            // ResizeEW -> ResizeNS -> Default.
            ok = ok && blood_ui_set_cursor(h, UI_CURSOR_RESIZE_EW) == 1uLL && mwin.invalidations == 2u;
            g_smoke_mv_probe.rect_count = 0u;
            [mv resetCursorRects];
            ok = ok && g_smoke_mv_probe.rect_count == 1u
                && g_smoke_mv_probe.last_cursor == [NSCursor resizeLeftRightCursor];

            ok = ok && blood_ui_set_cursor(h, UI_CURSOR_RESIZE_NS) == 1uLL && mwin.invalidations == 3u;
            ok = ok && blood_ui_set_cursor(h, UI_CURSOR_DEFAULT) == 1uLL && mwin.invalidations == 4u;

            // Back at Default: a11y rect already synced to mf2 (no spurious invalidation on repeat)
            // and resetCursorRects delegates to a11y IBeamCursor at mf2.
            ok = ok && blood_ui_a11y_update(h, &mf2, 1, NULL, 0, NULL, 0, 0, 0uLL) == 1uLL;
            ok = ok && mwin.invalidations == 4u;
            g_smoke_mv_probe.rect_count = 0u;
            [mv resetCursorRects];
            ok = ok && g_smoke_mv_probe.rect_count == 1u
                && g_smoke_mv_probe.last_cursor == [NSCursor IBeamCursor]
                && NSEqualRects(g_smoke_mv_probe.last_rect, NSMakeRect(40, 30, 70, 22));

            // 3. UiOverlayMetalView hitTest: and resetCursorRects respect explicit overlay hits,
            // unflipped superview coordinates, ui_scale, and cursor-rect invalidation dedupe.
            Class ovCls = smoke_cursor_overlay_view_class();
            ok = ok && ovCls != Nil;
            if (ovCls != Nil) {
                NSView *parent = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
                NSView *base_ref = [[ovCls alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)]; // flipped reference metal_view
                NSView *sib_far = [[NSView alloc] initWithFrame:NSMakeRect(80, 30, 80, 60)];  // logical [80, 10, 80, 60]
                NSView *sib_in = [[NSView alloc] initWithFrame:NSMakeRect(25, 75, 20, 10)];   // logical [25, 15, 20, 10]
                NSView *ov = [[ovCls alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
                ov.shellHandle = h;
                [parent addSubview:base_ref];
                [parent addSubview:sib_far];
                [parent addSubview:sib_in];
                [parent addSubview:ov];
                ui_shell_test_set_cursor_view(h, (__bridge void *)mwin, (__bridge void *)base_ref, NULL);
                ui_shell_test_set_overlay_view(h, (__bridge void *)ov);

                // Validation rejects bad handle, blocking_len > rects_len, NULL with non-zero count, and oversized count.
                ClipRect bad = { .rect = { 10.0f, 10.0f, 20.0f, 20.0f } };
                ok = ok && blood_ui_set_overlay_hits(0uLL, &bad, 1uLL, 0uLL) == 0uLL;
                ok = ok && blood_ui_set_overlay_hits(h, &bad, 1uLL, 2uLL) == 0uLL;
                ok = ok && blood_ui_set_overlay_hits(h, NULL, 1uLL, 0uLL) == 0uLL;
                ok = ok && blood_ui_set_overlay_hits(h, &bad, (uint64_t)UI_OVERLAY_HIT_CAP + 1uLL, 0uLL) == 0uLL;
                ok = ok && ui_shell_test_overlay_state(h) == 0u;

                // Legacy mode (no set_overlay_hits call yet): full-frame hitTest, full-bounds cursor rect, blocks siblings when visible.
                ok = ok && [ov hitTest:NSMakePoint(10, 10)] == ov;
                ok = ok && [ov hitTest:NSMakePoint(190, 90)] == ov;
                ok = ok && ui_shell_test_overlay_blocks_view(h, true, (__bridge void *)sib_far);
                ok = ok && !ui_shell_test_overlay_blocks_view(h, false, (__bridge void *)sib_far);
                ok = ok && blood_ui_set_cursor(h, UI_CURSOR_POINTER) == 1uLL;
                uint32_t inv0 = mwin.invalidations;
                g_smoke_mv_probe.rect_count = 0u;
                [ov resetCursorRects];
                ok = ok && g_smoke_mv_probe.rect_count == 1u
                    && NSEqualRects(g_smoke_mv_probe.last_rect, NSMakeRect(0, 0, 200, 100));
                id nil_ev = nil;
                [ov cursorUpdate:nil_ev]; // legacy mode accepts nil without crash

                // Explicit empty (decorative blocks_input: false overlay): passes all hits, adds 0 cursor rects, never blocks.
                ok = ok && blood_ui_set_overlay_hits(h, NULL, 0uLL, 0uLL) == 1uLL;
                ok = ok && ui_shell_test_overlay_state(h) == 1u;
                ok = ok && mwin.invalidations == inv0 + 1u;
                ok = ok && blood_ui_set_overlay_hits(h, NULL, 0uLL, 0uLL) == 1uLL && mwin.invalidations == inv0 + 1u;
                ok = ok && [ov hitTest:NSMakePoint(10, 10)] == nil;
                ok = ok && !ui_shell_test_overlay_blocks_view(h, true, (__bridge void *)sib_far);
                g_smoke_mv_probe.rect_count = 0u;
                [ov resetCursorRects];
                ok = ok && g_smoke_mv_probe.rect_count == 0u;
                [ov cursorUpdate:nil_ev]; // explicit mode ignores nil without crash

                // Non-finite / empty blocking rects are filtered (valid_blocking_n == 0); logical [20, 10, 40, 20]
                // in unflipped parent (h=100) covers parent y in (70, 90] (since local.y = 100 - parent.y).
                ClipRect mixed[3] = {
                    { .rect = { NAN, 0.0f, 10.0f, 10.0f } },
                    { .rect = { 0.0f, 0.0f, 0.0f, 10.0f } },
                    { .rect = { 20.0f, 10.0f, 40.0f, 20.0f } },
                };
                ok = ok && blood_ui_set_overlay_hits(h, mixed, 3uLL, 2uLL) == 1uLL;
                ok = ok && ui_shell_test_overlay_state(h) == (1u | 4u | (1u << 16u));
                ok = ok && mwin.invalidations == inv0 + 2u;
                ok = ok && [ov hitTest:NSMakePoint(20, 90)] == ov;
                ok = ok && [ov hitTest:NSMakePoint(59, 71)] == ov;
                ok = ok && [ov hitTest:NSMakePoint(60, 80)] == nil; // right edge excluded
                ok = ok && [ov hitTest:NSMakePoint(30, 70)] == nil; // bottom edge excluded (local.y = 30)
                ok = ok && [ov hitTest:NSMakePoint(30, 20)] == nil; // would hit only if Y flip was missing
                ok = ok && !ui_shell_test_overlay_blocks_view(h, true, (__bridge void *)sib_in); // non-blocking rect
                g_smoke_mv_probe.rect_count = 0u;
                [ov resetCursorRects];
                ok = ok && g_smoke_mv_probe.rect_count == 1u
                    && NSEqualRects(g_smoke_mv_probe.last_rect, NSMakeRect(20, 10, 40, 20));

                // Partial-window blocking popover [20, 10, 40, 20] (blocking_len=1): no spurious cursor invalidation,
                // blocks covered sib_in, does NOT block uncovered sib_far, and respects overlay_active=false.
                ok = ok && blood_ui_set_overlay_hits(h, &mixed[2], 1uLL, 1uLL) == 1uLL;
                ok = ok && ui_shell_test_overlay_state(h) == (1u | 2u | 4u | (1u << 8u) | (1u << 16u));
                ok = ok && mwin.invalidations == inv0 + 2u;
                ok = ok && ui_shell_test_overlay_blocks_view(h, true, (__bridge void *)sib_in);
                ok = ok && !ui_shell_test_overlay_blocks_view(h, true, (__bridge void *)sib_far);
                ok = ok && !ui_shell_test_overlay_blocks_view(h, false, (__bridge void *)sib_in);

                // Full-window modal backdrop hits inclusive bottom edge y == 0 of unflipped superview and blocks sib_far.
                ClipRect full = { .rect = { 0.0f, 0.0f, 200.0f, 100.0f } };
                ok = ok && blood_ui_set_overlay_hits(h, &full, 1uLL, 1uLL) == 1uLL;
                ok = ok && [ov hitTest:NSMakePoint(50, 0)] == ov;
                ok = ok && ui_shell_test_overlay_blocks_view(h, true, (__bridge void *)sib_far);

                // Hidden overlay yields nil and adds 0 cursor rects even with a full-window rect.
                ov.hidden = YES;
                ok = ok && [ov hitTest:NSMakePoint(50, 50)] == nil;
                g_smoke_mv_probe.rect_count = 0u;
                [ov resetCursorRects];
                ok = ok && g_smoke_mv_probe.rect_count == 0u;
                ov.hidden = NO;

                // ui_scale = 1.5 scales cursor rects and tolerates 1/16 pt EV_RESIZE quantization & bottom edge.
                ok = ok && blood_ui_set_ui_scale(h, 1500uLL) == 1uLL;
                ok = ok && blood_ui_set_overlay_hits(h, &mixed[2], 1uLL, 0uLL) == 1uLL;
                g_smoke_mv_probe.rect_count = 0u;
                [ov resetCursorRects];
                ok = ok && g_smoke_mv_probe.rect_count == 1u
                    && NSEqualRects(g_smoke_mv_probe.last_rect, NSMakeRect(30, 15, 60, 30));
                NSView *sib_edge = [[NSView alloc] initWithFrame:NSMakeRect(100, 0, 100, 100)]; // flush bottom-right
                [parent addSubview:sib_edge positioned:NSWindowBelow relativeTo:ov];
                ClipRect qfull_15 = { .rect = { 0.0f, 0.0f, 133.3125f, 66.625f } }; // floor-quantized 200/1.5, 100/1.5 at 1/16 pt
                ok = ok && blood_ui_set_overlay_hits(h, &qfull_15, 1uLL, 1uLL) == 1uLL;
                ok = ok && ui_shell_test_overlay_blocks_view(h, true, (__bridge void *)sib_edge);
                ok = ok && [ov hitTest:NSMakePoint(50, 0)] == ov;      // inclusive bottom edge at 1.5x
                ok = ok && [ov hitTest:NSMakePoint(50, 0.05)] == ov;   // quantized bottom strip at 1.5x
                ok = ok && [ov hitTest:NSMakePoint(199.98, 50)] == ov; // quantized right strip at 1.5x
                ok = ok && [ov hitTest:NSMakePoint(199.98, 0)] == ov;  // quantized bottom-right corner at 1.5x
                // Near-edge rect ending strictly past eps (~0.396 pt at 1.5x) must NOT extend to the edge.
                ClipRect near_15 = { .rect = { 0.0f, 0.0f, 132.0f, 66.0f } };
                ok = ok && blood_ui_set_overlay_hits(h, &near_15, 1uLL, 1uLL) == 1uLL;
                ok = ok && [ov hitTest:NSMakePoint(199.98, 50)] == nil;
                ok = ok && [ov hitTest:NSMakePoint(50, 0.05)] == nil;
                ok = ok && !ui_shell_test_overlay_blocks_view(h, true, NULL);
                // ui_scale = 1.1 quantized viewport (200/1.1 = 181.818... -> 181.8125) also blocks flush sibling.
                ok = ok && blood_ui_set_ui_scale(h, 1100uLL) == 1uLL;
                ClipRect qfull_11 = { .rect = { 0.0f, 0.0f, 181.8125f, 90.875f } };
                ok = ok && blood_ui_set_overlay_hits(h, &qfull_11, 1uLL, 1uLL) == 1uLL;
                ok = ok && ui_shell_test_overlay_blocks_view(h, true, (__bridge void *)sib_edge);
                // ui_scale = 1.45 exact division edge (no 1-ulp inverse-multiply miss).
                ClipRect edge = { .rect = { 100.0f, 10.0f, 20.0f, 20.0f } };
                ok = ok && blood_ui_set_overlay_hits(h, &edge, 1uLL, 0uLL) == 1uLL;
                ok = ok && blood_ui_set_ui_scale(h, 1450uLL) == 1uLL;
                ok = ok && [ov hitTest:NSMakePoint(100.0 * (double)1.45f, 80.0)] == ov;
                ok = ok && blood_ui_set_ui_scale(h, 1000uLL) == 1uLL;
                ClipRect overhang = { .rect = { 180.0f, 80.0f, 50.0f, 50.0f } };
                ok = ok && blood_ui_set_overlay_hits(h, &overhang, 1uLL, 0uLL) == 1uLL;
                g_smoke_mv_probe.rect_count = 0u;
                [ov resetCursorRects];
                ok = ok && g_smoke_mv_probe.rect_count == 1u
                    && NSEqualRects(g_smoke_mv_probe.last_rect, NSMakeRect(180, 80, 20, 20));

                // Heap spillover (40), heap-to-heap replacement (36), filtered spillover (40 -> 1), and clear.
                ClipRect many[40];
                for (int i = 0; i < 40; i++) {
                    many[i] = (ClipRect){ .rect = { (float)(i * 4), 2.0f, 3.0f, 10.0f } };
                }
                ok = ok && blood_ui_set_overlay_hits(h, many, 40uLL, 0uLL) == 1uLL;
                ok = ok && ui_shell_test_overlay_state(h) == (1u | 4u | (40u << 16u));
                ok = ok && [ov hitTest:NSMakePoint(39 * 4 + 1, 95)] == ov;
                ok = ok && blood_ui_set_overlay_hits(h, many, 36uLL, 1uLL) == 1uLL;
                ok = ok && ui_shell_test_overlay_state(h) == (1u | 2u | 4u | (1u << 8u) | (36u << 16u));
                for (int i = 1; i < 40; i++) many[i].rect[2] = 0.0f;
                ok = ok && blood_ui_set_overlay_hits(h, many, 40uLL, 0uLL) == 1uLL;
                ok = ok && ui_shell_test_overlay_state(h) == (1u | 4u | (1u << 16u));

                // Off-main-thread update on windowed probe shell dispatches cursor invalidation to main queue.
                uint32_t inv_bg = mwin.invalidations;
                OverlayThreadArg harg = { .host = h, .count = 0uLL, .blocking_len = 0uLL, .rc = 0uLL };
                pthread_t hth;
                if (pthread_create(&hth, NULL, overlay_setter_thread, &harg) == 0) {
                    pthread_join(hth, NULL);
                    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
                    ok = ok && harg.rc == 1uLL && ui_shell_test_overlay_state(h) == 1u && mwin.invalidations == inv_bg + 1u;
                } else {
                    ok = false;
                }

                ov.shellHandle = 0uLL;
                ui_shell_test_set_overlay_view(h, NULL);
                ui_shell_test_set_cursor_view(h, (__bridge void *)mwin, (__bridge void *)mv, NULL);
            }

            mv.shellHandle = 0uLL;
            ui_shell_test_set_cursor_view(h, NULL, NULL, NULL);
            g_smoke_mv_probe = (SmokeMetalCursorProbe){ 0 };
        }
        if (h != 0uLL) blood_ui_close(h);

        // Off-main-thread call on a windowless headless shell updates cursor safely.
        uint64_t hbg = blood_ui_open(64u, 64u, (const uint8_t *)ctitle, sizeof(ctitle) - 1,
            UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X);
        if (hbg != 0uLL) {
            CursorThreadArg arg = { .host = hbg, .kind = UI_CURSOR_TEXT, .rc = 0uLL };
            pthread_t th;
            if (pthread_create(&th, NULL, cursor_setter_thread, &arg) == 0) {
                pthread_join(th, NULL);
                ok = ok && arg.rc == 1uLL && ui_shell_test_cursor_kind(hbg) == UI_CURSOR_TEXT;
            } else {
                ok = false;
            }
            OverlayThreadArg oarg = {
                .host = hbg,
                .rect = { .rect = { 4.0f, 6.0f, 12.0f, 8.0f } },
                .count = 1uLL,
                .blocking_len = 1uLL,
                .rc = 0uLL,
            };
            pthread_t oth;
            if (pthread_create(&oth, NULL, overlay_setter_thread, &oarg) == 0) {
                pthread_join(oth, NULL);
                ok = ok && oarg.rc == 1uLL && ui_shell_test_overlay_state(hbg) == (1u | 2u | 4u | (1u << 8u) | (1u << 16u));
            } else {
                ok = false;
            }
            blood_ui_close(hbg);
        } else {
            ok = false;
        }
#endif
        return ok;
    }
}

// Exercises UiMetalView's standard Edit menu responder actions and validation without AppKit windows.
static bool verify_edit_menu_actions(void) {
    @autoreleasepool {
        Class mvCls = NSClassFromString(@"UiMetalView");
        if (!mvCls) return false;
        static const char title[] = "Edit";
        uint64_t h = blood_ui_open(128u, 64u, (const uint8_t *)title, sizeof(title) - 1,
            UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X);
        if (!h) return false;
        bool ok = true;
        // Switch headless shell out of scripted mode so blood_ui_poll drains queued inbox events.
        HostEvent ev[16];
        memset(ev, 0, sizeof(ev));
        if (blood_ui_post_event(h, 1uLL, 0uLL, 0, 0) != 1uLL) ok = false;
        if (blood_ui_poll(h, 0uLL, ev, 16uLL) != 1uLL) ok = false;

        NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 128, 64)];
        NSView *mv = [[mvCls alloc] initWithFrame:NSMakeRect(0, 0, 128, 64)];
        NSView *sib = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 64, 32)];
        mv.shellHandle = h;
        [root addSubview:mv];
        [root addSubview:sib];

        const struct {
            SEL sel;
            uint32_t mods;
            int32_t ch;
            int32_t kc;
        } cases[] = {
            { @selector(undo:),      UI_MOD_CMD,                'z', kVK_ANSI_Z },
            { @selector(redo:),      UI_MOD_CMD | UI_MOD_SHIFT, 'z', kVK_ANSI_Z },
            { @selector(cut:),       UI_MOD_CMD,                'x', kVK_ANSI_X },
            { @selector(copy:),      UI_MOD_CMD,                'c', kVK_ANSI_C },
            { @selector(paste:),     UI_MOD_CMD,                'v', kVK_ANSI_V },
            { @selector(selectAll:), UI_MOD_CMD,                'a', kVK_ANSI_A },
        };
        const size_t ncases = sizeof(cases) / sizeof(cases[0]);
        id<NSUserInterfaceValidations> val = [mv conformsToProtocol:@protocol(NSUserInterfaceValidations)]
            ? (id<NSUserInterfaceValidations>)mv : nil;
        ok = ok && val != nil;

        for (size_t i = 0; i < ncases && ok; i++) {
            NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:@"" action:cases[i].sel keyEquivalent:@""];
            ok = [mv respondsToSelector:cases[i].sel]
                && [val validateUserInterfaceItem:item]
                && [mv tryToPerform:cases[i].sel with:item]
                && ![sib tryToPerform:cases[i].sel with:item];
        }
        if (ok) {
            id nil_item = nil;
            NSMenuItem *null_act = [[NSMenuItem alloc] initWithTitle:@"" action:NULL keyEquivalent:@""];
            NSMenuItem *unknown = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(performClose:) keyEquivalent:@""];
            NSMenuItem *inherited = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(print:) keyEquivalent:@""];
            ok = ![val validateUserInterfaceItem:nil_item]
                && ![val validateUserInterfaceItem:null_act]
                && ![val validateUserInterfaceItem:unknown]
                && [val validateUserInterfaceItem:inherited];
        }
        if (ok) {
            uint64_t n = blood_ui_poll(h, 0uLL, ev, 16uLL);
            ok = (n == (uint64_t)ncases);
            for (size_t i = 0; i < ncases && ok; i++) {
                ok = ev[i].kind == 7u
                    && ev[i].mods == cases[i].mods
                    && ev[i].a == cases[i].ch
                    && ev[i].b == cases[i].kc
                    && ev[i].t_ns > 0uLL;
            }
        }
        // Detached and closed handles disable validation and drop dispatches without queuing.
        mv.shellHandle = 0uLL;
        for (size_t i = 0; i < ncases && ok; i++) {
            NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:@"" action:cases[i].sel keyEquivalent:@""];
            if ([val validateUserInterfaceItem:item]) ok = false;
            [mv tryToPerform:cases[i].sel with:item];
        }
        if (ok && blood_ui_poll(h, 0uLL, ev, 16uLL) != 0uLL) ok = false;

        mv.shellHandle = h;
        (void)blood_ui_close(h);
        for (size_t i = 0; i < ncases && ok; i++) {
            NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:@"" action:cases[i].sel keyEquivalent:@""];
            if ([val validateUserInterfaceItem:item]) ok = false;
            [mv tryToPerform:cases[i].sel with:item];
        }
        return ok;
    }
}

// Exercises custom headless inbox override, cross-thread blood_ui_post_event coalescing,
// blood_mac_nswindow (NULL when headless), UI_WINDOW_START_HIDDEN, and blood_mac_set_post_pass.
static bool verify_hooks_headless(const char *png, int frames_arg) {
    const char *prev_script = getenv("BLOOD_UI_HEADLESS_SCRIPT");
    char saved_script[32] = { 0 };
    bool had_script = false;
    if (prev_script) {
        had_script = true;
        (void)snprintf(saved_script, sizeof(saved_script), "%s", prev_script);
        unsetenv("BLOOD_UI_HEADLESS_SCRIPT");
    }
    static const char htitle[] = "Hooks";
    uint64_t h = blood_ui_open(W_PT, H_PT, (const uint8_t *)htitle, sizeof(htitle) - 1, UI_WINDOW_FLOATING_PANEL | UI_WINDOW_START_HIDDEN);
    uint64_t hs = 0;
    if (frames_arg > 0) {
        hs = blood_ui_open(W_PT, H_PT, (const uint8_t *)htitle, sizeof(htitle) - 1, UI_WINDOW_FLOATING_PANEL | UI_WINDOW_START_HIDDEN);
    }
    if (had_script) setenv("BLOOD_UI_HEADLESS_SCRIPT", saved_script, 1);
    if (!h) { if (hs) blood_ui_close(hs); return false; }
    bool ok = blood_mac_nswindow(h) == NULL && blood_mac_nswindow(0) == NULL;
    if (frames_arg > 0) {
        ok = ok && hs != 0;
        if (hs) {
            HostEvent sev[4];
            int limit = frames_arg > 100000 ? 100000 : frames_arg;
            for (int f = 0; f < limit && ok; f++) {
                ok = ok && blood_ui_poll(hs, 0, sev, 4) == 0;
            }
            uint64_t qn = blood_ui_poll(hs, 0, sev, 4);
            ok = ok && qn == 1 && sev[0].kind == 10u;
            blood_ui_close(hs);
        }
    }
    // Headless defaults to silent/inbox-only without BLOOD_UI_HEADLESS_SCRIPT=1 (no canned events).
    HostEvent pre_ev[4];
    ok = ok && blood_ui_poll(h, 0, pre_ev, 4) == 0;
    // Headless has no window, so even a zero-length clipboard clear still returns 0.
    ok = ok && blood_ui_clipboard_write(h, NULL, 0) == 0;
    ok = ok && blood_ui_post_event(0, 1u, 0, 0, 0) == 0;

    // Three identical EV_TICKs coalesce to one; consecutive trailing EV_MOVEs with matching mods
    // coalesce to the latest position; EV_MOVEs across another event or different mods stay separate.
    ok = ok && blood_ui_post_event(h, 1u, 0, 0, 0) == 1;
    ok = ok && blood_ui_post_event(h, 1u, 0, 0, 0) == 1;
    ok = ok && blood_ui_post_event(h, 1u, 0, 0, 0) == 1;
    ok = ok && blood_ui_post_event(h, 3u, 0, -16, -16) == 1;
    ok = ok && blood_ui_post_event(h, 3u, 0, -16, -16) == 1;
    ok = ok && blood_ui_post_event(h, 3u, 0, 64, 96) == 1;
    ok = ok && blood_ui_post_event(h, 3u, 1, 16, 16) == 1;
    ok = ok && blood_ui_post_event(h, 7u, 0, 13, 36) == 1;
    ok = ok && blood_ui_post_event(h, 3u, 0, 128, 32) == 1;

    HostEvent ev[8];
    uint64_t n = blood_ui_poll(h, 0, ev, 8);
    ok = ok && n == 5
        && ev[0].kind == 1u && ev[0].t_ns > 0
        && ev[1].kind == 3u && ev[1].mods == 0u && ev[1].a == 64 && ev[1].b == 96
        && ev[2].kind == 3u && ev[2].mods == 1u && ev[2].a == 16 && ev[2].b == 16
        && ev[3].kind == 7u && ev[3].a == 13
        && ev[4].kind == 3u && ev[4].mods == 0u && ev[4].a == 128 && ev[4].b == 32;
    // Flooding >256 distinct EV_MOVEs must coalesce without overflowing or dropping EV_QUIT.
    for (int i = 0; i < 300; i++) {
        ok = ok && blood_ui_post_event(h, 3u, 0, (int64_t)i * 16, (int64_t)i * 8) == 1;
    }
    ok = ok && blood_ui_post_event(h, 10u, 0, 0, 0) == 1;
    uint64_t fn = blood_ui_poll(h, 0, ev, 8);
    ok = ok && fn == 2
        && ev[0].kind == 3u && ev[0].a == 299 * 16 && ev[0].b == 299 * 8
        && ev[1].kind == 10u;
    // Empty custom headless inbox returns 0 immediately rather than falling back to canned script.
    ok = ok && blood_ui_poll(h, 0, ev, 8) == 0;

    // Cross-thread wake + drain on blocking poll.
    PosterArg parg = { .host = h, .ok = false };
    pthread_t th;
    if (pthread_create(&th, NULL, poster_thread, &parg) != 0) {
        blood_ui_close(h);
        return false;
    }
    uint32_t seen = 0;
    HostEvent got[8];
    for (int tries = 0; tries < 16 && seen < 4; tries++) {
        uint64_t m = blood_ui_poll(h, 250, ev, 8);
        for (uint64_t i = 0; i < m && seen < 8; i++) got[seen++] = ev[i];
    }
    pthread_join(th, NULL);
    ok = ok && parg.ok && seen == 4
        && got[0].kind == UI_EV_FOCUS
        && got[1].kind == UI_EV_BLUR
        && got[2].kind == 200u && got[2].mods == 5u && got[2].a == -42 && got[2].b == 1234
        && got[3].kind == 10u;

    // Post-pass hook: NULL is a no-op; non-NULL runs right before commit on headless offscreen_tex.
    PostPassProbe pp = { .calls = 0, .args_ok = true };
    QuadInst bg = quad(0, 0, W_PT, H_PT, 0.02f, 0.02f, 0.03f);
    blood_mac_set_post_pass(h, NULL, &pp);
    smoke_present_basic(h, &bg, 1, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 2u, 0);
    ok = ok && pp.calls == 0;

    blood_mac_set_post_pass(h, smoke_post_pass, &pp);
    smoke_present_basic(h, &bg, 1, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 2u, 0);
    ok = ok && pp.calls == 1 && pp.args_ok;
    ok = ok && blood_ui_screenshot(0, (const uint8_t *)png, strlen(png)) == 0;
    ok = ok && blood_ui_screenshot(h, NULL, 0) == 0;
    ok = ok && blood_ui_screenshot(h, (const uint8_t *)png, strlen(png)) == 1;
    blood_ui_close(h);

    // UI_WINDOW_HEADLESS_DAEMON starts directly on the custom inbox (never firing canned demo steps).
    uint64_t hd = blood_ui_open(W_PT, H_PT, (const uint8_t *)htitle, sizeof(htitle) - 1, UI_WINDOW_FLOATING_PANEL | UI_WINDOW_HEADLESS_DAEMON);
    ok = ok && hd != 0 && blood_mac_nswindow(hd) == NULL && blood_ui_poll(hd, 0, ev, 8) == 0;
    // Before any frame is presented, screenshot must fail rather than saving an unrendered texture.
    ok = ok && blood_ui_screenshot(hd, (const uint8_t *)png, strlen(png)) == 0;
    // Minimum content size + EV_RESIZE coalescing + blood_ui_poll_live synchronous callback + re-entrancy guard.
    ok = ok && blood_ui_set_min_size(0, 200.0f, 120.0f) == 0;
    ok = ok && blood_ui_set_min_size(hd, NAN, 120.0f) == 0;
    ok = ok && blood_ui_set_min_size(hd, 200.0f, 120.0f) == 1;
    ok = ok && blood_ui_post_event(hd, 2u, 0, 140 * 16, 80 * 16) == 1;
    ok = ok && blood_ui_post_event(hd, 2u, 0, 160 * 16, 90 * 16) == 1;
    ok = ok && blood_ui_post_event(hd, 7u, 0, 13, 36) == 1;
    LiveResizeProbe lrp = { .host = hd, .guard_ok = true };
    uint64_t ln = blood_ui_poll_live(hd, 0, ev, 8, smoke_on_live_resize, (uint64_t)(uintptr_t)&lrp);
    // Coalesced EV_RESIZE clamped to (200, 120) pt was handled synchronously; EV_KEY stayed in ev[0];
    // nested EV_RESIZE (260, 150) queued during callback drains on the next turn without re-entry.
    ok = ok && ln == 1 && ev[0].kind == 7u && ev[0].a == 13
        && lrp.calls == 1u && lrp.max_depth == 1u && lrp.guard_ok
        && lrp.last_a == 200 * 16 && lrp.last_b == 120 * 16;
    char pill_png[512];
    snprintf(pill_png, sizeof(pill_png), "%s.pill.png", png);
    Png pill = { 0 };
    bool pill_saved = blood_ui_screenshot(hd, (const uint8_t *)pill_png, strlen(pill_png)) == 1 && load_png(pill_png, &pill);
    unlink(pill_png);
    bool pill_ok = pill_saved && pill.w == 400 && pill.h == 240;
    if (pill_ok) {
        // Pill at (20, 20, 80, 28) pt @ 2x: (22.5, 22.5) pt = (45, 45) px lies outside a circular r=14
        // capsule (+2.26 pt) where old p=4.4 squircle was inside (-0.52 pt); (26, 26) pt = (52, 52) px is inside.
        const uint8_t *out_px = pill.px + (45u * pill.w + 45u) * 4u;
        const uint8_t *in_px  = pill.px + (52u * pill.w + 52u) * 4u;
        pill_ok = out_px[1] < 30 && in_px[1] > 180;
    }
    free(pill.px);
    ok = ok && pill_ok;
    uint64_t ln2 = blood_ui_poll_live(hd, 0, ev, 8, smoke_on_live_resize, (uint64_t)(uintptr_t)&lrp);
    ok = ok && ln2 == 0 && lrp.calls == 2u && lrp.max_depth == 1u && lrp.guard_ok
        && lrp.last_a == 260 * 16 && lrp.last_b == 150 * 16;
    if (hd) blood_ui_close(hd);

    // Re-entrant close inside post_pass_fn (held BORROW_SHELL) must defer instead of self-deadlocking.
    uint64_t hpp = blood_ui_open(64u, 64u, (const uint8_t *)htitle, sizeof(htitle) - 1, UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON);
    ok = ok && hpp != 0uLL;
    if (hpp != 0uLL) {
        blood_mac_set_post_pass(hpp, smoke_close_in_post_pass, &hpp);
        QuadInst q1 = quad(0, 0, 64, 64, 0.1f, 0.1f, 0.1f);
        smoke_present_basic(hpp, &q1, 1, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 2u | UI_PRESENT_OFFSCREEN, 0);
        ok = ok && hpp != 0uLL && blood_ui_post_event(hpp, 1u, 0, 0, 0) == 0uLL;
    }

    // Re-entrant close inside blood_ui_poll_live callback must not UAF when callback returns 0.
    uint64_t hlv = blood_ui_open(64u, 64u, (const uint8_t *)htitle, sizeof(htitle) - 1, UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON);
    ok = ok && hlv != 0uLL;
    if (hlv != 0uLL) {
        uint32_t close_calls = 0u;
        ok = ok && blood_ui_post_event(hlv, 2u, 0, 120 * 16, 80 * 16) == 1uLL;
        ok = ok && blood_ui_post_event(hlv, 7u, 0, 13, 36) == 1uLL;
        (void)blood_ui_poll_live(hlv, 0, ev, 8, smoke_close_in_live_cb, (uint64_t)(uintptr_t)&close_calls);
        ok = ok && close_calls == 1u && blood_ui_post_event(hlv, 1u, 0, 0, 0) == 0uLL;
    }

    ok = ok && verify_a11y_headless();
    ok = ok && verify_fullscreen_fail_delegate();
    ok = ok && verify_scroll_phase_encoding();
    ok = ok && verify_pointer_cursor_and_a11y_rects();
    ok = ok && verify_edit_menu_actions();

    // Custom material slot registration, rendering, and clearing + document vs panel ui_scale clamp.
    uint64_t hmat = blood_ui_open(64u, 64u, (const uint8_t *)htitle, sizeof(htitle) - 1,
        UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X);
    uint64_t hpan = blood_ui_open(64u, 64u, (const uint8_t *)htitle, sizeof(htitle) - 1,
        UI_WINDOW_FLOATING_PANEL | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X);
    if (hmat != 0uLL && hpan != 0uLL) {
        ok = ok && blood_ui_set_ui_scale(hmat, 2500uLL) == 1uLL && fabsf(blood_ui_ui_scale(hmat) - 2.0f) < 0.001f;
        ok = ok && blood_ui_set_ui_scale(hmat, 1000uLL) == 1uLL && fabsf(blood_ui_ui_scale(hmat) - 1.0f) < 0.001f;
        ok = ok && blood_ui_set_ui_scale(hpan, 2500uLL) == 1uLL && fabsf(blood_ui_ui_scale(hpan) - 1.6f) < 0.001f;
        const char mat_src[] =
            "fragment QuadFOut smoke_cyan_mat(QuadVOut in [[stage_in]], device const QuadInst *quads [[buffer(0)]]) {\n"
            "    (void)in; (void)quads;\n"
            "    return quad_over(float4(0.0f, 1.0f, 1.0f, 1.0f));\n"
            "}\n";
        const char mat_fn[] = "smoke_cyan_mat";
        ok = ok && blood_mac_register_material(hmat, 0u, mat_src, sizeof(mat_src) - 1, mat_fn, sizeof(mat_fn) - 1) == 0u;
        ok = ok && blood_mac_register_material(hmat, UI_MAX_MATERIALS + 1u, mat_src, sizeof(mat_src) - 1, mat_fn, sizeof(mat_fn) - 1) == 0u;
        ok = ok && blood_mac_register_material(hmat, 1u, mat_src, sizeof(mat_src) - 1, mat_fn, sizeof(mat_fn) - 1) == 1u;
        QuadInst mqs[2];
        mqs[0] = quad(0, 0, 64, 64, 0.0f, 0.0f, 0.0f);
        mqs[1] = quad(16, 16, 32, 32, 1.0f, 0.0f, 0.0f);
        mqs[1].kind = UI_QUAD_MATERIAL_BASE + 1u;
        smoke_present_basic(hmat, mqs, 2, NULL, 0, NULL, 0, NULL, 0, NULL, 0, 2u | UI_PRESENT_OFFSCREEN, 0);
        uint8_t mpx[64 * 64 * 4];
        memset(mpx, 0, sizeof(mpx));
        uint64_t mread = blood_ui_read_pixels(hmat, mpx, sizeof(mpx));
        size_t center_off = (32u * 64u + 32u) * 4u;
        // BGRA8: cyan is B>200, G>200, R<40.
        ok = ok && mread == sizeof(mpx) && mpx[center_off + 0] > 200 && mpx[center_off + 1] > 200 && mpx[center_off + 2] < 40;
        ok = ok && blood_mac_register_material(hmat, 1u, NULL, 0uLL, NULL, 0uLL) == 1u;
    } else {
        ok = false;
    }
    if (hpan != 0uLL) blood_ui_close(hpan);
    if (hmat != 0uLL) blood_ui_close(hmat);

    Png hp = { 0 };
    bool hloaded = load_png(png, &hp);
    size_t magenta = 0;
    if (hloaded) {
        for (size_t py = 520; py < 552 && py < hp.h; py++) {
            for (size_t px = 800; px < 832 && px < hp.w; px++) {
                const uint8_t *c = hp.px + (py * hp.w + px) * 4;
                if (c[0] > 180 && c[1] < 80 && c[2] > 180) magenta++;
            }
        }
    }
    free(hp.px);
    return ok && hloaded && magenta > 900;
}

// One white run of text on the cleared frame, drawn dx, dy points from its rest (TextRun.shift)
// holding `loose` of the rest's pixel rounding loosely (TextRun.loose), and read back.
static bool shifted_text(uint64_t h, const char *png, float y, float dx, float dy, float loose, Png *out) {
    static const char text[] = "Shift 0.25 px";
    TextRun t = run(60, y, 320, 40, 0, sizeof(text) - 1, 24, 0);
    t.shift = (blood_f32x2){ dx, dy };
    t.loose = loose;
    smoke_present_basic(h, NULL, 0, &t, 1, (const uint8_t *)text, sizeof(text) - 1, NULL, 0, NULL, 0, 2u, 0);
    return blood_ui_screenshot(h, (const uint8_t *)png, strlen(png)) == 1 && load_png(png, out);
}

static double undo_white_text_cov(double b) {
    if (b <= 0.002) return 0.0;
    const double bg_srgb = 0.06;
    const double bg_lin = 0.004776953480693729;
    double l = bg_lin + b * (1.0 - bg_lin);
    double s = (l <= 0.0031308) ? (12.92 * l) : (1.055 * pow(l, 1.0 / 2.4) - 0.055);
    double a = (s - bg_srgb) / (1.0 - bg_srgb);
    return a > 1.0 ? 1.0 : (a > 0.0 ? a : 0.0);
}

// Where the frame's text is: the centre of its coverage, in pixels, and how much there is. On a
// frame with nothing else in it a pixel's alpha is its glyph coverage after glyph_fs's sRGB-blend
// inverse transfer; undone, it is the coverage a glyph moved between pixels shares out linearly,
// so the centre moves by exactly the distance the glyph did.
static double ink_centre(const Png *p, double *cx, double *cy) {
    double sum = 0, sx = 0, sy = 0;
    for (size_t y = 0; y < p->h; y++) for (size_t x = 0; x < p->w; x++) {
        double cov = undo_white_text_cov(p->px[(y * p->w + x) * 4 + 3] / 255.0);
        sum += cov; sx += cov * ((double)x + 0.5); sy += cov * ((double)y + 0.5);
    }
    *cx = sum > 0 ? sx / sum : 0;
    *cy = sum > 0 ? sy / sum : 0;
    return sum;
}

// Text in motion: a run shifted by whole pixels is its rest moved, pixel for pixel; shifted by a
// fraction of a pixel, across or down, its ink moves by that fraction; and a fully loose run sits
// where its rect says rather than on the pixel its rest rounds to.
static bool verify_text_shift(const char *png) {
    static const char title[] = "Shift";
    uint64_t h = blood_ui_open(W_PT, H_PT, (const uint8_t *)title, sizeof(title) - 1, UI_WINDOW_FLOATING_PANEL | UI_WINDOW_START_HIDDEN);
    if (!h) return false;
    Png rest = { 0 }, at = { 0 };
    double rx = 0, ry = 0, x = 0, y = 0;
    bool ok = shifted_text(h, png, 100.3f, 0, 0, 0, &rest);
    double rink = ok ? ink_centre(&rest, &rx, &ry) : 0;
    ok = ok && rink > 500;

    // 1.5 points right and 1 up is 3 pixels and 2: the same pixels, 3 right and 2 up.
    ok = ok && shifted_text(h, png, 100.3f, 1.5f, -1.0f, 0, &at) && at.w == rest.w && at.h == rest.h;
    size_t moved = 0, wrong = 0;
    for (size_t py = 2; ok && py < rest.h; py++) for (size_t px = 0; px + 3 < rest.w; px++) {
        const uint8_t *a = rest.px + (py * rest.w + px) * 4, *b = at.px + ((py - 2) * at.w + px + 3) * 4;
        if (a[3] != 0) moved++;
        if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2] || a[3] != b[3]) wrong++;
    }
    ok = ok && moved > 500 && wrong == 0;
    free(at.px); at.px = NULL;

    static const float steps[8][2] = { { 0.125f, 0 }, { 0.25f, 0 }, { 0.4f, 0 }, { 0, 0.125f }, { 0, 0.3f }, { 0.3f, 0.2f }, { -0.3f, -0.45f }, { 2.3f, 1.7f } };
    for (int i = 0; ok && i < 8; i++) {
        ok = shifted_text(h, png, 100.3f, steps[i][0], steps[i][1], 0, &at);
        double ink = ok ? ink_centre(&at, &x, &y) : 0;
        ok = ok && fabs(x - rx - 2.0 * steps[i][0]) < 0.03 && fabs(y - ry - 2.0 * steps[i][1]) < 0.03 && fabs(ink - rink) < 0.01 * rink;
        free(at.px); at.px = NULL;
    }

    // Loose, the run is within the rest's rounding of it (a quarter pixel across, half down), and
    // follows its rect by an eighth and a quarter of a pixel, which no rest does.
    double lx = 0, ly = 0;
    ok = ok && shifted_text(h, png, 100.3f, 0, 0, 1, &at);
    ok = ok && ink_centre(&at, &lx, &ly) > 500 && fabs(lx - rx) < 0.30 && fabs(ly - ry) < 0.55;
    free(at.px); at.px = NULL;
    ok = ok && shifted_text(h, png, 100.3f + 0.125f, 0.0625f, 0, 1, &at);
    ok = ok && ink_centre(&at, &x, &y) > 500 && fabs(x - lx - 0.125) < 0.05 && fabs(y - ly - 0.25) < 0.03;
    free(at.px);
    free(rest.px);
    blood_ui_close(h);
    return ok;
}

#ifdef UI_METAL_TEST
@interface SmokeTrackingMetalLayer : CAMetalLayer
@property (nonatomic, assign) uint32_t nilContentsCount;
@end

@implementation SmokeTrackingMetalLayer
- (void)setContents:(id)contents {
    if (contents == nil) self.nilContentsCount++;
    [super setContents:contents];
}
@end

static bool verify_overlay_layer_lifecycle(int *out_allocated) {
    bool ok = true;
    if (out_allocated) *out_allocated = 0;

    // 1. ui_metal_set_overlay_layer must never assign contents = nil (detaches CAImageQueue),
    //    must mark an attached/reattached layer dirty so an empty first frame clears stale pixels,
    //    and must clear dirty back to false once a no-overlay frame acquires and clears a drawable.
    CAMetalLayer *base = [CAMetalLayer layer];
    SmokeTrackingMetalLayer *ov = [SmokeTrackingMetalLayer layer];
    UiMetal *m = ui_metal_create((__bridge void *)base, 32, 32, 1.0f, false);
    if (!m) return false;
    ov.nilContentsCount = 0u;
    ok = ok && ui_metal_test_overlay_state(m) == 0u;

    ui_metal_set_overlay_layer(m, (__bridge void *)ov);
    ok = ok && ov.nilContentsCount == 0u
        && ui_metal_test_overlay_state(m) == (1u | 2u)
        && ov.drawableSize.width == 32.0 && ov.drawableSize.height == 32.0;

    // Same-layer attach is a no-op and must not touch contents.
    ui_metal_set_overlay_layer(m, (__bridge void *)ov);
    ok = ok && ov.nilContentsCount == 0u && ui_metal_test_overlay_state(m) == (1u | 2u);

    QuadInst ov_q = quad(0, 0, 16, 16, 1.0f, 0.0f, 0.0f);
    ov_q.flags = 4u;
    (void)ui_metal_render(m, &ov_q, 1, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0.0f);
    bool allocated = (ui_metal_test_overlay_state(m) & 4u) != 0u;
    if (out_allocated) *out_allocated = allocated ? 1 : 0;
    if (allocated) ok = ok && ui_metal_test_overlay_state(m) == (1u | 2u | 4u);

    ui_metal_set_overlay_layer(m, NULL);
    ok = ok && ov.nilContentsCount == 0u && ui_metal_test_overlay_state(m) == 0u;
    if (allocated) ok = ok && ov.drawableSize.width == 1.0 && ov.drawableSize.height == 1.0;

    // Reattaching the same CAMetalLayer must restore dirty = true and drawableSize without clearing contents.
    ui_metal_set_overlay_layer(m, (__bridge void *)ov);
    ok = ok && ov.nilContentsCount == 0u
        && ui_metal_test_overlay_state(m) == (1u | 2u)
        && ov.drawableSize.width == 32.0 && ov.drawableSize.height == 32.0;

    if (allocated) {
        (void)ui_metal_render(m, NULL, 0, NULL, 0, NULL, 0, NULL, 0, NULL, 0, false, 0.0f);
        if ((ui_metal_test_overlay_state(m) & 4u) != 0u) {
            ok = ok && ui_metal_test_overlay_state(m) == (1u | 4u);
            // Re-attaching the same layer while clean must keep overlay_dirty == false.
            ui_metal_set_overlay_layer(m, (__bridge void *)ov);
            ok = ok && ui_metal_test_overlay_state(m) == (1u | 4u);
        }
    }
    ok = ok && ov.nilContentsCount == 0u;
    ui_metal_set_overlay_layer(m, NULL);
    ui_metal_destroy(m);

    // 2. sync_overlay_metal_view tears down UiOverlayMetalView on dismiss and allocates a fresh view on reopen.
    const char *title = "ov-sync";
    uint64_t h = blood_ui_open(120, 80, (const uint8_t *)title, strlen(title), UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X);
    if (!h) return false;
    NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 120, 80)];
    NSView *mv = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 120, 80)];
    NSView *sib = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 120, 80)];
    [root addSubview:mv];
    void *p = NULL;
    ok = ok && !ui_shell_test_sync_overlay(h, (__bridge void *)root, (__bridge void *)mv, false, &p) && p == NULL;
    ok = ok && ui_shell_test_sync_overlay(h, (__bridge void *)root, (__bridge void *)mv, true, &p) && p != NULL;
    NSView *first = (__bridge NSView *)p; // Keep alive so reopen cannot reuse the same pointer address.
    ok = ok && first.superview == root && root.subviews.lastObject == first
        && first.shellHandle == h && [first.layer isKindOfClass:[CAMetalLayer class]];
    ok = ok && !ui_shell_test_sync_overlay(h, (__bridge void *)root, (__bridge void *)mv, true, &p)
        && (__bridge NSView *)p == first;
    [root addSubview:sib positioned:NSWindowAbove relativeTo:first];
    ok = ok && !ui_shell_test_sync_overlay(h, (__bridge void *)root, (__bridge void *)mv, true, &p)
        && root.subviews.lastObject == first;
    ok = ok && ui_shell_test_sync_overlay(h, (__bridge void *)root, (__bridge void *)mv, false, &p) && p == NULL;
    ok = ok && first.superview == nil && first.shellHandle == 0uLL;
    ok = ok && !ui_shell_test_sync_overlay(h, (__bridge void *)root, (__bridge void *)mv, false, &p) && p == NULL;
    ok = ok && ui_shell_test_sync_overlay(h, (__bridge void *)root, (__bridge void *)mv, true, &p) && p != NULL;
    NSView *second = (__bridge NSView *)p;
    ok = ok && second != first && second.layer != first.layer && second.superview == root
        && root.subviews.lastObject == second && second.shellHandle == h;
    bool dismissed = ui_shell_test_sync_overlay(h, (__bridge void *)root, (__bridge void *)mv, false, &p);
    ok = ok && dismissed && p == NULL;
    blood_ui_close(h);
    return ok;
}
#endif

#ifdef UI_METAL_TEST
extern uint32_t ui_shell_test_hotkey_sig(uint64_t host);
#endif

// Exercises hotkey table growth past 32 slots, replacement, slot reuse, sibling isolation,
// adopt cleanup/signature rotation, re-growth from an empty table, and close with live entries.
static bool verify_growable_hotkeys(void) {
    static const char title_a[] = "hk-grow-a";
    static const char title_b[] = "hk-grow-b";
    const uint64_t hk_flags = UI_WINDOW_STANDARD | UI_WINDOW_HEADLESS_DAEMON | UI_WINDOW_SCALE_1X;
    uint64_t a = blood_ui_open(64u, 64u, (const uint8_t *)title_a, sizeof(title_a) - 1u, hk_flags);
    if (a == 0uLL) return false;
    uint64_t b = blood_ui_open(64u, 64u, (const uint8_t *)title_b, sizeof(title_b) - 1u, hk_flags);
    if (b == 0uLL) {
        (void)blood_ui_close(a);
        return false;
    }

    bool ok = true;
    // 150 distinct hotkeys cross 0 -> 32 -> 64 -> 128 -> 256.
    for (uint64_t hk_id = 100uLL; hk_id <= 249uLL && ok; hk_id++) {
        ok = blood_ui_register_hotkey(a, hk_id, 49uLL, UI_MOD_CTRL | UI_MOD_OPT) == 1uLL;
    }
    ok = ok && blood_ui_register_hotkey(a, 150uLL, 40uLL, UI_MOD_CMD) == 1uLL;
    ok = ok && blood_ui_unregister_hotkey(a, 120uLL) == 1uLL;
    ok = ok && blood_ui_unregister_hotkey(a, 120uLL) == 0uLL;
    ok = ok && blood_ui_register_hotkey(a, 999uLL, 49uLL, UI_MOD_CMD | UI_MOD_SHIFT) == 1uLL;
    ok = ok && blood_ui_register_hotkey(b, 100uLL, 49uLL, UI_MOD_CMD) == 1uLL;

#ifdef UI_METAL_TEST
    uint32_t sig_a0 = ui_shell_test_hotkey_sig(a);
    uint32_t sig_b = ui_shell_test_hotkey_sig(b);
    ok = ok && sig_a0 != 0u && sig_b != 0u && sig_a0 != sig_b;
#endif

    ok = ok && blood_ui_adopt(a) == a;

#ifdef UI_METAL_TEST
    uint32_t sig_a1 = ui_shell_test_hotkey_sig(a);
    ok = ok && sig_a1 != 0u && sig_a1 != sig_a0 && sig_a1 != sig_b;
#endif

    for (uint64_t hk_id = 100uLL; hk_id <= 249uLL && ok; hk_id++) {
        ok = blood_ui_unregister_hotkey(a, hk_id) == 0uLL;
    }
    ok = ok && blood_ui_unregister_hotkey(a, 999uLL) == 0uLL;
    ok = ok && blood_ui_unregister_hotkey(b, 100uLL) == 1uLL;

    // Re-grow from the freed NULL/0 table after adopt and leave 64 live entries for close.
    for (uint64_t hk_id = 500uLL; hk_id <= 564uLL && ok; hk_id++) {
        ok = blood_ui_register_hotkey(a, hk_id, 49uLL, UI_MOD_OPT) == 1uLL;
    }
    ok = ok && blood_ui_unregister_hotkey(a, 532uLL) == 1uLL;

    uint64_t close_a = blood_ui_close(a);
    uint64_t close_b = blood_ui_close(b);
    return ok && close_a == 0uLL && close_b == 0uLL;
}

int main(int argc, char **argv) {
#ifdef UI_METAL_TEST
    if (argc == 2 && strcmp(argv[1], "--metal-startup") == 0) {
        @autoreleasepool {
            bool shaders = verify_shader_startup() && verify_shader_fixes();
            bool growth = verify_instance_growth();
            bool system_mono = verify_system_mono();
            printf("metallib_reload=%s instance_growth=%s system_mono=%s\n", shaders ? "ok" : "FAILED", growth ? "ok" : "FAILED", system_mono ? "ok" : "FAILED");
            bool labels = verify_label_changes();
            bool fonts_mt = verify_font_concurrency();
            bool trace = verify_metal_trace();
            bool sym_scale = verify_clamped_symbol_scale();
            bool icon_clip = verify_icon_clip_zero();
            bool img_replay = verify_offscreen_image_invalidation();
            bool atlas_clear = verify_glyph_atlas_clear();
            bool glyph_budget = verify_glyph_budget_and_atlas_wake();
            int ov_alloc = 0;
            bool overlay = verify_overlay_layer_lifecycle(&ov_alloc);
            bool frac_clip = verify_fractional_scale_clip_seam();
            bool async_wakes = ui_shell_test_async_wakes();
            bool icon_wake = ui_shell_test_icon_ready_wake();
            bool ime_repeat = ui_shell_test_ime_repeat();
            bool modal_budget = ui_shell_test_modal_present_no_glyph_budget();
            bool color_emoji = verify_color_emoji();
            printf("label_changes=%s font_concurrency=%s\n", labels ? "ok" : "FAILED", fonts_mt ? "ok" : "FAILED");
            printf("metal_trace=%s sym_scale=%s icon_clip=%s img_replay=%s atlas_clear=%s overlay_lifecycle=%s ov_alloc=%d frac_clip=%s async_wakes=%s glyph_budget=%s icon_wake=%s ime_repeat=%s modal_budget=%s color_emoji=%s\n",
                   trace ? "ok" : "FAILED", sym_scale ? "ok" : "FAILED",
                   icon_clip ? "ok" : "FAILED", img_replay ? "ok" : "FAILED",
                   atlas_clear ? "ok" : "FAILED", overlay ? "ok" : "FAILED", ov_alloc,
                   frac_clip ? "ok" : "FAILED", async_wakes ? "ok" : "FAILED",
                   glyph_budget ? "ok" : "FAILED", icon_wake ? "ok" : "FAILED",
                   ime_repeat ? "ok" : "FAILED", modal_budget ? "ok" : "FAILED",
                   color_emoji ? "ok" : "FAILED");
            return shaders && growth && system_mono && labels && fonts_mt && trace && sym_scale && icon_clip && img_replay && atlas_clear && glyph_budget && overlay && frac_clip && async_wakes && icon_wake && ime_repeat && modal_budget && color_emoji ? 0 : 1;
        }
    }
#endif
    const char *png = NULL;
    int frames_arg = 0;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--headless-render") == 0) png = argv[i + 1];
        else if (strcmp(argv[i], "--frames") == 0) {
            int n = atoi(argv[i + 1]);
            frames_arg = n < 1 ? 1 : (n > 100000 ? 100000 : n);
        }
    }
    if (!png) { fprintf(stderr, "usage: smoke_mac --headless-render out.png [--frames N]\n"); return 2; }
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "--large-glyphs") == 0)
        return verify_large_glyphs(png) ? 0 : 1;
    bool hooks_ok = verify_hooks_headless(png, frames_arg);
    bool shift_ok = verify_text_shift(png);
    setenv("BLOOD_UI_HEADLESS_SCRIPT", "1", 1);
    static const char title[] = "UI Smoke";
    uint64_t host = blood_ui_open(W_PT, H_PT, (const uint8_t *)title, sizeof(title) - 1, UI_WINDOW_STANDARD);
    if (!host) { fprintf(stderr, "smoke_mac: no host\n"); return 2; }

    static const char family[] = "Avenir Next";
    static const char file[] = "/System/Library/Fonts/Supplemental/Chalkduster.ttf";
    static const char missing[] = "No Such Family Anywhere";
    uint64_t fam_ok = blood_ui_font(host, 16, (const uint8_t *)family, sizeof(family) - 1, 2);
    uint64_t file_ok = blood_ui_font(host, 17, (const uint8_t *)file, sizeof(file) - 1, 0);
    uint64_t miss_ok = blood_ui_font(host, 18, (const uint8_t *)missing, sizeof(missing) - 1, 0);

    // A 64x64 checker of blue and green, opaque.
    static uint8_t rgba[64 * 64 * 4];
    for (uint32_t y = 0; y < 64; y++) for (uint32_t x = 0; x < 64; x++) {
        uint8_t *c = rgba + (y * 64 + x) * 4;
        bool on = ((x / 8) + (y / 8)) % 2 == 0;
        c[0] = on ? 30 : 20; c[1] = on ? 90 : 200; c[2] = on ? 230 : 60; c[3] = 255;
    }
    uint64_t image = blood_ui_image(host, 0, rgba, sizeof(rgba), 64, 64);
    uint64_t again = blood_ui_image(host, image, rgba, sizeof(rgba), 64, 64);
    uint64_t spare = blood_ui_image(host, 0, rgba, sizeof(rgba), 64, 64);
    uint64_t freed = blood_ui_image_release(host, spare);
    uint64_t short_ok = blood_ui_image(host, 0, rgba, 16, 64, 64);
    uint64_t full = blood_ui_toggle_fullscreen(host);
    uint64_t shown = blood_ui_set_visible(host, 1);
    uint64_t hk_add = blood_ui_register_hotkey(host, 7, 49, UI_MOD_CTRL | UI_MOD_OPT);
    uint64_t hk_swap = blood_ui_register_hotkey(host, 7, 40, UI_MOD_CMD);
    uint64_t hk_two = blood_ui_register_hotkey(host, 9, 49, UI_MOD_CMD);
    uint64_t hk_drop = blood_ui_unregister_hotkey(host, 9);
    uint64_t hk_gone = blood_ui_unregister_hotkey(host, 9);
    bool hk_extra = true;
    for (uint64_t hk_id = 1000uLL; hk_id < 1040uLL; hk_id++) {
        if (blood_ui_register_hotkey(host, hk_id, 49, UI_MOD_CTRL | UI_MOD_OPT) != 1) hk_extra = false;
    }
    for (uint64_t hk_id = 1000uLL; hk_id < 1040uLL; hk_id++) {
        if (blood_ui_unregister_hotkey(host, hk_id) != 1) hk_extra = false;
    }
    bool hk_ok = shown == 1 && hk_add == 1 && hk_swap == 1 && hk_two == 1 && hk_drop == 1 && hk_gone == 0
        && hk_extra && verify_growable_hotkeys();
    GlassKnobs knobs = { .glass_opacity = 1.0f, .frost_opacity = 0.4f, .tint_alpha = 0.2f, .corner_radius = 16.0f,
                         .tint_rgb = 0x203040u, .style = GlassStyle_Clear, .appearance = GlassAppearance_Dark };
    bool glass_ok = blood_ui_set_glass(host, &knobs, 1) == 1 && blood_ui_set_glass(host, NULL, 1) == 0 && blood_ui_set_glass(host, &knobs, 0) == 0;
    bool ext_ok = bind_externals(host);

    // Chrome helpers: CoreText measurement (proportional, scaled, mono, custom family/file), haptics,
    // screen-share privacy, and Dock icon visibility.
    static const char m_sample[] = "Blood UI";
    static const char m_narrow[] = "iiiiiiii";
    static const char m_wide[]   = "WWWWWWWW";
    static const char m_menlo[]  = "Menlo";
    float w16 = blood_ui_measure_text(host, (const uint8_t *)m_sample, sizeof(m_sample) - 1, 16.0f, 0, NULL, 0);
    float w32 = blood_ui_measure_text(host, (const uint8_t *)m_sample, sizeof(m_sample) - 1, 32.0f, 0, NULL, 0);
    float wi_prop = blood_ui_measure_text(host, (const uint8_t *)m_narrow, sizeof(m_narrow) - 1, 16.0f, 0, NULL, 0);
    float ww_prop = blood_ui_measure_text(host, (const uint8_t *)m_wide, sizeof(m_wide) - 1, 16.0f, 0, NULL, 0);
    float wi_mono = blood_ui_measure_text(host, (const uint8_t *)m_narrow, sizeof(m_narrow) - 1, 16.0f, 4, NULL, 0);
    float ww_mono = blood_ui_measure_text(host, (const uint8_t *)m_wide, sizeof(m_wide) - 1, 16.0f, 4, NULL, 0);
    float w_fam   = blood_ui_measure_text(host, (const uint8_t *)m_sample, sizeof(m_sample) - 1, 16.0f, 1, (const uint8_t *)m_menlo, sizeof(m_menlo) - 1);
    float w_file  = blood_ui_measure_text(host, (const uint8_t *)m_sample, sizeof(m_sample) - 1, 16.0f, 0, (const uint8_t *)file, sizeof(file) - 1);
    float w_zero  = blood_ui_measure_text(host, (const uint8_t *)m_sample, 0, 16.0f, 0, NULL, 0)
                  + blood_ui_measure_text(0, (const uint8_t *)m_sample, sizeof(m_sample) - 1, 16.0f, 0, NULL, 0);
    bool measure_ok = w16 > 25.0f && w32 > w16 * 1.7f && ww_prop > wi_prop * 1.8f
        && fabsf(ww_mono - wi_mono) < 0.25f && w_fam > 25.0f && w_file > 25.0f && w_zero == 0.0f;
    float fm13[4] = {0}, fm26[4] = {0}, fm256[4] = {0}, fm_bad[4] = {0};
    uint64_t fm13_n = blood_ui_font_metrics(host, 13.0f, 0, fm13, 4);
    uint64_t fm26_n = blood_ui_font_metrics(host, 26.0f, 0, fm26, 4);
    uint64_t fm256_n = blood_ui_font_metrics(host, 13.0f, 256, fm256, 4);
    uint64_t fm_bad_n = blood_ui_font_metrics(host, NAN, 0, fm_bad, 4)
                      + blood_ui_font_metrics(host, 0.0f, 0, fm_bad, 4)
                      + blood_ui_font_metrics(host, 13.0f, 0, fm_bad, 3);
    bool metrics_ok = fm13_n == 4 && fm26_n == 4 && fm_bad_n == 0 &&
        fm256_n == 4 && fm256[0] == fm13[0] &&
        fm13[0] > 0 && fm13[1] > 0 && fm13[3] < fm13[0] &&
        fm26[0] > 0 && fm26[1] > 0 && fm26[3] < fm26[0] &&
        fabsf(fm26[0] / fm13[0] - 2.0f) <= 0.2f &&
        fabsf(fm26[1] / fm13[1] - 2.0f) <= 0.2f &&
        fabsf(fm26[3] / fm13[3] - 2.0f) <= 0.2f;
#ifdef UI_METAL_TEST
    bool exact_size_ok = verify_exact_size();
    bool measure_key_ok = verify_measure_key_face_mask();
    bool colon_ok = verify_tabular_colon();
    bool text_cache_ok = verify_text_caches();
    bool label_cache_ok = verify_label_cache() && verify_long_paragraph() && verify_fast_text_and_clip_dedup();
#else
    bool exact_size_ok = true, measure_key_ok = true, colon_ok = true;
    bool text_cache_ok = true, label_cache_ok = true;
#endif
    bool chrome_ok = measure_ok && measure_key_ok
        && blood_ui_haptic(host, UI_HAPTIC_ALIGNMENT) == 1
        && blood_ui_haptic(host, UI_HAPTIC_LEVEL_CHANGE) == 1
        && blood_ui_haptic(host, UI_HAPTIC_GENERIC) == 1
        && blood_ui_haptic(host, 99) == 0 && blood_ui_haptic(0, 0) == 0
        && blood_ui_set_screen_share_private(host, 1) == 1
        && blood_ui_set_screen_share_private(host, 0) == 1
        && blood_ui_set_screen_share_private(host, 2) == 0
        && blood_ui_set_dock_icon_visible(host, 0) == 1
        && blood_ui_set_dock_icon_visible(host, 1) == 1
        && blood_ui_set_dock_icon_visible(host, 2) == 0;

    // Text table: [0..17) "Blood UI on macOS", [17..22) "chalk", [22..31) "let x = 1",
    // [31..40) "star.fill", [40..46) "folder", [46..50) U+1F525 fire emoji, [50..53) "txt".
    static const char text[] = "Blood UI on macOS" "chalk" "let x = 1" "star.fill" "folder" "\xF0\x9F\x94\xA5" "txt";
    uint64_t evicted_prewarm = 0, evicted_miss = 99;
    uint32_t keys = 0, frames = 0, ticks = 0, hotkeys = 0;
    bool quit = false;
    HostEvent ev[8];
    while (!quit && frames < 100000) {
        uint64_t n = blood_ui_poll(host, 0, ev, 8);
        uint64_t t_ns = 0;
        for (uint64_t i = 0; i < n; i++) {
            if (ev[i].kind == 7 || ev[i].kind == 8) keys++;
            if (ev[i].kind == 1) ticks++;
            if (ev[i].kind == UI_EV_HOTKEY) hotkeys += ev[i].a == 7 ? 1u : 100u;
            if (ev[i].kind == 10) quit = true;
            t_ns = ev[i].t_ns;
        }
        if (quit) break;
        float phase = (float)(t_ns % 1000000000uLL) / 1e9f;
        // The backdrop, a glass surface, white stripes 4 pt wide every 8 pt, and over the right half
        // of the stripes a frosted overlay that draws nothing of its own.
        QuadInst quads[32];
        uint32_t qn = 0;
        quads[qn++] = quad(0, 0, W_PT, H_PT, 0.012f, 0.012f, 0.016f);
        quads[qn++] = glass(24, 100, 320, 60);
        for (float sx = 300; sx < 476 && qn < 31; sx += 8) {
            QuadInst st = quad(sx, 20, 4, 40, 1, 1, 1);
            st.radii = (blood_f16x4){ 0, 0, 0, 0 };
            quads[qn++] = st;
        }
        QuadInst frost = quad(384, 16, 84, 48, 0, 0, 0);
        frost.fill = (blood_f16x4){ 0, 0, 0, 0 };
        frost.flags = 1u | 4u | 16u;
        frost.border = (blood_f16x4){ 0, 0, 0, 1 };
        quads[qn++] = frost;
        QuadInst glow = quad(390, 96, 56, 56, 0.9f, 0.55f, 0.1f);
        glow.kind = 4u;
        glow.shadow = (blood_f16x4){ (_Float16)0.4f, 0, 0, 0 };
        if (qn < 32) quads[qn++] = glow;
        TriInst tris[1] = {{
            .a = { 356.0f, 100.0f }, .b = { 384.0f, 100.0f }, .c = { 370.0f, 144.0f },
            .ink_a = { (_Float16)0.9f, (_Float16)0.2f, (_Float16)0.3f, (_Float16)1.0f },
            .ink_b = { (_Float16)0.2f, (_Float16)0.9f, (_Float16)0.4f, (_Float16)1.0f },
            .ink_c = { (_Float16)0.2f, (_Float16)0.4f, (_Float16)1.0f, (_Float16)1.0f },
            .meta = { 0xFFFFFFFFu, 0u, 0u, 0u },
        }};
        TextRun runs[3] = { run(24, 20, 400, 40, 0, 17, 28, 16), run(24, 64, 300, 30, 17, 5, 20, 17), run(36, 110, 300, 40, 22, 9, 16, 4) };
        StrokeInst strokes[2] = { wire(phase * 1.25f - 0.25f, phase * 1.25f), arc(phase * 6.2831855f) };
        ImageInst img;
        memset(&img, 0, sizeof(img));
        img.rect = (blood_f32x4){ 24, 170, 128, 100 };
        img.uv = (blood_f32x4){ 0, 0, 1, 1 };
        img.tint = (blood_f16x4){ 1, 1, 1, 1 };
        img.image = (uint32_t)image;
        ImageInst imgs[6] = { img, ext_tile(1, 164), ext_tile(2, 200), ext_tile(3, 236), ext_tile(4, 272), ext_tile(5, 308) };
        IconRun icons[4];
        memset(icons, 0, sizeof(icons));
        icons[0].rect = (blood_f32x4){ 180, 64, 28, 28 };
        icons[0].byte_off = 31; icons[0].byte_len = 9;
        icons[0].size_milli = (uint16_t)(20u * 64u);
        icons[0].kind = UI_ICON_SYMBOL; icons[0].weight = 2;
        icons[0].rgba[0] = 40; icons[0].rgba[1] = 220; icons[0].rgba[2] = 255; icons[0].rgba[3] = 255;

        icons[1].rect = (blood_f32x4){ 220, 64, 28, 28 };
        icons[1].byte_off = 40; icons[1].byte_len = 6;
        icons[1].kind = UI_ICON_FILE; icons[1].rgba[3] = 255;

        icons[2].rect = (blood_f32x4){ 260, 64, 28, 28 };
        icons[2].byte_off = 46; icons[2].byte_len = 4;
        icons[2].kind = UI_ICON_EMOJI; icons[2].rgba[3] = 255;

        icons[3].byte_off = 50; icons[3].byte_len = 3;
        icons[3].kind = UI_ICON_PREWARM;

        if (frames == 0) {
            smoke_present_basic(host, quads, qn, runs, 3, (const uint8_t *)text, sizeof(text) - 1, strokes, 2, imgs, 6, 2u, 0);
        } else {
            blood_ui_present_frame(host, quads, qn, tris, 1, icons, 4, runs, 3, (const uint8_t *)text, sizeof(text) - 1, strokes, 2, imgs, 6, NULL, 0, 2u, 0);
        }
        if (frames == 10) {
            evicted_prewarm = blood_ui_evict_icon(host, (const uint8_t *)"txt", 3);
            evicted_miss = blood_ui_evict_icon(host, (const uint8_t *)"no_such_icon_key", 16);
        }
        frames++;
    }
    blood_ui_close(host);

    Png p = { 0 };
    bool loaded = load_png(png, &p);
    size_t pic = loaded ? lit(&p, 30, 176, 116, 88) : 0;
    size_t words = loaded ? lit(&p, 24, 20, 260, 40) : 0;
    size_t chalk = loaded ? lit(&p, 24, 64, 120, 30) : 0;
    size_t lines = loaded ? lit(&p, 360, 140, 80, 80) + lit(&p, 0, 228, 480, 80) : 0;
    // The checker is blue and green: its pixels must not be grey.
    size_t coloured = 0;
    if (loaded) {
        for (size_t py = 352; py < 528 && py < p.h; py++) for (size_t px = 60; px < 292 && px < p.w; px++) {
            const uint8_t *c = p.px + (py * p.w + px) * 4;
            int hi = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : (c[1] > c[2] ? c[1] : c[2]);
            int lo = c[0] < c[1] ? (c[0] < c[2] ? c[0] : c[2]) : (c[1] < c[2] ? c[1] : c[2]);
            if (hi - lo > 60) coloured++;
        }
    }
    // Each bound slot shows its colour across its tile's middle (16x16 pt, 1024 px); the cleared one nothing.
    size_t ext_r = loaded ? tinted(&p, 172, 188, 16, 16, 0) : 0;
    size_t ext_g = loaded ? tinted(&p, 208, 188, 16, 16, 1) : 0;
    size_t ext_b = loaded ? tinted(&p, 244, 188, 16, 16, 2) : 0;
    size_t ext_y = loaded ? tinted(&p, 280, 188, 16, 16, 3) : 0;
    size_t ext_gone = loaded ? lit(&p, 308, 180, 32, 32) : 1;
    bool slots_ok = ext_ok && ext_r > 1000 && ext_g > 1000 && ext_b > 1000 && ext_y > 1000 && ext_gone == 0;
    // The bare stripes keep their full contrast; under the frost they blur nearly flat.
    int sharp = loaded ? spread(&p, 40, 304, 376) : 0;
    int soft = loaded ? spread(&p, 40, 396, 452) : 255;
    bool frost_ok = sharp > 180 && soft < 100;
    size_t rim = loaded ? lit(&p, 60, 99.5f, 220, 2) : 0;
    // Default glass (24,100,320,60) must keep a bright top rim and a flat interior (x=240 pt
    // sits clear of the 9-char label at x=36 pt; sample at 2x: y=100, 103, and 130 pt).
    int glass_rim_r = 0, glass_near_r = 0, glass_mid_r = 0;
    bool glass_flat_ok = false;
    if (loaded && p.w > 480u && p.h > 260u) {
        glass_rim_r = p.px[(200u * p.w + 480u) * 4u];
        glass_near_r = p.px[(206u * p.w + 480u) * 4u];
        glass_mid_r = p.px[(260u * p.w + 480u) * 4u];
        int drift = glass_near_r - glass_mid_r;
        if (drift < 0) drift = -drift;
        glass_flat_ok = (glass_rim_r > glass_near_r + 20) && (drift <= 2);
    }

    // Verify BGRA8 icon atlas runs: cyan SF Symbol (180,64), colored folder icon (220,64), and warm
    // full-color AppleColorEmoji (260,64).
    size_t sym_px = 0, file_px = 0, emoji_px = 0;
    if (loaded) {
        for (size_t py = 128; py < 184 && py < p.h; py++) {
            for (size_t px = 360; px < 416 && px < p.w; px++) {
                const uint8_t *c = p.px + (py * p.w + px) * 4;
                if (c[2] > 140 && c[1] > 110 && c[0] < 90) sym_px++;
            }
            for (size_t px = 440; px < 496 && px < p.w; px++) {
                const uint8_t *c = p.px + (py * p.w + px) * 4;
                int hi = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : (c[1] > c[2] ? c[1] : c[2]);
                int lo = c[0] < c[1] ? (c[0] < c[2] ? c[0] : c[2]) : (c[1] < c[2] ? c[1] : c[2]);
                if (hi > 80 && hi - lo > 35) file_px++;
            }
            for (size_t px = 520; px < 576 && px < p.w; px++) {
                const uint8_t *c = p.px + (py * p.w + px) * 4;
                if (c[0] > 150 && c[0] > c[2] + 50) emoji_px++;
            }
        }
    }
    size_t tri_px = loaded ? lit(&p, 358, 102, 24, 38) : 0;
    size_t glow_px = loaded ? lit(&p, 404, 110, 28, 28) : 0;
    bool icons_ok = sym_px > 120 && file_px > 120 && emoji_px > 120 && evicted_prewarm >= 1 && evicted_miss == 0 && tri_px > 100 && glow_px > 100;
    free(p.px);
    bool ok = hooks_ok && shift_ok && fam_ok == 1 && file_ok == 1 && miss_ok == 0 && image == 1 && again == 1 && spare == 2 && freed == 1
        && short_ok == 0 && full == 0 && keys == 6 && hk_ok && hotkeys == 1 && ticks > 100 && frames > 100 && loaded
        && pic > 30000 && coloured > 30000 && words > 500 && chalk > 200 && lines > 500
        && glass_ok && slots_ok && frost_ok && rim > 200 && glass_flat_ok && chrome_ok &&
        icons_ok &&
        metrics_ok && exact_size_ok && colon_ok && text_cache_ok && label_cache_ok;
    printf("text_phase1: font_metrics=%s exact_size=%s tabular_colon=%s frame_cache=%s raster_scratch=%s label_cache=%s\n",
           metrics_ok ? "ok" : "FAILED", exact_size_ok ? "ok" : "FAILED", colon_ok ? "ok" : "FAILED",
           text_cache_ok ? "ok" : "FAILED", text_cache_ok ? "ok" : "FAILED", label_cache_ok ? "ok" : "FAILED");
    printf("smoke_mac: family=%llu file=%llu missing=%llu image=%llu replace=%llu spare=%llu "
           "freed=%llu short=%llu fullscreen=%llu hotkey_lifecycle=%s hotkeys=%u keys=%u "
           "ticks=%u frames=%u png=%zux%zu image_px=%zu coloured=%zu title_px=%zu chalk_px=%zu "
           "stroke_px=%zu glass_knobs=%s ext_slots=%s ext_px=%zu/%zu/%zu/%zu cleared_px=%zu "
           "frost=%s stripes=%d frosted=%d glass_rim_px=%zu glass_flat=%s glass_r=%d/%d/%d "
           "chrome=%s icons=%s icon_px=%zu/%zu/%zu hooks=%s text_shift=%s evicted=%llu -> %s\n",
           fam_ok, file_ok, miss_ok, image, again, spare, freed, short_ok, full,
           hk_ok ? "ok" : "FAILED", hotkeys, keys, ticks, frames, p.w, p.h, pic, coloured, words,
           chalk, lines, glass_ok ? "ok" : "FAILED", slots_ok ? "ok" : "FAILED",
           ext_r, ext_g, ext_b, ext_y, ext_gone, frost_ok ? "ok" : "FAILED", sharp, soft, rim,
           glass_flat_ok ? "ok" : "FAILED", glass_rim_r, glass_near_r, glass_mid_r,
           chrome_ok ? "ok" : "FAILED", icons_ok ? "ok" : "FAILED", sym_px, file_px, emoji_px,
           hooks_ok ? "ok" : "FAILED", shift_ok ? "ok" : "FAILED", evicted_prewarm,
           ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
