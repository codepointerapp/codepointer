// Owned HLSL shaders for ui on Windows (pkg/ui/win/shaders.hlsl), the D3D12 port of
// pkg/ui/linux/shaders.wgsl.inc and pkg/ui/mac/shaders.metal.inc:
// - Instanced 80-byte QuadInst: continuous squircle corners, crisp 1px borders,
//   Wallace analytical Gaussian box shadows (polynomial erf), glass, radial glow,
//   2-stop linear gradient, vibrancy hole-punch, Jimenez dither.
// - Instanced 64-byte TriInst: analytical edge-AA Gouraud-shaded triangles with
//   optional sharp shared edges and per-instance clip rects.
// - Instanced 32-byte GlyphInst: DirectWrite grayscale R8 4-subpixel-bin atlas with
//   fractional TextRun.shift coverage interpolation and linear-premultiplied blend.
// - Instanced 64-byte StrokeInst: quadratic Bezier and circle-arc distance fields,
//   arc-length window with feathered tail, dashes, and round caps.
// - Instanced 64-byte ImageInst: uploaded RGBA8 sRGB or external texture stretched
//   over a rect, clipped and tinted.
// Struct layouts match pkg/ui/mac/ui_types.h byte-for-byte; f16x4 is packed as uint2
// and f16x2 as uint, unpacked via f16tof32() for 100% Feature Level 11_0+ and WARP support.

struct QuadInst {
    float4 rect;
    float4 clip;
    uint   kind;
    uint   flags;
    uint2  radii;
    uint2  border;
    uint2  fill;
    uint2  second_ink;
    uint2  shadow;
};

struct TriInst {
    float2 a;
    float2 b;
    float2 c;
    uint2  ink_a;
    uint2  ink_b;
    uint2  ink_c;
    uint4  meta;
};

struct GlyphInst {
    float2 pos;
    uint2  color;
    uint   size;
    uint   uv_pos;
    uint   uv_size;
    uint   clip_ix;
};

struct StrokeInst {
    float4 ctrl;
    float4 end_w;
    uint2  arc;
    uint2  ink;
    uint4  meta;
};

struct ImageInst {
    float4 rect;
    float4 clip;
    float4 uv;
    uint2  tint;
    uint   image;
    uint   flags;
};

struct ClipRect {
    float4 rect;
    float4 radii;
};

cbuffer FrameCB : register(b0) {
    float2 viewport_pt;
    float  scale;
    uint   frame_ix;
};

cbuffer DrawCB : register(b1) {
    uint base_instance;
    uint clip_count;
    uint image_flags;
    uint draw_pad;
};

StructuredBuffer<QuadInst>   quads   : register(t0);
StructuredBuffer<TriInst>    tris    : register(t1);
StructuredBuffer<GlyphInst>  glyphs  : register(t2);
StructuredBuffer<ClipRect>   clips   : register(t3);
StructuredBuffer<StrokeInst> strokes : register(t4);
StructuredBuffer<ImageInst>  images  : register(t5);
Texture2D<float>             atlas     : register(t6);
Texture2D<float4>            image_tex : register(t7);
Texture2D<float4>            atlas_ct  : register(t8);

SamplerState atlas_samp : register(s0);
SamplerState image_samp : register(s1);

float2 unpack_f16x2(uint v) {
    return float2(f16tof32(v & 0xFFFFu), f16tof32(v >> 16));
}

float4 unpack_f16x4(uint2 v) {
    return float4(
        f16tof32(v.x & 0xFFFFu), f16tof32(v.x >> 16),
        f16tof32(v.y & 0xFFFFu), f16tof32(v.y >> 16)
    );
}

float4 to_ndc(float2 pt) {
    float2 vp = max(viewport_pt, float2(1.0, 1.0));
    return float4((pt.x / vp.x) * 2.0 - 1.0, 1.0 - (pt.y / vp.y) * 2.0, 0.0, 1.0);
}

// Per-instance scissor clip in points: all-zero is none, and one with no area hides the instance.
bool clipped(float4 c, float2 pt) {
    if (all(c == float4(0.0, 0.0, 0.0, 0.0))) {
        return false;
    }
    return !(c.z > 0.0) || !(c.w > 0.0) ||
           pt.x < c.x || pt.x > c.x + c.z ||
           pt.y < c.y || pt.y > c.y + c.w;
}

// Exact 4-corner CSG intersection clip coverage in [0, 1].
// All-zero rect is unclipped (1.0); max(radii) <= 0.01 keeps the exact AABB fast path (0 or 1).
// Inherited radii are never shrunk to the sub-rect, avoiding bleed on short lines/nested clips
// and eliminating midline discontinuities when r_i > min(w, h) * 0.5.
float clip_coverage(ClipRect cr, float2 pt, float aa) {
    float4 c = cr.rect;
    if (all(c == float4(0.0, 0.0, 0.0, 0.0))) { return 1.0; }
    float x0 = c.x, y0 = c.y, x1 = c.x + c.z, y1 = c.y + c.w;
    if (!(c.z > 0.0 && c.w > 0.0 && c.z < 1e9 && c.w < 1e9) ||
        !(pt.x >= x0 && pt.x <= x1 && pt.y >= y0 && pt.y <= y1)) {
        return 0.0;
    }
    float tl = (cr.radii.x > 0.01 && cr.radii.x < 1e9) ? cr.radii.x : 0.0;
    float tr = (cr.radii.y > 0.01 && cr.radii.y < 1e9) ? cr.radii.y : 0.0;
    float br = (cr.radii.z > 0.01 && cr.radii.z < 1e9) ? cr.radii.z : 0.0;
    float bl = (cr.radii.w > 0.01 && cr.radii.w < 1e9) ? cr.radii.w : 0.0;
    float max_r = max(max(tl, tr), max(br, bl));
    if (max_r <= 0.01) { return 1.0; }
    float2 qbox = float2(max(x0 - pt.x, pt.x - x1), max(y0 - pt.y, pt.y - y1));
    float d = length(max(qbox, float2(0.0, 0.0))) + min(max(qbox.x, qbox.y), 0.0);
    if (tl > 0.0 && pt.x < x0 + tl && pt.y < y0 + tl) { d = max(d, length(pt - float2(x0 + tl, y0 + tl)) - tl); }
    if (tr > 0.0 && pt.x > x1 - tr && pt.y < y0 + tr) { d = max(d, length(pt - float2(x1 - tr, y0 + tr)) - tr); }
    if (br > 0.0 && pt.x > x1 - br && pt.y > y1 - br) { d = max(d, length(pt - float2(x1 - br, y1 - br)) - br); }
    if (bl > 0.0 && pt.x < x0 + bl && pt.y > y1 - bl) { d = max(d, length(pt - float2(x0 + bl, y1 - bl)) - bl); }
    return saturate(0.5 - d / (2.0 * aa));
}

