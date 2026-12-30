# vt

A pure-Blood VT500/xterm terminal emulator (`namespace vt`, `caps: []`, zero FFI, zero `unsafe`) that depends only on `std` and `ui.tokens`.

It is kept separate from [`pkg/terminal`](../terminal/), the TUI client and host library, so headless tests and CLI binaries pay no emulator overhead and no FFI capability is granted to untrusted PTY byte streams. It is consumed by [`pkg/ui/terminal`](../ui/terminal/), which backs the [`apps/bterm`](../../apps/bterm/) application.

## Capabilities

- **Compact cells:** 8-byte `Cell` values and 16-byte `RowMeta` headers hold Unicode scalars, wide cells, styles, colors, hyperlinks, and semantic tags.
- **Paged scrollback:** fixed 256 KiB cell pages with byte-capped retention and zero-allocation warm page reuse; side tables stay lazy on plain ASCII pages.
- **Fast, strict parsing:** a `u8x32` SIMD printable-ASCII path plus inline CSI fast paths, backed by a Paul Williams VT500 state machine and strict RFC 3629 UTF-8 decoding. Feeds are chunk-boundary invariant.
- **Terminal behavior:** SGR (`;` and `:`, 16/256/RGB, BCE, underline styles), cursor/erase/insert/delete/scroll operations, margins, tab stops, DEC Special Graphics, alternate screens, `DECSC`/`DECRC`, extended modes and replies, soft-wrap resize reflow, and `DECSWL`/`DECDWL`/`DECDHL` line sizes.
- **Renderer support:** dirty-row tracking, monotonic wrapping generations, and incremental renderer-ready `Snapshot` data with merged background, cell, and link runs.
- **Protocols and encoding:** extended OSC and `OSC 133` prompt marks, `XTGETTCAP`/`DECRQSS` and streaming `tmux -CC` DCS, Kitty graphics and Unicode placeholders, custom PUA glyphs (`ESC _ 25a1`), and outbound key, mouse, paste, focus, resize, and color-scheme encoders.
- **Text tools:** character/word/line/block selection with sanitized HTML, budgeted literal search across soft wraps, and replayable VT, plain-text, and HTML export.
- **Optional scrollback compression:** incremental idle compression of cold pages using a versioned `BVTP` v1 layout over `std.compress.zstd`, exposed through `Terminal.compress_cold_scrollback`, `Terminal.decompress_all_scrollback`, and `Terminal.scrollback_stats`.

## Quick start

```blood
let t = vt.Terminal.new(24u64, 80u64)
t.feed_str("hello \x1b[1;32mworld\x1b[0m\r\n")
let line = t.row_text(0u64)
let bold_green = t.style_at(0u64, 6u64)
t.clear_dirty()
```

## Limits and contract

- Scrollback defaults to 10,000 lines (2,000 on `wasm32`; width multiplier clamped to `80..=240`, line cap `10,000,000`), and caps at 1 GiB of cell storage; the cap excludes row metadata and per-page side tables.
- OSC payloads are capped at 16 KiB; queued events are capped at 1,024 entries (256 reserved for replies), plus a separate 65,536-entry bucket for all `tmux -CC` control-mode frames (whose `Enter`/`Exit` lifecycle events are never dropped).
- Plain `Terminal.feed` rejects external Kitty `t=f/t/s` transfers with `ENOTSUP`; hosts handle them through `Terminal.feed_until_kitty_transfer` and `Terminal.complete_kitty_transfer`.
- Hosts can call `std.mem.trim_heap()` after an idle compression pass or when a background tab detaches to return freed heap pages promptly, as `pkg/ui/terminal` does.
- `pkg/vt` itself has `caps: []` and no FFI (`test_caps: [.Env]` is used only for `test_deps` round-trip checks against `pkg/terminal`). See [`INTERFACE.md`](INTERFACE.md) for full invariants, coordinate conventions, and behavioral contracts.
