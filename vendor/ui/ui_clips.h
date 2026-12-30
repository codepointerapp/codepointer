// The frame's clip table, the same on both GPU hosts (mac/metal_mac.m, linux/wgpu_linux.c).
// FrameBuffers.clips (blood_ui_present_frame's clips) fill clip-buffer slots 0..fb_cn, and each
// StrokeInst.meta[0] / TriInst.meta[0] names one of them or UI_NO_CLIP. The host appends the clips
// it shapes TextRuns and IconRuns with from fb_cn on, so neither overwrites the other.
#ifndef UI_CLIPS_H
#define UI_CLIPS_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "mac/ui_types.h"

#ifndef UI_NO_CLIP
#define UI_NO_CLIP 0xFFFFFFFFu
#endif
// StrokeInst.meta[2] bit: the stroke draws on the modal overlay layer (ui.canvas.STROKE_OVERLAY).
#define UI_STROKE_OVERLAY 4u
// QuadInst.flags / ImageInst.flags bit 2: modal overlay layer (matches ui.engine.QUAD_OVERLAY).
#ifndef UI_FLAG_OVERLAY
#define UI_FLAG_OVERLAY 4u
#endif
// QuadInst.flags / ImageInst.flags bit 5: bits 16..31 select FrameBuffers.clips[slot].
#ifndef UI_FLAG_CLIP_INDEX
#define UI_FLAG_CLIP_INDEX 32u
#endif
// Bits 8..15: ascending 8-bit draw band (0..=255), honored independently on base and overlay layers
// and ignored by all GPU shaders (matches *_DRAW_BAND_* / MAX_DRAW_BAND in pkg/ui/gpu/abi.blood).
#ifndef UI_FLAG_DRAW_BAND_SHIFT
#define UI_FLAG_DRAW_BAND_SHIFT 8u
#endif
#ifndef UI_FLAG_DRAW_BAND_MASK
#define UI_FLAG_DRAW_BAND_MASK 0xFF00u
#endif
#ifndef UI_MAX_DRAW_BAND
#define UI_MAX_DRAW_BAND 255u
#endif
// TriInst.meta[1] and StrokeInst.meta[2] bits 8..15: ascending 8-bit draw band (0..=255).
#ifndef UI_TRI_BAND_SHIFT
#define UI_TRI_BAND_SHIFT 8u
#endif
#ifndef UI_TRI_BAND_MASK
#define UI_TRI_BAND_MASK 0xFF00u
#endif
#ifndef UI_STROKE_BAND_SHIFT
#define UI_STROKE_BAND_SHIFT 8u
#endif
#ifndef UI_STROKE_BAND_MASK
#define UI_STROKE_BAND_MASK 0xFF00u
#endif
// Legacy overlay-band macro names kept for existing callers and parity checks.
#ifndef UI_FLAG_OVERLAY_BAND_SHIFT
#define UI_FLAG_OVERLAY_BAND_SHIFT 8u
#endif
#ifndef UI_FLAG_OVERLAY_BAND_MASK
#define UI_FLAG_OVERLAY_BAND_MASK 0xFF00u
#endif
#ifndef UI_MAX_OVERLAY_BAND
#define UI_MAX_OVERLAY_BAND 255u
#endif
// TextRun.align bit 2: optically center single-line text on cap height (matches ui.RUN_TRIM_CAP).
#ifndef UI_RUN_TRIM_CAP
#define UI_RUN_TRIM_CAP 0x04u
#endif
// TextRun.align bit 3: the low byte of clip lane 1 is the band; upper bits carry text style. Paired
// with UI_RUN_CLIP_INDEX; lane 0 holds a slot in 0..fb_cn or UI_NO_CLIP when unclipped.
#ifndef UI_RUN_BANDED
#define UI_RUN_BANDED 0x08u
#endif
// TextRun.align / IconRun.kind bit 6: lane 0 of clip holds a bit-copied uint32_t slot in 0..fb_cn.
#ifndef UI_RUN_CLIP_INDEX
#define UI_RUN_CLIP_INDEX 0x40u
#endif
#ifndef UI_ICON_CLIP_INDEX
#define UI_ICON_CLIP_INDEX 0x40u
#endif
// IconRun kind/weight masks and split 8-bit draw band (low nibble in kind[2..5], high in weight[4..7]).
#ifndef UI_ICON_KIND_MASK
#define UI_ICON_KIND_MASK 0x03u
#endif
#ifndef UI_ICON_BAND_LO_SHIFT
#define UI_ICON_BAND_LO_SHIFT 2u
#endif
#ifndef UI_ICON_BAND_LO_MASK
#define UI_ICON_BAND_LO_MASK 0x3Cu
#endif
#ifndef UI_ICON_WEIGHT_MASK
#define UI_ICON_WEIGHT_MASK 0x07u
#endif
#ifndef UI_ICON_BAND_HI_MASK
#define UI_ICON_BAND_HI_MASK 0xF0u
#endif
// 256-bit occupancy mask covering draw bands 0..=255.
#ifndef UI_BAND_MASK_WORDS
#define UI_BAND_MASK_WORDS 8u
#endif