// Abramowitz & Stegun 7.1.26 polynomial erf (max error < 1.5e-7) for Wallace analytical box shadows.
float poly_erf(float x) {
    float s = sign(x);
    float a = abs(x);
    float t = 1.0 / (1.0 + 0.3275911 * a);
    float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-a * a);
    return s * y;
}

// Analytical Gaussian-convolved rounded box shadow. Straight edges stay flush with the box
// (half-plane erf at signed distance d); rounded corners add a 3-point tangential Gauss-Hermite
// curvature correction for the corner arc, smoothed into the straight-edge segments.
float shadow_rounded_box(float2 p, float2 half_size, float r, float sigma, bool sharp) {
    float s = max(sigma * 0.5, 0.5);
    float inv_s = 1.0 / (1.41421356 * s);
    float2 qa = abs(p);
    // Sharp rectangle: exact separable Wallace convolution across the entire quad.
    if (sharp) {
        float gx = 0.5 * (poly_erf((half_size.x - qa.x) * inv_s) + poly_erf((half_size.x + qa.x) * inv_s));
        float gy = 0.5 * (poly_erf((half_size.y - qa.y) * inv_s) + poly_erf((half_size.y + qa.y) * inv_s));
        return saturate(gx * gy);
    }
    float rad = clamp(r, 0.0, min(half_size.x, half_size.y));
    float2 q = qa - (half_size - float2(rad, rad));
    float2 qp = max(q, float2(0.0, 0.0));
    float d = length(qp) + min(max(q.x, q.y), 0.0) - rad;
    float base = 0.5 * (1.0 - poly_erf(d * inv_s));
    float delta = 3.0 * s * s / (2.0 * max(rad, 1e-3));
    float arc = 0.6666667 * base + 0.3333333 * (0.5 * (1.0 - poly_erf((d + delta) * inv_s)));
    float corner_w = 0.0;
    if (q.x > 0.0 && q.y > 0.0) {
        corner_w = 1.0;
    } else if (q.y > 0.0) {
        corner_w = saturate(0.5 + q.x * (0.5 / s));
    } else if (q.x > 0.0) {
        corner_w = saturate(0.5 + q.y * (0.5 / s));
    }
    return saturate(lerp(base, arc, corner_w));
}

// Continuous Apple-style squircle SDF: gentle p=2.7 superellipse for cards/panes, blending
// smoothly to a true circular arc (p=2.0) by rad >= 0.95 * min_half so pills/switches stay round.
float sdf_rrect(float2 p, float2 half_size, float r, bool squircle) {
    float min_half = min(half_size.x, half_size.y);
    float rad = min(r, min_half);
    float2 q = abs(p) - (half_size - float2(rad, rad));
    float2 qp = max(q, float2(0.0, 0.0));
    float outer;
    if (squircle && rad > 1.5 && rad < min_half * 0.95 && qp.x > 0.0 && qp.y > 0.0) {
        float ratio = rad / max(min_half, 1e-4);
        float exp_p = lerp(2.7, 2.0, smoothstep(0.55, 0.95, ratio));
        float2 n = qp / rad;
        outer = pow(pow(max(n.x, 0.0), exp_p) + pow(max(n.y, 0.0), exp_p), 1.0 / exp_p) * rad;
    } else {
        outer = length(qp);
    }
    return outer + min(max(q.x, q.y), 0.0) - rad;
}

// Selects the quadrant corner radius for p from (TL, TR, BR, BL) = (x, y, z, w).
float quad_corner_radius(float2 p, float4 r) {
    float2 pair = (p.x > 0.0) ? r.yz : r.xw;
    return max((p.y > 0.0) ? pair.y : pair.x, 0.0);
}

float shadow_corner_radius(float2 sp, float4 r, float sigma) {
    float s = max(sigma * 0.5, 0.5);
    float tx = smoothstep(-s, s, sp.x);
    float ty = smoothstep(-s, s, sp.y);
    float top_r = lerp(max(r.x, 0.0), max(r.y, 0.0), tx);
    float bot_r = lerp(max(r.w, 0.0), max(r.z, 0.0), tx);
    return lerp(top_r, bot_r, ty);
}

// Jimenez interleaved gradient noise (sub-LSB triangular dither against 8-bit banding).
float ign_dither(float2 pixel_pos) {
    float n = frac(52.9829189 * frac(dot(pixel_pos, float2(0.06711056, 0.00583715))));
    return (n - 0.5) / 255.0;
}

// Scale linear-space IGN dither by the local inverse sRGB OETF derivative (dL/dE) so noise
// stays within +-0.5 sRGB LSB across the ramp instead of amplifying by 12.92x near black.
float3 ign_dither_srgb(float2 pixel_pos, float4 premul) {
    float d = ign_dither(pixel_pos);
    float3 unpre = premul.rgb / max(premul.a, 1e-6);
    float3 slope = clamp(2.27488 * pow(max(unpre, float3(0.0031308, 0.0031308, 0.0031308)), float3(7.0 / 12.0, 7.0 / 12.0, 7.0 / 12.0)),
                         float3(1.0 / 12.92, 1.0 / 12.92, 1.0 / 12.92), float3(1.0, 1.0, 1.0));
    return max(premul.rgb + d * slope * premul.a, float3(0.0, 0.0, 0.0));
}

// Corner vid of the two triangles (0,0) (1,0) (0,1) and (1,0) (1,1) (0,1) covering a unit square.
float2 unit_quad(uint vid) {
    return float2((float)((0x1Au >> vid) & 1u), (float)((0x34u >> vid) & 1u));
}

float cross2(float2 a, float2 b) {
    return a.x * b.y - a.y * b.x;
}

// -----------------------------------------------------------------------------
// Quad & Vibrancy pipelines
// -----------------------------------------------------------------------------

struct QuadVOut {
    float4 pos : SV_Position;
    float2 pt  : TEXCOORD0;
    nointerpolation uint iid : TEXCOORD1;
};

QuadVOut quad_vs(uint vid : SV_VertexID, uint inst_id : SV_InstanceID) {
    uint iid = base_instance + inst_id;
    QuadInst q = quads[iid];
    float4 sh = unpack_f16x4(q.shadow);
    // Only a plain rect casts a shadow: a glass quad keeps its rim light in the shadow lanes.
    float pad = (q.kind == 0u && sh.x > 0.01 && sh.w > 0.001) ? (sh.x * 2.4 + abs(sh.y) + 2.0) : 1.5;
    float2 lo = q.rect.xy - float2(pad, pad);
    float2 hi = q.rect.xy + q.rect.zw + float2(pad, pad);
    float2 o = unit_quad(vid);
    QuadVOut outv;
    outv.pt = lerp(lo, hi, o);
    outv.pos = to_ndc(outv.pt);
    outv.iid = iid;
    return outv;
}

