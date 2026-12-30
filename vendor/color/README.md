# color

Pure-Blood, zero-FFI color science (`caps: []`, no `unsafe`, no dependencies outside `std`). All
per-pixel operations allocate no heap memory (verified with `@budget(max_heap_allocs: 0)` in
`color_tests.blood`), evaluate curves and matrices in `f64`, preserve negative and HDR excursions,
and map non-finite input channels to `0.0`.

## Layout

| File | Provides |
|---|---|
| `color.blood` | `Rgb`, `Rgba` (`r`, `g`, `b`, `a` matching `ui.Color`), `Transfer` (`Linear`, `Srgb`, `Rec709`, `Gamma22`, `Gamma24`, `Pq`, `Hlg`), `from_srgb_u8`, `to_srgb_u8`, `from_rgba_u32`, `to_rgba_u32` (packed gamma-encoded sRGB `0xRRGGBBAA`, matching `shader.color_bits`), `Rgba.premultiply` / `unpremultiply`, `Rgb.relative_luminance`, `contrast_ratio` |
| `primaries.blood` | `Primaries` (`Rec709`, `Srgb`, `DisplayP3`, `Rec2020`, `AcesAP0`, `AcesAP1`), `ColorSpace` (`LinearRec709`, `LinearSrgb`, `LinearDisplayP3`, `LinearRec2020`, `Aces2065_1`, `AcesCg`), `ColorSpace.primaries`, `convert_space`, `ColorMatrix`, `ColorMatrix.to_linear_srgb`, `Primaries.to_xyz`, `Primaries.conversion` (Bradford D65 ↔ ACES adaptation), `white_balance` (linear Rec.709, Planckian fit anchored at 6500 K) |
| `correction.blood` | `exposure`, `LiftGammaGain`, `Levels`, and `Perceptual` (Oklab hue, saturation, lightness, vibrance on linear Rec.709) |
| `curve.blood` | `Knot`, `Curve`, `CurveError`, `CurveIssue` — shape-preserving Fritsch–Butland piecewise cubic Hermite curves with `O(log n)` zero-alloc sampling |
| `cube.blood` | `CubeLut`, `Interpolation` (`Trilinear`, `Tetrahedral`), `CubeError`, `CubeIssue` — strict 1D/3D Adobe `.cube` parsing (`parse`, bounded `parse_3d`) and `O(1)` zero-alloc sampling |
| `parse.blood` | `parse_hex`, `parse_rgb`, `parse_rgb_strict`, `parse_oklch`, `lookup_named` — zero-alloc `[u8]` CSS/SVG/OKLCH color parsing, plus `to_srgb_u8_f64` |
| `color_tests.blood` | Hermetic unit tests (`tests` batch, `marks: [.Leaf]`) |
| `parse_tests.blood` | Hermetic unit tests for `parse.blood` (including a `@budget(max_heap_allocs: 0)` check) |

## Quick example

```blood
let lin = color.from_rgba_u32(0x735244ffu32).rgb()
let ap1 = color.convert_space(lin, color.ColorSpace.LinearSrgb, color.ColorSpace.AcesCg)
let lit = color.exposure(ap1, 0.5)
let back = color.convert_space(lit, color.ColorSpace.AcesCg, color.ColorSpace.LinearSrgb)
let packed = color.to_rgba_u32(back.with_alpha(1.0))
```

## Contract notes

- **Transfer independence:** Decode with `Transfer.decode` / `decode_rgb` before grading or
  converting primaries; encode back only for storage or display.
- **Extended range:** Transfer curves reflect through the origin (`copysign`), `ColorMatrix` and
  `exposure` do not clip gamuts or highlights above `1.0`, and `f64` intermediates saturate only at
  the finite `f32` boundary (`±3.4028235e38`).
- **Non-finite hygiene:** `NaN` and `±inf` input channels become `0.0`; `CubeLut.sample` clamps
  `NaN` to `domain_min`; invalid correction controls fall back to neutral; `Rgba.unpremultiply`
  returns `Rgba.clear()` when `a <= 0.0`.
- **`.cube` parsing:** Accepts LF/CRLF/CR, an optional UTF-8 BOM, full-line or trailing `#`
  comments, and matching DaVinci Resolve `LUT_1D_INPUT_RANGE` / `LUT_3D_INPUT_RANGE` headers as
  uniform domain bounds (one 1D or 3D table per file; combining with `DOMAIN_MIN` / `DOMAIN_MAX`
  is rejected as duplicate). `parse_3d` enforces `max_side` before reserving storage and returns
  the red-fastest `(side, domain_min, domain_max, data)` tuple without copying samples.