// The clip-table ceiling, the same fact as `MAX_CLIPS` in pkg/ui/gpu/abi.blood and the three hosts
// (a `_Static_assert` in each host keeps them equal). A frame may carry this many distinct clips;
// one that names a slot past its `fb_cn` (or past this cap) is dropped by the host.
#define UI_CLIP_CAP 16384u

// Whether `cix` names one of the frame's clips (or none at all). A slot at or past `fb_cn` would
// read a shaped text or icon clip, and one past the table would read out of bounds: either falls
// closed — the host drops the instance — and never draws it across the whole window.
static inline bool clip_ok(uint32_t cix, uint32_t fb_cn) {
    return cix == UI_NO_CLIP || cix < fb_cn;
}

static inline bool inst_clip_ok(uint32_t flags, uint32_t fb_cn) {
    return (flags & UI_FLAG_CLIP_INDEX) == 0u || (flags >> 16u) < fb_cn;
}

static inline uint32_t ui_draw_band(uint32_t flags) {
    return (flags >> UI_FLAG_DRAW_BAND_SHIFT) & UI_MAX_DRAW_BAND;
}

static inline uint32_t ui_run_band(const TextRun *tr) {
    if (!tr || (tr->align & (UI_RUN_BANDED | UI_RUN_CLIP_INDEX)) != (UI_RUN_BANDED | UI_RUN_CLIP_INDEX)) {
        return 0u;
    }
    uint32_t lane1 = 0u;
    memcpy(&lane1, (const uint8_t *)&tr->clip + sizeof(uint32_t), sizeof(lane1));
    return lane1 & UI_MAX_DRAW_BAND;
}

// Indexed, banded text uses lane 2 for presentation scale. A zero lane is identity.
static inline float ui_run_scale(const TextRun *tr) {
    if ((tr->align & (UI_RUN_BANDED | UI_RUN_CLIP_INDEX)) != (UI_RUN_BANDED | UI_RUN_CLIP_INDEX)) return 1.0f;
    float scale;
    memcpy(&scale, (const uint8_t *)&tr->clip + 2 * sizeof(float), sizeof(scale));
    return isfinite(scale) && scale > 0.0f ? scale : 1.0f;
}

// Indexed, banded text uses lane 3 for total vertical presentation scale; zero inherits scale_x.
static inline float ui_run_scale_y(const TextRun *tr, float scale_x) {
    if ((tr->align & (UI_RUN_BANDED | UI_RUN_CLIP_INDEX)) != (UI_RUN_BANDED | UI_RUN_CLIP_INDEX)) return scale_x;
    float scale_y;
    memcpy(&scale_y, (const uint8_t *)&tr->clip + 3 * sizeof(float), sizeof(scale_y));
    return isfinite(scale_y) && scale_y > 0.0f ? scale_y : scale_x;
}

// Decodes Font.run_style's baseline pitch (1/16 pt, bits 19..30) and untrimmed flag (bit 31)
// from indexed, banded TextRun clip lane 1 (matches pkg/ui/slab/slab.blood and host/text.blood).
static inline float ui_run_line_pitch(const TextRun *tr, bool *out_untrimmed) {
    if (out_untrimmed) *out_untrimmed = false;
    if (!tr || (tr->align & (UI_RUN_BANDED | UI_RUN_CLIP_INDEX)) !=
        (UI_RUN_BANDED | UI_RUN_CLIP_INDEX)) {
        return 0.0f;
    }
    uint32_t lane1 = 0u;
    memcpy(&lane1, (const uint8_t *)&tr->clip + sizeof(uint32_t), sizeof(lane1));
    uint32_t pitch_16 = (lane1 >> 19u) & 0xFFFu;
    if (pitch_16 == 0u) return 0.0f;
    if (out_untrimmed) *out_untrimmed = (lane1 & 0x80000000u) != 0u;
    return (float)pitch_16 / 16.0f;
}

// Matches ui.line_inset in pkg/ui/style.blood: extra leading follows the ascent ratio;
// contracting a line reverses the split.
static inline float ui_line_inset(float pitch, float natural, float baseline) {
    if (!(natural > 0.0f) || !isfinite(natural) || !isfinite(pitch) || !isfinite(baseline)) {
        return 0.0f;
    }
    float ratio = baseline / natural;
    float extra = pitch - natural;
    return extra * (extra >= 0.0f ? ratio : (1.0f - ratio));
}