float4 quad_fs(QuadVOut inp) : SV_Target0 {
    QuadInst q = quads[inp.iid];
    float aa = 0.5 / max(scale, 1.0);
    float clip_cov = 1.0;
    if ((q.flags & 32u) != 0u) {
        uint cslot = q.flags >> 16u;
        if (cslot >= clip_count) { discard; }
        clip_cov = clip_coverage(clips[cslot], inp.pt, aa);
        if (clip_cov <= 0.0005) { discard; }
    } else if (clipped(q.clip, inp.pt)) {
        discard;
    }
    float2 half_sz = q.rect.zw * 0.5;
    float2 p = inp.pt - (q.rect.xy + half_sz);
    float4 r4 = unpack_f16x4(q.radii);
    float rad = quad_corner_radius(p, r4);
    float max_rad = max(max(r4.x, r4.y), max(r4.z, r4.w));
    float4 fill = unpack_f16x4(q.fill);
    float d = sdf_rrect(p, half_sz, rad, (q.flags & 1u) != 0u);
    float fill_cov = saturate(0.5 - d / (2.0 * aa));
    if (max_rad <= 0.01) {
        fill_cov = (abs(p.x) <= half_sz.x && abs(p.y) <= half_sz.y) ? 1.0 : 0.0;
    }
    // Vibrancy hole (kind 1): normally dispatched via vibrancy_pso; fallback here.
    if (q.kind == 1u) {
        float vc = fill_cov * clip_cov;
        if (vc <= 0.0005) { discard; }
        return fill * vc;
    }
    // Radial Gaussian glow (kind 4).
    if (q.kind == 4u) {
        float2 ur = p / max(half_sz, float2(1e-4, 1e-4));
        float d2 = dot(ur, ur);
        if (d2 >= 1.0) { discard; }
        float s0 = unpack_f16x4(q.shadow).x;
        float sigma = (s0 > 0.01) ? s0 : 0.45;
        float k = 0.5 / (sigma * sigma);
        float edge = exp(-k);
        float fall = saturate((exp(-k * d2) - edge) / max(1.0 - edge, 1e-5)) * (1.0 - d2);
        float4 out_col = fill * (fall * clip_cov);
        if (out_col.a <= 0.0005) { discard; }
        return float4(ign_dither_srgb(inp.pos.xy, out_col), out_col.a);
    }
    // Glass surface (kind 2) or pill (kind 3).
    if (q.kind == 2u || q.kind == 3u) {
        if (fill_cov <= 0.0005) { discard; }
        float4 rim = unpack_f16x4(q.border);
        float4 lit = unpack_f16x4(q.shadow);
        float4 rim_ink = unpack_f16x4(q.second_ink);
        bool pill = (q.kind == 3u);
        float2 k = min(float2(max(max_rad * 1.25, 12.0), max(max_rad * 1.25, 12.0)), max(half_sz * 0.85, float2(2.0, 2.0)));
        float2 d_pos = max(half_sz - p, float2(0.0, 0.0));
        float2 d_neg = max(half_sz + p, float2(0.0, 0.0));
        float2 raw_n = exp(-d_pos / k) - exp(-d_neg / k);
        float2 n = raw_n / sqrt(dot(raw_n, raw_n) + 0.015);
        float top_light = saturate(-n.y);
        float bot_bounce = saturate(n.y);
        float diag_tl = pow(saturate(dot(n, normalize(float2(-0.65, -0.76)))), 2.1);
        float diag_br = pow(saturate(dot(n, normalize(float2(0.65, 0.76)))), 2.4);
        float3 hi = float3(1.0, 1.0, 1.0);
        if (rim_ink.w > 0.0005) {
            float3 unpre = saturate(rim_ink.rgb / max(rim_ink.w, 0.0005));
            hi = unpre / max(max(unpre.r, unpre.g), max(unpre.b, 0.001));
        }
        float4 col = fill * fill_cov;
        if (lit.z > 0.0005) {
            // Cap the e-fold in points so a tall sheet is lit no deeper than a button.
            float wash_span = min(max(q.rect.w, 1.0) / 5.2, 6.0);
            float sheen = exp(-max(inp.pt.y - q.rect.y, 0.0) / wash_span) * lit.z * fill_cov;
            col = float4(col.rgb + hi * sheen, saturate(col.a + sheen * 0.4));
        }
        if (rim.z > 0.0005) {
            float fresnel = exp(-max(-d, 0.0) / (max(rim.y, 1.0) * 0.36)) * fill_cov;
            float dir_w = pill ? (0.45 + 0.65 * top_light)
                               : (0.72 + 0.28 * top_light + 0.14 * bot_bounce + lit.y * (0.25 * diag_tl + 0.18 * diag_br));
            float g = fresnel * rim.z * dir_w;
            float4 gc = float4(hi * g, clamp(g * 0.82, 0.0, 0.88));
            col = gc + col * (1.0 - gc.a);
        }
        float ring = saturate(fill_cov - saturate(0.5 - (d + max(rim.x, 0.5)) / (2.0 * aa)));
        if (ring > 0.0005 && rim_ink.w > 0.0005) {
            float rim_w = pill ? (0.30 + 0.85 * top_light)
                               : (0.45 + 0.55 * top_light + 0.25 * bot_bounce + lit.x * (0.35 * diag_tl + 0.22 * diag_br));
            float4 bc = rim_ink * (ring * rim_w);
            if ((q.flags & 16u) == 0u && rim.w > 0.0005) {
                float prism = rim.w * ring * (0.35 + 0.65 * (diag_tl + diag_br));
                float3 disp = float3(saturate(-n.x), saturate(abs(n.y)) * 0.5, saturate(n.x));
                bc = float4(bc.rgb + disp * (prism * 0.35), bc.a);
            }
            col = bc + col * (1.0 - saturate(bc.a));
        }
        col *= clip_cov;
        if (col.a <= 0.0005) { discard; }
        return float4(ign_dither_srgb(inp.pos.xy, col), col.a);
    }
    // Rounded 2-stop linear gradient (kind 5).
    if (q.kind == 5u) {
        if (fill_cov <= 0.0005) { discard; }
        float4 gsh = unpack_f16x4(q.shadow);
        float4 gb = unpack_f16x4(q.border);
        float tx = saturate((inp.pt.x - q.rect.x) / max(q.rect.z, 1.0));
        float ty = saturate((inp.pt.y - q.rect.y) / max(q.rect.w, 1.0));
        float t = (gsh.x > 0.5) ? ty : tx;
        float4 grad = lerp(fill, unpack_f16x4(q.second_ink), t);
        float ra = 0.0;
        if (gb.x > 0.01 && gsh.y > 0.001) {
            float ring = saturate(fill_cov - saturate(0.5 - (d + gb.x) / (2.0 * aa)));
            ra = saturate(gsh.y * ring);
        }
        float4 gcol = (float4(ra, ra, ra, ra) + grad * max(fill_cov - ra, 0.0)) * clip_cov;
        if (gcol.a <= 0.0005) { discard; }
        return float4(ign_dither_srgb(inp.pos.xy, gcol), gcol.a);
    }
    // Discard unknown/custom quad kinds instead of interpreting packed params as a plain rect.
    if (q.kind != 0u) { discard; }
    // 1. Wallace analytical Gaussian box shadow (exterior only; box covers its own shadow).
    float4 out_col = float4(0.0, 0.0, 0.0, 0.0);
    float4 shadow = unpack_f16x4(q.shadow);
    bool has_shadow = shadow.x > 0.01 && shadow.w > 0.001 && fill_cov < 1.0;
    if (has_shadow) {
        float2 sp = p - float2(0.0, shadow.y);
        out_col = float4(0.0, 0.0, 0.0, shadow_rounded_box(sp, half_sz, shadow_corner_radius(sp, r4, shadow.x), shadow.x, max_rad <= 0.01) * shadow.w);
    }
    // 2. Partition the shared outer SDF coverage between border ring, interior fill, and exterior
    //    shadow so outer AA is never double-counted and translucent fills stay unshadowed.
    float4 bc = float4(0.0, 0.0, 0.0, 0.0);
    float bw = unpack_f16x4(q.border).x;
    float4 ink = unpack_f16x4(q.second_ink);
    if (bw > 0.01 && ink.w > 0.001) {
        float inner_cov = saturate(0.5 - (d + bw) / (2.0 * aa));
        bc = ink * saturate(fill_cov - inner_cov);
    }
    float4 quad_col = bc + fill * max(fill_cov - bc.a, 0.0);
    out_col = quad_col + out_col * (1.0 - fill_cov);
    out_col *= clip_cov;
    if (out_col.a <= 0.0005) { discard; }
    // A constant fill has no ramp to band; dither only where the shadow ramp is visible.
    if (has_shadow) {
        out_col = float4(ign_dither_srgb(inp.pos.xy, out_col), out_col.a);
    }
    return out_col;
}

