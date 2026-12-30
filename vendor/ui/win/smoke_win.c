// Live headless D3D12 + DirectWrite smoke judge for pkg/ui/win/ (smoke_win.c):
// Compiles cleanly with clang.exe -std=c23 -Wall -Wextra -Werror against Windows SDK libs ONLY
// (d3d12.lib, dxgi.lib, dwrite.lib, ole32.lib, dxguid.lib, user32.lib, gdi32.lib) — 0 external DLLs.
//
// Usage:
//   smoke_win.exe --headless-render [--warp | --hw | --both] [--png out.png] [--frames N]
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
#include <windows.h>
#include <objbase.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ui_win.h"
#include "dwrite_c.h"

static QuadInst make_quad(float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b, float rad) {
    QuadInst q;
    memset(&q, 0, sizeof(q));
    q.rect = (blood_f32x4){ x, y, w, h };
    q.radii = ui_f16x4(rad, rad, rad, rad);
    q.fill = ui_f16x4(ui_win_srgb_to_lin(r), ui_win_srgb_to_lin(g), ui_win_srgb_to_lin(b), 1.0f);
    return q;
}

static TextRun make_run(float x, float y, float w, float h, uint32_t off, uint32_t len, uint16_t size_pt, uint8_t face) {
    TextRun t;
    memset(&t, 0, sizeof(t));
    t.rect = (blood_f32x4){ x, y, w, h };
    t.byte_off = off;
    t.byte_len = len;
    t.size_milli = (uint16_t)(size_pt * 64u);
    t.face = face;
    t.rgba[0] = 255u; t.rgba[1] = 255u; t.rgba[2] = 255u; t.rgba[3] = 255u;
    return t;
}

static const uint8_t *px_at(const uint8_t *bgra, uint32_t w, uint32_t x, uint32_t y) {
    return bgra + ((size_t)y * (size_t)w + (size_t)x) * 4u;
}

static size_t count_lit_bgra(const uint8_t *bgra, uint32_t w, uint32_t h, float x, float y, float rw, float rh, float scale) {
    size_t n = 0u;
    uint32_t x0 = (uint32_t)(x * scale), y0 = (uint32_t)(y * scale);
    uint32_t x1 = (uint32_t)((x + rw) * scale), y1 = (uint32_t)((y + rh) * scale);
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    for (uint32_t py = y0; py < y1; py++) {
        for (uint32_t px = x0; px < x1; px++) {
            const uint8_t *c = px_at(bgra, w, px, py);
            if (c[0] > 45u || c[1] > 45u || c[2] > 45u) n++;
        }
    }
    return n;
}

static double undo_white_text_cov(double b) {
    if (b <= 0.002) return 0.0;
    const double bg_srgb = 0.06;
    const double bg_lin = 0.004776953480693729;
    double l = bg_lin + b * (1.0 - bg_lin);
    double s = (l <= 0.0031308) ? (12.92 * l) : (1.055 * pow(l, 1.0 / 2.4) - 0.055);
    const double gamma = 1.8; // Default DirectWrite grayscale blend gamma on headless surfaces.
    double bg_g = pow(bg_srgb, gamma);
    double a = (pow(s > 0.0 ? s : 0.0, gamma) - bg_g) / (1.0 - bg_g);
    return a > 1.0 ? 1.0 : (a > 0.0 ? a : 0.0);
}

// Compute coverage-weighted ink centroid in pixel space from BGRA8 sRGB buffer (red channel c[2]).
static double ink_centre_bgra(const uint8_t *bgra, uint32_t w, uint32_t h, float x, float y, float rw, float rh, float scale, double *cx, double *cy) {
    uint32_t x0 = (uint32_t)(x * scale), y0 = (uint32_t)(y * scale);
    uint32_t x1 = (uint32_t)((x + rw) * scale), y1 = (uint32_t)((y + rh) * scale);
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    double sum = 0.0, sx = 0.0, sy = 0.0, base = 0.0;
    for (uint32_t py = y0; py < y1; py++) {
        for (uint32_t px = x0; px < x1; px++) {
            double c = (double)px_at(bgra, w, px, py)[2] / 255.0; // R in BGRA
            double lin = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
            if (py == y0 && px == x0) base = lin;
            double span = 1.0 - base;
            double cov = (span <= 1e-6 || lin <= base + 0.004) ? 0.0 : undo_white_text_cov((lin - base) / span);
            sum += cov;
            sx += cov * ((double)px + 0.5);
            sy += cov * ((double)py + 0.5);
        }
    }
    *cx = sum > 0.0 ? sx / sum : 0.0;
    *cy = sum > 0.0 ? sy / sum : 0.0;
    return sum;
}

static bool test_odd_width_257x193(bool prefer_warp) {
    const uint32_t W = 257u, H = 193u;
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
    UiGpu *g = ui_gpu_create(&surf, W, H, 1.0f);
    if (!g) { fprintf(stderr, "smoke_win[257x193]: ui_gpu_create failed\n"); return false; }

    // Upload 32x32 RGBA checker image (blue & green) + external BGRA solid cyan texture.
    uint8_t checker[32 * 32 * 4];
    for (uint32_t y = 0u; y < 32u; y++) {
        for (uint32_t x = 0u; x < 32u; x++) {
            uint8_t *c = checker + (y * 32u + x) * 4u;
            bool on = (((x / 4u) + (y / 4u)) & 1u) == 0u;
            c[0] = on ? 30u : 20u; c[1] = on ? 90u : 210u; c[2] = on ? 235u : 60u; c[3] = 255u;
        }
    }
    uint32_t img_id = ui_gpu_upload_image(g, 0u, checker, sizeof(checker), 32u, 32u);
    uint32_t img_rep = ui_gpu_upload_image(g, img_id, checker, sizeof(checker), 32u, 32u);
    uint32_t img_spare = ui_gpu_upload_image(g, 0u, checker, sizeof(checker), 32u, 32u);
    ui_gpu_release_image(g, img_spare);
    uint32_t img_short = ui_gpu_upload_image(g, 0u, checker, 16u, 32u, 32u);

    uint8_t ext_bgra[16 * 16 * 4];
    for (uint32_t i = 0u; i < 16u * 16u; i++) {
        ext_bgra[i * 4u + 0u] = 220u; // B
        ext_bgra[i * 4u + 1u] = 210u; // G
        ext_bgra[i * 4u + 2u] = 20u;  // R
        ext_bgra[i * 4u + 3u] = 255u; // A
    }
    bool ext_ok = ui_gpu_upload_external_pixels(g, 1u, ext_bgra, sizeof(ext_bgra), 16u, 16u, 16u * 4u, PixelOrder_Bgra8);

    // Build quads:
    // 0: full-screen dark backdrop
    // 1: red quad at (10, 10, 50, 36)
    // 2: green quad at (70, 10, 50, 36)
    // 3: vibrancy hole punch (kind=1) inside green quad at (80, 16, 30, 24)
    // 4: clipped yellow quad at (130, 10, 50, 36), clip=(130, 10, 20, 36)
    // 5: blue quad right at the odd right edge (200, 10, 56, 36) -> covers x=200..255!
    // 6: overlay magenta quad (UI_FLAG_OVERLAY) over part of red quad at (40, 20, 16, 16)
    QuadInst quads[7];
    quads[0] = make_quad(0.0f, 0.0f, (float)W, (float)H, 20u, 22u, 26u, 0.0f);
    quads[1] = make_quad(10.0f, 10.0f, 50.0f, 36.0f, 230u, 40u, 30u, 0.0f);
    quads[2] = make_quad(70.0f, 10.0f, 50.0f, 36.0f, 30u, 220u, 50u, 0.0f);
    quads[3] = make_quad(80.0f, 16.0f, 30.0f, 24.0f, 0u, 0u, 0u, 0.0f);
    quads[3].kind = 1u; // Vibrancy hole-punch!
    quads[4] = make_quad(130.0f, 10.0f, 50.0f, 36.0f, 230u, 220u, 30u, 0.0f);
    quads[4].clip = (blood_f32x4){ 130.0f, 10.0f, 20.0f, 36.0f };
    quads[5] = make_quad(200.0f, 10.0f, 56.0f, 36.0f, 30u, 70u, 235u, 0.0f);
    quads[6] = make_quad(40.0f, 20.0f, 16.0f, 16.0f, 220u, 30u, 220u, 0.0f);
    quads[6].flags = UI_FLAG_OVERLAY;

    // Clipped Gouraud triangle (clip slot 0 = (10, 60, 35, 50)): right half is clipped out!
    ClipRect clips[1] = { { .rect = { 10.0f, 60.0f, 35.0f, 50.0f } } };
    TriInst tri;
    memset(&tri, 0, sizeof(tri));
    tri.a = (blood_f32x2){ 12.0f, 105.0f };
    tri.b = (blood_f32x2){ 78.0f, 105.0f };
    tri.c = (blood_f32x2){ 45.0f, 62.0f };
    tri.ink_a = ui_f16x4(ui_win_srgb_to_lin(240u), ui_win_srgb_to_lin(240u), ui_win_srgb_to_lin(40u), 1.0f);
    tri.ink_b = tri.ink_a;
    tri.ink_c = tri.ink_a;
    tri.meta = (blood_u32x4){ 0u, 0u, 0u, 0u }; // clip_ix = 0

    // Bezier stroke + circle arc stroke.
    StrokeInst strokes[2];
    memset(strokes, 0, sizeof(strokes));
    strokes[0].ctrl = (blood_f32x4){ 10.0f, 140.0f, 80.0f, 115.0f };
    strokes[0].end_w = (blood_f32x4){ 150.0f, 140.0f, 3.0f, 150.0f };
    strokes[0].arc = ui_f16x4(0.0f, 1.0f, 0.0f, 0.0f);
    strokes[0].ink = ui_f16x4(0.85f, 0.45f, 0.05f, 1.0f);
    strokes[0].meta = (blood_u32x4){ UI_NO_CLIP, 255u, 1u, 1u };

    strokes[1].ctrl = (blood_f32x4){ 210.0f, 130.0f, 0.0f, 3.14159f };
    strokes[1].end_w = (blood_f32x4){ 22.0f, 0.0f, 3.0f, 70.0f };
    strokes[1].arc = ui_f16x4(0.0f, 1.0f, 0.0f, 0.0f);
    strokes[1].ink = ui_f16x4(0.1f, 0.85f, 0.7f, 1.0f);
    strokes[1].meta = (blood_u32x4){ UI_NO_CLIP, 255u, 1u, 2u };

    // Two images: uploaded RGBA checker + external BGRA cyan texture.
    ImageInst imgs[2];
    memset(imgs, 0, sizeof(imgs));
    imgs[0].rect = (blood_f32x4){ 90.0f, 60.0f, 48.0f, 48.0f };
    imgs[0].uv = (blood_f32x4){ 0.0f, 0.0f, 1.0f, 1.0f };
    imgs[0].tint = ui_f16x4(1.0f, 1.0f, 1.0f, 1.0f);
    imgs[0].image = img_id;

    imgs[1].rect = (blood_f32x4){ 148.0f, 60.0f, 40.0f, 40.0f };
    imgs[1].uv = (blood_f32x4){ 0.0f, 0.0f, 1.0f, 1.0f };
    imgs[1].tint = ui_f16x4(1.0f, 1.0f, 1.0f, 1.0f);
    imgs[1].image = UI_IMAGE_EXTERNAL | 1u;

    // DirectWrite text run at bottom.
    static const char msg[] = "D3D12 Odd-257";
    TextRun tr = make_run(10.0f, 158.0f, 230.0f, 28.0f, 0u, (uint32_t)(sizeof(msg) - 1u), 16u, 0u);

    ui_gpu_render(g, quads, 7u, &tri, 1u, &tr, 1u, (const uint8_t *)msg, sizeof(msg) - 1u, strokes, 2u, imgs, 2u, clips, 1u, 0.0f, 0u);

    uint64_t dims = ui_gpu_read_pixels(g, NULL, 0uLL);
    size_t tight_total = (size_t)W * (size_t)H * 4u;
    uint8_t *bgra = calloc(1u, tight_total);
    uint64_t got = bgra ? ui_gpu_read_pixels(g, bgra, tight_total) : 0uLL;

    bool dims_ok = (dims == (((uint64_t)W << 32) | (uint64_t)H)) && (got == tight_total);
    bool red_ok = false, blue_edge_ok = false, vib_ok = false, clip_quad_ok = false, ov_ok = false;
    bool tri_ok = false, stroke_ok = false, img_ok = false, ext_px_ok = false, text_ok = false;

    if (dims_ok) {
        const uint8_t *p_red = px_at(bgra, W, 25u, 25u); // BGRA: B~30, G~40, R~230, A=255
        red_ok = (p_red[2] > 215u && p_red[1] < 60u && p_red[0] < 50u && p_red[3] == 255u);

        // Odd-width pitch check: sample x=250 on two consecutive rows (y=25 and y=26)!
        const uint8_t *p_b0 = px_at(bgra, W, 250u, 25u);
        const uint8_t *p_b1 = px_at(bgra, W, 250u, 26u);
        blue_edge_ok = (p_b0[0] > 215u && p_b0[2] < 50u && p_b1[0] > 215u && p_b1[2] < 50u);

        // Vibrancy hole-punch inside green quad: green border at (74, 25), hole at (95, 28).
        const uint8_t *p_grn = px_at(bgra, W, 74u, 25u);
        const uint8_t *p_hole = px_at(bgra, W, 95u, 28u);
        vib_ok = (p_grn[1] > 200u && p_grn[3] == 255u && p_hole[3] == 0u && p_hole[0] == 0u && p_hole[1] == 0u && p_hole[2] == 0u);

        // Clipped yellow quad: inside clip (138, 25) is yellow; outside clip (165, 25) is backdrop.
        const uint8_t *p_cin = px_at(bgra, W, 138u, 25u);
        const uint8_t *p_cout = px_at(bgra, W, 165u, 25u);
        clip_quad_ok = (p_cin[2] > 210u && p_cin[1] > 200u && p_cin[0] < 50u && p_cout[2] < 35u && p_cout[1] < 35u);

        // Overlay magenta quad over red quad at (48, 28): B>200, R>200, G<50.
        const uint8_t *p_ov = px_at(bgra, W, 48u, 28u);
        ov_ok = (p_ov[0] > 200u && p_ov[2] > 200u && p_ov[1] < 50u);

        // Clipped yellow triangle: inside clip (30, 95) is yellow; outside clip (58, 95) is backdrop.
        const uint8_t *p_tin = px_at(bgra, W, 30u, 95u);
        const uint8_t *p_tout = px_at(bgra, W, 58u, 95u);
        tri_ok = (p_tin[2] > 210u && p_tin[1] > 210u && p_tin[0] < 60u && p_tout[2] < 35u && p_tout[1] < 35u);

        // Strokes: Bezier + arc.
        size_t s_px = count_lit_bgra(bgra, W, H, 10.0f, 120.0f, 145.0f, 28.0f, 1.0f) +
                      count_lit_bgra(bgra, W, H, 185.0f, 125.0f, 55.0f, 35.0f, 1.0f);
        stroke_ok = (s_px > 200u);

        // Uploaded checker image: vivid blue/green pixels inside (92, 62, 44, 44).
        size_t vivid = 0u;
        for (uint32_t py = 62u; py < 106u; py++) {
            for (uint32_t px = 92u; px < 136u; px++) {
                const uint8_t *c = px_at(bgra, W, px, py);
                uint8_t hi = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : (c[1] > c[2] ? c[1] : c[2]);
                uint8_t lo = c[0] < c[1] ? (c[0] < c[2] ? c[0] : c[2]) : (c[1] < c[2] ? c[1] : c[2]);
                if (hi - lo > 60u) vivid++;
            }
        }
        img_ok = (img_id == 1u && img_rep == 1u && img_spare == 2u && img_short == 0u && vivid > 1500u);

        // External BGRA cyan texture at (168, 80): B>200, G>190, R<40.
        const uint8_t *p_ext = px_at(bgra, W, 168u, 80u);
        ext_px_ok = ext_ok && (p_ext[0] > 200u && p_ext[1] > 190u && p_ext[2] < 40u);

        // DirectWrite text at bottom.
        size_t t_px = count_lit_bgra(bgra, W, H, 10.0f, 156.0f, 220.0f, 30.0f, 1.0f);
        text_ok = (t_px > 120u);
    }

    bool clr_ext = ui_gpu_clear_external_texture(g, 1u) && (ui_gpu_frame_latency_handle(g) == NULL);
    uint64_t dbg_errs = ui_gpu_debug_error_count(g);
    bool is_warp = ui_gpu_is_warp(g);
    free(bgra);
    ui_gpu_destroy(g);

    bool ok = dims_ok && red_ok && blue_edge_ok && vib_ok && clip_quad_ok && ov_ok &&
              tri_ok && stroke_ok && img_ok && ext_px_ok && text_ok && clr_ext && dbg_errs == 0uLL;
    printf("smoke_win[257x193,%s]: dims=%d red=%d odd_edge=%d vibrancy=%d clip_q=%d overlay=%d tri=%d stroke=%d img=%d ext=%d text=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW",
           dims_ok, red_ok, blue_edge_ok, vib_ok, clip_quad_ok, ov_ok, tri_ok, stroke_ok, img_ok, ext_px_ok, text_ok,
           (unsigned long long)dbg_errs, ok ? "ok" : "FAILED");
    return ok;
}