// Matches ui_text_font_metrics and FontMetrics.{line_h,base} (pkg/ui/text/metrics.blood).
static inline void ui_norm_line_metrics(
    float asc, float desc, float line, float *nat_px, float *nat_base
) {
    float d = desc > 0.0f ? desc : 0.0f;
    float sum = asc + d;
    float l = line > sum ? line : sum;
    *nat_px = l;
    *nat_base = (l + asc - d) * 0.5f;
}

// Single-line baseline in device pixels for trim-cap, untrimmed explicit pitch, or centered box.
static inline float ui_single_line_baseline(
    const TextRun *tr, float sc, float asc, float desc, float line, float cap_px
) {
    float top = tr->rect[1] * sc, h = tr->rect[3] * sc;
    if ((tr->align & UI_RUN_TRIM_CAP) != 0u && cap_px > 0.0f) return top + (h + cap_px) * 0.5f;
    bool untrimmed = false;
    float pitch_pt = ui_run_line_pitch(tr, &untrimmed);
    if (untrimmed) {
        float nat_px = 0.0f, nat_base = 0.0f;
        ui_norm_line_metrics(asc, desc, line, &nat_px, &nat_base);
        if (nat_px > 0.0f && isfinite(nat_px)) {
            float pitch_px = pitch_pt * sc;
            float line_y = top + (h - pitch_px) * 0.5f
                + ui_line_inset(pitch_px, nat_px, nat_base);
            return line_y + nat_base;
        }
    }
    return top + (h + asc - desc) * 0.5f;
}
// Unions the run's screen-space vertical box [*box_y, *box_y + *box_h] with a natural-space span
// [ly0, ly1] (scaled by zoom_y, shifted by shift_y), writes back the finite positive unclipped
// union, intersects with the parent clip, and reports whether the resulting height exceeds 0.5 pt.
static inline bool ui_apply_run_vspan(
    float *box_y, float *box_h, double ly0, double ly1, bool have_span,
    float zoom_y, float shift_y, bool has_clip, float parent_y, float parent_h,
    float *out_cy, float *out_ch
) {
    double uy0 = (double)*box_y;
    double uy1 = uy0 + (double)*box_h;
    if (have_span) {
        double sy0 = ly0 * (double)zoom_y + (double)shift_y;
        double sy1 = ly1 * (double)zoom_y + (double)shift_y;
        if (isfinite(sy0) && isfinite(sy1) && sy1 >= sy0) {
            uy0 = fmin(uy0, sy0);
            uy1 = fmax(uy1, sy1);
            float ny = (float)uy0, nh = (float)(uy1 - uy0);
            if (isfinite(ny) && isfinite(nh) && nh > 0.0f) {
                *box_y = ny;
                *box_h = nh;
            }
        }
    }
    if (has_clip) {
        double py0 = (double)parent_y;
        double py1 = fmin(py0 + (double)parent_h, (double)(parent_y + parent_h));
        uy0 = fmax(uy0, py0);
        uy1 = fmin(uy1, py1);
    }
    float cy = (float)uy0;
    float ch = (float)fmax(0.0, uy1 - (double)cy);
    if (has_clip && ch > 0.0f && cy + ch > parent_y + parent_h) ch = nextafterf(ch, 0.0f);
    *out_cy = cy;
    *out_ch = ch;
    return isfinite(cy) && isfinite(ch) && ch > 0.5f;
}

// Horizontal offset for TextRun.align bits 0..1 (0 left, 1 center, 2 right) when line_w < box_w.
static inline float ui_align_offset(uint8_t align, float box_w, float line_w) {
    uint8_t al = align & 0x03u;
    if (!isfinite(box_w) || !isfinite(line_w)) return 0.0f;
    float w = line_w > 0.0f ? line_w : 0.0f;
    if (!(w < box_w)) return 0.0f;
    if (al == 1u) return (box_w - w) * 0.5f;
    if (al == 2u) return box_w - w;
    return 0.0f;
}

// Shape in natural coordinates, then scale the glyph instances. Clip boxes stay in screen space.
static inline TextRun ui_natural_run_xy(const TextRun *tr, float scale_x, float scale_y) {
    TextRun run = *tr;
    run.rect[0] /= scale_x;
    run.rect[1] /= scale_y;
    run.rect[2] /= scale_x;
    run.rect[3] /= scale_y;
    return run;
}


static inline uint32_t ui_icon_band(const IconRun *ic) {
    if (!ic) return 0u;
    return (uint32_t)(ic->weight & UI_ICON_BAND_HI_MASK)
        | (((uint32_t)(ic->kind & UI_ICON_BAND_LO_MASK)) >> UI_ICON_BAND_LO_SHIFT);
}