// Vibrancy hole punch (kind 1): clears premultiplied RGB and alpha by (1 - fill_cov) under
// vibrancy_pso (Zero, InvSrcAlpha) so backdrop material shows through cleanly.
float4 vibrancy_fs(QuadVOut inp) : SV_Target0 {
    QuadInst q = quads[inp.iid];
    float aa = 0.5 / max(scale, 1.0);
    float clip_cov = 1.0;
    if ((q.flags & 32u) != 0u) {
        uint cslot = q.flags >> 16u;
        if (cslot >= clip_count) { discard; }
        clip_cov = clip_coverage(clips[cslot], inp.pt, aa);
        if (clip_cov <= 0.0005) { discard; }
    } else if (clipped(q.clip, inp.pt)) {
        discard;
    }
    float2 half_sz = q.rect.zw * 0.5;
    float2 p = inp.pt - (q.rect.xy + half_sz);
    float4 r4 = unpack_f16x4(q.radii);
    float rad = quad_corner_radius(p, r4);
    float max_rad = max(max(r4.x, r4.y), max(r4.z, r4.w));
    float d = sdf_rrect(p, half_sz, rad, (q.flags & 1u) != 0u);
    float fill_cov = saturate(0.5 - d / (2.0 * aa));
    if (max_rad <= 0.01) {
        fill_cov = (abs(p.x) <= half_sz.x && abs(p.y) <= half_sz.y) ? 1.0 : 0.0;
    }
    fill_cov *= clip_cov;
    if (fill_cov <= 0.0005) { discard; }
    return float4(0.0, 0.0, 0.0, fill_cov);
}

// -----------------------------------------------------------------------------
// Triangle pipeline
// -----------------------------------------------------------------------------

float tri_edge_cov(float d, float2 e, float sgn, float aa, bool sharp) {
    if (!sharp) {
        return saturate(0.5 + d / (2.0 * aa));
    }
    float2 dir = e * sgn;
    bool tl = (dir.y < 0.0) || (dir.y == 0.0 && dir.x > 0.0);
    return (d > 0.0 || (d == 0.0 && tl)) ? 1.0 : 0.0;
}

QuadVOut tri_vs(uint vid : SV_VertexID, uint inst_id : SV_InstanceID) {
    uint iid = base_instance + inst_id;
    TriInst t = tris[iid];
    float2 lo = min(t.a, min(t.b, t.c)) - float2(1.5, 1.5);
    float2 hi = max(t.a, max(t.b, t.c)) + float2(1.5, 1.5);
    float2 o = unit_quad(vid);
    QuadVOut outv;
    outv.pt = lerp(lo, hi, o);
    outv.pos = to_ndc(outv.pt);
    outv.iid = iid;
    return outv;
}

float4 tri_fs(QuadVOut inp) : SV_Target0 {
    TriInst t = tris[inp.iid];
    float aa = 0.5 / max(scale, 1.0);
    float clip_cov = 1.0;
    uint cix = t.meta.x;
    if (cix != 0xFFFFFFFFu && cix < clip_count) {
        clip_cov = clip_coverage(clips[cix], inp.pt, aa);
        if (clip_cov <= 0.0005) { discard; }
    }
    float2 e0 = t.b - t.a;
    float2 e1 = t.c - t.b;
    float2 e2 = t.a - t.c;
    float area2 = cross2(e0, t.c - t.a);
    if (abs(area2) < 1e-5) { discard; }
    float sgn = (area2 >= 0.0) ? 1.0 : -1.0;
    uint fl = t.meta.y;
    float c0 = tri_edge_cov(sgn * cross2(e0, inp.pt - t.a) / max(length(e0), 1e-5), e0, sgn, aa, (fl & 8u) != 0u);
    float c1 = tri_edge_cov(sgn * cross2(e1, inp.pt - t.b) / max(length(e1), 1e-5), e1, sgn, aa, (fl & 16u) != 0u);
    float c2 = tri_edge_cov(sgn * cross2(e2, inp.pt - t.c) / max(length(e2), 1e-5), e2, sgn, aa, (fl & 32u) != 0u);
    float cov = min(c0, min(c1, c2)) * clip_cov;
    if (cov <= 0.0005) { discard; }
    float wa = cross2(e1, inp.pt - t.b) / area2;
    float wc = cross2(e0, inp.pt - t.a) / area2;
    float3 w = max(float3(wa, 1.0 - wa - wc, wc), float3(0.0, 0.0, 0.0));
    w /= max(w.x + w.y + w.z, 1e-6);
    float4 ink_a = unpack_f16x4(t.ink_a);
    float4 ink_b = unpack_f16x4(t.ink_b);
    float4 ink_c = unpack_f16x4(t.ink_c);
    float4 col = (ink_a * w.x + ink_b * w.y + ink_c * w.z) * cov;
    if (col.a <= 0.0005) { discard; }
    if (!(all(ink_a == ink_b) && all(ink_a == ink_c))) {
        col = float4(ign_dither_srgb(inp.pos.xy, col), col.a);
    }
    return col;
}

// -----------------------------------------------------------------------------
// Glyph pipeline
// -----------------------------------------------------------------------------