static bool test_text_shift_and_multiframe(bool prefer_warp, const char *png_path, uint32_t num_frames) {
    const uint32_t W_PT = 480u, H_PT = 320u;
    const float SCALE = 2.0f;
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
    UiGpu *g = ui_gpu_create(&surf, W_PT, H_PT, SCALE);
    if (!g) { fprintf(stderr, "smoke_win[text]: ui_gpu_create failed\n"); return false; }

    static const char fam_georgia[] = "Georgia";
    static const char font_file[] = "C:\\Windows\\Fonts\\consola.ttf";
    static const char fam_missing[] = "No Such Family Anywhere";
    bool fam_ok = ui_gpu_register_face(g, 16u, (const uint8_t *)fam_georgia, sizeof(fam_georgia) - 1u, 3u);
    bool file_ok = ui_gpu_register_face(g, 17u, (const uint8_t *)font_file, sizeof(font_file) - 1u, 0u);
    bool miss_ok = ui_gpu_register_face(g, 18u, (const uint8_t *)fam_missing, sizeof(fam_missing) - 1u, 0u);

    // Measure text checks (1:1 logical pixel sizing, monotonic width & size, FACE_MONO,
    // FACE_LIGHT, FACE_TABULAR_MONO, and UI_FACE_USER 16..255).
    static const char m1[] = "Hello";
    static const char m2[] = "Hello World";
    static const char mi[] = "iiii";
    static const char mw[] = "WWWW";
    float w1 = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)m1, sizeof(m1) - 1u, 14.0f, 0u, NULL, 0u);
    float w2 = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)m2, sizeof(m2) - 1u, 14.0f, 0u, NULL, 0u);
    float w3 = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)m1, sizeof(m1) - 1u, 28.0f, 0u, NULL, 0u);
    float w_mono_i = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mi, sizeof(mi) - 1u, 14.0f, UI_FACE_MONO, NULL, 0u);
    float w_mono_w = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw, sizeof(mw) - 1u, 14.0f, UI_FACE_MONO, NULL, 0u);
    float w_light  = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)m1, sizeof(m1) - 1u, 14.0f, UI_FACE_LIGHT, NULL, 0u);
    float w_tab_i  = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mi, sizeof(mi) - 1u, 14.0f, UI_FACE_TABULAR_MONO, NULL, 0u);
    float w_tab_w  = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw, sizeof(mw) - 1u, 14.0f, UI_FACE_TABULAR_MONO, NULL, 0u);
    // Slot 17 is Consolas (.ttf monospace), slot 16 is Georgia (proportional): verify UI_FACE_USER lookup!
    float w_u17_i  = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mi, sizeof(mi) - 1u, 14.0f, 17u, NULL, 0u);
    float w_u17_w  = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw, sizeof(mw) - 1u, 14.0f, 17u, NULL, 0u);
    float w_u16_i  = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mi, sizeof(mi) - 1u, 14.0f, 16u, NULL, 0u);
    float w_u16_w  = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw, sizeof(mw) - 1u, 14.0f, 16u, NULL, 0u);
    bool user_meas_ok = (w_light > 10.0f)
        && (w_tab_i > 10.0f && fabsf(w_tab_w - w_tab_i) < 0.5f)
        && (w_u17_i > 10.0f && fabsf(w_u17_w - w_u17_i) < 0.5f)
        && (w_u16_w > w_u16_i * 1.5f);
    static const char mw_sample[] = "Hamburgefontsiv 0123456789";
    static const char fam_var[] = "Segoe UI Variable Text";
    static const char fam_segoe[] = "Segoe UI";
    float w_400 = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw_sample, sizeof(mw_sample) - 1u, 28.0f, 0u, NULL, 0u);
    float w_500 = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw_sample, sizeof(mw_sample) - 1u, 28.0f, 1u, NULL, 0u);
    float w_600 = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw_sample, sizeof(mw_sample) - 1u, 28.0f, 2u, NULL, 0u);
    float w_700 = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw_sample, sizeof(mw_sample) - 1u, 28.0f, 3u, NULL, 0u);
    bool has_var = ui_gpu_register_face(g, 19u, (const uint8_t *)fam_var, sizeof(fam_var) - 1u, 1u);
    bool w_ok = (w_400 <= w_500 && w_500 <= w_600 && w_600 <= w_700)
             && (!has_var || (w_400 < w_500 && w_500 < w_600));
    if (ui_gpu_register_face(g, 20u, (const uint8_t *)fam_segoe, sizeof(fam_segoe) - 1u, UI_FACE_LIGHT)
        && ui_gpu_register_face(g, 21u, (const uint8_t *)fam_segoe, sizeof(fam_segoe) - 1u, 3u)) {
        float w_sl = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw_sample, sizeof(mw_sample) - 1u, 28.0f, 20u, NULL, 0u);
        float w_sb = ui_text_measure(ui_gpu_text(g), SCALE, (const uint8_t *)mw_sample, sizeof(mw_sample) - 1u, 28.0f, 21u, NULL, 0u);
        w_ok = w_ok && (w_sl > 10.0f && w_sl < w_sb);
    }
    bool meas_ok = (w1 > 10.0f && w2 > w1 * 1.6f && w3 > w1 * 1.7f && w3 < w1 * 2.3f) &&
                   (w_mono_i > 10.0f && fabsf(w_mono_w - w_mono_i) < 0.5f) && user_meas_ok && w_ok;

    // UTF-8 text including non-ASCII fallback (café + em-dash + CJK) and CJK rendered via custom .ttf slot 17!
    static const char text[] = "Blood UI on Windows" "Georgia" "let x = 1" "caf\xC3\xA9 \xE2\x80\x94 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";
    const uint32_t off_title = 0u, len_title = 19u;
    const uint32_t off_geo = 19u, len_geo = 7u;
    const uint32_t off_code = 26u, len_code = 9u;
    const uint32_t off_fb = 35u, len_fb = (uint32_t)(sizeof(text) - 1u - 35u);
    const uint32_t off_cjk = (uint32_t)(sizeof(text) - 1u - 9u), len_cjk = 9u; // "日本語"

    uint64_t total_us = 0uLL;
    uint64_t warm_hits_0 = 0uLL, warm_misses_0 = 0uLL;
    uint64_t warm_hits_1 = 0uLL, warm_misses_1 = 0uLL;
    for (uint32_t f = 0u; f < num_frames; f++) {
        float phase = (float)(f % 60u) / 60.0f;
        QuadInst quads[2] = {
            make_quad(0.0f, 0.0f, (float)W_PT, (float)H_PT, 18u, 18u, 22u, 0.0f),
            make_quad(24.0f, 100.0f, 320.0f, 60.0f, 36u, 36u, 44u, 8.0f),
        };
        // Runs 4..5: rest at (180, 172), and shifted smoothly across frames (final frame: +0.25, +0.125 pt).
        // Run 6: CJK rendered in custom .ttf slot 17 (consola.ttf has no CJK -> proves GetFamilyNames fallback!).
        TextRun runs[7] = {
            make_run(24.0f, 20.0f, 420.0f, 40.0f, off_title, len_title, 26u, 0u),
            make_run(24.0f, 64.0f, 240.0f, 30.0f, off_geo, len_geo, 20u, 16u),
            make_run(36.0f, 110.0f, 280.0f, 36.0f, off_code, len_code, 16u, 17u),
            make_run(24.0f, 250.0f, 360.0f, 32.0f, off_fb, len_fb, 18u, 0u),
            make_run(180.0f, 172.0f, 160.0f, 20.0f, off_title, 8u, 14u, 0u),
            make_run(180.0f, 196.0f, 160.0f, 20.0f, off_title, 8u, 14u, 0u),
            make_run(24.0f, 218.0f, 140.0f, 28.0f, off_cjk, len_cjk, 18u, 17u),
        };
        runs[5].shift = (f + 1u == num_frames)
            ? (blood_f32x2){ 0.25f, 0.125f }
            : (blood_f32x2){ phase * 1.5f, phase * 0.5f };

        StrokeInst s;
        memset(&s, 0, sizeof(s));
        s.ctrl = (blood_f32x4){ 400.0f, 180.0f, phase * 6.283185f, phase * 6.283185f + 2.2f };
        s.end_w = (blood_f32x4){ 32.0f, 0.0f, 3.0f, 70.0f };
        s.arc = ui_f16x4(0.0f, 1.0f, 0.0f, 0.0f);
        s.ink = ui_f16x4(0.8f, 0.5f, 0.05f, 1.0f);
        s.meta = (blood_u32x4){ UI_NO_CLIP, 255u, 1u, 2u };

        total_us += ui_gpu_render(g, quads, 2u, NULL, 0u, runs, 7u, (const uint8_t *)text, sizeof(text) - 1u, &s, 1u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        if (f == 0u) {
            ui_text_shape_stats(ui_gpu_text(g), &warm_hits_0, &warm_misses_0);
        }
    }
    ui_text_shape_stats(ui_gpu_text(g), &warm_hits_1, &warm_misses_1);
    uint64_t warm_reshapes = warm_misses_1 - warm_misses_0;
    uint64_t warm_hits = warm_hits_1 - warm_hits_0;
    bool cache_ok = (num_frames <= 1u) || (warm_reshapes == 0uLL && warm_hits >= (uint64_t)(num_frames - 1u) * 7uLL);

    uint32_t pw = (uint32_t)(W_PT * SCALE), ph = (uint32_t)(H_PT * SCALE);
    size_t nbytes = (size_t)pw * (size_t)ph * 4u;
    uint8_t *bgra = calloc(1u, nbytes);
    bool rd_ok = bgra && ui_gpu_read_pixels(g, bgra, nbytes) == nbytes;

    bool png_ok = true;
    if (png_path && png_path[0] != 0) {
        png_ok = ui_gpu_save_png(g, png_path);
    }

    size_t title_px   = rd_ok ? count_lit_bgra(bgra, pw, ph, 24.0f, 20.0f, 360.0f, 40.0f, SCALE) : 0u;
    size_t geo_px     = rd_ok ? count_lit_bgra(bgra, pw, ph, 24.0f, 64.0f, 180.0f, 30.0f, SCALE) : 0u;
    size_t file_px    = rd_ok ? count_lit_bgra(bgra, pw, ph, 36.0f, 110.0f, 220.0f, 36.0f, SCALE) : 0u;
    size_t fb_px      = rd_ok ? count_lit_bgra(bgra, pw, ph, 24.0f, 250.0f, 300.0f, 32.0f, SCALE) : 0u;
    size_t ttf_cjk_px = rd_ok ? count_lit_bgra(bgra, pw, ph, 24.0f, 218.0f, 140.0f, 28.0f, SCALE) : 0u;

    double rx = 0.0, ry = 0.0, sx = 0.0, sy = 0.0;
    double rest_ink  = rd_ok ? ink_centre_bgra(bgra, pw, ph, 176.0f, 170.0f, 168.0f, 24.0f, SCALE, &rx, &ry) : 0.0;
    double shift_ink = rd_ok ? ink_centre_bgra(bgra, pw, ph, 176.0f, 194.0f, 168.0f, 24.0f, SCALE, &sx, &sy) : 0.0;
    bool shift_ok = rest_ink > 80.0 && fabs(shift_ink - rest_ink) < 0.03 * rest_ink &&
                    fabs((sx - rx) - 0.5) < 0.08 && fabs((sy - ry) - 48.25) < 0.08;

    // Exercise DXGI_ERROR_DEVICE_REMOVED recovery hook live and verify rendering resumes cleanly!
    bool rec_ok = ui_gpu_recover_device_removed(g) && ui_gpu_device_removed_count(g) == 1uLL;
    if (rec_ok) {
        QuadInst rq = make_quad(0.0f, 0.0f, (float)W_PT, (float)H_PT, 20u, 200u, 40u, 0.0f);
        TextRun rtr = make_run(24.0f, 20.0f, 300.0f, 40.0f, off_title, len_title, 24u, 0u);
        ui_gpu_render(g, &rq, 1u, NULL, 0u, &rtr, 1u, (const uint8_t *)text, sizeof(text) - 1u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        if (ui_gpu_read_pixels(g, bgra, nbytes) == nbytes) {
            const uint8_t *p = px_at(bgra, pw, 400u, 400u);
            size_t post_txt = count_lit_bgra(bgra, pw, ph, 24.0f, 20.0f, 300.0f, 40.0f, SCALE);
            rec_ok = (p[1] > 180u && p[2] < 40u && post_txt > 200u);
        } else {
            rec_ok = false;
        }
    }

    uint64_t dbg_errs = ui_gpu_debug_error_count(g);
    bool is_warp = ui_gpu_is_warp(g);
    free(bgra);
    ui_gpu_destroy(g);

    bool ok = fam_ok && file_ok && !miss_ok && meas_ok && cache_ok && rd_ok && png_ok && dbg_errs == 0uLL &&
              title_px > 400u && geo_px > 150u && file_px > 150u && fb_px > 150u && ttf_cjk_px > 100u && shift_ok && rec_ok;
    printf("smoke_win[text,%s]: fam=%d file=%d miss=%d meas=%d(%.1f,%.1f,%.1f) user_meas=%d cache=%d(hits=%llu,reshapes=%llu) frames=%u avg_us=%llu title=%zu geo=%zu ttf=%zu ttf_cjk=%zu fb=%zu shift=%s(%.3f,%.3f) rec=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW",
           fam_ok, file_ok, !miss_ok, meas_ok, w1, w2, w3, user_meas_ok, cache_ok,
           (unsigned long long)warm_hits, (unsigned long long)warm_reshapes, num_frames,
           (unsigned long long)(num_frames ? total_us / num_frames : 0uLL),
           title_px, geo_px, file_px, ttf_cjk_px, fb_px, shift_ok ? "ok" : "FAILED", sx - rx, sy - ry, rec_ok,
           (unsigned long long)dbg_errs, ok ? "ok" : "FAILED");
    return ok;
}

static bool test_zero_handle_leaks(bool prefer_warp) {
    // Warm up shared process-level COM/DXGI state on cycle 0, then verify 5 full cycles leak 0 handles.
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
    for (int i = 0; i < 1; i++) {
        UiGpu *g = ui_gpu_create(&surf, 128u, 96u, 1.0f);
        if (!g) return false;
        QuadInst q = make_quad(0.0f, 0.0f, 128.0f, 96.0f, 40u, 80u, 120u, 0.0f);
        ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        ui_gpu_destroy(g);
    }

    DWORD h_before = 0u, h_after = 0u;
    GetProcessHandleCount(GetCurrentProcess(), &h_before);
    for (int cycle = 0; cycle < 5; cycle++) {
        UiGpu *g = ui_gpu_create(&surf, 257u, 193u, 1.0f);
        if (!g) return false;
        QuadInst q = make_quad(0.0f, 0.0f, 257.0f, 193.0f, 60u, 90u, 180u, 4.0f);
        static const char s[] = "leak check";
        TextRun tr = make_run(8.0f, 8.0f, 200.0f, 24.0f, 0u, (uint32_t)(sizeof(s) - 1u), 14u, 0u);
        ui_gpu_render(g, &q, 1u, NULL, 0u, &tr, 1u, (const uint8_t *)s, sizeof(s) - 1u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint8_t *buf = malloc(257u * 193u * 4u);
        if (buf) {
            (void)ui_gpu_read_pixels(g, buf, 257u * 193u * 4u);
            free(buf);
        }
        ui_gpu_destroy(g);
    }
    GetProcessHandleCount(GetCurrentProcess(), &h_after);
    int32_t delta = (int32_t)h_after - (int32_t)h_before;
    bool ok = (delta == 0);
    printf("smoke_win[leaks,%s]: handles_before=%lu handles_after=%lu delta=%d -> %s\n",
           prefer_warp ? "WARP" : "HW", (unsigned long)h_before, (unsigned long)h_after, delta, ok ? "ok" : "FAILED");
    return ok;
}

static bool test_dcomp_resize_zero_handle_leaks(bool prefer_warp) {
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_DCOMP, .hwnd = NULL, .prefer_warp = prefer_warp };
    UiGpu *g = ui_gpu_create(&surf, 320u, 200u, 1.0f);
    if (!g) {
        // Environments without a composition swapchain skip without failing headless rendering.
        printf("smoke_win[dcomp_resize,%s]: skipped (no composition swapchain)\n", prefer_warp ? "WARP" : "HW");
        return true;
    }
    bool is_warp = ui_gpu_is_warp(g);
    // Verify waitable handle lifecycle when DXGI grants FRAME_LATENCY_WAITABLE_OBJECT:
    // initially signaled (count=1), note_ready suppresses duplicate waits, offscreen render leaves
    // the acquired token untouched, onscreen present re-arms it, and ResizeBuffers keeps the handle.
    void *fh0 = ui_gpu_frame_latency_handle(g);
    uint64_t gen0 = ui_gpu_swapchain_gen(g);
    bool waitable_ok = true;
    if (fh0 != NULL) {
        bool init_sig = (WaitForSingleObject((HANDLE)fh0, 0u) == WAIT_OBJECT_0);
        if (init_sig) ui_gpu_note_frame_latency_ready(g);
        bool suppressed = init_sig && (ui_gpu_frame_latency_handle(g) == NULL);
        (void)ui_gpu_render(g, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, UI_PRESENT_OFFSCREEN);
        bool off_kept = suppressed && (ui_gpu_frame_latency_handle(g) == NULL);
        waitable_ok = init_sig && suppressed && off_kept;
    }
    // Warm up 3 cycles (matching RING_COUNT) with render before resize so wait_gpu_idle drains
    // prior async DComp submissions and one-time swapchain/WARP handles settle before sampling.
    bool resize_ok = true;
    for (int i = 0; i < 3; i++) {
        uint32_t w = (i & 1) ? 320u : 400u;
        uint32_t h = (i & 1) ? 200u : 280u;
        (void)ui_gpu_render(g, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        if (i == 0 && fh0 != NULL && ui_gpu_swapchain_gen(g) == gen0) {
            waitable_ok = waitable_ok && (ui_gpu_frame_latency_handle(g) == fh0);
        }
        resize_ok = ui_gpu_resize(g, w, h, 1.0f) && resize_ok;
        if (i == 0 && fh0 != NULL && resize_ok && ui_gpu_swapchain_gen(g) == gen0) {
            waitable_ok = waitable_ok && (ui_gpu_frame_latency_handle(g) == fh0);
        }
        if (!resize_ok || ui_gpu_device_removed_count(g) != 0uLL) break;
    }
    DWORD h_before = 0u, h_after = 0u;
    if (!GetProcessHandleCount(GetCurrentProcess(), &h_before)) {
        fprintf(stderr, "smoke_win[dcomp_resize,%s]: GetProcessHandleCount(before) failed (err=%lu)\n",
                is_warp ? "WARP" : "HW", (unsigned long)GetLastError());
        ui_gpu_destroy(g);
        return false;
    }
    for (int i = 0; i < 6; i++) {
        uint32_t w = (i & 1) ? 400u : 320u;
        uint32_t h = (i & 1) ? 280u : 200u;
        (void)ui_gpu_render(g, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        resize_ok = ui_gpu_resize(g, w, h, 1.0f) && resize_ok;
        if (!resize_ok || ui_gpu_device_removed_count(g) != 0uLL) break;
    }
    if (!GetProcessHandleCount(GetCurrentProcess(), &h_after)) {
        fprintf(stderr, "smoke_win[dcomp_resize,%s]: GetProcessHandleCount(after) failed (err=%lu)\n",
                is_warp ? "WARP" : "HW", (unsigned long)GetLastError());
        ui_gpu_destroy(g);
        return false;
    }
    uint64_t dbg_errs = ui_gpu_debug_error_count(g);
    uint64_t dev_rem = ui_gpu_device_removed_count(g);
    int64_t delta = (int64_t)h_after - (int64_t)h_before;
    ui_gpu_destroy(g);
    bool ok = resize_ok && waitable_ok && (delta <= 0) && (dbg_errs == 0uLL) && (dev_rem == 0uLL);
    printf("smoke_win[dcomp_resize,%s]: ok=%d waitable=%d(%d) handles_before=%lu handles_after=%lu delta=%lld d3d12_errs=%llu dev_rem=%llu -> %s\n",
           is_warp ? "WARP" : "HW", resize_ok, waitable_ok, fh0 != NULL ? 1 : 0, (unsigned long)h_before, (unsigned long)h_after,
           (long long)delta, (unsigned long long)dbg_errs, (unsigned long long)dev_rem, ok ? "ok" : "FAILED");
    return ok;
}

// 2-window shared-device + generation recovery test:
// 1) Open A and B concurrently on one shared UiWinShared; recover A -> verify A renders cleanly
//    on the new generation, then B automatically migrates to the new generation and renders cleanly.
// 2) Open C and D concurrently; recover C -> destroy D without rendering D again (verifying D's
//    old UiWinShared ref stays alive until D drops it, with zero UAF / zero cross-device fence
//    signaling), then render C and destroy C -> verify d3d12_errs == 0 and handles_delta == 0.
static bool test_two_window_shared_recovery(bool prefer_warp) {
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
    const uint32_t W = 129u, H = 97u;
    const size_t nbytes = (size_t)W * (size_t)H * 4u;
    uint8_t *buf = calloc(1u, nbytes);
    if (!buf) return false;

    // Warm-up so initial DXGI/D3D12 thread-pool handles are stable before handle count measurement.
    UiGpu *warm = ui_gpu_create(&surf, 64u, 64u, 1.0f);
    if (!warm) { free(buf); return false; }
    ui_gpu_destroy(warm);

    DWORD h_before = 0u, h_after = 0u;
    GetProcessHandleCount(GetCurrentProcess(), &h_before);

    bool ok_a = false, ok_b = false, ok_cd = false;
    uint64_t dbg_errs = 0uLL;
    static const char lbl[] = "2-win";

    // Case 1: A recovers, then B renders and migrates.
    UiGpu *a = ui_gpu_create(&surf, W, H, 1.0f);
    UiGpu *b = ui_gpu_create(&surf, W, H, 1.0f);
    if (a && b) {
        QuadInst qa = make_quad(0.0f, 0.0f, (float)W, (float)H, 210u, 40u, 30u, 0.0f);
        QuadInst qb = make_quad(0.0f, 0.0f, (float)W, (float)H, 30u, 70u, 220u, 0.0f);
        TextRun tr = make_run(8.0f, 8.0f, 100.0f, 24.0f, 0u, (uint32_t)(sizeof(lbl) - 1u), 14u, 0u);
        ui_gpu_render(a, &qa, 1u, NULL, 0u, &tr, 1u, (const uint8_t *)lbl, sizeof(lbl) - 1u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        ui_gpu_render(b, &qb, 1u, NULL, 0u, &tr, 1u, (const uint8_t *)lbl, sizeof(lbl) - 1u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);

        // Recover A while B still holds the previous UiWinShared generation!
        if (ui_gpu_recover_device_removed(a)) {
            QuadInst qa2 = make_quad(0.0f, 0.0f, (float)W, (float)H, 30u, 210u, 60u, 0.0f);
            ui_gpu_render(a, &qa2, 1u, NULL, 0u, &tr, 1u, (const uint8_t *)lbl, sizeof(lbl) - 1u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            if (ui_gpu_read_pixels(a, buf, nbytes) == nbytes) {
                const uint8_t *p = px_at(buf, W, 100u, 60u);
                ok_a = (p[1] > 190u && p[2] < 50u && count_lit_bgra(buf, W, H, 8.0f, 8.0f, 90.0f, 24.0f, 1.0f) > 20u);
            }
            // Now B renders: must detect the newer generation, migrate safely, and draw blue + text!
            ui_gpu_render(b, &qb, 1u, NULL, 0u, &tr, 1u, (const uint8_t *)lbl, sizeof(lbl) - 1u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            if (ui_gpu_read_pixels(b, buf, nbytes) == nbytes) {
                const uint8_t *p = px_at(buf, W, 100u, 60u);
                ok_b = (p[0] > 190u && p[2] < 50u && ui_gpu_device_removed_count(b) == 1uLL);
            }
        }
        dbg_errs += ui_gpu_debug_error_count(a);
        dbg_errs += ui_gpu_debug_error_count(b);
    }
    ui_gpu_destroy(b);
    ui_gpu_destroy(a);

    // Case 2: C recovers, then D is destroyed directly without rendering again!
    UiGpu *c = ui_gpu_create(&surf, W, H, 1.0f);
    UiGpu *d = ui_gpu_create(&surf, W, H, 1.0f);
    if (c && d) {
        QuadInst qc = make_quad(0.0f, 0.0f, (float)W, (float)H, 220u, 180u, 30u, 0.0f);
        ui_gpu_render(c, &qc, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        ui_gpu_render(d, &qc, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool c_rec = ui_gpu_recover_device_removed(c);
        dbg_errs += ui_gpu_debug_error_count(d);
        ui_gpu_destroy(d); // Drops last ref on old generation while C uses the new generation!
        d = NULL;
        if (c_rec) {
            ui_gpu_render(c, &qc, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            if (ui_gpu_read_pixels(c, buf, nbytes) == nbytes) {
                const uint8_t *p = px_at(buf, W, 64u, 48u);
                ok_cd = (p[2] > 200u && p[1] > 160u && p[0] < 50u);
            }
        }
        dbg_errs += ui_gpu_debug_error_count(c);
    }
    ui_gpu_destroy(d);
    ui_gpu_destroy(c);

    GetProcessHandleCount(GetCurrentProcess(), &h_after);
    int32_t delta = (int32_t)h_after - (int32_t)h_before;
    free(buf);

    bool ok = ok_a && ok_b && ok_cd && dbg_errs == 0uLL && delta == 0;
    printf("smoke_win[2win_rec,%s]: a=%d b=%d cd=%d d3d12_errs=%llu handles_delta=%d -> %s\n",
           prefer_warp ? "WARP" : "HW", ok_a, ok_b, ok_cd, (unsigned long long)dbg_errs, delta,
           ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// Unicode UTF-8 PNG export test (verifies MultiByteToWideChar + _wfopen_s)
// -----------------------------------------------------------------------------
static bool test_unicode_png_path(bool prefer_warp) {
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
    UiGpu *g = ui_gpu_create(&surf, 64u, 48u, 1.0f);
    if (!g) return false;
    QuadInst q = make_quad(0.0f, 0.0f, 64.0f, 48.0f, 40u, 150u, 220u, 4.0f);
    (void)ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);

    wchar_t wtmp[MAX_PATH] = { 0 };
    wchar_t wpath[MAX_PATH] = { 0 };
    char utf8_path[MAX_PATH * 4] = { 0 };
    bool save_ok = false;
    bool sig_ok = false;
    DWORD wtn = GetTempPathW(MAX_PATH, wtmp);
    if (wtn > 0u && wtn < MAX_PATH) {
        int wn = swprintf(wpath, MAX_PATH, L"%lsblood_smoke_caf\x00E9_shot_%lu_%d.png",
                          wtmp, (unsigned long)GetCurrentProcessId(), prefer_warp ? 1 : 0);
        if (wn > 0 && wn < MAX_PATH) {
            int u8n = WideCharToMultiByte(CP_UTF8, 0u, wpath, -1, utf8_path, (int)sizeof(utf8_path), NULL, NULL);
            if (u8n > 1) {
                save_ok = ui_gpu_save_png(g, utf8_path);
                if (save_ok) {
                    FILE *pf = NULL;
                    if (_wfopen_s(&pf, wpath, L"rb") == 0 && pf != NULL) {
                        uint8_t sig[8] = { 0 };
                        static const uint8_t want_sig[8] = { 0x89u, 'P', 'N', 'G', '\r', '\n', 0x1Au, '\n' };
                        sig_ok = (fread(sig, 1u, 8u, pf) == 8u) && (memcmp(sig, want_sig, 8u) == 0);
                        (void)fclose(pf);
                    }
                }
                (void)DeleteFileW(wpath);
            }
        }
    }
    // Invalid UTF-8 path must fail closed rather than silently writing replacement characters.
    bool bad_utf8_rejected = !ui_gpu_save_png(g, "\xFF\xFE_invalid.png");
    uint64_t errs = ui_gpu_debug_error_count(g);
    bool is_warp = ui_gpu_is_warp(g);
    ui_gpu_destroy(g);

    bool ok = save_ok && sig_ok && bad_utf8_rejected && (errs == 0uLL);
    printf("smoke_win[unicode_png,%s]: save=%d sig=%d bad_utf8=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW", save_ok, sig_ok, bad_utf8_rejected,
           (unsigned long long)errs, ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// Minimal RFC 1950/1951 (stored + fixed-Huffman) PNG RGBA8 decoder for smoke
// verification of ui_gpu_save_png linear-space unpremultiply (0 extra DLLs).
// -----------------------------------------------------------------------------
typedef struct {
    const uint8_t *p;
    size_t         n;
    size_t         pos;
    uint32_t       bits;
    uint32_t       nbits;
} SmokeBitR;

static bool sbr_get(SmokeBitR *br, uint32_t k, uint32_t *out) {
    while (br->nbits < k) {
        if (br->pos >= br->n) return false;
        br->bits |= (uint32_t)br->p[br->pos++] << br->nbits;
        br->nbits += 8u;
    }
    *out = br->bits & ((1u << k) - 1u);
    br->bits >>= k;
    br->nbits -= k;
    return true;
}

static bool sbr_get_rev(SmokeBitR *br, uint32_t k, uint32_t *out) {
    uint32_t v = 0u;
    for (uint32_t i = 0u; i < k; i++) {
        uint32_t b = 0u;
        if (!sbr_get(br, 1u, &b)) return false;
        v = (v << 1u) | b;
    }
    *out = v;
    return true;
}

static bool sbr_fixed_sym(SmokeBitR *br, uint32_t *sym) {
    uint32_t c = 0u;
    if (!sbr_get_rev(br, 7u, &c)) return false;
    if (c <= 0x17u) { *sym = 256u + c; return true; }
    uint32_t b = 0u;
    if (!sbr_get(br, 1u, &b)) return false;
    c = (c << 1u) | b;
    if (c >= 0x30u && c <= 0xBFu) { *sym = c - 0x30u; return true; }
    if (c >= 0xC0u && c <= 0xC7u) { *sym = 280u + (c - 0xC0u); return true; }
    if (!sbr_get(br, 1u, &b)) return false;
    c = (c << 1u) | b;
    if (c >= 0x190u && c <= 0x1FFu) { *sym = 144u + (c - 0x190u); return true; }
    return false;
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static bool decode_smoke_png_rgba(const wchar_t *wpath, uint32_t want_w, uint32_t want_h, uint8_t *out_rgba) {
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
    FILE *fp = NULL;
    if (_wfopen_s(&fp, wpath, L"rb") != 0 || !fp) return false;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return false; }
    long fsz = ftell(fp);
    if (fsz < 33 || fsz > (16L << 20)) { fclose(fp); return false; }
    rewind(fp);
    uint8_t *file = malloc((size_t)fsz);
    if (!file) { fclose(fp); return false; }
    bool rd = fread(file, 1u, (size_t)fsz, fp) == (size_t)fsz;
    fclose(fp);
    static const uint8_t sig[8] = { 0x89u, 'P', 'N', 'G', '\r', '\n', 0x1Au, '\n' };
    if (!rd || memcmp(file, sig, 8u) != 0) { free(file); return false; }

    const uint8_t *idat = NULL;
    size_t idat_len = 0u;
    bool ihdr_ok = false;
    size_t off = 8u;
    while (off + 12u <= (size_t)fsz) {
        uint32_t clen = get_be32(file + off);
        if ((size_t)clen > (size_t)fsz - off - 12u) break;
        const uint8_t *ctype = file + off + 4u;
        const uint8_t *cdata = file + off + 8u;
        if (memcmp(ctype, "IHDR", 4u) == 0 && clen == 13u) {
            ihdr_ok = (get_be32(cdata) == want_w && get_be32(cdata + 4u) == want_h &&
                       cdata[8] == 8u && cdata[9] == 6u);
        } else if (memcmp(ctype, "IDAT", 4u) == 0) {
            idat = cdata;
            idat_len = (size_t)clen;
        } else if (memcmp(ctype, "IEND", 4u) == 0) {
            break;
        }
        off += 12u + (size_t)clen;
    }
    if (!ihdr_ok || !idat || idat_len < 6u) { free(file); return false; }

    size_t bpr = (size_t)want_w * 4u;
    size_t row = bpr + 1u;
    size_t raw_cap = row * (size_t)want_h;
    uint8_t *raw = malloc(raw_cap);
    if (!raw) { free(file); return false; }
    size_t out_n = 0u;
    SmokeBitR br = { .p = idat + 2u, .n = idat_len - 6u };
    bool ok = true;
    uint32_t bfinal = 0u;
    while (ok && !bfinal) {
        uint32_t btype = 0u;
        if (!sbr_get(&br, 1u, &bfinal) || !sbr_get(&br, 2u, &btype)) { ok = false; break; }
        if (btype == 0u) {
            br.bits = 0u;
            br.nbits = 0u;
            if (br.pos + 4u > br.n) { ok = false; break; }
            uint16_t len = (uint16_t)(br.p[br.pos] | ((uint16_t)br.p[br.pos + 1u] << 8));
            br.pos += 4u;
            if (br.pos + len > br.n || out_n + len > raw_cap) { ok = false; break; }
            memcpy(raw + out_n, br.p + br.pos, len);
            br.pos += len;
            out_n += len;
        } else if (btype == 1u) {
            for (;;) {
                uint32_t sym = 0u;
                if (!sbr_fixed_sym(&br, &sym)) { ok = false; break; }
                if (sym < 256u) {
                    if (out_n >= raw_cap) { ok = false; break; }
                    raw[out_n++] = (uint8_t)sym;
                } else if (sym == 256u) {
                    break;
                } else if (sym <= 285u) {
                    uint32_t li = sym - 257u, le = 0u, dc = 0u, de = 0u;
                    if (lext[li] && !sbr_get(&br, lext[li], &le)) { ok = false; break; }
                    if (!sbr_get_rev(&br, 5u, &dc) || dc >= 30u) { ok = false; break; }
                    if (dext[dc] && !sbr_get(&br, dext[dc], &de)) { ok = false; break; }
                    size_t ml = (size_t)lbase[li] + le;
                    size_t dist = (size_t)dbase[dc] + de;
                    if (dist == 0u || dist > out_n || out_n + ml > raw_cap) { ok = false; break; }
                    for (size_t k = 0u; k < ml; k++) {
                        raw[out_n] = raw[out_n - dist];
                        out_n++;
                    }
                } else {
                    ok = false;
                    break;
                }
            }
        } else {
            ok = false;
        }
    }
    if (ok && out_n == raw_cap) {
        for (uint32_t y = 0u; y < want_h && ok; y++) {
            const uint8_t *sr = raw + (size_t)y * row;
            uint8_t *dr = out_rgba + (size_t)y * bpr;
            if (sr[0] == 0u) {
                memcpy(dr, sr + 1u, bpr);
            } else if (sr[0] == 1u) {
                for (size_t x = 0u; x < bpr; x++) {
                    dr[x] = (uint8_t)(sr[1u + x] + (x >= 4u ? dr[x - 4u] : 0u));
                }
            } else {
                ok = false;
            }
        }
    } else {
        ok = false;
    }
    free(raw);
    free(file);
    return ok;
}

static bool near_u8(uint8_t got, uint8_t want, int tol) {
    int d = (int)got - (int)want;
    return d >= -tol && d <= tol;
}

#ifdef UI_WIN_TEST
void ui_gpu_test_set_capture_backbuffer(UiGpu *g, bool enable);
uint64_t ui_gpu_test_read_backbuffer(UiGpu *g, uint8_t *dst, uint64_t dst_cap);
void ui_gpu_test_set_cleartype_params(
    bool override_on, bool enabled, bool bgr, uint32_t gamma_milli,
    float enhanced_contrast, float cleartype_level, bool flat
);
bool ui_gpu_test_has_ct_atlas(const UiGpu *g);
#endif

// -----------------------------------------------------------------------------
// Live windowed readback (DComp + HWND), DComp premultiplied-alpha resolve,
// unknown q.kind discard, and linear-space PNG unpremultiply.
// -----------------------------------------------------------------------------
static bool test_live_readback_dcomp_alpha_and_png(bool prefer_warp) {
    const uint32_t W = 128u, H = 64u;
    const size_t nbytes = (size_t)W * (size_t)H * 4u;
    uint8_t *bgra = calloc(1u, nbytes);
    uint8_t *png_rgba = calloc(1u, nbytes);
    if (!bgra || !png_rgba) { free(bgra); free(png_rgba); return false; }

    bool dcomp_skipped = false;
    bool pre_ok = true, live_ok = true, discard_ok = true, bb_ok = true, png_ok = true;
    uint64_t dbg_errs = 0uLL;
    bool is_warp = prefer_warp;

    UiWinSurface dsurf = { .kind = UI_WIN_SURFACE_DCOMP, .hwnd = NULL, .prefer_warp = prefer_warp };
    UiGpu *dg = ui_gpu_create(&dsurf, W, H, 1.0f);
    if (!dg) {
        dcomp_skipped = true;
    } else {
        is_warp = ui_gpu_is_warp(dg);
        pre_ok = (ui_gpu_read_pixels(dg, NULL, 0uLL) == (((uint64_t)W << 32) | (uint64_t)H))
              && (ui_gpu_read_pixels(dg, bgra, nbytes) == 0uLL);

        QuadInst qs[6];
        memset(qs, 0, sizeof(qs));
        // 0: 50% translucent white (linear-premultiplied)
        qs[0].rect = (blood_f32x4){ 16.0f, 8.0f, 24.0f, 24.0f };
        qs[0].fill = ui_f16x4(0.5f, 0.5f, 0.5f, 0.5f);
        // 1: 50% translucent mid-gray sRGB(128)
        float g128 = ui_win_srgb_to_lin(128u) * 0.5f;
        qs[1].rect = (blood_f32x4){ 48.0f, 8.0f, 24.0f, 24.0f };
        qs[1].fill = ui_f16x4(g128, g128, g128, 0.5f);
        // 2: 50% translucent sRGB(200, 100, 50)
        qs[2].rect = (blood_f32x4){ 80.0f, 8.0f, 24.0f, 24.0f };
        qs[2].fill = ui_f16x4(
            ui_win_srgb_to_lin(200u) * 0.5f,
            ui_win_srgb_to_lin(100u) * 0.5f,
            ui_win_srgb_to_lin(50u) * 0.5f,
            0.5f
        );
        // 3: opaque rounded white pill (exercises antialiased 0 < a < 1 edge pixels)
        qs[3] = make_quad(16.0f, 38.0f, 60.0f, 20.0f, 255u, 255u, 255u, 10.0f);
        // 4: opaque sRGB(40, 150, 220)
        qs[4] = make_quad(84.0f, 38.0f, 32.0f, 20.0f, 40u, 150u, 220u, 0.0f);
        // 5: unknown custom quad kind 7 with packed neon params (must discard in stock shader)
        qs[5] = make_quad(108.0f, 8.0f, 16.0f, 16.0f, 255u, 0u, 255u, 0.0f);
        qs[5].kind = 7u;
        qs[5].shadow = ui_f16x4(8.0f, 0.0f, 5.0f, 1.0f);

#ifdef UI_WIN_TEST
        ui_gpu_test_set_capture_backbuffer(dg, true);
#endif
        // Onscreen present (flags == 0, NOT UI_PRESENT_OFFSCREEN).
        uint64_t rus = ui_gpu_render(dg, qs, 6u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint64_t got = ui_gpu_read_pixels(dg, bgra, nbytes);
        if (rus == 0uLL || got != nbytes) {
            live_ok = false;
            discard_ok = false;
        } else {
            const uint8_t *p_bg = px_at(bgra, W, 4u, 4u);
            const uint8_t *p_w50 = px_at(bgra, W, 28u, 20u);
            const uint8_t *p_op = px_at(bgra, W, 100u, 48u);
            const uint8_t *p_k7 = px_at(bgra, W, 116u, 16u);
            live_ok = (p_bg[0] == 0u && p_bg[1] == 0u && p_bg[2] == 0u && p_bg[3] == 0u)
                   && near_u8(p_w50[2], 188u, 2) && near_u8(p_w50[3], 128u, 2)
                   && near_u8(p_op[0], 220u, 1) && near_u8(p_op[1], 150u, 1) && near_u8(p_op[2], 40u, 1) && p_op[3] == 255u;
            discard_ok = (p_k7[0] == 0u && p_k7[1] == 0u && p_k7[2] == 0u && p_k7[3] == 0u);
        }

#ifdef UI_WIN_TEST
        uint8_t *bb = calloc(1u, nbytes);
        if (!bb || ui_gpu_test_read_backbuffer(dg, bb, nbytes) != nbytes) {
            bb_ok = false;
        } else {
            bool no_over_alpha = true;
            for (size_t i = 0u; i < nbytes; i += 4u) {
                uint8_t a = bb[i + 3u];
                if (bb[i + 0u] > a || bb[i + 1u] > a || bb[i + 2u] > a) {
                    no_over_alpha = false;
                    break;
                }
            }
            const uint8_t *bw = px_at(bb, W, 28u, 20u);
            const uint8_t *bm = px_at(bb, W, 60u, 20u);
            const uint8_t *bo = px_at(bb, W, 100u, 48u);
            const uint8_t *so = px_at(bgra, W, 100u, 48u);
            const uint8_t *b0 = px_at(bb, W, 4u, 4u);
            bb_ok = no_over_alpha
                 && (b0[0] == 0u && b0[1] == 0u && b0[2] == 0u && b0[3] == 0u)
                 && near_u8(bw[0], 128u, 2) && near_u8(bw[1], 128u, 2) && near_u8(bw[2], 128u, 2) && near_u8(bw[3], 128u, 2)
                 && near_u8(bm[0], 64u, 2) && near_u8(bm[1], 64u, 2) && near_u8(bm[2], 64u, 2) && near_u8(bm[3], 128u, 2)
                 && (memcmp(bo, so, 4u) == 0);
        }
        free(bb);
#endif

        wchar_t wtmp[MAX_PATH] = { 0 }, wpath[MAX_PATH] = { 0 };
        char u8path[MAX_PATH * 4] = { 0 };
        png_ok = false;
        DWORD wtn = GetTempPathW(MAX_PATH, wtmp);
        if (wtn > 0u && wtn < MAX_PATH &&
            swprintf(wpath, MAX_PATH, L"%lsblood_smoke_dcomp_%lu_%d.png",
                     wtmp, (unsigned long)GetCurrentProcessId(), prefer_warp ? 1 : 0) > 0 &&
            WideCharToMultiByte(CP_UTF8, 0u, wpath, -1, u8path, (int)sizeof(u8path), NULL, NULL) > 1) {
            if (ui_gpu_save_png(dg, u8path) && decode_smoke_png_rgba(wpath, W, H, png_rgba)) {
                const uint8_t *pb = px_at(png_rgba, W, 4u, 4u);
                const uint8_t *pw = px_at(png_rgba, W, 28u, 20u);
                const uint8_t *pc = px_at(png_rgba, W, 92u, 20u);
                const uint8_t *po = px_at(png_rgba, W, 100u, 48u);
                png_ok = (pb[0] == 0u && pb[1] == 0u && pb[2] == 0u && pb[3] == 0u)
                      && near_u8(pw[0], 255u, 2) && near_u8(pw[1], 255u, 2) && near_u8(pw[2], 255u, 2) && near_u8(pw[3], 128u, 2)
                      && near_u8(pc[0], 200u, 3) && near_u8(pc[1], 100u, 3) && near_u8(pc[2], 50u, 3) && near_u8(pc[3], 128u, 2)
                      && near_u8(po[0], 40u, 1) && near_u8(po[1], 150u, 1) && near_u8(po[2], 220u, 1) && po[3] == 255u;
            }
            (void)DeleteFileW(wpath);
        }

        dbg_errs += ui_gpu_debug_error_count(dg);
        ui_gpu_destroy(dg);
    }

    // Live UI_WIN_SURFACE_HWND readback via transient offscreen replay (hidden window, never shown).
    bool hwnd_ok = true;
    static const wchar_t k_cls[] = L"BloodSmokeHiddenHwnd";
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = k_cls;
    (void)RegisterClassW(&wc);
    HWND hw = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, k_cls, L"", WS_POPUP,
                              0, 0, (int)W, (int)H, NULL, NULL, wc.hInstance, NULL);
    if (hw) {
        UiWinSurface hsurf = { .kind = UI_WIN_SURFACE_HWND, .hwnd = hw, .prefer_warp = prefer_warp };
        UiGpu *hg = ui_gpu_create(&hsurf, W, H, 1.0f);
        if (hg) {
            bool hpre = (ui_gpu_read_pixels(hg, bgra, nbytes) == 0uLL);
            QuadInst qr = make_quad(0.0f, 0.0f, (float)W, (float)H, 230u, 30u, 30u, 0.0f);
            QuadInst qb = make_quad(0.0f, 0.0f, (float)W, (float)H, 30u, 60u, 230u, 0.0f);
            (void)ui_gpu_render(hg, &qr, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            bool r1 = (ui_gpu_read_pixels(hg, bgra, nbytes) == nbytes)
                   && px_at(bgra, W, 32u, 32u)[2] > 210u && px_at(bgra, W, 32u, 32u)[0] < 50u;
            // Second onscreen frame must not return stale pixels from frame 1.
            (void)ui_gpu_render(hg, &qb, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            bool r2 = (ui_gpu_read_pixels(hg, bgra, nbytes) == nbytes)
                   && px_at(bgra, W, 32u, 32u)[0] > 210u && px_at(bgra, W, 32u, 32u)[2] < 50u;
            // Repeated readback without a new render replays cleanly after transient target release.
            memset(bgra, 0, nbytes);
            bool r3 = (ui_gpu_read_pixels(hg, bgra, nbytes) == nbytes)
                   && px_at(bgra, W, 32u, 32u)[0] > 210u && px_at(bgra, W, 32u, 32u)[2] < 50u;
            hwnd_ok = hpre && r1 && r2 && r3;
            dbg_errs += ui_gpu_debug_error_count(hg);
            ui_gpu_destroy(hg);
        }
        DestroyWindow(hw);
    }
    (void)UnregisterClassW(k_cls, wc.hInstance);

    free(bgra);
    free(png_rgba);
    bool ok = pre_ok && live_ok && discard_ok && bb_ok && png_ok && hwnd_ok && (dbg_errs == 0uLL);
    printf("smoke_win[live_rb,%s]: dcomp_skip=%d pre=%d live=%d discard=%d bb_alpha=%d png=%d hwnd=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW", dcomp_skipped, pre_ok, live_ok, discard_ok, bb_ok, png_ok, hwnd_ok,
           (unsigned long long)dbg_errs, ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// Fractional-DPI 1:1 image & hairline snapping (125% / 150%) and DComp Mica sidebar
// -----------------------------------------------------------------------------
static void fill_checker_rgba(uint8_t *rgba, uint32_t dim) {
    for (uint32_t y = 0u; y < dim; y++) {
        for (uint32_t x = 0u; x < dim; x++) {
            uint8_t v = (((x + y) & 1u) == 0u) ? 255u : 0u;
            uint8_t *c = rgba + (size_t)(y * dim + x) * 4u;
            c[0] = v; c[1] = v; c[2] = v; c[3] = 255u;
        }
    }
}

static bool checker_exact_bgra(const uint8_t *bgra, uint32_t pw, uint32_t ph, uint32_t x0, uint32_t y0, uint32_t dim) {
    if (x0 + dim > pw || y0 + dim > ph) return false;
    for (uint32_t y = 0u; y < dim; y++) {
        for (uint32_t x = 0u; x < dim; x++) {
            uint8_t want = (((x + y) & 1u) == 0u) ? 255u : 0u;
            const uint8_t *p = px_at(bgra, pw, x0 + x, y0 + y);
            if (p[0] != want || p[1] != want || p[2] != want || p[3] != 255u) return false;
        }
    }
    return true;
}

static ImageInst make_img(float x, float y, float w, float h, uint32_t id) {
    ImageInst im;
    memset(&im, 0, sizeof(im));
    im.rect = (blood_f32x4){ x, y, w, h };
    im.uv = (blood_f32x4){ 0.0f, 0.0f, 1.0f, 1.0f };
    im.tint = ui_f16x4(1.0f, 1.0f, 1.0f, 1.0f);
    im.image = id;
    return im;
}

static uint32_t count_bright_col(const uint8_t *bgra, uint32_t pw, uint32_t x, uint32_t y0, uint32_t y1, uint8_t thr) {
    uint32_t n = 0u;
    for (uint32_t y = y0; y < y1; y++) {
        if (px_at(bgra, pw, x, y)[2] > thr) n++;
    }
    return n;
}

static uint32_t count_bright_row(const uint8_t *bgra, uint32_t pw, uint32_t y, uint32_t x0, uint32_t x1, uint8_t thr) {
    uint32_t n = 0u;
    for (uint32_t x = x0; x < x1; x++) {
        if (px_at(bgra, pw, x, y)[2] > thr) n++;
    }
    return n;
}

static bool test_fractional_dpi_snap_and_mica_sidebar(bool prefer_warp) {
    uint8_t c16[16u * 16u * 4u];
    uint8_t c24[24u * 24u * 4u];
    fill_checker_rgba(c16, 16u);
    fill_checker_rgba(c24, 24u);

    bool c16_ok = true, c24_ok = true, ext_ok = true, img_clip_ok = true, guard_ok = true;
    bool hdiv_ok = true, vdiv_ok = true, odd_ok = true, replay_ok = false;
    bool dcomp_sb_ok = true, dcomp_skip = false, hl_sb_ok = false;
    uint64_t dbg_errs = 0uLL;
    bool is_warp = prefer_warp;

    const float scales[2] = { 1.25f, 1.5f };
    const uint32_t want_thick[2] = { 1u, 2u };
    for (int si = 0; si < 2; si++) {
        const float sc = scales[si];
        const uint32_t wt = want_thick[si];
        const uint32_t W_pt = 200u, H_pt = 160u;
        UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
        UiGpu *g = ui_gpu_create(&surf, W_pt, H_pt, sc);
        if (!g) return false;
        is_warp = ui_gpu_is_warp(g);

        uint64_t dims = ui_gpu_read_pixels(g, NULL, 0uLL);
        uint32_t pw = (uint32_t)(dims >> 32);
        uint32_t ph = (uint32_t)(dims & 0xFFFFFFFFu);
        float kx = (float)pw / (float)W_pt;
        float ky = (float)ph / (float)H_pt;

        uint32_t id16 = ui_gpu_upload_image(g, 0u, c16, sizeof(c16), 16u, 16u);
        uint32_t id24 = ui_gpu_upload_image(g, 0u, c24, sizeof(c24), 24u, 24u);
        bool ext_up = ui_gpu_upload_external_pixels(g, 1u, c16, sizeof(c16), 16u, 16u, 16u * 4u, PixelOrder_Rgba8);

        ImageInst imgs[11];
        imgs[0] = make_img(4.5f / kx, 4.5f / ky, 16.0f / kx, 16.0f / ky, id16);
        imgs[1] = make_img(28.25f / kx, 4.75f / ky, 16.0f / kx, 16.0f / ky, id16);
        // Tight inline clip matching a 15.9 px icon at a .5 px origin: must not trim the far edge.
        imgs[2] = make_img(52.5f / kx, 7.5f / ky, 15.9f / kx, 15.9f / ky, id16);
        imgs[2].clip = imgs[2].rect;
        // Intentional half-clip: right half must remain clipped out.
        imgs[3] = make_img(76.5f / kx, 4.5f / ky, 16.0f / kx, 16.0f / ky, id16);
        imgs[3].clip = (blood_f32x4){ 76.5f / kx, 4.5f / ky, 8.0f / kx, 16.0f / ky };
        imgs[4] = make_img(100.5f / kx, 4.5f / ky, 24.0f / kx, 24.0f / ky, id24);
        imgs[5] = make_img(132.25f / kx, 4.75f / ky, 24.0f / kx, 24.0f / ky, id24);
        imgs[6] = make_img(164.5f / kx, 4.5f / ky, 16.0f / kx, 16.0f / ky, UI_IMAGE_EXTERNAL | 1u);
        // Reserved flag bits 6 and 7, non-full UV, and > 0.2 px size delta must stay unsnapped.
        imgs[7] = make_img(188.5f / kx, 4.5f / ky, 16.0f / kx, 16.0f / ky, id16);
        imgs[7].flags = 0x40u;
        imgs[8] = make_img(212.5f / kx, 4.5f / ky, 16.0f / kx, 16.0f / ky, id16);
        imgs[8].flags = 0x80u;
        imgs[9] = make_img(188.5f / kx, 28.5f / ky, 16.0f / kx, 16.0f / ky, id16);
        imgs[9].uv = (blood_f32x4){ 0.0f, 0.0f, 1.0f, 0.999f };
        imgs[10] = make_img(212.5f / kx, 28.5f / ky, 16.5f / kx, 16.5f / ky, id16);

        QuadInst qs[21];
        // Backdrop distinct from 0 and 255.
        qs[0] = make_quad(0.0f, 0.0f, (float)W_pt, (float)H_pt, 30u, 32u, 38u, 0.0f);
        float hy_pt[8], vx_pt[8];
        for (uint32_t p = 0u; p < 8u; p++) {
            hy_pt[p] = (42.0f + (float)p * 8.0f + (float)p * 0.125f) / ky;
            qs[1u + p] = make_quad(8.0f / kx, hy_pt[p], 60.0f / kx, 1.0f, 255u, 255u, 255u, 0.0f);
            if (p == 7u) qs[1u + p].flags = UI_FLAG_OVERLAY;

            vx_pt[p] = (84.0f + (float)p * 8.0f + (float)p * 0.125f) / kx;
            qs[9u + p] = make_quad(vx_pt[p], 42.0f / ky, 1.0f, 60.0f / ky, 255u, 255u, 255u, 0.0f);
        }
        // Exclusion guards: sub-quarter-px, bordered, shadowed, and rounded thin quads.
        qs[17] = make_quad(8.0f / kx, 125.0f / ky, 60.0f / kx, 0.1f / ky, 255u, 255u, 255u, 0.0f);
        float unsnap_phase = (si == 0) ? 0.4f : 0.7f;
        uint32_t unsnap_want = (si == 0) ? 2u : 1u;
        qs[18] = make_quad(8.0f / kx, (135.0f + unsnap_phase) / ky, 60.0f / kx, 1.0f, 255u, 255u, 255u, 0.0f);
        qs[18].border = ui_f16x4(0.5f, 0.0f, 0.0f, 0.0f);
        qs[18].second_ink = ui_f16x4(1.0f, 1.0f, 1.0f, 1.0f);
        qs[19] = make_quad(8.0f / kx, (145.0f + unsnap_phase) / ky, 60.0f / kx, 1.0f, 255u, 255u, 255u, 0.0f);
        qs[19].shadow = ui_f16x4(2.0f, 0.0f, 0.0f, 0.5f);
        qs[20] = make_quad(8.0f / kx, 155.5f / ky, 60.0f / kx, 1.0f, 255u, 255u, 255u, 0.5f);

        (void)ui_gpu_render(g, qs, 21u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, imgs, 11u, NULL, 0u, 0.0f, 0u);
        size_t nbytes = (size_t)pw * (size_t)ph * 4u;
        uint8_t *bgra = calloc(1u, nbytes);
        bool rd = bgra && (id16 != 0u) && (id24 != 0u) && ext_up && (ui_gpu_read_pixels(g, bgra, nbytes) == nbytes);
        if (!rd) {
            c16_ok = c24_ok = ext_ok = img_clip_ok = guard_ok = hdiv_ok = vdiv_ok = false;
        } else {
            uint32_t ix0 = (uint32_t)floorf(imgs[0].rect[0] * kx + 0.5f);
            uint32_t iy0 = (uint32_t)floorf(imgs[0].rect[1] * ky + 0.5f);
            uint32_t ix4 = (uint32_t)floorf(imgs[4].rect[0] * kx + 0.5f);
            uint32_t iy4 = (uint32_t)floorf(imgs[4].rect[1] * ky + 0.5f);
            uint32_t ix6 = (uint32_t)floorf(imgs[6].rect[0] * kx + 0.5f);
            uint32_t iy6 = (uint32_t)floorf(imgs[6].rect[1] * ky + 0.5f);
            c16_ok = c16_ok
                  && checker_exact_bgra(bgra, pw, ph, ix0, iy0, 16u)
                  && near_u8(px_at(bgra, pw, ix0 - 1u, iy0 + 5u)[2], 30u, 2)
                  && near_u8(px_at(bgra, pw, ix0 + 16u, iy0 + 5u)[2], 30u, 2)
                  && checker_exact_bgra(bgra, pw, ph, 28u, 5u, 16u);
            c24_ok = c24_ok
                  && checker_exact_bgra(bgra, pw, ph, ix4, iy4, 24u)
                  && checker_exact_bgra(bgra, pw, ph, 132u, 5u, 24u);
            ext_ok = ext_ok && checker_exact_bgra(bgra, pw, ph, ix6, iy6, 16u);
            uint8_t half_in = px_at(bgra, pw, 80u, 10u)[2];
            // 52.5 and 7.5 are exact multiples of both 1.25 and 1.5, so imgs[2] snaps to (53, 8).
            img_clip_ok = img_clip_ok
                       && checker_exact_bgra(bgra, pw, ph, 53u, 8u, 16u)
                       && (half_in == 0u || half_in == 255u)
                       && near_u8(px_at(bgra, pw, 88u, 10u)[2], 30u, 2);

            for (uint32_t p = 0u; p < 8u; p++) {
                uint32_t sy = (uint32_t)floorf(hy_pt[p] * ky + 0.5f);
                uint32_t hc = count_bright_col(bgra, pw, 38u, sy - 2u, sy + 4u, 128u);
                if (hc != wt) hdiv_ok = false;
                for (uint32_t k = 0u; k < wt; k++) {
                    if (px_at(bgra, pw, 38u, sy + k)[2] != 255u) hdiv_ok = false;
                }

                uint32_t sx = (uint32_t)floorf(vx_pt[p] * kx + 0.5f);
                uint32_t vc = count_bright_row(bgra, pw, 72u, sx - 2u, sx + 4u, 128u);
                if (vc != wt) vdiv_ok = false;
                for (uint32_t k = 0u; k < wt; k++) {
                    if (px_at(bgra, pw, sx + k, 72u)[2] != 255u) vdiv_ok = false;
                }
            }

            uint8_t f6 = px_at(bgra, pw, 193u, 9u)[2];
            uint8_t f7 = px_at(bgra, pw, 217u, 9u)[2];
            uint8_t uvp = px_at(bgra, pw, 193u, 33u)[2];
            bool sz_blur = !checker_exact_bgra(bgra, pw, ph, 213u, 29u, 16u);
            bool sub_q = (count_bright_col(bgra, pw, 38u, 123u, 128u, 60u) == 0u);
            bool bdr_q = (count_bright_col(bgra, pw, 38u, 133u, 139u, 128u) == unsnap_want);
            bool shd_q = (count_bright_col(bgra, pw, 38u, 143u, 149u, 128u) == unsnap_want);
            bool rnd_q = (px_at(bgra, pw, 38u, 155u)[2] > 100u);
            guard_ok = guard_ok
                    && (f6 > 60u && f6 < 240u)
                    && (f7 > 60u && f7 < 240u)
                    && (uvp > 60u && uvp < 240u)
                    && sz_blur && sub_q && bdr_q && shd_q && rnd_q;
        }
        free(bgra);
        dbg_errs += ui_gpu_debug_error_count(g);
        ui_gpu_destroy(g);
    }

    // Odd logical size at 125% (101x61 pt -> 126x76 px, so kx/ky differ slightly from scale).
    {
        const uint32_t W_pt = 101u, H_pt = 61u;
        UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
        UiGpu *g = ui_gpu_create(&surf, W_pt, H_pt, 1.25f);
        if (!g) {
            odd_ok = false;
        } else {
            uint64_t dims = ui_gpu_read_pixels(g, NULL, 0uLL);
            uint32_t pw = (uint32_t)(dims >> 32), ph = (uint32_t)(dims & 0xFFFFFFFFu);
            float kx = (float)pw / (float)W_pt, ky = (float)ph / (float)H_pt;
            uint32_t id16 = ui_gpu_upload_image(g, 0u, c16, sizeof(c16), 16u, 16u);
            uint32_t id24 = ui_gpu_upload_image(g, 0u, c24, sizeof(c24), 24u, 24u);
            ImageInst imgs[2] = {
                make_img(10.5f / kx, 10.5f / ky, 16.0f / 1.25f, 16.0f / 1.25f, id16),
                make_img(40.5f / kx, 10.5f / ky, 24.0f / 1.25f, 24.0f / 1.25f, id24),
            };
            (void)ui_gpu_render(g, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, imgs, 2u, NULL, 0u, 0.0f, 0u);
            size_t nbytes = (size_t)pw * (size_t)ph * 4u;
            uint8_t *bgra = calloc(1u, nbytes);
            uint32_t x16 = (uint32_t)floorf(imgs[0].rect[0] * kx + 0.5f);
            uint32_t y16 = (uint32_t)floorf(imgs[0].rect[1] * ky + 0.5f);
            uint32_t x24 = (uint32_t)floorf(imgs[1].rect[0] * kx + 0.5f);
            uint32_t y24 = (uint32_t)floorf(imgs[1].rect[1] * ky + 0.5f);
            odd_ok = bgra && (ui_gpu_read_pixels(g, bgra, nbytes) == nbytes)
                  && checker_exact_bgra(bgra, pw, ph, x16, y16, 16u)
                  && checker_exact_bgra(bgra, pw, ph, x24, y24, 24u);
            free(bgra);
            dbg_errs += ui_gpu_debug_error_count(g);
            ui_gpu_destroy(g);
        }
    }

    // Live HWND last_frame replay must observe the snapped upload ring instances.
    {
        static const wchar_t k_cls[] = L"BloodSmokeSnapHwnd";
        WNDCLASSW wc = { 0 };
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = k_cls;
        (void)RegisterClassW(&wc);
        HWND hw = CreateWindowExW(0u, k_cls, L"", WS_POPUP, 0, 0, 80, 60, NULL, NULL, wc.hInstance, NULL);
        if (hw) {
            UiWinSurface hsurf = { .kind = UI_WIN_SURFACE_HWND, .hwnd = hw, .prefer_warp = prefer_warp };
            UiGpu *hg = ui_gpu_create(&hsurf, 64u, 48u, 1.25f);
            if (hg) {
                uint32_t id16 = ui_gpu_upload_image(hg, 0u, c16, sizeof(c16), 16u, 16u);
                ImageInst im = make_img(8.5f / 1.25f, 8.5f / 1.25f, 16.0f / 1.25f, 16.0f / 1.25f, id16);
                QuadInst hdiv = make_quad(4.0f, 35.4f / 1.25f, 50.0f, 1.0f, 255u, 255u, 255u, 0.0f);
                (void)ui_gpu_render(hg, &hdiv, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, &im, 1u, NULL, 0u, 0.0f, 0u);
                uint8_t px[80u * 60u * 4u];
                uint32_t rx0 = (uint32_t)floorf(im.rect[0] * 1.25f + 0.5f);
                uint32_t ry0 = (uint32_t)floorf(im.rect[1] * 1.25f + 0.5f);
                replay_ok = (ui_gpu_read_pixels(hg, px, sizeof(px)) == sizeof(px))
                         && checker_exact_bgra(px, 80u, 60u, rx0, ry0, 16u)
                         && (count_bright_col(px, 80u, 30u, 33u, 39u, 128u) == 1u);
                dbg_errs += ui_gpu_debug_error_count(hg);
                ui_gpu_destroy(hg);
            }
            DestroyWindow(hw);
        }
        (void)UnregisterClassW(k_cls, wc.hInstance);
    }

    // Onscreen DComp sidebar_w_pt > 0 preserves alpha == 0 (for DWM Mica); offscreen/headless keep fallback fill.
    {
        const uint32_t W = 128u, H = 64u, SB = 48u;
        const size_t nbytes = (size_t)W * (size_t)H * 4u;
        uint8_t *buf = calloc(1u, nbytes);
        if (!buf) return false;

        UiWinSurface dsurf = { .kind = UI_WIN_SURFACE_DCOMP, .hwnd = NULL, .prefer_warp = prefer_warp };
        UiGpu *dg = ui_gpu_create(&dsurf, W, H, 1.0f);
        if (!dg) {
            dcomp_skip = true;
        } else {
            QuadInst content = make_quad((float)SB, 0.0f, (float)(W - SB), (float)H, 40u, 150u, 220u, 0.0f);
#ifdef UI_WIN_TEST
            ui_gpu_test_set_capture_backbuffer(dg, true);
#endif
            uint64_t rus = ui_gpu_render(dg, &content, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, (float)SB, 0u);
            if (rus == 0uLL || ui_gpu_read_pixels(dg, buf, nbytes) != nbytes) {
                dcomp_sb_ok = false;
            } else {
                for (uint32_t y = 0u; y < H && dcomp_sb_ok; y++) {
                    for (uint32_t x = 0u; x < SB; x++) {
                        const uint8_t *p = px_at(buf, W, x, y);
                        if (p[0] != 0u || p[1] != 0u || p[2] != 0u || p[3] != 0u) {
                            dcomp_sb_ok = false;
                            break;
                        }
                    }
                }
                if (px_at(buf, W, 80u, 32u)[3] != 255u) dcomp_sb_ok = false;
            }
#ifdef UI_WIN_TEST
            if (dcomp_sb_ok) {
                if (ui_gpu_test_read_backbuffer(dg, buf, nbytes) != nbytes) {
                    dcomp_sb_ok = false;
                } else {
                    for (uint32_t y = 0u; y < H && dcomp_sb_ok; y++) {
                        for (uint32_t x = 0u; x < SB; x++) {
                            const uint8_t *p = px_at(buf, W, x, y);
                            if (p[0] != 0u || p[1] != 0u || p[2] != 0u || p[3] != 0u) {
                                dcomp_sb_ok = false;
                                break;
                            }
                        }
                    }
                }
            }
#endif
            // Offscreen render on DComp keeps the opaque fallback sidebar fill (matching macOS).
            (void)ui_gpu_render(dg, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, (float)SB, UI_PRESENT_OFFSCREEN);
            if (ui_gpu_read_pixels(dg, buf, nbytes) == nbytes) {
                const uint8_t *ps = px_at(buf, W, 24u, 32u);
                if (!(near_u8(ps[2], 24u, 1) && near_u8(ps[1], 24u, 1) && near_u8(ps[0], 26u, 1) && ps[3] == 255u)) {
                    dcomp_sb_ok = false;
                }
            } else {
                dcomp_sb_ok = false;
            }
            dbg_errs += ui_gpu_debug_error_count(dg);
            ui_gpu_destroy(dg);
        }

        UiWinSurface hsurf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
        UiGpu *hg = ui_gpu_create(&hsurf, W, H, 1.0f);
        if (hg) {
            (void)ui_gpu_render(hg, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, (float)SB, 0u);
            if (ui_gpu_read_pixels(hg, buf, nbytes) == nbytes) {
                const uint8_t *ps = px_at(buf, W, 24u, 32u);
                const uint8_t *po = px_at(buf, W, 80u, 32u);
                hl_sb_ok = near_u8(ps[2], 24u, 1) && near_u8(ps[1], 24u, 1) && near_u8(ps[0], 26u, 1) && ps[3] == 255u
                        && near_u8(po[2], 22u, 1) && near_u8(po[1], 22u, 1) && near_u8(po[0], 24u, 1) && po[3] == 255u;
            }
            dbg_errs += ui_gpu_debug_error_count(hg);
            ui_gpu_destroy(hg);
        }
        free(buf);
    }

    bool ok = c16_ok && c24_ok && ext_ok && img_clip_ok && guard_ok && hdiv_ok && vdiv_ok
           && odd_ok && replay_ok && dcomp_sb_ok && hl_sb_ok && (dbg_errs == 0uLL);
    printf("smoke_win[snap_mica,%s]: c16=%d c24=%d ext=%d clip=%d guard=%d hdiv=%d vdiv=%d odd=%d replay=%d dcomp_sb=%d(skip=%d) hl_sb=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW", c16_ok, c24_ok, ext_ok, img_clip_ok, guard_ok, hdiv_ok, vdiv_ok,
           odd_ok, replay_ok, dcomp_sb_ok, dcomp_skip, hl_sb_ok,
           (unsigned long long)dbg_errs, ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// TDR retention of uploaded images[]
// -----------------------------------------------------------------------------
static bool test_tdr_image_retention(bool prefer_warp) {
    const uint32_t W = 64u, H = 64u;
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
    UiGpu *g = ui_gpu_create(&surf, W, H, 1.0f);
    if (!g) return false;
    uint8_t swatch[4u * 4u * 4u];
    for (uint32_t i = 0u; i < 16u; i++) {
        swatch[i * 4u + 0u] = 240u;
        swatch[i * 4u + 1u] = 50u;
        swatch[i * 4u + 2u] = 200u;
        swatch[i * 4u + 3u] = 255u;
    }
    uint32_t id = ui_gpu_upload_image(g, 0u, swatch, sizeof(swatch), 4u, 4u);
    ImageInst im;
    memset(&im, 0, sizeof(im));
    im.rect = (blood_f32x4){ 0.0f, 0.0f, (float)W, (float)H };
    im.uv = (blood_f32x4){ 0.0f, 0.0f, 1.0f, 1.0f };
    im.tint = ui_f16x4(1.0f, 1.0f, 1.0f, 1.0f);
    im.image = id;

    bool rec = (id != 0u) && ui_gpu_recover_device_removed(g);
    uint8_t px[64u * 64u * 4u];
    bool kept = false;
    if (rec) {
        (void)ui_gpu_render(g, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, &im, 1u, NULL, 0u, 0.0f, 0u);
        if (ui_gpu_read_pixels(g, px, sizeof(px)) == sizeof(px)) {
            const uint8_t *c = px_at(px, W, 32u, 32u);
            kept = near_u8(c[2], 240u, 3) && near_u8(c[1], 50u, 3) && near_u8(c[0], 200u, 3);
        }
    }
    uint64_t errs = ui_gpu_debug_error_count(g);
    bool is_warp = ui_gpu_is_warp(g);
    ui_gpu_destroy(g);
    bool ok = rec && kept && errs == 0uLL;
    printf("smoke_win[tdr_img,%s]: rec=%d kept=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW", rec, kept, (unsigned long long)errs, ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// Async per-window HLSL shader reload (d3dcompiler_47.dll vs_5_1/ps_5_1)
// -----------------------------------------------------------------------------
static char *read_base_hlsl(size_t *out_len) {
    *out_len = 0u;
    const char *cands[2] = { "pkg/ui/win/shaders.hlsl", "shaders.hlsl" };
    char rel[MAX_PATH * 2] = { 0 };
    const char *f = __FILE__;
    const char *sl1 = strrchr(f, '\\');
    const char *sl2 = strrchr(f, '/');
    const char *sl = (sl1 && (!sl2 || sl1 > sl2)) ? sl1 : sl2;
    if (sl) {
        size_t dlen = (size_t)(sl - f) + 1u;
        if (dlen + 16u < sizeof(rel)) {
            memcpy(rel, f, dlen);
            memcpy(rel + dlen, "shaders.hlsl", 13u);
        }
    }
    FILE *fp = NULL;
    for (int i = 0; i < 3 && !fp; i++) {
        const char *path = (i < 2) ? cands[i] : (rel[0] ? rel : NULL);
        if (!path) continue;
        if (fopen_s(&fp, path, "rb") != 0) fp = NULL;
    }
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > (4L << 20)) { fclose(fp); return NULL; }
    rewind(fp);
    char *buf = malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return NULL; }
    if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) { free(buf); fclose(fp); return NULL; }
    fclose(fp);
    buf[sz] = '\0';
    *out_len = (size_t)sz;
    return buf;
}

static char *splice_before(const char *base, size_t base_len, const char *anchor, const char *ins, size_t *out_len) {
    const char *hit = strstr(base, anchor);
    if (!hit) return NULL;
    size_t pre = (size_t)(hit - base);
    size_t ilen = strlen(ins);
    char *out = malloc(base_len + ilen + 1u);
    if (!out) return NULL;
    memcpy(out, base, pre);
    memcpy(out + pre, ins, ilen);
    memcpy(out + pre + ilen, hit, base_len - pre);
    out[base_len + ilen] = '\0';
    *out_len = base_len + ilen;
    return out;
}

static void smoke_shader_ready_cb(void *ctx) {
    volatile LONG *cnt = (volatile LONG *)ctx;
    InterlockedIncrement(cnt);
}

static uint32_t wait_shader_reload(UiGpu *g, uint32_t *out_gen, uint32_t *out_ms, char *msg, size_t msg_cap) {
    ULONGLONG deadline = GetTickCount64() + 15000uLL;
    for (;;) {
        uint64_t packed = ui_gpu_shader_reload_status(g, (uint8_t *)msg, msg_cap > 0u ? (uint64_t)(msg_cap - 1u) : 0uLL);
        uint32_t gen = (uint32_t)(packed & 0xFFFFFFFFuLL);
        uint32_t st = (uint32_t)((packed >> 32) & 0xFuLL);
        uint32_t ms = (uint32_t)((packed >> 36) & 0xFFFFuLL);
        uint32_t mlen = (uint32_t)((packed >> 52) & 0xFFFuLL);
        if (msg && msg_cap > 0u) {
            if (mlen >= msg_cap) mlen = (uint32_t)(msg_cap - 1u);
            msg[mlen] = '\0';
        }
        if (st != 1u || GetTickCount64() >= deadline) {
            if (out_gen) *out_gen = gen;
            if (out_ms) *out_ms = ms;
            return st;
        }
        Sleep(2u);
    }
}

static bool test_shader_reload(bool prefer_warp, bool check_lazy_dll) {
    bool lazy_ok = !check_lazy_dll || (GetModuleHandleW(L"d3dcompiler_47.dll") == NULL);
    size_t base_len = 0u;
    char *base = read_base_hlsl(&base_len);
    if (!base) {
        fprintf(stderr, "smoke_win[shader_reload]: could not read shaders.hlsl\n");
        return false;
    }
    size_t custom_len = 0u;
    char *custom = splice_before(
        base, base_len, "if (q.kind == 1u) {",
        "if (q.kind == 7u) { return float4(0.0, 1.0, 0.25, 1.0); }\n    ",
        &custom_len
    );
    free(base);
    if (!custom) return false;

    const uint32_t W = 64u, H = 64u;
    const size_t nbytes = (size_t)W * (size_t)H * 4u;
    uint8_t px[64u * 64u * 4u];
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = prefer_warp };
    UiGpu *a = ui_gpu_create(&surf, W, H, 1.0f);
    UiGpu *b = ui_gpu_create(&surf, W, H, 1.0f);
    if (!a || !b) {
        free(custom);
        ui_gpu_destroy(b);
        ui_gpu_destroy(a);
        return false;
    }
    bool is_warp = ui_gpu_is_warp(a);
    volatile LONG cb_count = 0;
    ui_gpu_set_shader_ready_cb(a, smoke_shader_ready_cb, (void *)&cb_count);

    char msg[256] = { 0 };
    bool init_ok = (ui_gpu_shader_reload_status(a, (uint8_t *)msg, sizeof(msg)) == 0uLL)
                && !ui_gpu_reload_shaders_async(a, NULL, 0uLL)
                && !ui_gpu_reload_shaders_async(a, (const uint8_t *)custom, 0uLL)
                && !ui_gpu_reload_shaders_async(a, (const uint8_t *)custom, (8uLL << 20) + 1uLL);

    // Custom kind=7 quad over default dark clear (22, 22, 24).
    QuadInst q7 = make_quad(0.0f, 0.0f, (float)W, (float)H, 255u, 0u, 0u, 0.0f);
    q7.kind = 7u;
    (void)ui_gpu_render(a, &q7, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    (void)ui_gpu_render(b, &q7, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    bool stock_discard = (ui_gpu_read_pixels(a, px, nbytes) == nbytes)
                      && near_u8(px_at(px, W, 32u, 32u)[2], 22u, 2)
                      && near_u8(px_at(px, W, 32u, 32u)[1], 22u, 2);

    // 1. Reload full spliced shaders.hlsl on window A.
    static const char bad_hlsl[] = "not valid hlsl @@@";
    bool q_ok = ui_gpu_reload_shaders_async(a, (const uint8_t *)custom, (uint64_t)custom_len);
    uint32_t gen1 = 0u, ms1 = 0u;
    uint32_t st1 = q_ok ? wait_shader_reload(a, &gen1, &ms1, msg, sizeof(msg)) : 0u;
    bool reload_ok = (st1 == 2u && gen1 == 1u && strncmp(msg, "Shaders reloaded", 16u) == 0);
    if (!reload_ok) {
        fprintf(stderr, "smoke_win[shader_reload]: reload failed st=%u gen=%u msg=%s\n", st1, gen1, msg);
    }
    // Wait briefly in case worker unlocked pso_mu just before invoking cb.
    for (int i = 0; i < 50 && InterlockedCompareExchange(&cb_count, 0, 0) < 1; i++) Sleep(1u);
    bool cb_ok = (InterlockedCompareExchange(&cb_count, 0, 0) >= 1);

    // Readback on A (auto-replays last frame with new PSO, then fresh render) -> linear (0, 1, 0.25) = sRGB (0, 255, ~137).
    bool replay_ok = (ui_gpu_read_pixels(a, px, nbytes) == nbytes)
                  && px_at(px, W, 32u, 32u)[2] < 5u
                  && px_at(px, W, 32u, 32u)[1] > 250u
                  && near_u8(px_at(px, W, 32u, 32u)[0], 137u, 4);
    (void)ui_gpu_render(a, &q7, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    bool color_ok = (ui_gpu_read_pixels(a, px, nbytes) == nbytes)
                 && px_at(px, W, 32u, 32u)[2] < 5u
                 && px_at(px, W, 32u, 32u)[1] > 250u
                 && near_u8(px_at(px, W, 32u, 32u)[0], 137u, 4);

    // Sibling window B must remain isolated on the shared base DXIL PSO (still discards kind=7).
    (void)ui_gpu_render(b, &q7, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    bool iso_ok = (ui_gpu_read_pixels(b, px, nbytes) == nbytes)
               && near_u8(px_at(px, W, 32u, 32u)[2], 22u, 2)
               && near_u8(px_at(px, W, 32u, 32u)[1], 22u, 2);

    // 2. Invalid HLSL reports ERROR (3) and keeps previous valid PSO alive on A.
    uint32_t gen2 = 0u, ms2 = 0u;
    bool bq = ui_gpu_reload_shaders_async(a, (const uint8_t *)bad_hlsl, sizeof(bad_hlsl) - 1u);
    uint32_t st2 = bq ? wait_shader_reload(a, &gen2, &ms2, msg, sizeof(msg)) : 0u;
    (void)ui_gpu_render(a, &q7, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    bool err_keep_ok = (st2 == 3u && gen2 == 2u && msg[0] != '\0')
                    && (ui_gpu_read_pixels(a, px, nbytes) == nbytes)
                    && px_at(px, W, 32u, 32u)[1] > 250u && px_at(px, W, 32u, 32u)[2] < 5u;

    // 3. Unpaired PS without VS is rejected (never mixes DXIL VS with DXBC PS).
    static const char ps_only[] = "float4 quad_fs(float4 p : SV_Position) : SV_Target0 { return float4(1,0,0,1); }\n";
    uint32_t gen3 = 0u, ms3 = 0u;
    bool pq = ui_gpu_reload_shaders_async(a, (const uint8_t *)ps_only, sizeof(ps_only) - 1u);
    uint32_t st3 = pq ? wait_shader_reload(a, &gen3, &ms3, msg, sizeof(msg)) : 0u;
    bool pair_ok = (st3 == 3u && gen3 == 3u && strstr(msg, "quad_vs") != NULL);

    // 4. Partial override (quad_vs + quad_fs only) keeps embedded DXIL tri_pso intact.
    static const char quad_only[] =
        "struct QV { float4 pos : SV_Position; };\n"
        "QV quad_vs(uint vid : SV_VertexID) {\n"
        "    float2 o = float2((float)((0x1Au >> vid) & 1u), (float)((0x34u >> vid) & 1u));\n"
        "    QV r; r.pos = float4(o.x * 2.0 - 1.0, 1.0 - o.y * 2.0, 0.0, 1.0); return r;\n"
        "}\n"
        "float4 quad_fs(QV inp) : SV_Target0 { return float4(1.0, 0.0, 1.0, 1.0); }\n";
    // Queue a slow full-library reload and immediately supersede it with quad_only to verify
    // req_seq coalescing commits the latest request (magenta, not green-cyan).
    uint32_t gen4 = 0u, ms4 = 0u;
    bool oq0 = ui_gpu_reload_shaders_async(a, (const uint8_t *)custom, (uint64_t)custom_len);
    bool oq = oq0 && ui_gpu_reload_shaders_async(a, (const uint8_t *)quad_only, sizeof(quad_only) - 1u);
    uint32_t st4 = oq ? wait_shader_reload(a, &gen4, &ms4, msg, sizeof(msg)) : 0u;
    TriInst tri;
    memset(&tri, 0, sizeof(tri));
    tri.a = (blood_f32x2){ 4.0f, 4.0f };
    tri.b = (blood_f32x2){ 28.0f, 4.0f };
    tri.c = (blood_f32x2){ 4.0f, 28.0f };
    tri.ink_a = ui_f16x4(0.0f, 1.0f, 1.0f, 1.0f);
    tri.ink_b = tri.ink_a;
    tri.ink_c = tri.ink_a;
    tri.meta = (blood_u32x4){ UI_NO_CLIP, 0u, 0u, 0u };
    (void)ui_gpu_render(a, &q7, 1u, &tri, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    bool partial_ok = (st4 == 2u && gen4 >= 4u)
                   && (ui_gpu_read_pixels(a, px, nbytes) == nbytes)
                   && px_at(px, W, 48u, 48u)[2] > 250u && px_at(px, W, 48u, 48u)[1] < 5u && px_at(px, W, 48u, 48u)[0] > 250u
                   && px_at(px, W, 8u, 8u)[2] < 5u && px_at(px, W, 8u, 8u)[1] > 250u && px_at(px, W, 8u, 8u)[0] > 250u;

    // 5. TDR recovery rebuilds A's active override PSO from retained DXBC blobs; B stays isolated.
    bool tdr_ok = ui_gpu_recover_device_removed(a);
    if (tdr_ok) {
        (void)ui_gpu_render(a, &q7, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool a_mag = (ui_gpu_read_pixels(a, px, nbytes) == nbytes)
                  && px_at(px, W, 32u, 32u)[2] > 250u && px_at(px, W, 32u, 32u)[1] < 5u && px_at(px, W, 32u, 32u)[0] > 250u;
        (void)ui_gpu_render(b, &q7, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool b_def = (ui_gpu_read_pixels(b, px, nbytes) == nbytes)
                  && near_u8(px_at(px, W, 32u, 32u)[2], 22u, 2);
        tdr_ok = a_mag && b_def;
    }

    uint64_t errs = ui_gpu_debug_error_count(a) + ui_gpu_debug_error_count(b);
    ui_gpu_destroy(b);
    ui_gpu_destroy(a);

    // 6. Warm create -> reload -> destroy (plus immediate-cancel destroy) leaks 0 handles.
    DWORD h0 = 0u, h1 = 0u;
    GetProcessHandleCount(GetCurrentProcess(), &h0);
    for (int i = 0; i < 3; i++) {
        UiGpu *t = ui_gpu_create(&surf, 32u, 32u, 1.0f);
        if (t) {
            (void)ui_gpu_reload_shaders_async(t, (const uint8_t *)quad_only, sizeof(quad_only) - 1u);
            if (i != 1) (void)wait_shader_reload(t, NULL, NULL, NULL, 0u);
            errs += ui_gpu_debug_error_count(t);
            ui_gpu_destroy(t);
        }
    }
    GetProcessHandleCount(GetCurrentProcess(), &h1);
    int32_t hdelta = (int32_t)h1 - (int32_t)h0;

    free(custom);
    bool ok = lazy_ok && init_ok && stock_discard && reload_ok && cb_ok && replay_ok && color_ok
           && iso_ok && err_keep_ok && pair_ok && partial_ok && tdr_ok && (errs == 0uLL) && (hdelta <= 0);
    printf("smoke_win[shader_reload,%s]: lazy=%d init=%d discard=%d reload=%d(%ums) cb=%d replay=%d color=%d iso=%d err_keep=%d pair=%d partial=%d tdr=%d handles_delta=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW", lazy_ok, init_ok, stock_discard, reload_ok, ms1, cb_ok, replay_ok,
           color_ok, iso_ok, err_keep_ok, pair_ok, partial_ok, tdr_ok, hdelta,
           (unsigned long long)errs, ok ? "ok" : "FAILED");
    return ok;
}

#ifdef UI_WIN_TEST
void ui_gpu_test_force_recover_fail(bool enable);
void ui_gpu_test_force_signal_fail(bool enable);

static bool test_signal_fail_no_hang(void) {
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = true };
    UiGpu *g = ui_gpu_create(&surf, 64u, 64u, 1.0f);
    if (!g) return false;
    QuadInst q = make_quad(0.0f, 0.0f, 64.0f, 64.0f, 30u, 210u, 60u, 0.0f);
    ui_gpu_test_force_signal_fail(true);
    ULONGLONG t0 = GetTickCount64();
    uint64_t r_fail = ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    ULONGLONG dt = GetTickCount64() - t0;
    ui_gpu_test_force_signal_fail(false);
    Sleep(60u);
    uint64_t r_ok = ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    uint8_t px[64u * 64u * 4u];
    bool green = (ui_gpu_read_pixels(g, px, sizeof(px)) == sizeof(px))
              && px_at(px, 64u, 32u, 32u)[1] > 190u && px_at(px, 64u, 32u, 32u)[2] < 50u;
    uint64_t errs = ui_gpu_debug_error_count(g);
    ui_gpu_destroy(g);
    bool ok = (r_fail == 0uLL) && (dt < 1000uLL) && (r_ok > 0uLL) && green && (errs == 0uLL);
    printf("smoke_win[signal_fail]: fail_ret=%llu dt_ms=%llu rec_ok=%d green=%d d3d12_errs=%llu -> %s\n",
           (unsigned long long)r_fail, (unsigned long long)dt, r_ok > 0uLL, green,
           (unsigned long long)errs, ok ? "ok" : "FAILED");
    return ok;
}

static bool test_tdr_backoff(void) {
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .hwnd = NULL, .prefer_warp = true };
    UiGpu *g = ui_gpu_create(&surf, 64u, 64u, 1.0f);
    if (!g) return false;
    QuadInst q = make_quad(0.0f, 0.0f, 64.0f, 64.0f, 30u, 210u, 60u, 0.0f);

    ui_gpu_test_force_recover_fail(true);
    bool f1 = !ui_gpu_recover_device_removed(g);
    uint64_t bo1 = ui_gpu_recover_backoff_us(g);
    uint64_t cnt1 = ui_gpu_device_removed_count(g);
    // Immediate retries during the 50 ms backoff window must not spin device recovery!
    for (int i = 0; i < 5; i++) {
        (void)ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    }
    uint64_t cnt1_after = ui_gpu_device_removed_count(g);

    // Wait past 50 ms -> next render retries once and doubles backoff to 100 ms.
    Sleep(60u);
    (void)ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    uint64_t bo2 = ui_gpu_recover_backoff_us(g);
    uint64_t cnt2 = ui_gpu_device_removed_count(g);
    for (int i = 0; i < 5; i++) {
        (void)ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    }
    uint64_t cnt2_after = ui_gpu_device_removed_count(g);

    // Clear fault, wait past 100 ms -> recovery succeeds, backoff stays armed for <4 healthy
    // presents and resets to 0 once 4 consecutive healthy frames complete!
    ui_gpu_test_force_recover_fail(false);
    Sleep(115u);
    (void)ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    uint64_t bo_after_1 = ui_gpu_recover_backoff_us(g);
    for (int i = 0; i < 3; i++) {
        (void)ui_gpu_render(g, &q, 1u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
    }
    uint64_t bo_rec = ui_gpu_recover_backoff_us(g);
    uint8_t px[64u * 64u * 4u];
    bool rd = ui_gpu_read_pixels(g, px, sizeof(px)) == sizeof(px);
    const uint8_t *c = px_at(px, 64u, 32u, 32u);
    bool green = rd && c[1] > 190u && c[2] < 50u;
    uint64_t errs = ui_gpu_debug_error_count(g);
    ui_gpu_destroy(g);

    bool ok = f1 && bo1 == 50000uLL && cnt1 == 1uLL && cnt1_after == 1uLL
           && bo2 == 100000uLL && cnt2 == 2uLL && cnt2_after == 2uLL
           && bo_after_1 == 100000uLL && bo_rec == 0uLL && green && errs == 0uLL;
    printf("smoke_win[tdr_backoff]: bo1=%llu bo2=%llu bo_rec=%llu bo1st=%llu cnts=%llu/%llu/%llu green=%d d3d12_errs=%llu -> %s\n",
           (unsigned long long)bo1, (unsigned long long)bo2, (unsigned long long)bo_rec,
           (unsigned long long)bo_after_1,
           (unsigned long long)cnt1_after, (unsigned long long)cnt2_after, (unsigned long long)cnt2,
           green, (unsigned long long)errs, ok ? "ok" : "FAILED");
    return ok;
}
#endif

static bool same_f32_bits(float a, float b) {
    uint32_t ab = 0u, bb = 0u;
    memcpy(&ab, &a, sizeof(ab));
    memcpy(&bb, &b, sizeof(bb));
    return ab == bb;
}

static bool test_text_opsz_offsets_and_growth(void) {
    UiText *t = ui_text_create(1.0f);
    if (!t) {
        printf("smoke_win[text_opsz_offsets_grow]: create=0 -> FAILED\n");
        return false;
    }

    static const char sample[] = "Hamburgefontsiv 0123456789";
    const uint8_t *sb = (const uint8_t *)sample;
    const uint64_t slen = sizeof(sample) - 1u;
    static const char fam_sm[] = "Segoe UI Variable Small";
    static const char fam_tx[] = "Segoe UI Variable Text";
    static const char fam_dp[] = "Segoe UI Variable Display";
    bool has_var = ui_text_register_face(t, 16u, (const uint8_t *)fam_tx, sizeof(fam_tx) - 1u, 0u);
    bool has_sm = ui_text_register_face(t, 17u, (const uint8_t *)fam_sm, sizeof(fam_sm) - 1u, 0u);
    bool has_dp = ui_text_register_face(t, 18u, (const uint8_t *)fam_dp, sizeof(fam_dp) - 1u, 0u);
    ui_text_begin_frame(t);

    // 1. Optical-size buckets (Small < 12 pt, Text 12..<20 pt, Display >= 20 pt) + weight ordering.
    float w10 = ui_text_measure(t, 1.0f, sb, slen, 10.0f, 0u, NULL, 0u);
    float w14 = ui_text_measure(t, 1.0f, sb, slen, 14.0f, 0u, NULL, 0u);
    float w28 = ui_text_measure(t, 1.0f, sb, slen, 28.0f, 0u, NULL, 0u);
    bool opsz_ok = (w10 > 10.0f && w14 > w10 && w28 > w14);
    if (has_var && has_sm && has_dp) {
        float ref10_sm = ui_text_measure(t, 1.0f, sb, slen, 10.0f, 17u, NULL, 0u);
        float ref10_tx = ui_text_measure(t, 1.0f, sb, slen, 10.0f, 16u, NULL, 0u);
        float ref14_tx = ui_text_measure(t, 1.0f, sb, slen, 14.0f, 16u, NULL, 0u);
        float ref28_tx = ui_text_measure(t, 1.0f, sb, slen, 28.0f, 16u, NULL, 0u);
        float ref28_dp = ui_text_measure(t, 1.0f, sb, slen, 28.0f, 18u, NULL, 0u);
        // Exact bucket boundaries: 11.9375 (Small) vs 12.0 (Text), 19.9375 (Text) vs 20.0 (Display).
        float w11 = ui_text_measure(t, 1.0f, sb, slen, 11.9375f, 0u, NULL, 0u);
        float r11 = ui_text_measure(t, 1.0f, sb, slen, 11.9375f, 17u, NULL, 0u);
        float w12 = ui_text_measure(t, 1.0f, sb, slen, 12.0f, 0u, NULL, 0u);
        float r12 = ui_text_measure(t, 1.0f, sb, slen, 12.0f, 16u, NULL, 0u);
        float w19 = ui_text_measure(t, 1.0f, sb, slen, 19.9375f, 0u, NULL, 0u);
        float r19 = ui_text_measure(t, 1.0f, sb, slen, 19.9375f, 16u, NULL, 0u);
        float w20 = ui_text_measure(t, 1.0f, sb, slen, 20.0f, 0u, NULL, 0u);
        float r20 = ui_text_measure(t, 1.0f, sb, slen, 20.0f, 18u, NULL, 0u);
        // Same em_px (20 px) from 10 pt @ 2x (Small) vs 20 pt @ 1x (Display) must not collide in cache.
        float w10_2x = ui_text_measure(t, 2.0f, sb, slen, 10.0f, 0u, NULL, 0u);
        float w20_1x = ui_text_measure(t, 1.0f, sb, slen, 20.0f, 0u, NULL, 0u);
        opsz_ok = opsz_ok
            && fabsf(w10 - ref10_sm) < 0.01f && w10 > ref10_tx + 0.5f
            && fabsf(w14 - ref14_tx) < 0.01f
            && fabsf(w28 - ref28_dp) < 0.01f && w28 < ref28_tx - 0.5f
            && (w10 / 10.0f) > (w14 / 14.0f) && (w14 / 14.0f) > (w28 / 28.0f)
            && fabsf(w11 - r11) < 0.01f && fabsf(w12 - r12) < 0.01f
            && fabsf(w19 - r19) < 0.01f && fabsf(w20 - r20) < 0.01f
            && (w10_2x * 2.0f) > w20_1x + 1.0f;
    }

    // Weight ordering 300 <= 400 < 500 < 600 <= 700 in every opsz bucket (strict on Win11 variable).
    static const float pts[3] = { 10.0f, 14.0f, 28.0f };
    bool wght_ok = true;
    for (uint32_t pi = 0u; pi < 3u; pi++) {
        float w300 = ui_text_measure(t, 1.0f, sb, slen, pts[pi], UI_FACE_LIGHT, NULL, 0u);
        float w400 = ui_text_measure(t, 1.0f, sb, slen, pts[pi], 0u, NULL, 0u);
        float w500 = ui_text_measure(t, 1.0f, sb, slen, pts[pi], 1u, NULL, 0u);
        float w600 = ui_text_measure(t, 1.0f, sb, slen, pts[pi], 2u, NULL, 0u);
        float w700 = ui_text_measure(t, 1.0f, sb, slen, pts[pi], 3u, NULL, 0u);
        wght_ok = wght_ok && (w300 <= w400 && w400 <= w500 && w500 <= w600 && w600 <= w700)
               && (!has_var || (w400 < w500 && w500 < w600));
    }

    // Vertical metrics remain strictly proportional across opsz buckets.
    float fm10[4] = { 0 }, fm14[4] = { 0 }, fm28[4] = { 0 };
    bool metrics_ok = ui_text_font_metrics(t, 10.0f, 0u, fm10)
        && ui_text_font_metrics(t, 14.0f, 0u, fm14)
        && ui_text_font_metrics(t, 28.0f, 0u, fm28)
        && fabsf((fm14[0] / fm10[0]) - 1.4f) < 0.001f
        && fabsf((fm28[0] / fm14[0]) - 2.0f) < 0.001f
        && fabsf((fm28[1] / fm10[1]) - 2.8f) < 0.001f
        && fabsf((fm28[3] / fm10[3]) - 2.8f) < 0.001f;

    // measure, single-line shape, wrapped shape, and field_offsets must share the exact same
    // opsz bucket (0 new cache misses after measure), including at fractional scale 1.333x.
    bool cache_parity_ok = true;
    static const float scales[2] = { 1.0f, 1.333f };
    static const uint16_t check_sm[5] = { 10u * 64u, 12u * 64u - 1u, 12u * 64u, 20u * 64u - 1u, 20u * 64u };
    for (uint32_t si = 0u; si < 2u; si++) {
        ui_text_set_scale(t, scales[si]);
        ui_text_begin_frame(t);
        for (uint32_t ki = 0u; ki < 5u; ki++) {
            float pt = (float)check_sm[ki] / 64.0f;
            float mw = ui_text_measure(t, scales[si], sb, slen, pt, 0u, NULL, 0u);
            uint64_t h0 = 0u, m0 = 0u, h1 = 0u, m1 = 0u;
            ui_text_shape_stats(t, &h0, &m0);
            GlyphInst gi[64];
            ClipRect cl[4];
            uint32_t cn = 0u;
            TextRun tr = make_run(0.0f, 0.0f, 1000.0f, pt * 1.5f, 0u, (uint32_t)slen, 10u, 0u);
            tr.size_milli = check_sm[ki];
            uint32_t n_line = ui_text_shape(t, &tr, 1u, sb, slen, false, gi, 0u, 64u, cl, &cn, 4u, 0u);
            tr.rect[3] = pt * 4.0f; // > 2.2 * pt -> emit_wrapped
            uint32_t n_wrap = ui_text_shape(t, &tr, 1u, sb, slen, false, gi, 0u, 64u, cl, &cn, 4u, 0u);
            uint64_t end_stops[2] = { 0u, slen };
            float end_xs[2] = { -1.0f, -1.0f };
            uint64_t n_fo = ui_text_field_offsets(t, scales[si], sb, slen, pt, 0u, end_stops, 2u, end_xs, 2u);
            ui_text_shape_stats(t, &h1, &m1);
            if (n_line == 0u || n_wrap != n_line || n_fo != 2u || m1 != m0 || h1 < h0 + 3u
                || end_xs[0] != 0.0f || !same_f32_bits(end_xs[1], mw)) {
                cache_parity_ok = false;
            }
        }
    }
    ui_text_set_scale(t, 1.5f);
    ui_text_begin_frame(t);

    // 2. ui_text_field_offsets: ASCII, UTF-8, CJK, surrogate pair, combining mark, ligature, errors, RTL.
    bool fo_ok = true;
    struct { const char *s; uint64_t stops[12]; uint64_t n; bool strict; } cases[] = {
        { "hello", { 0, 1, 2, 3, 4, 5 }, 6, true },
        { "AVAV", { 0, 1, 2, 3, 4 }, 5, true },
        { "caf\xC3\xA9", { 0, 1, 2, 3, 5 }, 5, true },
        { "a\xE4\xB8\xAD" "b", { 0, 1, 4, 5 }, 4, true },
        { "a\xF0\x9F\x98\x80" "b", { 0, 1, 5, 6 }, 4, true },
        { "ae\xCC\x81" "b", { 0, 1, 4, 5 }, 4, true },
        { "fi fl ffi", { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 }, 10, true },
    };
    for (size_t ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
        const uint8_t *cs = (const uint8_t *)cases[ci].s;
        uint64_t clen = (uint64_t)strlen(cases[ci].s);
        float xs[12] = { 0 };
        float mw = ui_text_measure(t, 1.5f, cs, clen, 14.0f, 0u, NULL, 0u);
        uint64_t got = ui_text_field_offsets(t, 1.5f, cs, clen, 14.0f, 0u, cases[ci].stops, cases[ci].n, xs, 12u);
        if (got != cases[ci].n || xs[0] != 0.0f || !same_f32_bits(xs[cases[ci].n - 1u], mw)) {
            fo_ok = false;
            continue;
        }
        for (uint64_t k = 0u; k < cases[ci].n; k++) {
            if (k > 0u && (cases[ci].strict ? !(xs[k] > xs[k - 1u]) : !(xs[k] >= xs[k - 1u]))) fo_ok = false;
            float one = -1.0f;
            if (ui_text_field_offsets(t, 1.5f, cs, clen, 14.0f, 0u, &cases[ci].stops[k], 1u, &one, 1u) != 1u
                || !same_f32_bits(one, xs[k])) {
                fo_ok = false;
            }
        }
    }
    // Combining mark mid-cluster stop aligns to cluster trailing edge; duplicates stay identical.
    {
        static const uint8_t comb[] = "ae\xCC\x81" "b";
        uint64_t st[6] = { 0, 1, 2, 4, 4, 5 };
        float xs[6] = { 0 };
        float mw = ui_text_measure(t, 1.5f, comb, 5u, 14.0f, 0u, NULL, 0u);
        if (ui_text_field_offsets(t, 1.5f, comb, 5u, 14.0f, 0u, st, 6u, xs, 6u) != 6u
            || !(xs[0] == 0.0f && xs[1] > 0.0f && xs[2] > xs[1] && fabsf(xs[2] - xs[3]) < 0.001f
                 && same_f32_bits(xs[3], xs[4]) && same_f32_bits(xs[5], mw))) {
            fo_ok = false;
        }
    }
    // Ligature font (Calibri, when installed): "fi" splits monotonically with 0 < x(1) < x(2).
    {
        static const char cal[] = "Calibri";
        if (ui_text_register_face(t, 19u, (const uint8_t *)cal, sizeof(cal) - 1u, 0u)) {
            ui_text_begin_frame(t);
            static const uint8_t fi[] = "fi";
            uint64_t st[3] = { 0, 1, 2 };
            float xs[3] = { 0 };
            float mw = ui_text_measure(t, 1.5f, fi, 2u, 14.0f, 19u, NULL, 0u);
            if (ui_text_field_offsets(t, 1.5f, fi, 2u, 14.0f, 19u, st, 3u, xs, 3u) != 3u
                || !(xs[0] == 0.0f && xs[1] > 0.0f && xs[1] < xs[2] && same_f32_bits(xs[2], mw))) {
                fo_ok = false;
            }
        }
    }
    // Fail-closed inputs: empty, short out_cap, non-monotonic, OOB, bad size, bad UTF-8, RTL fallback.
    {
        uint64_t z = 0u, st3[3] = { 0, 1, 2 }, bad_mono[3] = { 0, 2, 1 }, bad_oob[2] = { 0, 9 };
        float out[3] = { -42.0f, -42.0f, -42.0f };
        static const uint8_t hi[] = "hi";
        static const uint8_t bad_u8[] = { 0xC0u, 0xAFu };
        static const uint8_t bad_sur[] = { 0xEDu, 0xA0u, 0x80u };
        static const uint8_t heb[] = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D";
        uint64_t heb_st[2] = { 0, 8 };
        if (ui_text_field_offsets(t, 1.0f, hi, 0u, 14.0f, 0u, &z, 1u, out, 1u) != 0u
            || ui_text_field_offsets(t, 1.0f, hi, 2u, 14.0f, 0u, st3, 3u, out, 2u) != 0u
            || out[0] != -42.0f
            || ui_text_field_offsets(t, 1.0f, hi, 2u, 14.0f, 0u, bad_mono, 3u, out, 3u) != 0u
            || ui_text_field_offsets(t, 1.0f, hi, 2u, 14.0f, 0u, bad_oob, 2u, out, 2u) != 0u
            || ui_text_field_offsets(t, 1.0f, hi, 2u, 0.0f, 0u, st3, 3u, out, 3u) != 0u
            || ui_text_field_offsets(t, 1.0f, hi, 2u, NAN, 0u, st3, 3u, out, 3u) != 0u
            || ui_text_field_offsets(t, 1.0f, hi, 2u, INFINITY, 0u, st3, 3u, out, 3u) != 0u
            || ui_text_field_offsets(t, 1.0f, bad_u8, 2u, 14.0f, 0u, st3, 2u, out, 2u) != 0u
            || ui_text_field_offsets(t, 1.0f, bad_sur, 3u, 14.0f, 0u, st3, 2u, out, 2u) != 0u
            || ui_text_field_offsets(t, 1.0f, heb, 8u, 14.0f, 0u, heb_st, 2u, out, 2u) != 0u) {
            fo_ok = false;
        }
    }

    // 3. Growable shaping past 4,096 glyphs (6,000-char shape + offsets, 40,000-char chunked run).
    ui_text_set_scale(t, 1.0f);
    ui_text_begin_frame(t);
    bool grow_ok = false;
    const uint32_t n6k = 6000u, n40k = 40000u;
    uint8_t *buf = malloc(n40k);
    GlyphInst *g6k = malloc((size_t)n6k * sizeof(GlyphInst));
    uint64_t *st6k = malloc((size_t)(n6k + 1u) * sizeof(uint64_t));
    float *xs6k = malloc((size_t)(n6k + 1u) * sizeof(float));
    if (buf && g6k && st6k && xs6k) {
        memset(buf, 'a', n40k);
        for (uint32_t i = 0u; i <= n6k; i++) st6k[i] = i;
        float w1k = ui_text_measure(t, 1.0f, buf, 1000u, 12.0f, 0u, NULL, 0u);
        float w6k = ui_text_measure(t, 1.0f, buf, n6k, 12.0f, 0u, NULL, 0u);
        float w40k = ui_text_measure(t, 1.0f, buf, n40k, 12.0f, 0u, NULL, 0u);
        TextRun r6k = make_run(0.0f, 0.0f, 200000.0f, 20.0f, 0u, n6k, 12u, 0u);
        ClipRect cl[2];
        uint32_t cn = 0u;
        uint32_t shaped_n = ui_text_shape(t, &r6k, 1u, buf, n6k, false, g6k, 0u, n6k, cl, &cn, 2u, 0u);
        uint64_t fo_n = ui_text_field_offsets(t, 1.0f, buf, n6k, 12.0f, 0u, st6k, n6k + 1u, xs6k, n6k + 1u);
        bool mono = (fo_n == n6k + 1u) && xs6k[0] == 0.0f && same_f32_bits(xs6k[n6k], w6k);
        for (uint32_t i = 1u; mono && i <= n6k; i++) {
            if (!(xs6k[i] > xs6k[i - 1u])) mono = false;
        }
        uint64_t st40[3] = { 0u, 20000u, n40k };
        float xs40[3] = { 0 };
        bool fo40 = ui_text_field_offsets(t, 1.0f, buf, n40k, 12.0f, 0u, st40, 3u, xs40, 3u) == 3u
            && xs40[0] == 0.0f && xs40[1] > 0.0f && xs40[1] < xs40[2] && same_f32_bits(xs40[2], w40k);
        grow_ok = (w1k > 100.0f)
            && fabsf((w6k / w1k) - 6.0f) < 0.02f
            && fabsf((w40k / w1k) - 40.0f) < 0.2f
            && shaped_n == n6k && mono && fo40;
    }
    free(xs6k);
    free(st6k);
    free(g6k);
    ui_text_destroy(t);

    // 4. Handle-leak check across repeated create / opsz + 6k shape / destroy cycles.
    DWORD h_before = 0u, h_after = 0u;
    bool leak_ok = buf != NULL && GetProcessHandleCount(GetCurrentProcess(), &h_before);
    for (int c = 0; leak_ok && c < 4; c++) {
        UiText *tmp = ui_text_create(1.0f);
        if (!tmp) { leak_ok = false; break; }
        (void)ui_text_measure(tmp, 1.0f, sb, slen, 10.0f, 1u, NULL, 0u);
        (void)ui_text_measure(tmp, 1.0f, sb, slen, 14.0f, 1u, NULL, 0u);
        (void)ui_text_measure(tmp, 1.0f, sb, slen, 28.0f, 1u, NULL, 0u);
        (void)ui_text_measure(tmp, 1.0f, buf, n6k, 12.0f, 0u, NULL, 0u);
        ui_text_destroy(tmp);
    }
    free(buf);
    leak_ok = leak_ok && GetProcessHandleCount(GetCurrentProcess(), &h_after) && h_after <= h_before;
    long h_delta = (long)h_after - (long)h_before;

    bool ok = opsz_ok && wght_ok && metrics_ok && cache_parity_ok && fo_ok && grow_ok && leak_ok;
    printf("smoke_win[text_opsz_offsets_grow]: var=%d opsz=%d wght=%d metrics=%d parity=%d fo=%d grow=%d handles_delta=%ld -> %s\n",
           has_var, opsz_ok, wght_ok, metrics_ok, cache_parity_ok, fo_ok, grow_ok, h_delta,
           ok ? "ok" : "FAILED");
    return ok;
}

// -----------------------------------------------------------------------------
// DirectWrite ClearType 3x1 + D3D12 dual-source blending verification
// -----------------------------------------------------------------------------
static void count_chroma_bgra(
    const uint8_t *bgra, uint32_t w, uint32_t h,
    uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
    uint8_t bg_r, uint8_t bg_g, uint8_t bg_b,
    uint32_t *out_lit, uint32_t *out_chroma, uint32_t *out_rb_diff, bool *out_all_a255
) {
    uint32_t lit = 0u, chroma = 0u, rb_diff = 0u;
    bool all_a255 = true;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    for (uint32_t y = y0; y < y1; y++) {
        for (uint32_t x = x0; x < x1; x++) {
            const uint8_t *p = px_at(bgra, w, x, y);
            uint8_t b = p[0], g = p[1], r = p[2], a = p[3];
            if (a != 255u) all_a255 = false;
            if (abs((int)r - (int)bg_r) > 2 || abs((int)g - (int)bg_g) > 2 || abs((int)b - (int)bg_b) > 2) {
                lit++;
            }
            if (r != g || g != b) chroma++;
            if (r != b) rb_diff++;
        }
    }
    if (out_lit) *out_lit = lit;
    if (out_chroma) *out_chroma = chroma;
    if (out_rb_diff) *out_rb_diff = rb_diff;
    if (out_all_a255) *out_all_a255 = all_a255;
}

static bool test_cleartype_atlas_and_union_bounds(void) {
    // 1. ui_f16_bits_to_f32 exactness (including subnormals, zero, normal, inf, nan).
    bool f16_ok = (ui_f16_bits_to_f32(0x0000u) == 0.0f)
               && (ui_f16_bits_to_f32(0x8000u) == -0.0f)
               && (ui_f16_bits_to_f32(0x3C00u) == 1.0f)
               && (ui_f16_bits_to_f32(0x0400u) == ldexpf(1.0f, -14))
               && (ui_f16_bits_to_f32(0x0200u) == ldexpf(1.0f, -15))
               && (ui_f16_bits_to_f32(0x0001u) == ldexpf(1.0f, -24))
               && (ui_f16_bits_to_f32(0x03FFu) == ldexpf(1023.0f, -24))
               && isinf(ui_f16_bits_to_f32(0x7C00u))
               && isnan(ui_f16_bits_to_f32(0x7E00u));

    // 2. Lazy allocation (0 B when disabled, when enabled with no glyphs, or after icon-only glyph)
    //    and clean invalidation across false -> true -> false.
    UiText *t = ui_text_create(1.0f);
    if (!t) return false;
    bool lazy_ok = (ui_text_atlas_rgba(t) == NULL);
    GlyphInst gi[32];
    ClipRect cl[4];
    uint32_t cn = 0u;
    const char *word = "Hello";
    TextRun tr = make_run(10.0f, 4.0f, 120.0f, 24.0f, 0u, (uint32_t)strlen(word), 14u, 0u);
    uint32_t n0 = ui_text_shape(t, &tr, 1u, (const uint8_t *)word, strlen(word), false, gi, 0u, 32u, cl, &cn, 4u, 0u);
    lazy_ok = lazy_ok && (n0 == 5u) && (ui_text_atlas_rgba(t) == NULL);

    ui_text_set_cleartype(t, true);
    lazy_ok = lazy_ok && (ui_text_atlas_rgba(t) == NULL);

    // Icon-only / PUA glyph must NOT allocate the companion atlas.
    if (ui_text_has_icon_face(t)) {
        static const uint8_t gear_utf8[3] = { 0xEEu, 0x9Cu, 0x93u }; // U+E713
        TextRun ir = make_run(10.0f, 4.0f, 40.0f, 24.0f, 0u, 3u, 16u, (uint8_t)UI_FACE_ICON);
        cn = 0u;
        (void)ui_text_shape(t, &ir, 1u, gear_utf8, 3u, false, gi, 0u, 32u, cl, &cn, 4u, 0u);
        lazy_ok = lazy_ok && (ui_text_atlas_rgba(t) == NULL);
    }

    // Re-shaping "Hello" after false -> true must allocate and populate every glyph (no empty slots).
    uint32_t mask = 0u;
    ui_text_set_ct_mask(t, &mask, 32u);
    cn = 0u;
    uint32_t n1 = ui_text_shape(t, &tr, 1u, (const uint8_t *)word, strlen(word), false, gi, 0u, 32u, cl, &cn, 4u, 0u);
    ui_text_set_ct_mask(t, NULL, 0u);
    const uint8_t *rgba = ui_text_atlas_rgba(t);
    bool toggle_ok = (n1 == 5u) && (rgba != NULL) && ((mask & 0x1Fu) == 0x1Fu);
    if (toggle_ok) {
        for (uint32_t i = 0u; i < n1; i++) {
            uint16_t uvb[2], szb[2];
            memcpy(uvb, &gi[i].uv_pos, sizeof(uvb));
            memcpy(szb, &gi[i].size, sizeof(szb));
            uint32_t ax = (uint32_t)lroundf(ui_f16_bits_to_f32(uvb[0]) * (float)UI_ATLAS_DIM);
            uint32_t ay = (uint32_t)lroundf(ui_f16_bits_to_f32(uvb[1]) * (float)UI_ATLAS_DIM);
            uint32_t aw = (uint32_t)lroundf(ui_f16_bits_to_f32(szb[0]));
            uint32_t ah = (uint32_t)lroundf(ui_f16_bits_to_f32(szb[1]));
            uint32_t nz = 0u;
            for (uint32_t r = 0u; r < ah; r++) {
                for (uint32_t c = 0u; c < aw; c++) {
                    const uint8_t *p = rgba + ((size_t)(ay + r) * UI_ATLAS_DIM + (ax + c)) * 4u;
                    if (p[0] || p[1] || p[2]) nz++;
                }
            }
            if (nz == 0u) toggle_ok = false;
        }
    }
    ui_text_set_cleartype(t, false);
    toggle_ok = toggle_ok && (ui_text_atlas_rgba(t) == NULL);

    // 3. UI_CLUSTER_ICON must not corrupt ui_text_field_offsets on mixed symbol + text runs.
    static const char mixed[] = "\xE2\x98\x85 Hi"; // U+2605 + " Hi"
    uint64_t stops[4] = { 0u, 3u, 4u, 6u };
    float offs[4] = { 0.0f };
    uint64_t got_offs = ui_text_field_offsets(t, 1.0f, (const uint8_t *)mixed, 6u, 14.0f, 0u, stops, 4u, offs, 4u);
    bool fo_ok = (got_offs == 4u) && (offs[0] == 0.0f) && (offs[1] > offs[0])
              && (offs[2] >= offs[1]) && (offs[3] > offs[2]);

    // 4. Exact union-bounds & unclipped fringe verification against a standalone DirectWrite oracle.
    bool union_ok = false;
    uint32_t widened = 0u;
    const char *fam_u8 = "Segoe UI";
    if (ui_text_register_face(t, UI_FACE_USER, (const uint8_t *)fam_u8, strlen(fam_u8), 0u)) {
        ui_text_set_cleartype(t, true);
        ui_text_begin_frame(t);
        IDWriteFactory3 *fac = NULL;
        IDWriteFontCollection *col = NULL;
        IDWriteFontFamily *ff = NULL;
        IDWriteFont *font = NULL;
        IDWriteFontFace *face = NULL;
        UINT32 fix = 0u;
        BOOL fex = FALSE;
        if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &UI_IID_IDWriteFactory3, (IUnknown **)&fac)) && fac &&
            SUCCEEDED(fac->lpVtbl->GetSystemFontCollection(fac, &col, FALSE)) && col &&
            SUCCEEDED(col->lpVtbl->FindFamilyName(col, L"Segoe UI", &fix, &fex)) && fex &&
            SUCCEEDED(col->lpVtbl->GetFontFamily(col, fix, &ff)) && ff &&
            SUCCEEDED(ff->lpVtbl->GetFirstMatchingFont(ff, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)) && font &&
            SUCCEEDED(font->lpVtbl->CreateFontFace(font, &face)) && face) {
            static const char k_chars[] = "ilIHWae/mn";
            uint8_t *ref_g = malloc(256u * 256u);
            uint8_t *ref_c = malloc(256u * 256u * 3u);
            bool all_match = (ref_g != NULL && ref_c != NULL);
            for (size_t ci = 0u; all_match && k_chars[ci] != '\0'; ci++) {
                UINT32 cp = (UINT32)(uint8_t)k_chars[ci];
                UINT16 gid = 0u;
                if (FAILED(face->lpVtbl->GetGlyphIndices(face, &cp, 1u, &gid)) || gid == 0u) {
                    all_match = false;
                    break;
                }
                for (uint32_t sb = 0u; sb < 4u && all_match; sb++) {
                    float x_pt = 10.0f + (float)sb * 0.25f;
                    TextRun cr = make_run(x_pt, 0.0f, 64.0f, 24.0f, 0u, 1u, 13u, (uint8_t)UI_FACE_USER);
                    cn = 0u;
                    uint32_t gn = ui_text_shape(t, &cr, 1u, (const uint8_t *)&k_chars[ci], 1u, false, gi, 0u, 32u, cl, &cn, 4u, 0u);
                    if (gn != 1u) { all_match = false; break; }

                    FLOAT adv = 0.0f;
                    DWRITE_GLYPH_OFFSET goff = { 0.0f, 0.0f };
                    DWRITE_GLYPH_RUN gr = {
                        .fontFace = face, .fontEmSize = 13.0f, .glyphCount = 1u,
                        .glyphIndices = &gid, .glyphAdvances = &adv, .glyphOffsets = &goff,
                    };
                    IDWriteGlyphRunAnalysis *ag = NULL, *ac = NULL;
                    RECT bg = { 0 }, bc = { 0 };
                    HRESULT h1 = fac->lpVtbl->CreateGlyphRunAnalysis(
                        fac, &gr, NULL, DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC,
                        DWRITE_MEASURING_MODE_NATURAL, DWRITE_GRID_FIT_MODE_ENABLED,
                        DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, (FLOAT)sb * 0.25f, 0.0f, &ag);
                    HRESULT h2 = fac->lpVtbl->CreateGlyphRunAnalysis(
                        fac, &gr, NULL, DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC,
                        DWRITE_MEASURING_MODE_NATURAL, DWRITE_GRID_FIT_MODE_ENABLED,
                        DWRITE_TEXT_ANTIALIAS_MODE_CLEARTYPE, (FLOAT)sb * 0.25f, 0.0f, &ac);
                    if (FAILED(h1) || FAILED(h2) || !ag || !ac ||
                        FAILED(ag->lpVtbl->GetAlphaTextureBounds(ag, DWRITE_TEXTURE_ALIASED_1x1, &bg)) ||
                        FAILED(ac->lpVtbl->GetAlphaTextureBounds(ac, DWRITE_TEXTURE_CLEARTYPE_3x1, &bc))) {
                        all_match = false;
                    } else {
                        uint32_t gw = (uint32_t)(bg.right - bg.left), gh = (uint32_t)(bg.bottom - bg.top);
                        uint32_t cw = (uint32_t)(bc.right - bc.left), ch = (uint32_t)(bc.bottom - bc.top);
                        if (FAILED(ag->lpVtbl->CreateAlphaTexture(ag, DWRITE_TEXTURE_ALIASED_1x1, &bg, ref_g, gw * gh)) ||
                            FAILED(ac->lpVtbl->CreateAlphaTexture(ac, DWRITE_TEXTURE_CLEARTYPE_3x1, &bc, ref_c, cw * ch * 3u))) {
                            all_match = false;
                        } else {
                            int32_t ul = bc.left < bg.left ? bc.left : bg.left;
                            int32_t ut = bc.top < bg.top ? bc.top : bg.top;
                            int32_t ur = bc.right > bg.right ? bc.right : bg.right;
                            int32_t ub = bc.bottom > bg.bottom ? bc.bottom : bg.bottom;
                            uint32_t uw = (uint32_t)(ur - ul), uh = (uint32_t)(ub - ut);
                            if (uw > gw) widened++;

                            uint16_t uvb[2], szb[2];
                            memcpy(uvb, &gi[0].uv_pos, sizeof(uvb));
                            memcpy(szb, &gi[0].size, sizeof(szb));
                            uint32_t ax = (uint32_t)lroundf(ui_f16_bits_to_f32(uvb[0]) * (float)UI_ATLAS_DIM);
                            uint32_t ay = (uint32_t)lroundf(ui_f16_bits_to_f32(uvb[1]) * (float)UI_ATLAS_DIM);
                            uint32_t aw = (uint32_t)lroundf(ui_f16_bits_to_f32(szb[0]));
                            uint32_t ah = (uint32_t)lroundf(ui_f16_bits_to_f32(szb[1]));
                            const uint8_t *at_g = ui_text_atlas(t);
                            const uint8_t *at_c = ui_text_atlas_rgba(t);
                            if (aw != uw || ah != uh || (int32_t)lroundf(gi[0].pos[0]) != 10 + ul || !at_c) {
                                all_match = false;
                            } else {
                                // Verify every grayscale and ClearType byte matches at its union offset.
                                for (uint32_t r = 0u; r < uh && all_match; r++) {
                                    for (uint32_t c = 0u; c < uw; c++) {
                                        int32_t gx = ul + (int32_t)c, gy = ut + (int32_t)r;
                                        uint8_t wg = (gx >= bg.left && gx < bg.right && gy >= bg.top && gy < bg.bottom)
                                            ? ref_g[(size_t)(gy - bg.top) * gw + (size_t)(gx - bg.left)] : 0u;
                                        uint8_t gg = at_g[(size_t)(ay + r) * UI_ATLAS_DIM + (ax + c)];
                                        if (gg != wg) { all_match = false; break; }
                                        uint8_t wr = 0u, wgr = 0u, wb = 0u;
                                        if (gx >= bc.left && gx < bc.right && gy >= bc.top && gy < bc.bottom) {
                                            const uint8_t *rp = ref_c + ((size_t)(gy - bc.top) * cw + (size_t)(gx - bc.left)) * 3u;
                                            wr = rp[0]; wgr = rp[1]; wb = rp[2];
                                        }
                                        const uint8_t *cp4 = at_c + ((size_t)(ay + r) * UI_ATLAS_DIM + (ax + c)) * 4u;
                                        if (cp4[0] != wr || cp4[1] != wgr || cp4[2] != wb) { all_match = false; break; }
                                    }
                                }
                            }
                        }
                    }
                    if (ag) ag->lpVtbl->Release(ag);
                    if (ac) ac->lpVtbl->Release(ac);
                }
            }
            free(ref_c);
            free(ref_g);
            union_ok = all_match && (widened > 0u);
        }
        if (face) face->lpVtbl->Release(face);
        if (font) font->lpVtbl->Release(font);
        if (ff) ff->lpVtbl->Release(ff);
        if (col) col->lpVtbl->Release(col);
        if (fac) fac->lpVtbl->Release(fac);
    }
    ui_text_destroy(t);
    bool ok = f16_ok && lazy_ok && toggle_ok && fo_ok && union_ok;
    printf("smoke_win[cleartype_atlas]: f16=%d lazy=%d toggle=%d field_off=%d union=%d(widened=%u) -> %s\n",
           f16_ok, lazy_ok, toggle_ok, fo_ok, union_ok, widened, ok ? "ok" : "FAILED");
    return ok;
}

static bool test_cleartype_render(bool prefer_warp) {
    char prev_env[32] = { 0 };
    DWORD prev_n = GetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", prev_env, (DWORD)sizeof(prev_env));
    bool had_env = (prev_n > 0u && prev_n < sizeof(prev_env));

    const uint32_t W = 240u, H = 160u;
    const size_t nbytes = (size_t)W * (size_t)H * 4u;
    uint8_t *px = calloc(1u, nbytes);
    uint8_t *px2 = calloc(1u, nbytes);
    uint8_t *bb = calloc(1u, nbytes);
    if (!px || !px2 || !bb) { free(px); free(px2); free(bb); return false; }

    static const char sample[] = "illuminate ClearType 123";
    const uint32_t slen = (uint32_t)(sizeof(sample) - 1u);
    uint64_t errs = 0uLL;
    bool is_warp = prefer_warp;

    // 1. Headless default (env unset) -> grayscale, 0 B companion atlas.
    (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", NULL);
#ifdef UI_WIN_TEST
    ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 0.5f, 1.0f, false);
#endif
    UiWinSurface hsurf = { .kind = UI_WIN_SURFACE_HEADLESS, .prefer_warp = prefer_warp };
    UiGpu *gh = ui_gpu_create(&hsurf, W, H, 1.0f);
    bool headless_off_ok = false;
    if (gh) {
        is_warp = ui_gpu_is_warp(gh);
        QuadInst q_white = make_quad(0.0f, 0.0f, (float)W, (float)H, 255u, 255u, 255u, 0.0f);
        TextRun r = make_run(8.0f, 8.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u);
        r.rgba[0] = 0u; r.rgba[1] = 0u; r.rgba[2] = 0u; r.align = UI_RUN_ON_LIGHT;
        (void)ui_gpu_render(gh, &q_white, 1u, NULL, 0u, &r, 1u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t lit = 0u, chroma = 0u;
        bool rd = (ui_gpu_read_pixels(gh, px, nbytes) == nbytes);
        count_chroma_bgra(px, W, H, 8u, 8u, 228u, 32u, 255u, 255u, 255u, &lit, &chroma, NULL, NULL);
        bool no_gpu_ct = true;
#ifdef UI_WIN_TEST
        no_gpu_ct = !ui_gpu_test_has_ct_atlas(gh);
#endif
        headless_off_ok = rd && lit > 50u && chroma == 0u && ui_text_atlas_rgba(ui_gpu_text(gh)) == NULL && no_gpu_ct;
        errs += ui_gpu_debug_error_count(gh);
        ui_gpu_destroy(gh);
    }

    // 2. BLOOD_UI_CLEARTYPE=1 on opaque light & dark, BGR swap, contrast gamma, icon/PUA/symbol,
    //    frac_px != 0, overlay exclusion, multi-window isolation, and TDR recovery.
    (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", "1");
    UiGpu *ga = ui_gpu_create(&hsurf, W, H, 1.0f);
    UiWinSurface osurf = { .kind = UI_WIN_SURFACE_HEADLESS, .prefer_warp = prefer_warp, .is_overlay = true };
    UiGpu *gov = ui_gpu_create(&osurf, W, H, 1.0f);
    UiGpu *gc = ui_gpu_create(&hsurf, 160u, 80u, 1.5f);
    bool rgb_ok = false, bgr_ok = true, gamma_ok = true, ec_ok = true, ctl_ok = true, dw_ok = true;
    bool icon_ok = false, frac_ok = false;
    bool ov_ok = false, iso_ok = false, tdr_ok = false, env0_ok = false;

    if (ga && gov && gc) {
        QuadInst qs[2] = {
            make_quad(0.0f, 0.0f, (float)W, 80.0f, 255u, 255u, 255u, 0.0f),
            make_quad(0.0f, 80.0f, (float)W, 80.0f, 22u, 22u, 22u, 0.0f),
        };
        TextRun rs[2] = {
            make_run(8.0f, 12.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u),
            make_run(8.0f, 92.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u),
        };
        rs[0].rgba[0] = 0u; rs[0].rgba[1] = 0u; rs[0].rgba[2] = 0u; rs[0].align = UI_RUN_ON_LIGHT;
        rs[1].align = UI_RUN_ON_DARK;

        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool rd_a = (ui_gpu_read_pixels(ga, px, nbytes) == nbytes);
        uint32_t l_lit = 0u, l_rb = 0u, d_lit = 0u, d_rb = 0u;
        bool l_a255 = false, d_a255 = false;
        count_chroma_bgra(px, W, H, 8u, 12u, 228u, 36u, 255u, 255u, 255u, &l_lit, NULL, &l_rb, &l_a255);
        count_chroma_bgra(px, W, H, 8u, 92u, 228u, 116u, 22u, 22u, 22u, &d_lit, NULL, &d_rb, &d_a255);
        rgb_ok = rd_a && l_lit > 50u && l_rb > 20u && l_a255 && d_lit > 50u && d_rb > 20u && d_a255
              && ui_text_atlas_rgba(ui_gpu_text(ga)) != NULL;

#ifdef UI_WIN_TEST
        // DirectWrite IDWriteRenderingParams + GetAlphaBlendParams query returns valid finite values.
        UiClearTypeParams dwp_def = { 0 }, dwp_mon = { 0 };
        POINT mon_pt = { 0, 0 };
        HMONITOR prim_mon = MonitorFromPoint(mon_pt, MONITOR_DEFAULTTOPRIMARY);
        bool q_def = ui_text_query_cleartype_params(ui_gpu_text(ga), NULL, &dwp_def);
        bool q_mon = ui_text_query_cleartype_params(ui_gpu_text(ga), (void *)prim_mon, &dwp_mon);
        dw_ok = q_def && q_mon
             && isfinite(dwp_def.gamma) && dwp_def.gamma > 0.0f && dwp_def.gamma <= 256.0f
             && isfinite(dwp_def.enhanced_contrast) && dwp_def.enhanced_contrast >= 0.0f
             && isfinite(dwp_def.grayscale_enhanced_contrast) && dwp_def.grayscale_enhanced_contrast >= 0.0f
             && dwp_def.cleartype_level >= 0.0f && dwp_def.cleartype_level <= 1.0f
             && isfinite(dwp_mon.gamma) && dwp_mon.gamma > 0.0f && dwp_mon.gamma <= 256.0f
             && isfinite(dwp_mon.enhanced_contrast) && dwp_mon.enhanced_contrast >= 0.0f
             && dwp_mon.cleartype_level >= 0.0f && dwp_mon.cleartype_level <= 1.0f
             && !(dwp_mon.bgr && dwp_mon.flat);

        // BGR channel swap must mirror R and B on every pixel over achromatic ink/background.
        ui_gpu_test_set_cleartype_params(true, true, true, 1800u, 0.5f, 1.0f, false);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bgr_ok = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        uint32_t swapped = 0u;
        for (size_t i = 0u; bgr_ok && i < nbytes; i += 4u) {
            if (px[i + 0u] != px2[i + 2u] || px[i + 2u] != px2[i + 0u] ||
                px[i + 1u] != px2[i + 1u] || px2[i + 3u] != 255u) {
                bgr_ok = false;
            } else if (px[i + 0u] != px[i + 2u]) {
                swapped++;
            }
        }
        bgr_ok = bgr_ok && (swapped > 40u);

        // Gamma 1000 vs 2200: dark-on-light is darker at 1000; light-on-dark is brighter at 2200;
        // gamma 0 defaults to DirectWrite's 1800 (matches px bit-for-bit).
        ui_gpu_test_set_cleartype_params(true, true, false, 0u, 0.5f, 1.0f, false);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool def_ok = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes) && (memcmp(px, px2, nbytes) == 0);

        ui_gpu_test_set_cleartype_params(true, true, false, 1000u, 0.5f, 1.0f, false);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool g1_ok = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        uint64_t sum_l_10 = 0u, sum_d_10 = 0u, sum_l_22 = 0u, sum_d_22 = 0u;
        for (uint32_t y = 12u; y < 36u; y++) {
            for (uint32_t x = 8u; x < 228u; x++) {
                const uint8_t *p = px_at(px2, W, x, y);
                sum_l_10 += (uint64_t)p[0] + p[1] + p[2];
            }
        }
        for (uint32_t y = 92u; y < 116u; y++) {
            for (uint32_t x = 8u; x < 228u; x++) {
                const uint8_t *p = px_at(px2, W, x, y);
                sum_d_10 += (uint64_t)p[0] + p[1] + p[2];
            }
        }
        ui_gpu_test_set_cleartype_params(true, true, false, 2200u, 0.5f, 1.0f, false);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool g2_ok = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        for (uint32_t y = 12u; y < 36u; y++) {
            for (uint32_t x = 8u; x < 228u; x++) {
                const uint8_t *p = px_at(px2, W, x, y);
                sum_l_22 += (uint64_t)p[0] + p[1] + p[2];
            }
        }
        for (uint32_t y = 92u; y < 116u; y++) {
            for (uint32_t x = 8u; x < 228u; x++) {
                const uint8_t *p = px_at(px2, W, x, y);
                sum_d_22 += (uint64_t)p[0] + p[1] + p[2];
            }
        }
        gamma_ok = def_ok && g1_ok && g2_ok && (sum_l_10 < sum_l_22) && (sum_d_22 > sum_d_10);

        // Enhanced contrast darkens black-on-white (luma <= 0.5) and leaves bright white-on-dark
        // (luma >= 0.75) untouched, matching IDWriteBitmapRenderTarget::DrawGlyphRun.
        ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 0.0f, 1.0f, false);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool ec0_rd = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        uint64_t sum_l_ec0 = 0u, sum_d_ec0 = 0u, sum_l_ec2 = 0u, sum_d_ec2 = 0u;
        for (uint32_t y = 12u; y < 36u; y++) {
            for (uint32_t x = 8u; x < 228u; x++) {
                const uint8_t *p = px_at(px2, W, x, y);
                sum_l_ec0 += (uint64_t)p[0] + p[1] + p[2];
            }
        }
        for (uint32_t y = 92u; y < 116u; y++) {
            for (uint32_t x = 8u; x < 228u; x++) {
                const uint8_t *p = px_at(px2, W, x, y);
                sum_d_ec0 += (uint64_t)p[0] + p[1] + p[2];
            }
        }
        ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 2.0f, 1.0f, false);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool ec2_rd = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        for (uint32_t y = 12u; y < 36u; y++) {
            for (uint32_t x = 8u; x < 228u; x++) {
                const uint8_t *p = px_at(px2, W, x, y);
                sum_l_ec2 += (uint64_t)p[0] + p[1] + p[2];
            }
        }
        for (uint32_t y = 92u; y < 116u; y++) {
            for (uint32_t x = 8u; x < 228u; x++) {
                const uint8_t *p = px_at(px2, W, x, y);
                sum_d_ec2 += (uint64_t)p[0] + p[1] + p[2];
            }
        }
        ec_ok = ec0_rd && ec2_rd && (sum_l_ec2 < sum_l_ec0) && (sum_d_ec2 == sum_d_ec0);

        // clearTypeLevel 0.5 reduces R/B spread vs 1.0; clearTypeLevel 0.0 is strictly neutral.
        uint64_t spread_10 = 0u, spread_05 = 0u;
        for (size_t i = 0u; i < nbytes; i += 4u) {
            int d = (int)px[i + 2u] - (int)px[i + 0u];
            spread_10 += (uint64_t)(d < 0 ? -d : d);
        }
        ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 0.5f, 0.5f, false);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool c05_rd = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        for (size_t i = 0u; i < nbytes; i += 4u) {
            int d = (int)px2[i + 2u] - (int)px2[i + 0u];
            spread_05 += (uint64_t)(d < 0 ? -d : d);
        }
        ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 0.5f, 0.0f, false);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool c00_rd = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        uint32_t c00_lit = 0u, c00_ch = 0u;
        count_chroma_bgra(px2, W, H, 8u, 12u, 228u, 36u, 255u, 255u, 255u, &c00_lit, &c00_ch, NULL, NULL);
        ctl_ok = c05_rd && c00_rd && (spread_05 > 0u) && (spread_05 < spread_10)
              && (c00_lit > 50u) && (c00_ch == 0u);

        ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 0.5f, 1.0f, false);
#endif

        // Overlay window stays strictly grayscale with 0 B companion atlas (even with env=1).
        (void)ui_gpu_render(gov, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t ov_lit = 0u, ov_ch = 0u;
        bool ov_rd = (ui_gpu_read_pixels(gov, px2, nbytes) == nbytes);
        count_chroma_bgra(px2, W, H, 0u, 0u, W, 80u, 255u, 255u, 255u, &ov_lit, &ov_ch, NULL, NULL);
        bool ov_no_gpu = true;
#ifdef UI_WIN_TEST
        ov_no_gpu = !ui_gpu_test_has_ct_atlas(gov);
#endif
        ov_ok = ov_rd && ov_lit > 50u && ov_ch == 0u && ui_text_atlas_rgba(ui_gpu_text(gov)) == NULL && ov_no_gpu;

        // Multi-window isolation: 1.5x window C owns a distinct companion atlas; A stays unchanged.
        QuadInst qc = make_quad(0.0f, 0.0f, 160.0f, 80.0f, 255u, 255u, 255u, 0.0f);
        TextRun rc = make_run(6.0f, 10.0f, 148.0f, 24.0f, 0u, slen, 13u, 0u);
        rc.rgba[0] = 0u; rc.rgba[1] = 0u; rc.rgba[2] = 0u; rc.align = UI_RUN_ON_LIGHT;
        (void)ui_gpu_render(gc, &qc, 1u, NULL, 0u, &rc, 1u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        const uint32_t cw = 240u, ch = 120u;
        bool c_rd = (ui_gpu_read_pixels(gc, px2, (size_t)cw * ch * 4u) == (size_t)cw * ch * 4u);
        uint32_t c_rb = 0u;
        count_chroma_bgra(px2, cw, ch, 0u, 0u, cw, ch, 255u, 255u, 255u, NULL, NULL, &c_rb, NULL);
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool a_same = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes) && (memcmp(px, px2, nbytes) == 0);
        iso_ok = c_rd && c_rb > 20u && a_same
              && ui_text_atlas_rgba(ui_gpu_text(gc)) != NULL
              && ui_text_atlas_rgba(ui_gpu_text(gc)) != ui_text_atlas_rgba(ui_gpu_text(ga));

        // TDR recovery rebuilds glyph_ct_pso + t8 atlas and reproduces identical ClearType pixels.
        if (ui_gpu_recover_device_removed(ga)) {
            (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            tdr_ok = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes) && (memcmp(px, px2, nbytes) == 0);
        }

        // PUA / icon-font / symbol / emoji glyphs stay strictly neutral (R == G == B).
        // Bytes: U+E713 (gear, 3B), U+E8BB (close, 3B), U+2713 (check, 3B), U+2605 (star, 3B).
        static const uint8_t ic_bytes[] = {
            0xEEu, 0x9Cu, 0x93u, 0xEEu, 0xA2u, 0xBBu,
            0xE2u, 0x9Cu, 0x93u, 0xE2u, 0x98u, 0x85u
        };
        TextRun irs[3];
        uint32_t irn = 0u;
        if (ui_text_has_icon_face(ui_gpu_text(ga))) {
            irs[irn] = make_run(10.0f, 10.0f, 80.0f, 32.0f, 0u, 6u, 18u, (uint8_t)UI_FACE_ICON);
            irs[irn].rgba[0] = 0u; irs[irn].rgba[1] = 0u; irs[irn].rgba[2] = 0u;
            irn++;
            irs[irn] = make_run(10.0f, 90.0f, 80.0f, 32.0f, 0u, 6u, 18u, (uint8_t)UI_FACE_ICON);
            irn++;
        }
        irs[irn] = make_run(100.0f, 10.0f, 80.0f, 32.0f, 6u, 6u, 18u, 0u);
        irs[irn].rgba[0] = 0u; irs[irn].rgba[1] = 0u; irs[irn].rgba[2] = 0u;
        irn++;
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, irs, irn, ic_bytes, sizeof(ic_bytes), NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t ic_lit_l = 0u, ic_ch_l = 0u, ic_lit_d = 0u, ic_ch_d = 0u;
        bool ic_rd = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        count_chroma_bgra(px2, W, H, 0u, 0u, W, 80u, 255u, 255u, 255u, &ic_lit_l, &ic_ch_l, NULL, NULL);
        count_chroma_bgra(px2, W, H, 0u, 80u, W, 160u, 22u, 22u, 22u, &ic_lit_d, &ic_ch_d, NULL, NULL);
        icon_ok = ic_rd && ic_lit_l > 10u && ic_ch_l == 0u && ic_ch_d == 0u
               && (irn < 3u || ic_lit_d > 10u);

        // Fractional shift (frac_px != 0) stays grayscale; integer shift stays ClearType.
        TextRun frs[3] = {
            make_run(8.0f, 8.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u),
            make_run(8.0f, 40.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u),
            make_run(8.0f, 92.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u),
        };
        frs[0].rgba[0] = 0u; frs[0].rgba[1] = 0u; frs[0].rgba[2] = 0u;
        frs[0].shift = (blood_f32x2){ 0.35f, 0.0f };
        frs[1].rgba[0] = 0u; frs[1].rgba[1] = 0u; frs[1].rgba[2] = 0u;
        frs[1].shift = (blood_f32x2){ 0.0f, 0.5f };
        frs[2].shift = (blood_f32x2){ 2.0f, 1.0f };
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, frs, 3u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t fx_lit = 0u, fx_ch = 0u, fy_lit = 0u, fy_ch = 0u, fi_rb = 0u;
        bool f_rd = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        count_chroma_bgra(px2, W, H, 0u, 0u, W, 36u, 255u, 255u, 255u, &fx_lit, &fx_ch, NULL, NULL);
        count_chroma_bgra(px2, W, H, 0u, 36u, W, 72u, 255u, 255u, 255u, &fy_lit, &fy_ch, NULL, NULL);
        count_chroma_bgra(px2, W, H, 0u, 80u, W, 140u, 22u, 22u, 22u, NULL, NULL, &fi_rb, NULL);
        frac_ok = f_rd && fx_lit > 50u && fx_ch == 0u && fy_lit > 50u && fy_ch == 0u && fi_rb > 20u;

        // BLOOD_UI_CLEARTYPE=0 disables ClearType on refresh and frees the CPU companion atlas.
        (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", "0");
        ui_gpu_refresh_cleartype();
        (void)ui_gpu_render(ga, qs, 2u, NULL, 0u, rs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t e0_lit = 0u, e0_ch = 0u;
        bool e0_rd = (ui_gpu_read_pixels(ga, px2, nbytes) == nbytes);
        count_chroma_bgra(px2, W, H, 0u, 0u, W, 80u, 255u, 255u, 255u, &e0_lit, &e0_ch, NULL, NULL);
        env0_ok = e0_rd && e0_lit > 50u && e0_ch == 0u && ui_text_atlas_rgba(ui_gpu_text(ga)) == NULL;

        errs += ui_gpu_debug_error_count(ga);
        errs += ui_gpu_debug_error_count(gov);
        errs += ui_gpu_debug_error_count(gc);
    }
    ui_gpu_destroy(gc);
    ui_gpu_destroy(gov);
    ui_gpu_destroy(ga);

    // 3. DirectComposition surface: transparent fallback (neutral + RGB <= A), opaque rounded card
    //    (ClearType + dst.a == 255 + bit-exact dcomp_fs), translucent hover tint over opaque card
    //    (still ClearType), rounded-corner straddle (neutral), vibrancy hole & custom kind=7 (neutral),
    //    254/255 near-opaque quad (neutral), and OS-disabled gate (env unset).
    bool dcomp_ok = true, dcomp_skip = false, os_off_ok = true;
    (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", NULL);
#ifdef UI_WIN_TEST
    ui_gpu_test_set_cleartype_params(true, false, false, 1800u, 0.5f, 1.0f, false);
#endif
    UiWinSurface dsurf = { .kind = UI_WIN_SURFACE_DCOMP, .prefer_warp = prefer_warp };
    UiGpu *dg = ui_gpu_create(&dsurf, W, H, 1.0f);
    if (!dg) {
        dcomp_skip = true;
    } else {
#ifdef UI_WIN_TEST
        // OS ClearType disabled (with env unset) -> 0 B atlas and neutral text on opaque quad.
        QuadInst q_op0 = make_quad(0.0f, 0.0f, (float)W, (float)H, 255u, 255u, 255u, 0.0f);
        TextRun r_op0 = make_run(8.0f, 8.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u);
        r_op0.rgba[0] = 0u; r_op0.rgba[1] = 0u; r_op0.rgba[2] = 0u;
        (void)ui_gpu_render(dg, &q_op0, 1u, NULL, 0u, &r_op0, 1u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t oo_lit = 0u, oo_ch = 0u;
        bool oo_rd = (ui_gpu_read_pixels(dg, px, nbytes) == nbytes);
        count_chroma_bgra(px, W, H, 8u, 8u, 228u, 32u, 255u, 255u, 255u, &oo_lit, &oo_ch, NULL, NULL);
        os_off_ok = oo_rd && oo_lit > 50u && oo_ch == 0u
                 && ui_text_atlas_rgba(ui_gpu_text(dg)) == NULL && !ui_gpu_test_has_ct_atlas(dg);

        // DWRITE_PIXEL_GEOMETRY_FLAT and clearTypeLevel == 0 also stay grayscale with 0 B atlas.
        ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 0.5f, 1.0f, true);
        (void)ui_gpu_render(dg, &q_op0, 1u, NULL, 0u, &r_op0, 1u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        os_off_ok = os_off_ok && ui_text_atlas_rgba(ui_gpu_text(dg)) == NULL && !ui_gpu_test_has_ct_atlas(dg);
        ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 0.5f, 0.0f, false);
        (void)ui_gpu_render(dg, &q_op0, 1u, NULL, 0u, &r_op0, 1u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        os_off_ok = os_off_ok && ui_text_atlas_rgba(ui_gpu_text(dg)) == NULL && !ui_gpu_test_has_ct_atlas(dg);

        // Transparent DComp grayscale text (resolved by dcomp_fs and composited in sRGB by DWM)
        // must match opaque-backed grayscale text without double-gamma alpha crush (dark & light).
        ui_gpu_test_set_capture_backbuffer(dg, true);
        ui_gpu_test_set_cleartype_params(true, false, false, 1800u, 0.5f, 1.0f, false);
        {
            QuadInst gq[2] = {
                make_quad(0.0f, 0.0f, (float)W, 40.0f, 15u, 15u, 15u, 0.0f),
                make_quad(0.0f, 40.0f, (float)W, 40.0f, 240u, 240u, 240u, 0.0f),
            };
            TextRun grs[2] = {
                make_run(8.0f, 8.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u),
                make_run(8.0f, 48.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u),
            };
            grs[0].rgba[0] = 240u; grs[0].rgba[1] = 240u; grs[0].rgba[2] = 240u; grs[0].align = UI_RUN_ON_DARK;
            grs[1].rgba[0] = 0u;   grs[1].rgba[1] = 0u;   grs[1].rgba[2] = 0u;   grs[1].align = UI_RUN_ON_LIGHT;
            (void)ui_gpu_render(dg, gq, 2u, NULL, 0u, grs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            bool g_op_rd = (ui_gpu_test_read_backbuffer(dg, px2, nbytes) == nbytes);
            (void)ui_gpu_render(dg, NULL, 0u, NULL, 0u, grs, 2u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            bool g_tr_rd = (ui_gpu_test_read_backbuffer(dg, bb, nbytes) == nbytes);
            int max_diff = 0;
            bool g_premul_ok = g_op_rd && g_tr_rd;
            for (uint32_t y = 0u; g_premul_ok && y < 80u; y++) {
                float bg_v = (y < 40u) ? 15.0f : 240.0f;
                for (uint32_t x = 0u; x < W; x++) {
                    const uint8_t *op = px_at(px2, W, x, y);
                    const uint8_t *tr = px_at(bb, W, x, y);
                    if (tr[0] > tr[3] || tr[1] > tr[3] || tr[2] > tr[3]) { g_premul_ok = false; break; }
                    float inv_a = 1.0f - ((float)tr[3] / 255.0f);
                    for (uint32_t c = 0u; c < 3u; c++) {
                        int comp = (int)lroundf((float)tr[c] + bg_v * inv_a);
                        int d = comp - (int)op[c];
                        if (d < 0) d = -d;
                        if (d > max_diff) max_diff = d;
                    }
                }
            }
            os_off_ok = os_off_ok && g_premul_ok && (max_diff <= 4);
        }

        ui_gpu_test_set_cleartype_params(true, true, false, 1800u, 0.5f, 1.0f, false);
#else
        (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", "1");
        ui_gpu_refresh_cleartype();
#endif
        // Frame A: ONLY transparent text (0 opaque quads) -> stays 0 B companion atlas.
        TextRun r_tr = make_run(8.0f, 4.0f, 220.0f, 22.0f, 0u, slen, 13u, 0u);
        (void)ui_gpu_render(dg, NULL, 0u, NULL, 0u, &r_tr, 1u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool tr_zero = (ui_text_atlas_rgba(ui_gpu_text(dg)) == NULL);

        // Frame B: mixed transparent + opaque rounded card + hover tint + kind=1 hole + kind=7 + a=254.
        QuadInst dqs[5];
        memset(dqs, 0, sizeof(dqs));
        // [0] Opaque dark rounded card (y=28..130, r=16)
        dqs[0] = make_quad(8.0f, 28.0f, 224.0f, 102.0f, 24u, 24u, 24u, 16.0f);
        // [1] Translucent neutral hover tint over y=56..78 inside card (keeps dst.a == 1.0)
        dqs[1].rect = (blood_f32x4){ 16.0f, 56.0f, 208.0f, 22.0f };
        dqs[1].fill = ui_f16x4(0.15f, 0.15f, 0.15f, 0.15f);
        // [2] Vibrancy hole (kind=1) over y=80..102 inside card
        dqs[2] = make_quad(16.0f, 80.0f, 208.0f, 22.0f, 0u, 0u, 0u, 0.0f);
        dqs[2].kind = 1u;
        // [3] Custom quad (kind=7, discarded by stock shader) over y=104..126 inside card
        dqs[3] = make_quad(16.0f, 104.0f, 208.0f, 22.0f, 24u, 24u, 24u, 0.0f);
        dqs[3].kind = 7u;
        // [4] Near-opaque 254/255 quad (y=134..158): dst.a == 254 < 255 -> must stay grayscale
        dqs[4].rect = (blood_f32x4){ 8.0f, 134.0f, 224.0f, 24.0f };
        float a254 = 254.0f / 255.0f;
        float c24 = ui_win_srgb_to_lin(24u) * a254;
        dqs[4].fill = ui_f16x4(c24, c24, c24, a254);

        TextRun drs[7] = {
            make_run(8.0f,   2.0f, 220.0f, 22.0f, 0u, slen, 13u, 0u), // transparent
            make_run(28.0f, 32.0f, 184.0f, 22.0f, 0u, slen, 13u, 0u), // opaque card interior
            make_run(28.0f, 56.0f, 184.0f, 22.0f, 0u, slen, 13u, 0u), // hover tint on opaque card
            make_run(28.0f, 80.0f, 184.0f, 22.0f, 0u, slen, 13u, 0u), // over vibrancy hole
            make_run(28.0f, 104.0f, 184.0f, 22.0f, 0u, slen, 13u, 0u), // over custom kind=7
            make_run(16.0f, 135.0f, 200.0f, 22.0f, 0u, slen, 13u, 0u), // over a=254/255 quad
            make_run(8.0f,  28.0f,  16.0f, 18.0f, 0u, 1u,   13u, 0u), // straddles TL rounded corner
        };
        (void)ui_gpu_render(dg, dqs, 5u, NULL, 0u, drs, 7u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool drd = (ui_gpu_read_pixels(dg, px, nbytes) == nbytes);
        uint32_t tr_lit = 0u, tr_ch = 0u, op_rb = 0u, hv_rb = 0u, vb_ch = 0u, k7_ch = 0u, n254_ch = 0u, cn_ch = 0u;
        bool op_a255 = false, hv_a255 = false;
        count_chroma_bgra(px, W, H, 8u, 2u, 228u, 24u, 0u, 0u, 0u, &tr_lit, &tr_ch, NULL, NULL);
        count_chroma_bgra(px, W, H, 28u, 32u, 212u, 54u, 24u, 24u, 24u, NULL, NULL, &op_rb, &op_a255);
        count_chroma_bgra(px, W, H, 28u, 56u, 212u, 78u, 24u, 24u, 24u, NULL, NULL, &hv_rb, &hv_a255);
        count_chroma_bgra(px, W, H, 28u, 80u, 212u, 102u, 0u, 0u, 0u, NULL, &vb_ch, NULL, NULL);
        count_chroma_bgra(px, W, H, 28u, 104u, 212u, 126u, 24u, 24u, 24u, NULL, &k7_ch, NULL, NULL);
        count_chroma_bgra(px, W, H, 16u, 135u, 216u, 157u, 24u, 24u, 24u, NULL, &n254_ch, NULL, NULL);
        count_chroma_bgra(px, W, H, 8u, 28u, 24u, 46u, 0u, 0u, 0u, NULL, &cn_ch, NULL, NULL);

        bool bb_ok = true;
#ifdef UI_WIN_TEST
        bb_ok = (ui_gpu_test_read_backbuffer(dg, bb, nbytes) == nbytes);
        for (size_t i = 0u; bb_ok && i < nbytes; i += 4u) {
            uint8_t a = bb[i + 3u];
            if (bb[i + 0u] > a || bb[i + 1u] > a || bb[i + 2u] > a) bb_ok = false;
        }
        // Opaque ClearType region must pass through dcomp_fs bit-exact with a == 255.
        for (uint32_t y = 32u; bb_ok && y < 54u; y++) {
            for (uint32_t x = 28u; x < 212u; x++) {
                const uint8_t *sp = px_at(px, W, x, y);
                const uint8_t *bp = px_at(bb, W, x, y);
                if (bp[3] != 255u || memcmp(sp, bp, 4u) != 0) { bb_ok = false; break; }
            }
        }
        uint32_t bb_tr_ch = 0u;
        count_chroma_bgra(bb, W, H, 8u, 2u, 228u, 24u, 0u, 0u, 0u, NULL, &bb_tr_ch, NULL, NULL);
        bb_ok = bb_ok && (bb_tr_ch == 0u);
#endif
        // Frame C: 4096 opaque quads (no occluders) + 70 runs on DComp: last_hit_k keeps run 69 ClearType
        // in O(1) instead of exhausting the 262144-probe budget (70 * 4096 = 286720).
        bool dc_4k_ok = false;
        QuadInst *dq4k = calloc(4096u, sizeof(QuadInst));
        if (dq4k) {
            dq4k[0] = make_quad(0.0f, 0.0f, (float)W, (float)H, 24u, 24u, 24u, 0.0f);
            for (uint32_t i = 1u; i < 4096u; i++) {
                dq4k[i] = make_quad(220.0f, 140.0f, 8.0f, 8.0f, 24u, 24u, 24u, 0.0f);
            }
            TextRun dr70[70];
            for (uint32_t i = 0u; i < 69u; i++) {
                dr70[i] = make_run(8.0f, 120.0f, 20.0f, 20.0f, 0u, 1u, 13u, 0u);
            }
            dr70[69] = make_run(8.0f, 60.0f, 200.0f, 22.0f, 0u, slen, 13u, 0u);
            (void)ui_gpu_render(dg, dq4k, 4096u, NULL, 0u, dr70, 70u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            uint32_t rb69 = 0u;
            bool rd4k = (ui_gpu_read_pixels(dg, px, nbytes) == nbytes);
            count_chroma_bgra(px, W, H, 8u, 60u, 208u, 82u, 24u, 24u, 24u, NULL, NULL, &rb69, NULL);
            dc_4k_ok = rd4k && rb69 > 20u;
            free(dq4k);
        }

        dcomp_ok = tr_zero && drd && tr_lit > 50u && tr_ch == 0u
                && op_rb > 20u && op_a255 && hv_rb > 20u && hv_a255
                && vb_ch == 0u && k7_ch == 0u && n254_ch == 0u && cn_ch == 0u && bb_ok && dc_4k_ok;
        errs += ui_gpu_debug_error_count(dg);
        ui_gpu_destroy(dg);
    }

    // 4. Live UI_WIN_SURFACE_HWND last_frame replay preserves ClearType and dst.a == 255.
    bool hwnd_ok = false;
    (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", "1");
    static const wchar_t k_ct_cls[] = L"BloodSmokeCtHiddenHwnd";
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = k_ct_cls;
    (void)RegisterClassW(&wc);
    HWND hw = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, k_ct_cls, L"", WS_POPUP,
                              0, 0, (int)W, (int)H, NULL, NULL, wc.hInstance, NULL);
    if (hw) {
        UiWinSurface wsurf = { .kind = UI_WIN_SURFACE_HWND, .hwnd = hw, .prefer_warp = prefer_warp };
        UiGpu *hg = ui_gpu_create(&wsurf, W, H, 1.0f);
        if (hg) {
            QuadInst qw = make_quad(0.0f, 0.0f, (float)W, (float)H, 255u, 255u, 255u, 0.0f);
            TextRun rw = make_run(8.0f, 12.0f, 220.0f, 24.0f, 0u, slen, 13u, 0u);
            rw.rgba[0] = 0u; rw.rgba[1] = 0u; rw.rgba[2] = 0u; rw.align = UI_RUN_ON_LIGHT;
            (void)ui_gpu_render(hg, &qw, 1u, NULL, 0u, &rw, 1u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
            bool r1 = (ui_gpu_read_pixels(hg, px, nbytes) == nbytes);
            memset(px2, 0, nbytes);
            bool r2 = (ui_gpu_read_pixels(hg, px2, nbytes) == nbytes);
            uint32_t h_rb = 0u;
            bool h_a255 = false;
            count_chroma_bgra(px, W, H, 8u, 12u, 228u, 36u, 255u, 255u, 255u, NULL, NULL, &h_rb, &h_a255);
            hwnd_ok = r1 && r2 && h_rb > 20u && h_a255 && (memcmp(px, px2, nbytes) == 0);
            errs += ui_gpu_debug_error_count(hg);
            ui_gpu_destroy(hg);
        }
        DestroyWindow(hw);
    }
    (void)UnregisterClassW(k_ct_cls, wc.hInstance);

    // 5. Dense 4096-quad gate: bg_opaque zero-occluder stays ClearType (cq_n == 0), 4095 disjoint
    //    occluders exhaust the 262144-probe budget and fail closed to grayscale, inline q.clip
    //    >= 1e9 / NaN origin keep occluders active, zero-width clip discards, shared clip edge
    //    is conservative, and partial occluder overlap does not suppress non-overlapping glyphs.
    bool budget_ok = false, clip_occ_ok = false;
    (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", "1");
    UiGpu *gb = ui_gpu_create(&hsurf, W, H, 1.0f);
    QuadInst *q4k = calloc(4096u, sizeof(QuadInst));
    if (gb && q4k) {
        q4k[0] = make_quad(0.0f, 0.0f, (float)W, (float)H, 255u, 255u, 255u, 0.0f);
        for (uint32_t i = 1u; i < 4096u; i++) {
            q4k[i] = make_quad(220.0f, 140.0f, 8.0f, 8.0f, 255u, 255u, 255u, 0.0f);
        }
        TextRun r70[70];
        r70[0] = make_run(8.0f, 8.0f, 200.0f, 22.0f, 0u, slen, 13u, 0u);
        r70[0].rgba[0] = 0u; r70[0].rgba[1] = 0u; r70[0].rgba[2] = 0u; r70[0].align = UI_RUN_ON_LIGHT;
        for (uint32_t i = 1u; i < 69u; i++) {
            r70[i] = make_run(8.0f, 120.0f, 20.0f, 20.0f, 0u, 1u, 13u, 0u);
            r70[i].rgba[0] = 0u; r70[i].rgba[1] = 0u; r70[i].rgba[2] = 0u;
        }
        r70[69] = make_run(8.0f, 60.0f, 200.0f, 22.0f, 0u, slen, 13u, 0u);
        r70[69].rgba[0] = 0u; r70[69].rgba[1] = 0u; r70[69].rgba[2] = 0u; r70[69].align = UI_RUN_ON_LIGHT;

        // 5a. Zero occluders on bg_opaque: 4096 opaque quads skipped -> run 0 and run 69 both ClearType.
        (void)ui_gpu_render(gb, q4k, 4096u, NULL, 0u, r70, 70u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t z_rb0 = 0u, z_rb69 = 0u;
        bool z_rd = (ui_gpu_read_pixels(gb, px, nbytes) == nbytes);
        count_chroma_bgra(px, W, H, 8u, 8u, 208u, 30u, 255u, 255u, 255u, NULL, NULL, &z_rb0, NULL);
        count_chroma_bgra(px, W, H, 8u, 60u, 208u, 82u, 255u, 255u, 255u, NULL, NULL, &z_rb69, NULL);

        // 5b. 4095 disjoint kind=7 occluders (discarded by stock shader): 64 * 4095 = 262080 probes,
        //     so run 0 stays ClearType while run 69 (after 262144 exhaustion) fails closed to grayscale.
        for (uint32_t i = 1u; i < 4096u; i++) q4k[i].kind = 7u;
        (void)ui_gpu_render(gb, q4k, 4096u, NULL, 0u, r70, 70u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t b_rb0 = 0u, b_lit69 = 0u, b_ch69 = 0u;
        bool b_rd = (ui_gpu_read_pixels(gb, px, nbytes) == nbytes);
        count_chroma_bgra(px, W, H, 8u, 8u, 208u, 30u, 255u, 255u, 255u, NULL, NULL, &b_rb0, NULL);
        count_chroma_bgra(px, W, H, 8u, 60u, 208u, 82u, 255u, 255u, 255u, &b_lit69, &b_ch69, NULL, NULL);
        budget_ok = z_rd && z_rb0 > 20u && z_rb69 > 20u && b_rd && b_rb0 > 20u && b_lit69 > 50u && b_ch69 == 0u;

        // 5c. Inline q.clip edge cases on kind=7 occluders + shared boundary + partial overlap.
        QuadInst cqs[6];
        memset(cqs, 0, sizeof(cqs));
        cqs[0] = make_quad(0.0f, 0.0f, (float)W, (float)H, 255u, 255u, 255u, 0.0f);
        // >= 1e9 extent: still drawn by clipped() -> must force grayscale.
        cqs[1] = make_quad(8.0f, 4.0f, 200.0f, 24.0f, 255u, 255u, 255u, 0.0f);
        cqs[1].kind = 7u;
        cqs[1].clip = (blood_f32x4){ 0.0f, 0.0f, 2e9f, 2e9f };
        // NaN origin with positive extent: still drawn by clipped() -> must force grayscale.
        cqs[2] = make_quad(8.0f, 34.0f, 200.0f, 24.0f, 255u, 255u, 255u, 0.0f);
        cqs[2].kind = 7u;
        cqs[2].clip = (blood_f32x4){ NAN, 0.0f, 500.0f, 500.0f };
        // Zero-width clip: discarded by clipped() -> stays ClearType.
        cqs[3] = make_quad(8.0f, 64.0f, 200.0f, 24.0f, 255u, 255u, 255u, 0.0f);
        cqs[3].kind = 7u;
        cqs[3].clip = (blood_f32x4){ 0.0f, 0.0f, 0.0f, 100.0f };
        // Inclusive shared edge at y = 108 (occluder clipped to y=94..108, every glyph straddles 108).
        cqs[4] = make_quad(8.0f, 94.0f, 200.0f, 24.0f, 255u, 255u, 255u, 0.0f);
        cqs[4].kind = 7u;
        cqs[4].clip = (blood_f32x4){ 8.0f, 94.0f, 200.0f, 14.0f };
        // Partial overlap on right half of run rect (x=140..220): left "illuminate" stays ClearType.
        cqs[5] = make_quad(140.0f, 128.0f, 80.0f, 24.0f, 255u, 255u, 255u, 0.0f);
        cqs[5].kind = 7u;

        TextRun crs[5] = {
            make_run(12.0f,   5.0f, 190.0f, 22.0f, 0u, slen, 13u, 0u),
            make_run(12.0f,  35.0f, 190.0f, 22.0f, 0u, slen, 13u, 0u),
            make_run(12.0f,  65.0f, 190.0f, 22.0f, 0u, slen, 13u, 0u),
            make_run(12.0f,  96.0f, 190.0f, 24.0f, 0u, 10u,  16u, 0u),
            make_run(12.0f, 129.0f, 200.0f, 22.0f, 0u, 10u,  13u, 0u),
        };
        for (uint32_t i = 0u; i < 5u; i++) {
            crs[i].rgba[0] = 0u; crs[i].rgba[1] = 0u; crs[i].rgba[2] = 0u; crs[i].align = UI_RUN_ON_LIGHT;
        }
        crs[3].clip = (blood_f32x4){ 12.0f, 108.0f, 190.0f, 12.0f };
        (void)ui_gpu_render(gb, cqs, 6u, NULL, 0u, crs, 5u, (const uint8_t *)sample, slen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t l_big = 0u, c_big = 0u, l_nan = 0u, c_nan = 0u, rb_zw = 0u, l_tie = 0u, c_tie = 0u, rb_part = 0u;
        bool c_rd = (ui_gpu_read_pixels(gb, px, nbytes) == nbytes);
        count_chroma_bgra(px, W, H, 12u, 5u, 202u, 27u, 255u, 255u, 255u, &l_big, &c_big, NULL, NULL);
        count_chroma_bgra(px, W, H, 12u, 35u, 202u, 57u, 255u, 255u, 255u, &l_nan, &c_nan, NULL, NULL);
        count_chroma_bgra(px, W, H, 12u, 65u, 202u, 87u, 255u, 255u, 255u, NULL, NULL, &rb_zw, NULL);
        count_chroma_bgra(px, W, H, 12u, 108u, 202u, 120u, 255u, 255u, 255u, &l_tie, &c_tie, NULL, NULL);
        count_chroma_bgra(px, W, H, 12u, 129u, 120u, 151u, 255u, 255u, 255u, NULL, NULL, &rb_part, NULL);
        clip_occ_ok = c_rd && l_big > 50u && c_big == 0u && l_nan > 50u && c_nan == 0u
                   && rb_zw > 20u && l_tie > 20u && c_tie == 0u && rb_part > 15u;

        errs += ui_gpu_debug_error_count(gb);
    }
    free(q4k);
    ui_gpu_destroy(gb);

    // Restore environment and test override.
#ifdef UI_WIN_TEST
    ui_gpu_test_set_cleartype_params(false, false, false, 1800u, 0.5f, 1.0f, false);
#endif
    (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", had_env ? prev_env : NULL);
    ui_gpu_refresh_cleartype();

    free(bb);
    free(px2);
    free(px);
    bool ok = headless_off_ok && rgb_ok && bgr_ok && gamma_ok && ec_ok && ctl_ok && dw_ok
           && icon_ok && frac_ok && ov_ok && iso_ok && tdr_ok && env0_ok && os_off_ok
           && dcomp_ok && hwnd_ok && budget_ok && clip_occ_ok && (errs == 0uLL);
    printf("smoke_win[cleartype,%s]: hl_off=%d rgb=%d bgr=%d gamma=%d ec=%d ctl=%d dw=%d icon=%d frac=%d ov=%d iso=%d tdr=%d env0=%d os_off=%d dcomp=%d(skip=%d) hwnd=%d budget=%d clip_occ=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW", headless_off_ok, rgb_ok, bgr_ok, gamma_ok, ec_ok, ctl_ok, dw_ok,
           icon_ok, frac_ok, ov_ok, iso_ok, tdr_ok, env0_ok, os_off_ok, dcomp_ok, dcomp_skip, hwnd_ok,
           budget_ok, clip_occ_ok, (unsigned long long)errs, ok ? "ok" : "FAILED");
    return ok;
}

static bool test_cleartype_shader_reload(bool prefer_warp) {
    char prev_env[32] = { 0 };
    DWORD prev_n = GetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", prev_env, (DWORD)sizeof(prev_env));
    bool had_env = (prev_n > 0u && prev_n < sizeof(prev_env));
    (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", "1");

    size_t base_len = 0u;
    char *base = read_base_hlsl(&base_len);
    const uint32_t W = 160u, H = 48u;
    const size_t nbytes = (size_t)W * (size_t)H * 4u;
    uint8_t *px = calloc(1u, nbytes);
    UiWinSurface surf = { .kind = UI_WIN_SURFACE_HEADLESS, .prefer_warp = prefer_warp };
    UiGpu *g = (base && px) ? ui_gpu_create(&surf, W, H, 1.0f) : NULL;
    bool pair_ok = false, quad_keeps_ct = false, glyph_only_off = false, full_keeps_ct = false;
    uint64_t errs = 0uLL;
    bool is_warp = prefer_warp;

    if (g) {
        is_warp = ui_gpu_is_warp(g);
        char msg[256] = { 0 };
        static const char word[] = "illuminate";
        const uint32_t wlen = (uint32_t)(sizeof(word) - 1u);
        QuadInst qw = make_quad(0.0f, 0.0f, (float)W, (float)H, 255u, 255u, 255u, 0.0f);
        TextRun rw = make_run(8.0f, 10.0f, 144.0f, 24.0f, 0u, wlen, 13u, 0u);
        rw.rgba[0] = 0u; rw.rgba[1] = 0u; rw.rgba[2] = 0u; rw.align = UI_RUN_ON_LIGHT;

        // 1. Unpaired glyph_ct_fs without glyph_ct_vs is rejected.
        static const char ct_ps_only[] =
            "struct O { float4 c : SV_Target0; float4 m : SV_Target1; };\n"
            "O glyph_ct_fs(float4 p : SV_Position) { O o; o.c = 0; o.m = 1; return o; }\n";
        uint32_t st = ui_gpu_reload_shaders_async(g, (const uint8_t *)ct_ps_only, sizeof(ct_ps_only) - 1u)
            ? wait_shader_reload(g, NULL, NULL, msg, sizeof(msg)) : 0u;
        pair_ok = (st == 3u && strstr(msg, "glyph_ct_vs") != NULL);

        // 2. Partial quad-only override keeps ClearType ON (embedded SM 6.0 glyph_ct_pso).
        static const char quad_white[] =
            "float4 quad_vs(uint vid : SV_VertexID) : SV_Position {\n"
            "    float2 o = float2((float)((0x1Au >> vid) & 1u), (float)((0x34u >> vid) & 1u));\n"
            "    return float4(o.x * 2.0 - 1.0, 1.0 - o.y * 2.0, 0.0, 1.0);\n"
            "}\n"
            "float4 quad_fs(float4 p : SV_Position) : SV_Target0 { return float4(1.0, 1.0, 1.0, 1.0); }\n";
        st = ui_gpu_reload_shaders_async(g, (const uint8_t *)quad_white, sizeof(quad_white) - 1u)
            ? wait_shader_reload(g, NULL, NULL, msg, sizeof(msg)) : 0u;
        (void)ui_gpu_render(g, &qw, 1u, NULL, 0u, &rw, 1u, (const uint8_t *)word, wlen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t rb = 0u;
        bool rd = (ui_gpu_read_pixels(g, px, nbytes) == nbytes);
        count_chroma_bgra(px, W, H, 8u, 10u, 152u, 34u, 255u, 255u, 255u, NULL, NULL, &rb, NULL);
        quad_keeps_ct = (st == 2u && rd && rb > 15u);

        // 3. glyph_vs + glyph_fs override WITHOUT glyph_ct_* disables ClearType (including replay).
        static const char glyph_green[] =
            "float4 glyph_vs(uint vid : SV_VertexID) : SV_Position {\n"
            "    float2 o = float2((float)((0x1Au >> vid) & 1u), (float)((0x34u >> vid) & 1u));\n"
            "    return float4(o.x * 2.0 - 1.0, 1.0 - o.y * 2.0, 0.0, 1.0);\n"
            "}\n"
            "float4 glyph_fs(float4 p : SV_Position) : SV_Target0 { return float4(0.0, 1.0, 0.0, 1.0); }\n";
        st = ui_gpu_reload_shaders_async(g, (const uint8_t *)glyph_green, sizeof(glyph_green) - 1u)
            ? wait_shader_reload(g, NULL, NULL, msg, sizeof(msg)) : 0u;
        bool rep = (ui_gpu_read_pixels(g, px, nbytes) == nbytes)
                && px_at(px, W, 80u, 24u)[1] > 250u && px_at(px, W, 80u, 24u)[2] < 5u;
        (void)ui_gpu_render(g, &qw, 1u, NULL, 0u, &rw, 1u, (const uint8_t *)word, wlen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        bool fr = (ui_gpu_read_pixels(g, px, nbytes) == nbytes)
               && px_at(px, W, 80u, 24u)[1] > 250u && px_at(px, W, 80u, 24u)[2] < 5u;
        glyph_only_off = (st == 2u && rep && fr);

        // 4. Full shaders.hlsl (with glyph_ct_vs + glyph_ct_fs) compiles SM 5.1 dual-source PSO and keeps CT ON.
        st = ui_gpu_reload_shaders_async(g, (const uint8_t *)base, (uint64_t)base_len)
            ? wait_shader_reload(g, NULL, NULL, msg, sizeof(msg)) : 0u;
        (void)ui_gpu_render(g, &qw, 1u, NULL, 0u, &rw, 1u, (const uint8_t *)word, wlen, NULL, 0u, NULL, 0u, NULL, 0u, 0.0f, 0u);
        uint32_t rb_full = 0u;
        bool rd_full = (ui_gpu_read_pixels(g, px, nbytes) == nbytes);
        count_chroma_bgra(px, W, H, 8u, 10u, 152u, 34u, 255u, 255u, 255u, NULL, NULL, &rb_full, NULL);
        full_keeps_ct = (st == 2u && rd_full && rb_full > 15u);

        errs = ui_gpu_debug_error_count(g);
        ui_gpu_destroy(g);
    }
    free(px);
    free(base);
    (void)SetEnvironmentVariableA("BLOOD_UI_CLEARTYPE", had_env ? prev_env : NULL);
    ui_gpu_refresh_cleartype();

    bool ok = pair_ok && quad_keeps_ct && glyph_only_off && full_keeps_ct && (errs == 0uLL);
    printf("smoke_win[cleartype_reload,%s]: pair=%d quad_ct=%d glyph_off=%d full_ct=%d d3d12_errs=%llu -> %s\n",
           is_warp ? "WARP" : "HW", pair_ok, quad_keeps_ct, glyph_only_off, full_keeps_ct,
           (unsigned long long)errs, ok ? "ok" : "FAILED");
    return ok;
}

int main(int argc, char **argv) {
    bool headless_render = false;
    bool run_warp = true;
    bool run_hw = true;
    bool enable_debug = false;
    const char *png_path = NULL;
    uint32_t frames = 60u;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--headless-render") == 0) {
            headless_render = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                png_path = argv[++i];
            }
        } else if (strcmp(argv[i], "--warp") == 0) {
            run_warp = true; run_hw = false;
        } else if (strcmp(argv[i], "--hw") == 0) {
            run_hw = true; run_warp = false;
        } else if (strcmp(argv[i], "--both") == 0) {
            run_hw = true; run_warp = true;
        } else if (strcmp(argv[i], "--debug") == 0) {
            enable_debug = true;
        } else if (strcmp(argv[i], "--png") == 0 && i + 1 < argc) {
            png_path = argv[++i];
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = (uint32_t)strtoul(argv[++i], NULL, 10);
            if (frames == 0u) frames = 1u;
        }
    }
    if (!headless_render) {
        fprintf(stderr, "usage: smoke_win --headless-render [out.png] [--warp|--hw|--both] [--debug] [--frames N]\n");
        return 2;
    }
    if (enable_debug) {
        (void)SetEnvironmentVariableA("BLOOD_UI_D3D12_DEBUG", "1");
    }

    (void)CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool all_ok = true;
    if (run_warp) {
        all_ok = test_odd_width_257x193(true) && all_ok;
        all_ok = test_text_shift_and_multiframe(true, png_path, frames) && all_ok;
        all_ok = test_unicode_png_path(true) && all_ok;
        all_ok = test_two_window_shared_recovery(true) && all_ok;
        all_ok = test_tdr_image_retention(true) && all_ok;
#ifdef UI_WIN_TEST
        all_ok = test_tdr_backoff() && all_ok;
        all_ok = test_signal_fail_no_hang() && all_ok;
#endif
        all_ok = test_zero_handle_leaks(true) && all_ok;
        all_ok = test_dcomp_resize_zero_handle_leaks(true) && all_ok;
        all_ok = test_live_readback_dcomp_alpha_and_png(true) && all_ok;
        all_ok = test_fractional_dpi_snap_and_mica_sidebar(true) && all_ok;
        all_ok = test_cleartype_render(true) && all_ok;
    }
    if (run_hw) {
        all_ok = test_odd_width_257x193(false) && all_ok;
        all_ok = test_text_shift_and_multiframe(false, run_warp ? NULL : png_path, frames) && all_ok;
        all_ok = test_unicode_png_path(false) && all_ok;
        all_ok = test_two_window_shared_recovery(false) && all_ok;
        all_ok = test_tdr_image_retention(false) && all_ok;
        all_ok = test_zero_handle_leaks(false) && all_ok;
        all_ok = test_dcomp_resize_zero_handle_leaks(false) && all_ok;
        all_ok = test_live_readback_dcomp_alpha_and_png(false) && all_ok;
        all_ok = test_fractional_dpi_snap_and_mica_sidebar(false) && all_ok;
        all_ok = test_cleartype_render(false) && all_ok;
    }
    all_ok = test_text_opsz_offsets_and_growth() && all_ok;
    all_ok = test_cleartype_atlas_and_union_bounds() && all_ok;
    // Run shader reload last so the first call proves normal startup/render/DComp never loaded
    // d3dcompiler_47.dll.
    bool checked_lazy = false;
    if (run_warp) {
        all_ok = test_shader_reload(true, !checked_lazy) && all_ok;
        checked_lazy = true;
        all_ok = test_cleartype_shader_reload(true) && all_ok;
    }
    if (run_hw) {
        all_ok = test_shader_reload(false, !checked_lazy) && all_ok;
        all_ok = test_cleartype_shader_reload(false) && all_ok;
    }
    CoUninitialize();
    printf("smoke_win: overall -> %s\n", all_ok ? "ok" : "FAILED");
    return all_ok ? 0 : 1;
}