static inline uint32_t ui_tri_band(const TriInst *t) {
    return t ? ((t->meta[1] >> UI_TRI_BAND_SHIFT) & UI_MAX_DRAW_BAND) : 0u;
}

static inline uint32_t ui_stroke_band(const StrokeInst *s) {
    return s ? ((s->meta[2] >> UI_STROKE_BAND_SHIFT) & UI_MAX_DRAW_BAND) : 0u;
}

static inline void ui_band_mask_set(uint32_t mask[8], uint32_t b) {
    if (mask && b <= UI_MAX_DRAW_BAND) mask[b >> 5u] |= (1u << (b & 31u));
}

static inline bool ui_band_mask_has(const uint32_t mask[8], uint32_t b) {
    return mask != NULL && b <= UI_MAX_DRAW_BAND && (mask[b >> 5u] & (1u << (b & 31u))) != 0u;
}

static inline void ui_band_mask_or(uint32_t dst[8], const uint32_t src[8]) {
    if (!dst || !src) return;
    for (uint32_t i = 0u; i < UI_BAND_MASK_WORDS; i++) dst[i] |= src[i];
}

// Returns the lowest set band >= `from` in 0..=255, or 256u if none remain.
static inline uint32_t ui_band_mask_next(const uint32_t mask[8], uint32_t from) {
    if (!mask || from > UI_MAX_DRAW_BAND) return 256u;
    uint32_t w = from >> 5u;
    uint32_t bits = mask[w] & (~0u << (from & 31u));
    while (bits == 0u) {
        w++;
        if (w >= UI_BAND_MASK_WORDS) return 256u;
        bits = mask[w];
    }
#if defined(__clang__) || defined(__GNUC__)
    return (w << 5u) + (uint32_t)__builtin_ctz((unsigned int)bits);
#else
    uint32_t bit = 0u;
    if ((bits & 0xFFFFu) == 0u) { bit += 16u; bits >>= 16u; }
    if ((bits & 0xFFu) == 0u) { bit += 8u; bits >>= 8u; }
    if ((bits & 0xFu) == 0u) { bit += 4u; bits >>= 4u; }
    if ((bits & 0x3u) == 0u) { bit += 2u; bits >>= 2u; }
    if ((bits & 0x1u) == 0u) { bit += 1u; }
    return (w << 5u) + bit;
#endif
}