struct GlyphVOut {
    float4 pos  : SV_Position;
    float2 uv   : TEXCOORD0;
    float2 pt   : TEXCOORD1;
    nointerpolation float4 color   : TEXCOORD2;
    nointerpolation uint   clip_ix : TEXCOORD3;
    float2 cell : TEXCOORD4;
    nointerpolation float2 frac_px : TEXCOORD5;
    nointerpolation float2 size    : TEXCOORD6;
};

GlyphVOut glyph_vs(uint vid : SV_VertexID, uint inst_id : SV_InstanceID) {
    uint iid = base_instance + inst_id;
    GlyphInst g = glyphs[iid];
    float2 o = unit_quad(vid);
    float2 px0 = floor(g.pos);
    float2 frac_px = g.pos - px0;
    float2 grow = ceil(frac_px);
    float2 sz = unpack_f16x2(g.size);
    float2 uvs = unpack_f16x2(g.uv_size);
    GlyphVOut outv;
    outv.cell = o * sz + o * grow;
    outv.pt = (px0 + outv.cell) / max(scale, 1e-4);
    outv.pos = to_ndc(outv.pt);
    outv.uv = unpack_f16x2(g.uv_pos) + o * uvs + o * grow * (uvs / max(sz, float2(1.0, 1.0)));
    outv.color = unpack_f16x4(g.color);
    outv.clip_ix = g.clip_ix;
    outv.frac_px = frac_px;
    outv.size = sz;
    return outv;
}

float txb_srgb_encode(float l) {
    return (l <= 0.0031308) ? (l * 12.92) : (1.055 * pow(max(l, 0.0031308), 1.0 / 2.4) - 0.055);
}

float txb_srgb_decode(float c) {
    return (c <= 0.04045) ? (c / 12.92) : pow(max(c + 0.055, 0.09545) / 1.055, 2.4);
}

float txb_srgb_cov(float a, float ink_lin, float ink_srgb, float bg_srgb) {
    float bg_lin = txb_srgb_decode(bg_srgb);
    float denom = ink_lin - bg_lin;
    if (abs(denom) < 0.02) { return a; }
    float target_lin = txb_srgb_decode(lerp(bg_srgb, ink_srgb, a));
    return saturate((target_lin - bg_lin) / denom);
}

// DirectWrite grayscale coverage transfer across light (pol == 1) and dark (pol == 2) backdrops.
// Applies grayscale enhanced contrast on dark-on-light text, blends in DirectWrite's gamma space,
// and returns either sRGB-space alpha (srgb_alpha == true, for transparent DirectComposition where
// dcomp_fs hands gamma-premultiplied bytes to DWM) or the linear-light *_SRGB inverse via
// txb_srgb_cov (for opaque-backed glyphs) so both paths produce identical visual stem weight.
float txb_gray_cov(
    float a, float ink_lin, float ink_srgb, float bg_srgb,
    float gamma, float inv_gamma, float ec, bool srgb_alpha
) {
    float ae = (ink_srgb < bg_srgb && ec > 0.0) ? ((a * (ec + 1.0)) / (a * ec + 1.0)) : a;
    float s_denom = ink_srgb - bg_srgb;
    if (abs(s_denom) < 0.02) { return ae; }
    float bg_g = pow(max(bg_srgb, 1e-6), gamma);
    float ink_g = (ink_srgb > 0.0) ? pow(max(ink_srgb, 1e-6), gamma) : 0.0;
    float mid = lerp(bg_g, ink_g, ae);
    float target_srgb = (mid > 0.0) ? pow(max(mid, 1e-6), inv_gamma) : 0.0;
    float a_srgb = saturate((target_srgb - bg_srgb) / s_denom);
    return srgb_alpha ? a_srgb : txb_srgb_cov(a_srgb, ink_lin, ink_srgb, bg_srgb);
}

float txb_text_coverage(float cov, float luminance, uint pol, float gamma, float ec, bool srgb_alpha) {
    float a = saturate(cov);
    float g = clamp(gamma, 1.0, 3.0);
    float inv_g = 1.0 / g;
    float ink_lin = saturate(luminance);
    float ink_srgb = txb_srgb_encode(ink_lin);
    if (pol == 1u) { return txb_gray_cov(a, ink_lin, ink_srgb, 0.94, g, inv_g, ec, srgb_alpha); }
    if (pol == 2u) { return txb_gray_cov(a, ink_lin, ink_srgb, 0.06, g, inv_g, ec, srgb_alpha); }
    float t = smoothstep(0.35, 0.65, ink_srgb);
    return lerp(
        txb_gray_cov(a, ink_lin, ink_srgb, 0.94, g, inv_g, ec, srgb_alpha),
        txb_gray_cov(a, ink_lin, ink_srgb, 0.06, g, inv_g, ec, srgb_alpha),
        t
    );
}

// draw_pad packs DirectWrite grayscale blend params:
//   bits  0..11: gamma * 1000 (1000..3000, 0 -> 1800)
//   bits 12..19: grayscaleEnhancedContrast * 64 (0..255; defaults to 1.0 when gamma_milli == 0)
//   bit  29    : emit sRGB-space alpha for non-opaque-backed DirectComposition glyphs
float4 glyph_fs(GlyphVOut inp) : SV_Target0 {
    float coverage_scale = 1.0;
    uint pol = inp.clip_ix >> 30u;
    uint slot = inp.clip_ix & 0xFFFFu;
    if (slot < clip_count) {
        ClipRect cr = clips[slot];
        float cc = clip_coverage(cr, inp.pt, 0.5 / max(scale, 1.0));
        if (cc <= 0.0005) { discard; }
        coverage_scale = cc;
        float4 box = cr.rect;
        uint feather = (inp.clip_ix >> 16u) & 0x3FFFu;
        if (feather != 0u) {
            float edge = min(inp.pt.y - box.y, box.y + box.w - inp.pt.y);
            coverage_scale *= saturate(edge * (64.0 / (float)feather));
        }
    }
    float cov = atlas.SampleLevel(atlas_samp, inp.uv, 0.0).r;
    if (inp.frac_px.x > 0.0 || inp.frac_px.y > 0.0) {
        uint aw, ah;
        atlas.GetDimensions(aw, ah);
        float2 texel = 1.0 / max(float2((float)aw, (float)ah), float2(1.0, 1.0));
        float2 here = step(inp.cell, inp.size);
        float2 back = step(float2(1.0, 1.0), inp.cell);
        float c00 = cov * here.x * here.y;
        float c10 = atlas.SampleLevel(atlas_samp, inp.uv - float2(texel.x, 0.0), 0.0).r * back.x * here.y;
        float c01 = atlas.SampleLevel(atlas_samp, inp.uv - float2(0.0, texel.y), 0.0).r * here.x * back.y;
        float c11 = atlas.SampleLevel(atlas_samp, inp.uv - texel, 0.0).r * back.x * back.y;
        cov = lerp(lerp(c00, c10, inp.frac_px.x), lerp(c01, c11, inp.frac_px.x), inp.frac_px.y);
    }
    if (cov <= 0.002) { discard; }
    // Unpremultiply the linear run colour to judge polarity, then apply polarity-aware coverage.
    float4 lin = inp.color;
    float alpha = max(lin.a, 1e-6);
    float luminance = saturate(dot(lin.rgb / alpha, float3(0.2126, 0.7152, 0.0722)));
    uint gamma_milli = draw_pad & 0xFFFu;
    float gamma = (gamma_milli == 0u) ? 1.8 : ((float)gamma_milli * 0.001);
    float ec = (gamma_milli == 0u) ? 1.0 : ((float)((draw_pad >> 12u) & 0xFFu) * (1.0 / 64.0));
    bool srgb_alpha = (draw_pad & 0x20000000u) != 0u;
    float boosted = txb_text_coverage(cov, luminance, pol, gamma, ec, srgb_alpha) * coverage_scale;
    if (boosted <= 0.002) { discard; }
    return lin * boosted;
}

