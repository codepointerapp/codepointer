# ui.tokens

Zero-C, zero-FFI shared UI tokens, key vocabulary, cell-lane layout constants, whole-cell `Area`, and grapheme-aware text wrapping/truncation (`namespace ui.tokens`; `caps: []`). Shared across `pkg/ui`, `pkg/terminal`, and `pkg/tui`.

## Key files

- `package.blood` — package manifest
- `keys.blood` - shared `KEY_*` and `MOD_*` tables
- `cell_bits.blood`, `area.blood` — packed 16-byte terminal cell-lane constants, SGR/color bits, and whole-cell `Area`
- `kitty.blood` - shared Kitty Unicode placeholder (`KITTY_PLACEHOLDER`), `KITTY_DIACRITIC_COUNT`, and 297-entry diacritic lookup (`kitty_diacritic_index`)
- `pt64.blood` — signed fixed-point `1/64` pt `Pt64` coordinates and dimensions
- `theme.blood`, `spec.blood` - surface/ink roles, `TokColor` and `FontSlot`, flat design-scale
  constants, and WCAG 2.1 contrast helpers
- `bidi.blood`, `measure.blood`, `text.blood`, `rich_text.blood` — UAX #9 bidi classes, cluster-boundary truncation, grapheme/width-aware wrapping, and `Pt64` rich-text layout
- `*_tests.blood` — unit tests (`pt64_tests.blood`, `rich_text_tests.blood`, `spec_tests.blood`, `text_tests.blood`, `theme_tests.blood`, `tokens_tests.blood`)

## Check & test

```sh
blood check pkg/ui/tokens/
blood test pkg/ui/tokens/
```