// Partitions src[0..src_count) into base instances followed by overlay instances, dropping invalid
// clip slots and stopping at dst_cap (preserving the same prefix when truncated). Zero heap
// allocations and zero reads from dst; base and overlay bands are tracked and stable-sorted
// independently, keeping an O(n) single-pass fast path whenever bands are already non-decreasing.
#define UI_DEFINE_PARTITION_BANDED(fn_name, elem_t, is_ov_expr, clip_ok_expr, band_expr)            \
static inline void fn_name(                                                                         \
    const elem_t *src, uint64_t src_count, uint32_t fb_cn,                                          \
    elem_t *dst, uint32_t dst_cap,                                                                  \
    uint32_t *out_base, uint32_t *out_base_max_band, uint32_t *base_mask,                           \
    uint32_t *out_ov, uint32_t *out_ov_max_band, uint32_t *ov_mask                                  \
) {                                                                                                 \
    if (base_mask) {                                                                                \
        for (uint32_t wi = 0u; wi < UI_BAND_MASK_WORDS; wi++) base_mask[wi] = 0u;                   \
    }                                                                                               \
    if (ov_mask) {                                                                                  \
        for (uint32_t wi = 0u; wi < UI_BAND_MASK_WORDS; wi++) ov_mask[wi] = 0u;                     \
    }                                                                                               \
    uint32_t base_n = 0u, base_max = 0u, ov_n = 0u, ov_max = 0u;                                    \
    if (src && dst && src_count > 0uLL && dst_cap > 0u) {                                           \
        {                                                                                           \
            uint32_t counts[UI_MAX_DRAW_BAND + 1u];                                                 \
            bool counts_init = false;                                                               \
            bool sorted = true;                                                                     \
            uint32_t prev_b = 0u;                                                                   \
            uint64_t scan_end = 0uLL;                                                               \
            for (uint64_t i = 0uLL; i < src_count && base_n < dst_cap; i++) {                       \
                const elem_t *it = &src[i];                                                         \
                if ((is_ov_expr) || !(clip_ok_expr)) continue;                                      \
                uint32_t b = (band_expr);                                                           \
                if (b != 0u && !counts_init) {                                                      \
                    for (uint32_t k = 0u; k <= UI_MAX_DRAW_BAND; k++) counts[k] = 0u;               \
                    counts[0u] = base_n;                                                            \
                    counts_init = true;                                                             \
                }                                                                                   \
                if (counts_init) counts[b]++;                                                       \
                if (base_mask) ui_band_mask_set(base_mask, b);                                      \
                if (b > base_max) base_max = b;                                                     \
                if (b < prev_b) sorted = false;                                                     \
                prev_b = b;                                                                         \
                dst[base_n++] = *it;                                                                \
                scan_end = i + 1uLL;                                                                \
            }                                                                                       \
            if (!sorted && counts_init) {                                                           \
                uint32_t off[UI_MAX_DRAW_BAND + 1u];                                                \
                uint32_t acc = 0u;                                                                  \
                for (uint32_t k = 0u; k <= base_max; k++) {                                         \
                    off[k] = acc;                                                                   \
                    acc += counts[k];                                                               \
                }                                                                                   \
                for (uint64_t i = 0uLL; i < scan_end; i++) {                                        \
                    const elem_t *it = &src[i];                                                     \
                    if ((is_ov_expr) || !(clip_ok_expr)) continue;                                  \
                    dst[off[(band_expr)]++] = *it;                                                  \
                }                                                                                   \
            }                                                                                       \
        }                                                                                           \
        uint32_t ov_cap = dst_cap - base_n;                                                         \
        if (ov_cap > 0u) {                                                                          \
            uint32_t counts[UI_MAX_DRAW_BAND + 1u];                                                 \
            bool counts_init = false;                                                               \
            bool sorted = true;                                                                     \
            uint32_t prev_b = 0u;                                                                   \
            uint64_t scan_end = 0uLL;                                                               \
            for (uint64_t i = 0uLL; i < src_count && ov_n < ov_cap; i++) {                          \
                const elem_t *it = &src[i];                                                         \
                if (!(is_ov_expr) || !(clip_ok_expr)) continue;                                     \
                uint32_t b = (band_expr);                                                           \
                if (b != 0u && !counts_init) {                                                      \
                    for (uint32_t k = 0u; k <= UI_MAX_DRAW_BAND; k++) counts[k] = 0u;               \
                    counts[0u] = ov_n;                                                              \
                    counts_init = true;                                                             \
                }                                                                                   \
                if (counts_init) counts[b]++;                                                       \
                if (ov_mask) ui_band_mask_set(ov_mask, b);                                          \
                if (b > ov_max) ov_max = b;                                                         \
                if (b < prev_b) sorted = false;                                                     \
                prev_b = b;                                                                         \
                dst[base_n + ov_n++] = *it;                                                         \
                scan_end = i + 1uLL;                                                                \
            }                                                                                       \
            if (!sorted && counts_init) {                                                           \
                uint32_t off[UI_MAX_DRAW_BAND + 1u];                                                \
                uint32_t acc = base_n;                                                              \
                for (uint32_t k = 0u; k <= ov_max; k++) {                                           \
                    off[k] = acc;                                                                   \
                    acc += counts[k];                                                               \
                }                                                                                   \
                for (uint64_t i = 0uLL; i < scan_end; i++) {                                        \
                    const elem_t *it = &src[i];                                                     \
                    if (!(is_ov_expr) || !(clip_ok_expr)) continue;                                 \
                    dst[off[(band_expr)]++] = *it;                                                  \
                }                                                                                   \
            }                                                                                       \
        }                                                                                           \
    }                                                                                               \
    if (out_base) *out_base = base_n;                                                               \
    if (out_base_max_band) *out_base_max_band = base_max;                                           \
    if (out_ov) *out_ov = ov_n;                                                                     \
    if (out_ov_max_band) *out_ov_max_band = ov_max;                                                 \
}

UI_DEFINE_PARTITION_BANDED(ui_partition_quads_banded, QuadInst,
    (it->flags & UI_FLAG_OVERLAY) != 0u, inst_clip_ok(it->flags, fb_cn), ui_draw_band(it->flags))
UI_DEFINE_PARTITION_BANDED(ui_partition_images_banded, ImageInst,
    (it->flags & UI_FLAG_OVERLAY) != 0u, inst_clip_ok(it->flags, fb_cn), ui_draw_band(it->flags))
UI_DEFINE_PARTITION_BANDED(ui_partition_tris_banded, TriInst,
    (it->meta[1] & UI_FLAG_OVERLAY) != 0u, clip_ok(it->meta[0], fb_cn), ui_tri_band(it))
UI_DEFINE_PARTITION_BANDED(ui_partition_strokes_banded, StrokeInst,
    (it->meta[2] & UI_STROKE_OVERLAY) != 0u, clip_ok(it->meta[0], fb_cn), ui_stroke_band(it))