// -----------------------------------------------------------------------------
// Stroke pipeline
// -----------------------------------------------------------------------------

struct StrokeVOut {
    float4 pos : SV_Position;
    float2 pt  : TEXCOORD0;
    nointerpolation uint iid : TEXCOORD1;
};

StrokeVOut stroke_vs(uint vid : SV_VertexID, uint inst_id : SV_InstanceID) {
    uint iid = base_instance + inst_id;
    StrokeInst s = strokes[iid];
    float pad = s.end_w.z + 2.0;
    float2 lo;
    float2 hi;
    if (s.meta.w == 2u) {
        float r = s.end_w.x + pad;
        lo = s.ctrl.xy - float2(r, r);
        hi = s.ctrl.xy + float2(r, r);
    } else {
        lo = min(s.ctrl.xy, min(s.ctrl.zw, s.end_w.xy)) - float2(pad, pad);
        hi = max(s.ctrl.xy, max(s.ctrl.zw, s.end_w.xy)) + float2(pad, pad);
    }
    float2 o = unit_quad(vid);
    StrokeVOut outv;
    outv.pt = lerp(lo, hi, o);
    outv.pos = to_ndc(outv.pt);
    outv.iid = iid;
    return outv;
}

float2 bezier_at(float2 p0, float2 p1, float2 p2, float t) {
    float m = 1.0 - t;
    return m * m * p0 + 2.0 * m * t * p1 + t * t * p2;
}

float bezier_t(float2 p, float2 p0, float2 p1, float2 p2) {
    float t = 0.5;
    [unroll]
    for (int i = 0; i < 5; i++) {
        float m = 1.0 - t;
        float2 db = 2.0 * m * (p1 - p0) + 2.0 * t * (p2 - p1);
        t = saturate(t - dot(bezier_at(p0, p1, p2, t) - p, db) / (dot(db, db) + 1e-5));
    }
    return t;
}

// Antiderivative of sqrt(u^2 + d2) for exact quadratic Bezier arc length (factor of 2 cancels).
float bezier_speed_int(float x, float d2, float eps) {
    float r = sqrt(x * x + d2);
    float lt = (d2 > eps) ? (d2 * sign(x) * log(max((abs(x) + r) / sqrt(d2), 1.0))) : 0.0;
    return 0.5 * (x * r + lt);
}

// Half-arc-length integral int_0^t |a + x*b| dx where a = p1 - p0, b = p0 - 2*p1 + p2.
float bezier_arc_len(float2 a, float2 b, float t) {
    float c2 = dot(a, a);
    float a2 = dot(b, b);
    if (a2 <= 1e-4 * c2) { return t * length(a + (0.5 * t) * b); }
    float sa = sqrt(a2);
    float u0 = dot(a, b) / sa;
    float u1 = u0 + sa * t;
    float d2 = max(c2 - u0 * u0, 0.0);
    float eps = 1e-10 * max(c2, a2);
    return max((bezier_speed_int(u1, d2, eps) - bezier_speed_int(u0, d2, eps)) / sa, 0.0);
}

// Safeguarded Newton inversion of normalized arc length target in (0, 1) to parameter t.
float bezier_t_for_s(float2 a, float2 b, float total, float target) {
    if (target <= 0.0 || target >= 1.0 || total <= 1e-6) { return target; }
    float goal = target * total;
    float lo = 0.0;
    float hi = 1.0;
    float t = target;
    for (int i = 0; i < 6; i++) {
        float err = bezier_arc_len(a, b, t) - goal;
        if (abs(err) <= 1e-5 * total) { return t; }
        if (err < 0.0) { lo = t; } else { hi = t; }
        float spd = length(a + t * b);
        float mid = 0.5 * (lo + hi);
        float cand = (spd > 1e-5) ? (t - err / spd) : mid;
        t = (cand > lo && cand < hi) ? cand : mid;
    }
    return t;
}

float4 stroke_fs(StrokeVOut inp) : SV_Target0 {
    StrokeInst s = strokes[inp.iid];
    float aa = 0.75 / max(scale, 1.0);
    float clip_cov = 1.0;
    uint cix = s.meta.x;
    if (cix != 0xFFFFFFFFu && cix < clip_count) {
        clip_cov = clip_coverage(clips[cix], inp.pt, 0.5 / max(scale, 1.0));
        if (clip_cov <= 0.0005) { discard; }
    }
    float hw = s.end_w.z;
    float len = s.end_w.w;
    float2 p = inp.pt;
    float4 arc = unpack_f16x4(s.arc);
    float s0 = arc.x;
    float s1 = arc.y;
    float feather = arc.z;
    float period = arc.w;
    bool dashed = (s.meta.z & 16u) != 0u && period > 0.01;
    bool is_arc = (s.meta.w == 2u);
    float a0 = s.ctrl.z;
    float sweep = s.ctrl.w - a0;
    float d;
    float t;
    if (is_arc) {
        float2 v = p - s.ctrl.xy;
        d = abs(length(v) - s.end_w.x);
        float ang = (dot(v, v) >= 1e-12) ? atan2(v.y, v.x) : a0;
        float rel = fmod(ang - a0, 6.2831853);
        if (sweep >= 0.0) {
            if (rel < 0.0) { rel = rel + 6.2831853; }
        } else if (rel > 0.0) {
            rel = rel - 6.2831853;
        }
        t = (sweep == 0.0) ? 0.0 : (rel / sweep);
    } else {
        t = bezier_t(p, s.ctrl.xy, s.ctrl.zw, s.end_w.xy);
        d = length(p - bezier_at(s.ctrl.xy, s.ctrl.zw, s.end_w.xy, t));
    }
    bool use_arc_len = false;
    float2 ba = float2(0.0, 0.0);
    float2 bb = float2(0.0, 0.0);
    float bez_total = 0.0;
    float t_raw = t;
    if (!is_arc && (s0 > 0.0 || s1 < 1.0 || feather > 0.01 || dashed)) {
        float2 p0 = s.ctrl.xy;
        float2 p1 = s.ctrl.zw;
        float2 p2 = s.end_w.xy;
        ba = p1 - p0;
        bb = p0 - 2.0 * p1 + p2;
        if (dot(bb, bb) > 1e-4 * dot(ba, ba)) {
            bez_total = bezier_arc_len(ba, bb, 1.0);
            if (bez_total > 1e-6) {
                use_arc_len = true;
                t = (t_raw <= 0.0) ? 0.0 : ((t_raw >= 1.0) ? 1.0 : saturate(bezier_arc_len(ba, bb, t_raw) / bez_total));
            }
        }
    }
    if ((s.meta.z & 1u) != 0u) {
        float2 e0;
        float2 e1;
        if (is_arc) {
            float r = s.end_w.x;
            e0 = s.ctrl.xy + r * float2(cos(a0 + sweep * s0), sin(a0 + sweep * s0));
            e1 = s.ctrl.xy + r * float2(cos(a0 + sweep * s1), sin(a0 + sweep * s1));
        } else {
            float t0 = use_arc_len ? bezier_t_for_s(ba, bb, bez_total, s0) : s0;
            float t1 = use_arc_len ? bezier_t_for_s(ba, bb, bez_total, s1) : s1;
            e0 = bezier_at(s.ctrl.xy, s.ctrl.zw, s.end_w.xy, t0);
            e1 = bezier_at(s.ctrl.xy, s.ctrl.zw, s.end_w.xy, t1);
        }
        float d0 = length(p - e0);
        float d1 = length(p - e1);
        float cap_d = min(d0, d1);
        if (t < s0 || t > s1) {
            if (cap_d > hw + aa) { discard; }
            d = cap_d;
            t = (d0 <= d1) ? s0 : s1;
        } else {
            d = min(d, cap_d);
        }
    } else {
        if (t < s0 || t > s1) { discard; }
        if (!is_arc) {
            float2 p0 = s.ctrl.xy;
            float2 p1 = s.ctrl.zw;
            float2 p2 = s.end_w.xy;
            if (s0 <= 0.0 && t_raw <= 0.0) {
                float2 tg0 = p1 - p0;
                if (dot(tg0, tg0) < 1e-8) { tg0 = p2 - p0; }
                if (dot(p - p0, tg0) < 0.0) { discard; }
            }
            if (s1 >= 1.0 && t_raw >= 1.0) {
                float2 tg1 = p2 - p1;
                if (dot(tg1, tg1) < 1e-8) { tg1 = p2 - p0; }
                if (dot(p - p2, tg1) > 0.0) { discard; }
            }
        }
    }
    float cov = saturate((hw + 0.5 * aa - d) / max(aa, 1e-4)) * clip_cov;
    if (cov <= 0.002) { discard; }
    float fade = 1.0;
    if (feather > 0.01) {
        float span = max(len * scale, 1e-3);
        fade = saturate((t - s0) * span / feather);
        fade = fade * fade;
    }
    if (dashed) {
        float duty = (float)s.meta.y / 255.0;
        if (frac(t * len / period) > duty) { discard; }
    }
    float4 ink = unpack_f16x4(s.ink);
    float a = ink.a * cov * fade;
    if (a <= 0.0005) { discard; }
    float4 out_col = float4(ink.rgb * cov * fade, a);
    if (feather > 0.01) {
        out_col = float4(ign_dither_srgb(inp.pos.xy, out_col), a);
    }
    return out_col;
}

// -----------------------------------------------------------------------------
// Image pipeline
// -----------------------------------------------------------------------------

struct ImageVOut {
    float4 pos : SV_Position;
    float2 pt  : TEXCOORD0;
    float2 uv  : TEXCOORD1;
    nointerpolation uint iid : TEXCOORD2;
};

ImageVOut image_vs(uint vid : SV_VertexID, uint inst_id : SV_InstanceID) {
    uint iid = base_instance + inst_id;
    ImageInst m = images[iid];
    float2 o = unit_quad(vid);
    ImageVOut outv;
    outv.pt = m.rect.xy + o * m.rect.zw;
    outv.pos = to_ndc(outv.pt);
    outv.uv = lerp(m.uv.xy, m.uv.zw, o);
    outv.iid = iid;
    return outv;
}

float4 image_fs(ImageVOut inp) : SV_Target0 {
    ImageInst m = images[inp.iid];
    float clip_cov = 1.0;
    if ((m.flags & 32u) != 0u) {
        uint cslot = m.flags >> 16u;
        if (cslot >= clip_count) { discard; }
        clip_cov = clip_coverage(clips[cslot], inp.pt, 0.5 / max(scale, 1.0));
        if (clip_cov <= 0.0005) { discard; }
    } else if (clipped(m.clip, inp.pt)) {
        discard;
    }
    float4 c = image_tex.SampleLevel(image_samp, inp.uv, 0.0);
    float4 premul = ((image_flags & 1u) != 0u) ? c : float4(c.rgb * c.a, c.a);
    float4 out_col = premul * unpack_f16x4(m.tint) * clip_cov;
    if (out_col.a <= 0.0005) { discard; }
    return out_col;
}

// -----------------------------------------------------------------------------
// DirectComposition presentation resolve (linear-premul sRGB -> gamma-premul UNORM)
// -----------------------------------------------------------------------------