#undef UI_DEFINE_PARTITION_BANDED

static inline uint32_t ui_quad_band_end(const QuadInst *quads, uint32_t start, uint32_t end, uint32_t band) {
    uint32_t i = start;
    while (i < end && ui_draw_band(quads[i].flags) == band) i++;
    return i;
}

static inline uint32_t ui_image_band_end(const ImageInst *imgs, uint32_t start, uint32_t end, uint32_t band) {
    uint32_t i = start;
    while (i < end && ui_draw_band(imgs[i].flags) == band) i++;
    return i;
}

static inline uint32_t ui_tri_band_end(const TriInst *tris, uint32_t start, uint32_t end, uint32_t band) {
    uint32_t i = start;
    while (i < end && ui_tri_band(&tris[i]) == band) i++;
    return i;
}

static inline uint32_t ui_stroke_band_end(const StrokeInst *strokes, uint32_t start, uint32_t end, uint32_t band) {
    uint32_t i = start;
    while (i < end && ui_stroke_band(&strokes[i]) == band) i++;
    return i;
}

static inline float ui_clip_corner_eff(float r, float dx, float dy) {
    if (!(r > 0.01f && r < 1e9f) || dx >= r || dy >= r) return 0.0f;
    float rx = r - dx;
    float ry = r - dy;
    if (rx * rx + ry * ry <= r * r) return 0.0f;
    float d = dx > dy ? dx : dy;
    return r > d ? (r - d) : 0.0f;
}

// Intersects a rounded ClipRect with an axis-aligned rectangle (x, y, w, h).
// Matches ui.engine.clip_rounded_to: an all-zero parent.rect means unclipped, and any disjoint,
// non-positive, or non-finite intersection collapses to {-1, -1, 0, 0} (matching
// ui.engine.empty_clip, never {0, 0, 0, 0} which shaders treat as unclipped). Inherited radii are
// computed against the clamped intersection and are intentionally NOT shrunk to its (w, h) so
// clip_coverage and rect_holds evaluate the exact parent corner arc (e.g. a 16 pt text line inside
// a 24 pt rounded card) and never expand past the parent arc.
static inline ClipRect ui_clip_intersect_aabb(ClipRect parent, float x, float y, float w, float h) {
    ClipRect out;
    out.rect = (blood_f32x4){ -1.0f, -1.0f, 0.0f, 0.0f };
    out.radii = (blood_f32x4){ 0.0f, 0.0f, 0.0f, 0.0f };
    if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || !(w > 0.0f && h > 0.0f)) {
        return out;
    }
    float px0 = parent.rect[0], py0 = parent.rect[1];
    float pw = parent.rect[2], ph = parent.rect[3];
    bool no_parent = (px0 == 0.0f && py0 == 0.0f && pw == 0.0f && ph == 0.0f);
    float ix0 = x, iy0 = y, iw = w, ih = h;
    if (!no_parent) {
        if (!isfinite(px0) || !isfinite(py0) || !isfinite(pw) || !isfinite(ph) || !(pw > 0.0f && ph > 0.0f)) {
            return out;
        }
        ix0 = px0 > x ? px0 : x;
        iy0 = py0 > y ? py0 : y;
        double pr = (double)px0 + (double)pw;
        double pb = (double)py0 + (double)ph;
        double ar = (double)x + (double)w;
        double ab = (double)y + (double)h;
        double ix1 = pr < ar ? pr : ar;
        double iy1 = pb < ab ? pb : ab;
        iw = (float)(ix1 - (double)ix0);
        ih = (float)(iy1 - (double)iy0);
        if (!isfinite(iw) || !isfinite(ih) || !(iw > 0.0f && ih > 0.0f)) return out;
    }
    out.rect = (blood_f32x4){ ix0, iy0, iw, ih };
    if (no_parent || !(iw < 1e9f && ih < 1e9f)) return out;
    float r0 = (parent.radii[0] > 0.01f && parent.radii[0] < 1e9f) ? parent.radii[0] : 0.0f;
    float r1 = (parent.radii[1] > 0.01f && parent.radii[1] < 1e9f) ? parent.radii[1] : 0.0f;
    float r2 = (parent.radii[2] > 0.01f && parent.radii[2] < 1e9f) ? parent.radii[2] : 0.0f;
    float r3 = (parent.radii[3] > 0.01f && parent.radii[3] < 1e9f) ? parent.radii[3] : 0.0f;
    float m0 = r0 > r1 ? r0 : r1;
    float m1 = r2 > r3 ? r2 : r3;
    if (!((m0 > m1 ? m0 : m1) > 0.01f)) return out;
    double px1 = (double)px0 + (double)pw;
    double py1 = (double)py0 + (double)ph;
    double bx1 = (double)ix0 + (double)iw;
    double by1 = (double)iy0 + (double)ih;
    float dl = ix0 > px0 ? (float)((double)ix0 - (double)px0) : 0.0f;
    float dt = iy0 > py0 ? (float)((double)iy0 - (double)py0) : 0.0f;
    float dr = px1 > bx1 ? (float)(px1 - bx1) : 0.0f;
    float db = py1 > by1 ? (float)(py1 - by1) : 0.0f;
    float tl = ui_clip_corner_eff(r0, dl, dt);
    float tr = ui_clip_corner_eff(r1, dr, dt);
    float br = ui_clip_corner_eff(r2, dr, db);
    float bl = ui_clip_corner_eff(r3, dl, db);
    out.radii = (blood_f32x4){ tl, tr, br, bl };
    return out;
}