float4 dcomp_vs(uint vid : SV_VertexID) : SV_Position {
    float2 uv = float2((float)((vid << 1u) & 2u), (float)(vid & 2u));
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

// Reads raw B8G8R8A8_UNORM bytes from the B8G8R8A8_UNORM_SRGB scene target (srgb(C_lin * a), a)
// and writes gamma-premultiplied (srgb(C_lin) * a, a) into the B8G8R8A8_UNORM composition
// swapchain so DXGI_ALPHA_MODE_PREMULTIPLIED never receives RGB > A halos on translucent edges.
float4 dcomp_fs(float4 pos : SV_Position) : SV_Target0 {
    float4 p = image_tex.Load(int3(int2(pos.xy), 0));
    if (p.a <= 0.0) { return float4(0.0, 0.0, 0.0, 0.0); }
    if (p.a >= 1.0) { return p; }
    float3 lin = float3(txb_srgb_decode(p.r), txb_srgb_decode(p.g), txb_srgb_decode(p.b));
    float3 straight = saturate(lin / p.a);
    float3 srgb = float3(txb_srgb_encode(straight.r), txb_srgb_encode(straight.g), txb_srgb_encode(straight.b));
    return float4(min(srgb * p.a, float3(p.a, p.a, p.a)), p.a);
}

// -----------------------------------------------------------------------------
// ClearType 3x1 dual-source glyph pipeline (opaque-backed, non-icon, frac_px == 0)
// -----------------------------------------------------------------------------

struct GlyphCtFOut {
    float4 color : SV_Target0;
    float4 mask  : SV_Target1;
};

GlyphVOut glyph_ct_vs(uint vid : SV_VertexID, uint inst_id : SV_InstanceID) {
    uint iid = base_instance + inst_id;
    GlyphInst g = glyphs[iid];
    float2 o = unit_quad(vid);
    float2 px0 = floor(g.pos);
    float2 sz = unpack_f16x2(g.size);
    float2 uvs = unpack_f16x2(g.uv_size);
    GlyphVOut outv;
    outv.cell = o * sz;
    outv.pt = (px0 + outv.cell) / max(scale, 1e-4);
    outv.pos = to_ndc(outv.pt);
    outv.uv = unpack_f16x2(g.uv_pos) + o * uvs;
    outv.color = unpack_f16x4(g.color);
    outv.clip_ix = g.clip_ix;
    outv.frac_px = float2(0.0, 0.0);
    outv.size = sz;
    return outv;
}

// Analytical inverse of a gamma-space ClearType blend onto a linear-light *_SRGB render target.
// At gamma == 1.0 this matches txb_srgb_cov; at gamma == 2.2 it approaches linear-light blending.
float3 txb_ct_gamma_cov(float3 a, float ink_lin, float ink_srgb, float bg_srgb, float gamma, float inv_gamma) {
    float bg_lin = txb_srgb_decode(bg_srgb);
    float denom = ink_lin - bg_lin;
    if (abs(denom) < 0.02) { return a; }
    float bg_g = pow(max(bg_srgb, 1e-6), gamma);
    float ink_g = (ink_srgb > 0.0) ? pow(max(ink_srgb, 1e-6), gamma) : 0.0;
    float3 mid = lerp(float3(bg_g, bg_g, bg_g), float3(ink_g, ink_g, ink_g), a);
    float3 target_srgb = float3(
        (mid.r > 0.0) ? pow(max(mid.r, 1e-6), inv_gamma) : 0.0,
        (mid.g > 0.0) ? pow(max(mid.g, 1e-6), inv_gamma) : 0.0,
        (mid.b > 0.0) ? pow(max(mid.b, 1e-6), inv_gamma) : 0.0
    );
    float3 target_lin = float3(
        txb_srgb_decode(target_srgb.r),
        txb_srgb_decode(target_srgb.g),
        txb_srgb_decode(target_srgb.b)
    );
    return saturate((target_lin - float3(bg_lin, bg_lin, bg_lin)) / denom);
}

float3 txb_ct_coverage(float3 cov, float luminance, uint pol, float gamma) {
    float3 a = saturate(cov);
    float g = clamp(gamma, 1.0, 3.0);
    float inv_g = 1.0 / g;
    float ink_lin = saturate(luminance);
    float ink_srgb = txb_srgb_encode(ink_lin);
    if (pol == 1u) { return txb_ct_gamma_cov(a, ink_lin, ink_srgb, 0.94, g, inv_g); }
    if (pol == 2u) { return txb_ct_gamma_cov(a, ink_lin, ink_srgb, 0.06, g, inv_g); }
    float t = smoothstep(0.35, 0.65, ink_srgb);
    return lerp(
        txb_ct_gamma_cov(a, ink_lin, ink_srgb, 0.94, g, inv_g),
        txb_ct_gamma_cov(a, ink_lin, ink_srgb, 0.06, g, inv_g),
        t
    );
}

// draw_pad packs DirectWrite ClearType blend params (from IDWriteRenderingParams / GetAlphaBlendParams):
//   bits  0..11: gamma * 1000 (1000..3000, 0 -> 1800)
//   bits 12..19: enhancedContrast * 64 (0..255)
//   bits 20..27: clearTypeLevel * 255 (0..255)
//   bit  28    : BGR subpixel order
// Paired with SrcBlend=ONE, DestBlend=INV_SRC1_COLOR, SrcBlendAlpha=ZERO, DestBlendAlpha=ONE so
// opaque dst.a == 1.0 stays strictly 1.0 for bit-exact DirectComposition pass-through.
GlyphCtFOut glyph_ct_fs(GlyphVOut inp) {
    float coverage_scale = 1.0;
    uint pol = inp.clip_ix >> 30u;
    uint slot = inp.clip_ix & 0xFFFFu;
    if (slot < clip_count) {
        ClipRect cr = clips[slot];
        float cc = clip_coverage(cr, inp.pt, 0.5 / max(scale, 1.0));
        if (cc <= 0.0005) { discard; }
        coverage_scale = cc;
        float4 box = cr.rect;
        uint feather = (inp.clip_ix >> 16u) & 0x3FFFu;
        if (feather != 0u) {
            float edge = min(inp.pt.y - box.y, box.y + box.w - inp.pt.y);
            coverage_scale *= saturate(edge * (64.0 / (float)feather));
        }
    }
    float3 cov = atlas_ct.SampleLevel(atlas_samp, inp.uv, 0.0).rgb;
    float ct_level = (float)((draw_pad >> 20u) & 0xFFu) * (1.0 / 255.0);
    cov = lerp(cov.ggg, cov, ct_level);
    if ((draw_pad & 0x10000000u) != 0u) {
        cov = cov.bgr;
    }
    if (max(cov.r, max(cov.g, cov.b)) <= 0.002) { discard; }
    uint gamma_milli = draw_pad & 0xFFFu;
    float gamma = (gamma_milli == 0u) ? 1.8 : ((float)gamma_milli * 0.001);
    float ec = (float)((draw_pad >> 12u) & 0xFFu) * (1.0 / 64.0);
    float4 lin = inp.color;
    float alpha = max(lin.a, 1e-6);
    float3 straight = saturate(lin.rgb / alpha);
    // Match DirectWrite's enhanced-contrast curve: full boost for dark/mid foregrounds (sRGB
    // BT.601 luma <= 0.5), ramping linearly to zero at luma >= 0.75 so light-on-dark stays crisp.
    if (ec > 0.0) {
        float3 fg_srgb = float3(
            txb_srgb_encode(straight.r),
            txb_srgb_encode(straight.g),
            txb_srgb_encode(straight.b)
        );
        float fg_luma = dot(fg_srgb, float3(0.299, 0.587, 0.114));
        float k = ec * saturate((0.75 - fg_luma) * 4.0);
        cov = (cov * (k + 1.0)) / (cov * k + 1.0);
    }
    float luminance = saturate(dot(straight, float3(0.2126, 0.7152, 0.0722)));
    float3 boosted = txb_ct_coverage(cov, luminance, pol, gamma) * coverage_scale;
    if (max(boosted.r, max(boosted.g, boosted.b)) <= 0.002) { discard; }
    GlyphCtFOut outf;
    // lin.rgb is already premultiplied by lin.a: lin.rgb * boosted == ink_lin * boosted * alpha.
    outf.color = float4(lin.rgb * boosted, 0.0);
    outf.mask = float4(lin.a * boosted, 1.0);
    return outf;
}