static inline bool ui_clip_rect_valid(ClipRect c) {
    return c.rect[2] > 0.0f && c.rect[3] > 0.0f && c.rect[2] < 1e9f && c.rect[3] < 1e9f;
}

static inline ClipRect ui_make_run_clip(
    bool has_ref, ClipRect ref_clip, float x, float y, float w, float h
) {
    if (has_ref) return ui_clip_intersect_aabb(ref_clip, x, y, w, h);
    ClipRect out;
    out.rect = (blood_f32x4){ x, y, w, h };
    out.radii = (blood_f32x4){ 0.0f, 0.0f, 0.0f, 0.0f };
    return out;
}

static inline bool ui_run_has_fade_y(
    const TextRun *tr, bool clip_indexed, bool has_ref, ClipRect ref_clip
) {
    if (!(isfinite(tr->fade_y) && tr->fade_y > 0.0f)) return false;
    return clip_indexed ? (has_ref && ref_clip.rect[2] > 0.0f && ref_clip.rect[3] > 0.0f)
                        : (tr->clip[2] > 0.0f && tr->clip[3] > 0.0f);
}

typedef enum { UI_VCLIP_DROP = 0, UI_VCLIP_READY = 1, UI_VCLIP_COUNT = 2 } UiVclipStatus;

// Shared deferred vertical-clip state for untrimmed pitched TextRuns (text_linux.c, text_win.c).
typedef struct {
    bool defer, single_pass, have_span, has_ref, has_clip, has_fade_y;
    float sc, box_y, box_h, cx, cy, cw, ch, zoom_y, shift_y, parent_y, parent_h;
    float nat_px, pitch_px;
    double top_inset, ly0;
    ClipRect ref_clip;
} UiVclipPlan;

static inline bool ui_vclip_apply_span(UiVclipPlan *p, double ly1) {
    return ui_apply_run_vspan(&p->box_y, &p->box_h, p->ly0, ly1, p->have_span,
        p->zoom_y, p->shift_y, p->has_clip, p->parent_y, p->parent_h, &p->cy, &p->ch);
}

static inline double ui_vclip_wrap_ly1(const UiVclipPlan *p, double lines) {
    return (p->top_inset + (lines - 1.0) * (double)p->pitch_px + (double)p->nat_px) / (double)p->sc;
}

static inline bool ui_vclip_apply_count(UiVclipPlan *p, uint32_t drawn) {
    return drawn > 0u && ui_vclip_apply_span(p, ui_vclip_wrap_ly1(p, (double)drawn));
}

// Plans the vertical clip for a deferred (untrimmed, pitch_pt > 0) run. On UI_VCLIP_COUNT, the
// caller counts wrapped lines without rasterizing and calls ui_vclip_apply_count.
static inline UiVclipStatus ui_vclip_plan(
    UiVclipPlan *p, const TextRun *tr, bool wrapped, bool trim_cap,
    float pitch_pt, float asc, float desc, float line, float cap_px
) {
    float sc = p->sc;
    if (!isfinite(sc) || !(sc > 0.0f)) return UI_VCLIP_DROP;
    float nat_base = 0.0f;
    ui_norm_line_metrics(asc, desc, line, &p->nat_px, &nat_base);
    p->pitch_px = pitch_pt * sc;
    p->have_span = p->nat_px > 0.0f && isfinite(p->nat_px);
    if (!wrapped) {
        p->have_span = p->have_span && !(trim_cap && cap_px > 0.0f);
        double ly1 = 0.0;
        if (p->have_span) {
            float line_y = tr->rect[1] * sc + (tr->rect[3] * sc - p->pitch_px) * 0.5f
                + ui_line_inset(p->pitch_px, p->nat_px, nat_base);
            p->ly0 = (double)line_y / (double)sc;
            ly1 = ((double)line_y + (double)p->nat_px) / (double)sc;
        }
        return ui_vclip_apply_span(p, ly1) ? UI_VCLIP_READY : UI_VCLIP_DROP;
    }
    if (!p->have_span && !(p->ch > 0.5f)) return UI_VCLIP_DROP;
    p->top_inset = (double)(tr->rect[1] * sc)
        + (double)ui_line_inset(p->pitch_px, p->nat_px, nat_base);
    p->ly0 = p->top_inset / (double)sc;
    // (double)float * (double)float is exact, so rel_bottom matches emit_wrapped.
    double rel_bottom = (double)tr->rect[3] * (double)sc + 0.5;
    if (isfinite(rel_bottom) && isfinite(p->pitch_px) && p->pitch_px > 0.0f) {
        double ml = floor(rel_bottom / (double)p->pitch_px);
        if ((ml + 1.0) * (double)p->pitch_px <= rel_bottom) ml += 1.0;
        if (ml * (double)p->pitch_px > rel_bottom) ml -= 1.0;
        if (!(ml >= 1.0)) return UI_VCLIP_DROP;
        double ply1 = ui_vclip_wrap_ly1(p, fmin(ml, (double)UINT32_MAX));
        float uby = p->box_y, ubh = p->box_h, ucy = 0.0f, uch = 0.0f;
        bool upper_ok = ui_apply_run_vspan(&uby, &ubh, p->ly0, ply1, p->have_span,
            p->zoom_y, p->shift_y, p->has_clip, p->parent_y, p->parent_h, &ucy, &uch);
        if (p->has_clip && p->have_span && !upper_ok) return UI_VCLIP_DROP;
        // Skip the NULL pre-pass when drawn=1 is already visible and the upper bound fits < 1e9;
        // ly1 is monotone in drawn, so only bottom-overhang runs pre-count.
        if (upper_ok && p->cw < 1e9f && (p->has_fade_y ? p->parent_h : uch) < 1e9f) {
            double d1_ly1 = (p->top_inset + (double)p->nat_px) / (double)sc;
            float dby = p->box_y, dbh = p->box_h, dcy = 0.0f, dch = 0.0f;
            if (ui_apply_run_vspan(&dby, &dbh, p->ly0, d1_ly1, p->have_span,
                    p->zoom_y, p->shift_y, p->has_clip, p->parent_y, p->parent_h, &dcy, &dch)) {
                p->cy = dcy;
                p->ch = dch;
                p->single_pass = true;
                return UI_VCLIP_READY;
            }
        }
    }
    return UI_VCLIP_COUNT;
}

// Builds the run's ClipRect (stationary parent span when fading vertically) and validates it when
// vertical clipping was deferred.
static inline bool ui_vclip_make_clip(const UiVclipPlan *p, ClipRect *out) {
    float clip_y = p->has_fade_y ? p->parent_y : p->cy;
    float clip_h = p->has_fade_y ? p->parent_h : p->ch;
    *out = ui_make_run_clip(p->has_ref, p->ref_clip, p->cx, clip_y, p->cw, clip_h);
    return !p->defer || ui_clip_rect_valid(*out);
}

// Finalizes a run's ClipRect after glyph emission; false means roll back glyphs and drop the run.
static inline bool ui_vclip_finish(
    UiVclipPlan *p, bool emitted, uint32_t drawn, ClipRect *want_clip
) {
    if (p->defer && !emitted) return false;
    if (p->single_pass && drawn != 1u) {
        if (!ui_vclip_apply_count(p, drawn)) return false;
        if (!p->has_fade_y) {
            *want_clip = ui_make_run_clip(p->has_ref, p->ref_clip, p->cx, p->cy, p->cw, p->ch);
            return ui_clip_rect_valid(*want_clip);
        }
    }
    return true;
}
// Whether strokes[0..sn] upload as they are: base strokes before overlay strokes, no overlay
// stroke cut off past cap, and every clip index in 0..fb_cn. When so, *base_n is the base count.
static inline bool strokes_direct(
    const StrokeInst *strokes, uint32_t sn, uint64_t stroke_count, uint32_t cap, uint32_t fb_cn,
    uint32_t *base_n
) {
    bool seen_ov = false;
    uint32_t base = 0;
    for (uint32_t i = 0; i < sn; i++) {
        uint32_t cix = strokes[i].meta[0];
        if (cix != UI_NO_CLIP && cix >= fb_cn) return false;
        if ((strokes[i].meta[2] & UI_STROKE_OVERLAY) != 0u) {
            seen_ov = true;
        } else if (seen_ov) {
            return false;
        } else {
            base++;
        }
    }
    if (seen_ov && stroke_count > cap) return false;
    *base_n = base;
    return true;
}

#endif
