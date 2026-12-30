# `pkg/vt` Interface Contract

Pure-Blood VT500/xterm emulator (`namespace vt`, `caps: []`, zero FFI, zero `unsafe`).
Depends only on `std` and `ui.tokens` (for `ATTR_*`, `COLOR_TAG_*`, `MOD_*`, `KEY_*`, `WidthMethod`, and text width helpers).

## 1. Layout & Performance Invariants (Do Not Break)

- `size_of<Cell>() == 8`, `align_of<Cell>() == 8`. `raw == 0` is an empty cell in the default style.
  `Cell.raw` is sealed (`priv raw: u64`); cross-type callers use `Cell.raw()` / `Cell.from_raw()`.
- `size_of<RowMeta>() == 16`, `align_of<RowMeta>() == 8`.
- `size_of<Style>() == 16`. `Style.attrs` stores only `STYLE_ATTR_MASK`
  (`bold | dim | italic | blink | reverse | hidden | strike | overline`). Underline state lives
  solely in `Style.underline: Underline` (never mirrored into `ATTR_UNDERLINE` / `ATTR_UNDERCURL`).
- `RowId.raw`, `RowGen.raw`, and `KittyFlags.bits` are `priv` (packed colors use `ui.tokens.PackedColor`).
- `feed.blood` keeps the `u8x32` SIMD printable-ASCII fast path (`widen_ascii_cells`) and zero-alloc
  steady-state page recycling (`vt_warm_feed_zero_alloc` budget: `max_heap_allocs: 0`).
  - `feed_active` falls back to `feed_one_byte` whenever `!(p.state is .Ground)`, `utf8_need != 0`,
    `modes.insert_mode`, `modes.left_right_margin`, `s.has_single_shift()`, or `s.active_is_dec_graphics()`. When
    `s.has_active_link()` is true, `emit_linked_ascii` batches printable ASCII runs when the target
    row has no `ROW_HAS_HYPERLINK` overlap at or past `s.cursor.col` (`col >= meta.used_cols`),
    `try_fast_osc` handles fast-path OSC sequences, and everything else falls back to `feed_one_byte`.
  - `try_fast_csi` returns `0` immediately when `modes.left_right_margin` is true.
  - `Screen.cached_ascii_base` embeds `screen_pen_bits(s)` (`s.semantic` and the `DECSCA` flag `s.protected`) via
    `ascii_cell_base_pen(sid, has_link, screen_pen_bits(s))`, so OSC 133 tagging and cell protection keep the SIMD fast path active.
- `row_budget_bytes(cols)` returns `size_of<RowMeta>() + size_of<Cell>() * min(cols, MAX_COLS)` (`16 + 8 * cols`), used by `default_scrollback_bytes` and byte-capped `PageList` sizing.
- `default_scrollback_lines()` (used by `Config`'s default, `Config.new`, and `Terminal.new`) returns `DEFAULT_SCROLLBACK_LINES_WASM` (`2,000`) when `std.os.target_os() == 3` (`wasm32`) and `DEFAULT_SCROLLBACK_LINES` (`10,000`) on all other targets.
- `Palette.default_dark()` and `PromptMarks.new()` perform zero heap allocations until `Palette.set(.Palette(_), _)`
  or `PromptMarks.record(...)` is called.
- `KittyStack` is inline (`[u8; 8]`, `KITTY_STACK_CAP = 8`), zero heap allocations. Pushing onto a full
  stack evicts the oldest entry (index `0`).

## 2. Coordinate Spaces & Ownership

- **Viewport row (`row`):** `0..s.rows`, shifted by `s.scroll_offset` (`0` = live bottom). Convert with `Screen.viewport_abs_row(row)`.
- **Live row:** `0..s.rows`, ignoring `scroll_offset`. Convert with `Screen.live_abs_row(row)`.
- **Absolute row (`abs_row`):** `0..s.pages.total_rows` (`0` = oldest retained scrollback row).
  `Selection` (`AbsPoint`), `PromptMark`, and `SearchMatch` store absolute rows.
- **Row identity:** `RowKey { id: RowId, gen: RowGen }`. Primary IDs are odd (`1, 3, 5, ...`),
  alternate IDs are even (`2, 4, 6, ...`), and `RIS` continues from `next_row_id` so keys never collide
  across screens or resets.
- **Half-open ranges:** `BgSpan`, `LinkSpan`, `CellRun`, and `SearchMatch` use half-open `[start_col, end_col)`.
- **Inclusive endpoints:** `Selection` spans inclusive `[start, end]` after `Selection.ordered()`.
- **Sinks (`*_into`):** take `mut out` as the final parameter and append (encoders) or overwrite/reuse
  in place (`build_snapshot_into`, `Terminal.drain_events`).
- **Ownership:** `Terminal.set_palette(move palette)` and `TermSink.push_event(move ev)` take ownership.
  All read accessors borrow `Terminal` / `Screen` and clone only the returned `str` / `Hyperlink` / `Snapshot`.
- **Single-namespace helper naming:** all files in `pkg/vt/` share `namespace vt`. In Blood, free `priv fn`
  items obey the namespace's one-owner rule across sibling files. Give new free `priv fn` / `priv const` / `priv struct` / `priv enum` items distinct descriptive names (or attach helpers as `priv fn Type.helper(...)`, which stay file-local).

## 3. Module Behavioral Seams

### 3.1 `reflow` (`pkg/vt/screen/reflow.blood`)
```blood
pub fn screen_reflow_resize(
    mut s: Screen,
    new_rows: u64,
    new_cols: u64,
    modes: Modes,
    mut saved_ext: Option<SavedCursor>,
)
```
- Called by `Terminal.resize_with_pixels` for `t.primary` only (`t.alt` continues to crop/pad via `screen_resize`,
  clearing `t.alt.selection` and `t.alt.marks`).
- Must clamp `(new_rows, new_cols)` to `MIN_DIM..=MAX_ROWS` / `MIN_DIM..=MAX_COLS`.
- When `new_cols == s.cols`, may delegate to `screen_resize` (height-only adjust) and remap `s.saved`,
  `saved_ext`, `s.marks`, and `s.selection` through `ResizeMap` (dropping evicted items).
- When `new_cols != s.cols` and `modes.autowrap` (`DECAWM`, `?7`) is off, delegates to the crop/pad
  `screen_resize` path instead of soft-wrap reflowing (still remapping saved cursors, marks, and selection).
- When `new_cols != s.cols` and `modes.autowrap` is on, reconstruct logical lines by joining consecutive rows linked by `ROW_WRAP`,
  ignoring trailing `WideHead` wrap spacers, trimming trailing empty default-style cells on the last row
  of each logical line (never dropping non-default BCE background cells), and re-wrapping to `new_cols`:
  - Re-insert a `WideHead` spacer + `ROW_WRAP | ROW_HAS_WIDE` when a 2-column cell cannot fit in the last column
    (if `new_cols == 1`, replace 2-column cells with a blank 1-column slot without `WideTail` or hyperlink binding,
    matching `screen_put_scalar` and `libghostty-vt`).
  - Re-intern styles, graphemes, and hyperlinks onto destination pages.
  - Preserve `s.scroll_offset` relative to content when scrolled back (clamped to `0..=scrollback_len()`),
    reset `scroll_top = 0`, `scroll_bottom = new_rows - 1`, `scroll_left = 0`, `scroll_right = new_cols - 1`,
    update `tabs` and `dirty` bitset, invalidate row/style caches, and call `mark_all_dirty()`.
  - Track and remap `s.cursor`, `s.saved`, `saved_ext`, `s.marks` (via `PromptMarks.remap`),
    and `s.selection` (via `selection_remap`). Never emit `.None` for `s.cursor`: when pushed above the
    active viewport top (both width-changing reflow and height-only `rf_height_only_resize`), reset to
    `(0, 0)` and, for the live cursor when `pending_wrap` was set before resize, advance one column
    (`(0, 1)` with `pending_wrap = false`, or `(0, 0)` with `pending_wrap = true` when `new_cols == 1`),
    matching `libghostty-vt` 1.1.0.
  - Match `libghostty-vt` 1.1.0 resize ordering and trailing-blank/BCE accounting:
    - When `!has_scrollback || old_sb == 0`, retain at most `min(old_rows, new_rows)` trailing blank rows
      (still deferring trailing no-text/BCE-only trimming until after width reflow when widening while shrinking
      height, and keeping `new_rows` pre-allocated rows).
    - When `has_scrollback && old_sb > 0` and shrinking columns (`new_cols < old_cols`), height adjusts before
      width reflow: trailing no-text (BCE-only or blank) rows above `max(old_sb + new_rows, old_cur_abs + 1)`
      are trimmed upfront when `new_rows < old_rows` (crossing `ROW_WRAP` just like `screen_resize`, with
      `rf_clear_last_row_wrap` clearing any dangling final-row wrap), while growing taller with
      `old_cur_row + 1 < old_rows` appends `new_rows - old_rows` blank rows; width reflow then subtracts
      soft-wrap continuation rows in `[emitted_sb - raw, emitted_sb)` from those trailing blanks.
    - When `has_scrollback && old_sb > 0` and widening columns (`new_cols > old_cols`), width reflow runs at
      `old_rows` before height adjusts: letting `sb_end = emitted_sb + 1` if `old_sb` landed mid-row
      (`col > 0`) on its predecessor's line (else `emitted_sb`) and
      `need1 = max(0, old_rows - max(0, emitted_content - sb_end))`, post-width scrollback is
      `sb_c = max(max(0, emitted_content - old_rows), min(max(0, cur_out_row - old_cur_row), max(0, sb_end - cont1)))`
      where `cont1` counts soft-wrap continuation rows in `[sb_end - need1, sb_end)`. Height then adjusts
      from `sb_c + old_rows`: shrinking trims trailing no-text emitted rows (including BCE-only tails) down to
      `max(sb_c + new_rows, cur_out_row + 1, last_text_end)` (preserving surviving BCE cell styles), and
      growing pads `new_rows - old_rows` bottom blanks iff `sb_c > 0 && old_cur_row + 1 < old_rows`.
    - Intentional invariant divergences vs `libghostty-vt` 1.1.0: `pkg/vt` stores a single `ROW_WRAP` bit per
      row (no separate desyncable `wrap_continuation` flag cleared or left behind by `ED` (`ED 0`/`ED 1`/`ED 2`) when `old_sb - 1` still
      has `ROW_WRAP`), never leaves a dangling `ROW_WRAP` on the final retained row, and never merges
      distinct lines across a blank soft-wrapped continuation row on a subsequent resize.
  - Keep `s.pages.total_rows >= new_rows` and respect `s.has_scrollback` / `s.max_bytes` (when `Scrollback.Disabled`,
  trim trailing blank rows below the cursor and retain the last `new_rows` emitted rows so `scrollback_len() == 0`).

### 3.2 `marks` (`pkg/vt/protocol/marks.blood`)
- `MAX_PROMPT_MARKS = 2000`. Entries live in a ring buffer sorted in ascending `(abs_row, col, seq)` order (prior to `u64`
  rollover) so navigation stays exact after backward cursor motion, while nonzero insertion sequence `seq` (starting at `1`,
  skipping `0` on `u64` rollover) tracks chronological age. Eviction and `remap` sorting compare unsigned `seq` values, and
  `record` places new or replaced marks at the end of their `(abs_row, col)` group, so chronological eviction and ascending
  `seq` order at equal coordinates are not guaranteed across `u64` rollover.
- `PromptMarks.record(mut m, mark)`: inserts `mark` in sorted order. When an entry with the same `(abs_row, col)` and phase
  kind already exists, replaces it at the end of its `(abs_row, col)` group (keeping distinct phase kinds and clearing its
  associated exit code) without evicting; only a new insertion when `len() == MAX_PROMPT_MARKS` drops the entry with the
  smallest unsigned `seq` first (chronologically oldest prior to rollover). Recording `.Output { exit_code: .Some(code) }`
  also attaches `code` as the latest explicit exit code on the most recently recorded `.Prompt` entry if it is still
  retained, before any insertion or eviction (matching by `seq`; guaranteed prior to `u64` rollover).
- `PromptMarks.evict_before(mut m, evicted_rows)`: called automatically by `ops.blood` (`screen_scroll_up_ext`, `ED 3`)
  and `Terminal.clear_scrollback` whenever rows are evicted from the front of `PageList` (only when `len() > 0`).
  No-op when `evicted_rows == 0` or empty. Drops entries with `abs_row < evicted_rows`; subtracts `evicted_rows` from survivors.
- `PromptMarks.remap(mut m, targets: [Option<MarkTarget>])`: `targets.len() == m.len()` (if shorter, treat missing as `.None`).
  Replaces `(abs_row, col, row_id)` for `.Some(t)`, drops `.None` entries, preserves `phase`, `seq`, and associated
  prompt exit codes, and re-sorts into ascending `(abs_row, col, seq)` order if remapping reordered any entries.
- `PromptMarks.get(m, idx)`: returns the `PromptMark` at sorted `(abs_row, col, seq)` index `idx`, or `.None` if out of bounds.
- `PromptMarks.exit_code_at(m, index)`: returns the latest explicit `OSC 133 ; D ; <code>` exit code associated
  chronologically (prior to `u64` rollover) with the `.Prompt` entry at sorted `index`, or `.None` for non-`.Prompt` entries (including `.Output`,
  whose own code lives on `PromptPhase.Output`), unfinished prompts, and out-of-bounds `index`.
- `PromptMarks.sequence_at(m, index)`: returns the emission sequence number `seq` of the mark at sorted `index`, or `.None`
  if out of bounds.
- `PromptMarks.prev_prompt(m, abs_row)`: returns the largest `e.abs_row < abs_row` where `e.phase is .Prompt`, else `.None`.
- `PromptMarks.next_prompt(m, abs_row)`: returns the smallest `e.abs_row > abs_row` where `e.phase is .Prompt`, else `.None`.
- `Terminal.prompt_marks(t) -> view PromptMarks from { t }`: borrows the active screen's `PromptMarks` in sorted
  `(abs_row, col, seq)` order.

### 3.3 `snapshot` (`pkg/vt/snapshot.blood`)
```blood
pub fn build_snapshot_into(t: Terminal, mut out: Snapshot)
```
- Reads the active screen (`t.primary` or `t.alt`) according to `t.modes.screen`.
- Does **not** mutate `t` (does not clear dirty bits; caller calls `t.clear_dirty()` after consuming).
- Sets `size`, `generation = t.generation()`, `screen = t.modes.screen`, `sync_output = t.modes.sync_output`,
  `scroll = ScrollInfo { scrollback_len, viewport_offset, viewport_rows: rows }`.
- `cursor`:
  - `.Hidden` if `!s.cursor.visible` or `!t.modes.cursor_visible`.
  - Else if `s.scroll_offset > 0` and `s.cursor.row + s.scroll_offset >= s.rows`, `.ScrolledAway`.
  - Else `.Visible { row: s.cursor.row + s.scroll_offset, col: s.cursor.col, shape: s.cursor.shape, blink: s.cursor.blink }`.
- Incremental reuse: `Terminal.instance_id()` returns a process-unique nonzero `u64` (via `std.sync.next_unique_id()`,
  preserved across `RIS`) so callers reusing `out` across terminals cannot alias cached rows.
  Callers reusing `out` must leave its cached `RowSnapshot` contents unmodified (or pass
  `Snapshot.empty()`).
  If `out.size == size && out.screen == screen && out.rows.len() == rows` (and `instance_id` matches),
  first check for a full-viewport scroll (`rows >= 2`): when slot `0` kept neither its exact
  `RowKey` nor its nonzero `RowId`, look for an exact `RowKey` match (with a nonzero `RowId`) for
  the first visible row in `out.rows[1..rows]`, or else (when slot `rows - 1` kept neither its exact
  `RowKey` nor its nonzero `RowId`) for the last visible row in `out.rows[0..rows - 1]`. When one
  matches, every visible page is non-cold, and every slot changed `RowKey`, `out.rows` is rotated in
  place before matching; otherwise rotation is skipped (for example on cold pages or partial scrolls
  where any slot kept its `RowKey`). Then, for each row `r`, compare the row's `RowKey` with
  `out.rows[r].key`:
  - If equal (and, after rotation, the row has a nonzero `RowId`), keep `bg_spans`/`runs`/`links`
    untouched, refresh `wrapped` and `line_size`, and set `out.rows[r].dirty = true` when rotated or
    `false` otherwise.
  - Otherwise rebuild `bg_spans`, `runs`, `links` in place (clearing and reusing existing `Vec` capacity),
    update `key`, `wrapped`, and `line_size`, and set `dirty = true`.
- `out.dirty`: `.Clean` if zero rows were dirtied and cursor/scroll/size/screen/generation match;
  `.Full` if `instance_id`/size/screen changed, `out.rows` was empty, or all rows were dirtied
  (including after a scroll rotation); otherwise `.Partial`.
- `bg_spans`: merge adjacent columns with identical non-default background `Color` (from `resolve_cell_style`).
  Does not emit a separate span for `ATTR_REVERSE` when the cell's foreground is `Color.Default`
  (renderers inspect `ATTR_REVERSE` on `CellRun.style` and swap against the theme fg/bg).
- `runs`: merge adjacent printable columns sharing identical resolved `Style` and `pinned` flag;
  skip `WideTail` and `WideHead` (extending `end_col` across `Wide`'s 2 columns); emit UTF-8 text;
  set `pinned = true` for non-ASCII scalars, wide cells, and graphemes; skip trailing default-empty cells.
- `links`: merge adjacent columns with `has_hyperlink()` and identical `(id, uri)`.

### 3.4 `encode` (`pkg/vt/encode.blood`)
- All `*_into` functions **append** to `out` (do not clear `out`).
- `KeySide { Either, Left, Right }` and `KeyMods.alt_side: KeySide` (defaulting to `.Either` in `KeyMods.none()`
  and `KeyMods.from_ui_bits()`; helper `KeyMods.with_alt_side(m, side)`) distinguish left vs right Alt/Option:
  `OptionAsAlt.Left` rejects `.Right`, `OptionAsAlt.Right` rejects `.Left`, `.Either` matches both, and
  `win32-input-mode` maps `.Right` to `RIGHT_ALT_PRESSED` (`0x01`) and `.Left`/`.Either` to `LEFT_ALT_PRESSED`.
- `encode_key_into(ev, config, mut out)`:
  - When `config.kitty.is_empty()`: legacy xterm/VT encoding (ignore `KeyAction.Release`; respect `app_cursor`,
    `app_keypad`, `newline_mode` for Enter, `modify_other_keys`, `option_as_alt`, and `ev.text` for printable chars),
    or `win32-input-mode` when `modes.win32_input` is active (physical Vk/Sc from `ev.key`, UTF-16 code units from
    `ev.text`, `ENHANCED_KEY` on extended keys, suppressing unsupported keys rather than emitting `0;0;0`).
  - When `!config.kitty.is_empty()`: Kitty keyboard protocol using `ui.tokens.KEY_*` constants where applicable,
    respecting `disambiguate`, `event_types` (emit `:2` repeat, `:3` release including CSI u on release; suppress
    release when unset), `alternate_keys` (`shifted_key` gated on `mods.shift`, `base_layout_key` independent),
    `report_all`, and `report_text` (never on release or with ctrl/alt/super; control scalars filtered).
- `encode_mouse_into(ev, modes, mut out)`:
  - When `modes.mouse_tracking is .None`: if `modes.screen is .Alternate && modes.alt_scroll`, map `WheelUp`/`WheelDown`
    presses to 3× Up/Down arrow (`ESC [ A/B` or `ESC O A/B` per `app_cursor`); otherwise append nothing.
  - Respect tracking filter (`X10`: press only, strips modifiers, rejects wheel/release/move and `Extra` buttons;
    `Normal`: press/release/wheel; `Button`: + move while button != `None`; `Any`: + all moves).
    Only `Extra(0..=1)` are encoded (codes `128..=129`); higher `Extra` indices are rejected without aliasing.
  - Encode per `modes.mouse_encoding` (`X10`, `Utf8`, `Sgr`, `Urxvt`, `SgrPixel`). Coordinates in `MouseEvent`
    are 0-based; cell wire formats validate before `+1`/`+32` (omitting `X10` coords `>= 223`, `Utf8` coords `>= 2015`,
    and `Sgr`/`Urxvt` coords `== u64::MAX`), while `SgrPixel` ignores cell coords and emits 1-based
    pixel coordinates (`px_x + 1`, `px_y + 1`) matching xterm mode 1016 and `pkg/terminal`
    (`kitty` and `libghostty-vt` 1.1.0 emit 0-based).
- `encode_paste_into(text, bracketed, mut out)`:
  - Replaces unsafe termios/C0 control bytes (including `NUL`, `ESC`, `DEL`) and UTF-8 C1 controls
    (`U+0080..=U+009F`, `0xC2 0x80..0x9F`) with spaces, normalizes `\r\n` and `\n` to `\r` when
    unbracketed, and wraps in `\x1b[200~`..`\x1b[201~` when `bracketed` is true.
- `encode_focus_into(focused, modes, mut out)`: emit `\x1b[I` / `\x1b[O` only when `modes.focus_events` is true.
- `encode_resize_report_into(size, pixel_size, mut out)`: emit `\x1b[48;<rows>;<cols>;<h_px>;<w_px>t`
  (`h_px = 0`, `w_px = 0` when `pixel_size` is `.None`).
- `encode_color_scheme_report_into(scheme, mut out)`: emit `\x1b[?997;1n` for `.Dark`, `\x1b[?997;2n` for `.Light`.
- `check_paste(text) -> PasteCheck`:
  - `has_newline`: contains `\n` or `\r`.
  - `has_control`: contains any byte `< 0x20` (excluding `\t`, `\n`, `\r`) or `0x7F` or C1 (`0xC2 0x80..0x9F`).
  - `has_bracket_end`: contains `\x1b[201~`.
  - Returns `.Safe` iff all three are false.

### 3.5 `select` (`pkg/vt/screen/select.blood`)
- `Selection.ordered()` returns `(start, end)` sorted by `(abs_row, col)`.
- `Screen.selection_line_range(s, sel) -> Option<(u64, u64)>`: orders `sel` via
  `Selection.ordered()`, returns `.None` when `s.pages.total_rows == 0` or
  `start.abs_row >= s.pages.total_rows`, clamps `end.abs_row` to `s.pages.total_rows - 1`, and
  returns the inclusive `(lo, hi)` absolute row range expanded across `ROW_WRAP` regardless of
  `sel.kind` (endpoint columns are ignored). Shares the `PageReadCache` wrap-walk helper with
  `.Line` selection extraction (zero heap allocation when `s.pages.cold_count == 0`).
- `selection_extract_text(s, sel)`:
  - Clamp endpoints to `0..s.pages.total_rows` and `0..s.cols` (return `""` if `total_rows == 0` or completely out of range).
  - `Char`: `start..=end` (if a `WideTail` is included at the boundary, include its `Wide` lead cell without duplicating).
  - `Word`: expand `start` left and `end` right across contiguous word characters (or non-word/whitespace classes) on their rows.
  - `Line`: expand `start.col = 0` and `end.col = s.cols - 1` (joining soft-wrapped logical lines).
  - `Block`: rectangular `[min(c0, c1)..=max(c0, c1)]` across `start.abs_row..=end.abs_row`, always `\n`-separated.
  - Join consecutive rows linked by `ROW_WRAP` with no `\n` (except `Block`), skip `WideTail`/`WideHead`, trim trailing
    unwrapped empty/space cells.
- `selection_extract_html(s, sel, palette)`: HTML-escape `&`, `<`, `>`, `"`, `'` and emit every scalar `>= 0x80` as a
  decimal numeric entity (`&#<n>;`, mapping surrogates and scalars `> 0x10FFFF` to `&#65533;`), wrapping non-default
  styled runs in `<span style="...">` with inline CSS matching `pkg/vt/format/html.blood` and resolved hex `#rrggbb`
  colors from `palette` (resolving fg/bg against palette `Foreground`/`Background` before swapping under
  `ATTR_REVERSE`; wrapped in `<pre>...</pre>`).
- `selection_evict_before(sel, evicted_rows)`: if `evicted_rows == 0`, return `.Some(sel)`.
  If `anchor.abs_row < evicted_rows || focus.abs_row < evicted_rows`, return `.None`;
  otherwise subtract `evicted_rows` from both.
- `selection_remap(sel, new_anchor, new_focus)`: if both are `.Some(a)` and `.Some(f)`, return
  `.Some(Selection { anchor: a, focus: f, kind: sel.kind })`; else `.None`.

### 3.6 `search` (`pkg/vt/screen/search.blood`)
- Case-sensitive literal UTF-8 substring search across logical lines (rows joined by `ROW_WRAP` can match
  across soft-wrap boundaries, reporting `abs_row` and `[start_col, end_col)` of the match start row/columns).
- Empty `needle` yields zero matches and returns `.Done` immediately.
- Uses a streaming KMP matcher with a bounded `O(needle_len)` circular ring of source cell positions
  (`O(text_len + needle_len)` time, `O(needle_len)` memory).
- `search_step(s, mut state, max_rows, mut out)` processes at most `max_rows` physical rows (minimum 1 if `max_rows == 0`),
  appends `SearchMatch` entries in ascending `(abs_row, start_col)` order, and returns `.Continue` or `.Done`.
  If `s` is mutated between calls (detected via `s.generation` or `s.reflow_gen`), pending cross-row KMP/ring state
  is reset, reflow/reset restarts from row 0, and front scrollback eviction shifts row indices using the exact
  `s.evicted_rows` counter so scanning never goes out of bounds; caller-owned entries already present in `out` on
  the first `search_step` call are preserved across eviction rebasing and reset truncation (clamped if shrunk).
  Callers should restart search via `search_start` after mutation if a line may have been edited mid-search.
- `search_find_all(s, needle)` returns all matches in `s`.
- Private fields of `SearchState` may be changed freely by the `search` worker.

### 3.7 `format` (`pkg/vt/format.blood`)
- `DEFAULT_PERSIST_ROWS = 2000`.
- Reads the active screen (`t.primary` or `t.alt`). On `primary`, starts at
  `start_row = if sb > max_scrollback_rows { sb - max_scrollback_rows } else { 0 }` through `total_rows - 1`.
  On `alt`, emits `0..rows - 1`.
- `format_terminal_plain`: trimmed rows separated by `\n` (omitting `\n` across `ROW_WRAP`, preserving trailing
  spaces on soft-wrapped rows), stripping `WideTail`/`WideHead`, expanding graphemes.
- `format_terminal_vt`: replayable VT stream emitting minimal delta SGR sequences (resetting before newline/end when non-default),
  OSC 8 hyperlinks (stripping C0, DEL, and UTF-8 C1 controls from id/URI), wide/grapheme text (toggling `?2027` as needed
  and pinning interior narrow clusters whose Unicode width is 2 with temporary `DECLRMM`/`DECSLRM` + `?7l`),
  BCE trailing fills (clearing wrapped-scroll BCE taint), `ROW_WRAP` / `pending_wrap` preservation (including horizontal
  margin `scroll_right`, `pending_wrap` outliving `DECLRMM`, `WidePrimary` straddling `scroll_right`, and saved/live
  `pending_wrap` on `WideHead`), `DECSTBM`/`DECLRMM`/`DECSLRM`, `DECSC` saved cursor,
  active charsets/style, cursor shape/visibility, `DECOM`, `DECAWM`, and `?2027` restoration
  so feeding the output into a fresh `Terminal` of the same dimensions reproduces the visible text, styles, and cursor.

### 3.8 `ops` (`pkg/vt/ops.blood`)
- Locked dispatch signatures called by `feed.blood`:
  - `screen_execute_c0(mut s: Screen, modes: Modes, mut sink: TermSink, b: u8)`
  - `screen_dispatch_esc(mut s: Screen, mut modes: Modes, csi: CsiParams, mut sink: TermSink, final_b: u8)`
  - `screen_dispatch_csi(mut s: Screen, mut modes: Modes, csi: CsiParams, mut sink: TermSink, pixel_size: Option<PixelSize>, final_b: u8)`
  - `screen_dispatch_osc(mut s: Screen, modes: Modes, mut sink: TermSink, mut palette: Palette, term: OscTerminator, payload: [u8])`
  - `screen_put_scalar(mut s: Screen, modes: Modes, cp_in: u32)`
  - `screen_apply_sgr(mut s: Screen, csi: CsiParams)`
  - `apply_sgr_basic(mut st: Style, code: u64)`
  - `decode_sgr_ext_semi(kind: u64, rem: u64, a: u64, b: u64, c: u64, mut target: ui.tokens.PackedColor) -> u64` and
    `set_sgr_ext_color(mut st: Style, code: u64, col: ui.tokens.PackedColor)`: shared semicolon-form extended-color
    decoder used by `parse_sgr_ext_color` (`ops.blood`) and `try_fast_csi` (`feed.blood`). Truncated
    colon-indexed forms (`38:5;1m`, `48:5;1m`, `58:5;1m`) stop the colon subparameter group at `;`,
    intentionally leaving the existing color unchanged and applying the trailing `;` attribute (unlike
    `libghostty-vt` 1.1.0, which accepts mixed colon/semicolon separators and parses `;1` as palette index `1`).
  - `screen_set_cursor(mut s: Screen, modes: Modes, row_1: u64, col_1: u64)`
  - `screen_resize(mut s: Screen, new_rows_in: u64, new_cols_in: u64, modes: Modes) -> ResizeMap`
  - `remap_saved_cursor(mut sc: SavedCursor, new_rows_in: u64, new_cols_in: u64, rmap: ResizeMap)`
  - `term_flush_action(mut t: Terminal)` / `term_hard_reset(mut t: Terminal)`
- Preserve zero-alloc steady feed (`vt_warm_feed_zero_alloc`) and chunk-boundary equivalence!
- Implement:
  1. `DECLRMM` (`CSI ? 69 h/l`) and `DECSLRM` (`CSI Pl ; Pr s`, disambiguated from `SCOSC` when `modes.left_right_margin` is true),
     plus horizontal margin clamping on `CUF`/`CUB`, `CR`/`BS`/`HT`, `DECOM`, wrap, `IL`/`DL`/`SU`/`SD`, `ICH`/`DCH`, `DECIC`/`DECDC`, and `BI`/`FI`. `ED`/`EL`/`ECH` ignore horizontal margins and erase across `[0, s.cols)` (`ECH` still stops at the effective row width on `DECDWL`/`DECDHL` rows), `VPR`/`HPR` clamp to screen bounds outside `DECOM`, and `CBT` stops at `0` outside `DECOM`, matching `libghostty-vt`.
     Reset `scroll_left = 0; scroll_right = s.cols - 1` on both primary and alternate screens when disabling `?69` or on
     `DECSTR` (`DECSTR` also resets `scroll_top..scroll_bottom` on both screens), and on the active screen for `DECALN`
     (`DECALN` also clears `s.style.attrs`, `underline`, and `underline_color` while keeping `fg`/`bg` and `active_link`,
     filling the viewport with unlinked `'E'` cells in that style, matching `libghostty-vt` 1.1.0),
     `RIS`, initial `EnterAlt`, and resize. Repeated `?1049h` while already on the alternate screen (matching `libghostty-vt`)
     saves `alt.saved`, clears the alt grid along with `alt.selection` and `alt.marks`, and preserves `primary.saved`,
     `DECLRMM`, and existing alt scroll margins (`scroll_left..scroll_right`).
  2. Additional DEC private modes & `DECRQM` (`query_dec_mode -> DecrqmStatus`):
     `?5` (`reverse_video`), `?9`/`?1000`/`?1002`/`?1003` (`mouse_tracking`),
     `?80` (`sixel_display`; `DECSDM`, VT382 / xterm >= 369 polarity: default `false` scrolls
     sixel images from the cursor, `true` anchors at top-left `(0, 0)` of the active screen
     without scrolling or moving the cursor; reset on `RIS`, preserved by `DECSTR`),
     `?1005`/`?1006`/`?1015`/`?1016` (`mouse_encoding`), `?1007` (`alt_scroll`),
     `?2031` (`color_scheme_reports`), `?2048` (`in_band_resize`; enabling immediately queues
     `CSI 48 ; rows ; cols ; h_px ; w_px t`, using `0` when `pixel_size` is unset), `?9001` (`win32_input`).
     ANSI modes also include ECMA-48 `BDSM` (`CSI 8 h` implicit, `CSI 8 l` explicit; default `true`,
     reset on `DECSTR` and `RIS`), and ANSI `DECRQM` (`CSI Ps $ p` -> `CSI Ps ; Pm $ y`) for modes
     `4` (`insert_mode`), `8` (`bidi_implicit`), and `20` (`newline_mode`).
  3. `ESC =` (`app_keypad = true`) and `ESC >` (`app_keypad = false`), `CSI > 4 ; m m` (`modify_other_keys`),
     `CSI > flags u` (push), `CSI < n u` (pop, default 1), `CSI = flags ; mode u` (set, default mode 1=Replace),
     `CSI ? u` (reply `CSI ? <flags> u`), using `s.kitty`.
  4. `CSI ? 996 n` (color scheme DSR reply via `encode_color_scheme_report_into`),
     `CSI 14 t` (reply `CSI 4 ; h ; w t` when `pixel_size` is `.Some`), `CSI 18 t` (reply `CSI 8 ; rows ; cols t`).
  5. `OSC 4` (palette query/set), `OSC 10/11/12` (fg/bg/cursor query/set), `OSC 104/110/111/112` (reset),
     echoing `term` (`\x07` for `.Bel`, `\x1b\\` for `.St`) with `rgb:rrrr/gggg/bbbb` replies and emitting
     `Event.PaletteChanged { target, color: .Some(rgb) | .None }`.
  6. `OSC 133 ; A / B / C / D[;exit]`: for `A`, when `s.cursor.col > 0 && s.cursor.col != s.effective_left(modes)`,
     first emit a fresh line (`CR` + `LF` respecting horizontal margins, matching `libghostty-vt`). Update `s.semantic`, call `s.invalidate_style_cache()`,
     record `PromptMark` in `s.marks`, and emit `Event.PromptMark(...)`.
  7. Respect `modes.width_method()` via `ui.tokens.scalar_width` / `str_width_with` (and ZWJ/VS16/flag/GB9c width promotion
     when `modes.grapheme_cluster` is true, scanning past zero-width extenders after an `InCB=Linker` for GB9c conjuncts).
     Under `?2027h`, nonzero-width `SpacingMark` scalars (e.g. Devanagari `U+093E`) remain in their own cell rather than
     collapsing `क + U+093E` into 1 cell under `WidthMethod.Unicode`, preserving `libghostty-vt` cursor advance (`काX` -> `col == 3`).
     Right-edge narrow-to-wide promotion under `?2027h` and `DECAWM` wraps the widened cluster to the next row (with a `WideHead` spacer when full-width).
  8. `REP` (`CSI Ps b`) repeats `last_cp` (also updated when a 2-column scalar is dropped on a 1-column region), capped at `rows * cols * 2` (max `65536`)
     (reducing excess by whole row-widths outside `DECLRMM`). Under active `DECLRMM`, each actual rectangle scroll charges
     `cost = (scroll_bottom - scroll_top + 1) * cols` against a `262144`-cell budget and stops once `scroll_cells_spent + cost > 262144`,
     strictly bounding copied cells to `<= 262144` (once the rectangle is filled, non-joining repeats also skip whole row-widths mod `step`).
     On a primary screen with scrollback inside a top-anchored partial vertical region (`scroll_top == 0 && scroll_bottom + 1 < rows`,
     without `DECLRMM`), each actual scroll charges the pinned-row copy cost `cost = (rows - 1 - scroll_bottom) * cols` against the same
     `262144`-cell budget and stops before exceeding it.

### 3.9 `compress` (`pkg/vt/page/compress.blood`)
- Public types:
  - `ColdPage { row_count: u64, cols: u64, rows_cap: u64, live_bytes: u64, data: std.bytes.Bytes }`
  - `PageStorage`: `Live | Incompressible | Cold(ColdPage)` (stored on `Page.storage`; cleared to `.Live` on `Page.reset` / `Page.reset_for_cap`).
  - `CompressReport { pages_compressed: u64, pages_skipped: u64, bytes_before: u64, bytes_after: u64, has_more: bool }` (`@derive(Copy, Eq, Show)`).
  - `ScrollbackStats { live_pages: u64, cold_pages: u64, live_bytes: u64, compressed_bytes: u64, saved_bytes: u64, decode_failures: u64 }` (`@derive(Copy, Eq, Show)`).
  - `PageDecodeError`: `BadMagic | UnsupportedVersion | CorruptHeader | CorruptPayload | TrailingBytes | DecompressFailed(std.compress.zstd.Error)` (`@derive(Copy, Eq, Show)`).
- Public `Terminal` methods (primary screen only; `alt` is untouched):
  - `Terminal.compress_cold_scrollback(mut t: Terminal, max_pages: u64) -> CompressReport`
  - `Terminal.decompress_all_scrollback(mut t: Terminal)`
  - `Terminal.scrollback_stats(t: Terminal) -> ScrollbackStats`
- `ScrollbackStats` semantics & eviction stability:
  - Cold pages retain their slot in `PageList.pages` / `PageList.ring` and their `start_row`, `row_count`, and `epoch` header fields, so `PageList.locate` never decompresses and `max_pages` / `max_total_rows` retention is unaffected by compression.
  - `live_bytes`, `compressed_bytes`, and `saved_bytes` cover the currently cold (`cold_pages`) cohort so `compressed_bytes == 0` when nothing is compressed and `saved_bytes == live_bytes - compressed_bytes` always equals exact uncompressed-minus-compressed savings.
  - `decode_failures` increments whenever `PageList.materialize_page_with` fails to decode or validate a `ColdPage` (replacing it with a blank `Live` fallback page whose live rows receive distinct sequential `RowId`s from `next_row_id` and whose `links.epoch` is bumped monotonically), and stays monotonic across the `Terminal` lifetime (preserved across resize, reflow, and `RIS`). Immutable read-only fallback decodes return a temporary blank page with `RowId(0)` without incrementing `decode_failures` or `next_row_id`.
  - `Terminal.allocated_cell_bytes` sums `cells.len() * 8` across `primary` and `alt` (drops when cold or pruned free-list pages release their cell slabs).
- `BVTP` v1 binary codec (`cm_` prefix):
  - 46-byte header: magic `BVTP`, version `1u8`, reserved `0u8`, little-endian `cols`, `rows_cap`, `start_row`, `row_count`, `epoch`.
  - Followed by live cells (`start_row..row_count`, raw `u64` LE), live `RowMeta` (`id`, `gen`,
    `flags`, `used_cols`), `StyleTable.entries` (at most `MAX_STYLE_ID + 1` entries; rejecting
    non-canonical `ui.tokens.PackedColor` encodings via `canonical_packed_color`, `attrs` bits outside
    `STYLE_ATTR_MASK`, invalid underline tags, a non-default entry at index `0` or any default style
    at index `>= 1`, and duplicate entries in `1..len` when rebuilding buckets via
    `StyleTable.rebuild_buckets`), `GraphemePool` (`scalars` + `spans`, at most
    `MAX_PAGE_GRAPHEMES * MAX_GRAPHEME_SCALARS` scalars and `MAX_PAGE_GRAPHEMES` spans; rejecting
    nonzero `pad`, zero-length spans, `len > MAX_GRAPHEME_SCALARS`, and out-of-bounds spans), and
    `LinkPool` (`epoch`, entries with
    UTF-8 validation, refcounts, and aggregate byte cap `MAX_PAGE_LINK_BYTES` matching
    `LinkPool.intern_and_bind`, `free_ids`, and strictly ascending sparse
    `(cell_off: u16, link_id: u16)` bindings with refcount reconciliation; buckets rebuilt via
    `LinkPool.rebuild_buckets`, rejecting duplicate live hyperlinks sharing `(id, uri)`).
  - Compressed with `std.compress.zstd.compress_with_scratch_into` (checksummed RFC 8878 frame: single-segment up to 4 MiB, or windowed with an exact 4 MiB `Window_Descriptor` when `live_bytes > 4 MiB`) into an exact-sized `std.bytes.Bytes`. When `compressed.len() >= live_bytes`, the page stays resident and is marked `PageStorage.Incompressible` (`pages_skipped += 1`) so future ticks skip it.
  - Decoded with `scan_frame` (single frame, exact EOF, `dict_id == 0`, checksum present, `single_segment == true` — including previously encoded frames above 4 MiB — or `!single_segment` only when `live_bytes > 4 MiB` and `window == 4 MiB`, `content_size == Some(live_bytes)`), `DecodeOptions.strict_window(live_bytes, max(live_bytes, 128 KiB))`, `live_bytes <= 16 MiB`, and `decompress_with_scratch_into(..., live_bytes, ...)`, followed by strict structural validation, exact EOF, and owner verification (`cols == PageList.cols`, `rows_cap == PageList.rows_cap`, and `bump_link_epoch(decoded.links.epoch)` equal to the retained hollow `Page.links.epoch`).
- Eligibility & transparent access:
  - A primary-screen page is eligible only if it is `.Live`, is not the last appending page, is outside the live viewport plus one guard page above it (so `clear_prev_wide_head` / `clear_abs_wrap` on `sb - 1` never hit a cold page), and is outside the currently visible scrolled viewport plus one guard page above `view_top`.
  - `max_pages` bounds attempted eligible pages (`pages_compressed + pages_skipped`); `max_pages == 0` performs no allocation, compression, or free-list pruning and reports `has_more` accurately, including when more than `2` resident slabs remain on `PageList.free`.
  - Excess resident pages in `PageList.free` are pruned down to `2` warm slabs (retaining slot IDs in `free`). `Page.release_buffers` preserves `epoch` and monotonically bumps `links.epoch`, and `compress_cold_scrollback` invalidates the screen's style/link cache whenever any page is compressed or pruned.
  - `Screen.materialize_viewport` (called by `Terminal.scroll`, eviction while scrolled back, and same-width height resize) materializes any cold page covering the visible viewport plus one guard page above it and the live viewport plus one guard page above it (zero allocation when all protected pages are already live). On same-width height changes where the page-count budget is unchanged, screens with `!has_scrollback` would not acquire a nonzero `head_skip`, and any newly appended bottom rows fit within `max_pages * rows_cap` without changing eviction, `screen_resize` (and `screen_reflow_resize` / `screen_reflow_resize_with_kitty` on same-width resizes) resizes `PageList` in place; only rows inspected for trimming or trailing wrap cleanup plus pages in the final protected bands (after anchoring the scrolled viewport on reflow resizes) are materialized, leaving other cold pages compressed, and height-only `PromptMark` remapping keeps each mark's recorded `row_id` on still-cold rows while refreshing resident rows from row metadata (so a corrupt page replaced by a blank fallback during resize updates its marks to the fallback `RowId`s). Width-changing resizes, page-budget changes, `!has_scrollback` top-cropping shrinks, and full-capacity vertical grows that would exceed `max_pages * rows_cap` materialize all cold pages and rebuild a fresh `PageList`. Dropping whole cold pages from either end or during `PageList.acquire_page` releases them directly without decompressing (partial head trims advance `start_row` and unbind stale links lazily on decode; partial tail trims materialize only the trimmed tail page).
  - Range read-only paths (`build_snapshot_into`, `search_step` / `search_find_all`,
    `Screen.selection_line_range`, `selection_extract_text` / `selection_extract_html`,
    `format_terminal_plain` / `format_terminal_vt`) decode cold pages transparently using a
    single-entry `PageReadCache` (zero allocation on the `cold_count == 0` live fast path).
    Single-item accessors (`Terminal.scrollback_row_text`, `Terminal.scrollback_cell`,
    `Screen.row_meta`, `copy_row_between`, and viewport cell accessors if ever pointed at a cold
    page) decode a cold page once per call; callers scanning large cold ranges should use
    `format_terminal_plain` / `format_terminal_vt` / `search_step` or call
    `decompress_all_scrollback` first.
- Runtime page release:
  - Replacing backing fields with zero-capacity buffers routes every buffer with `> 4096` B usable payload (`> 4104` B whole-block, per `BUF_CACHE_CLASS_MAX = 4104` and `BUF_GUARD_BYTES = 8` in `std/rt/mem.blood`) directly to `rt_host_free` via `std/rt/buf.blood`; 32/64 B blocks live in `std/rt/slab.blood` 16 KiB slabs released via `madvise` (`MADV_DONTNEED` / `MADV_FREE_REUSABLE`) / `VirtualAlloc(MEM_RESET)` and chunk `munmap`.
  - On single-threaded Linux glibc, `tune_glibc_mmap` (`std/rt/buf.blood`) raises `M_MMAP_THRESHOLD` to 32 MiB + 64 KiB and `M_TRIM_THRESHOLD` to 64 MiB + 128 KiB (unless overridden by `MALLOC_MMAP_THRESHOLD_` / `MALLOC_TRIM_THRESHOLD_` / `GLIBC_TUNABLES`), so freed 256 KiB slabs remain on glibc's `brk` heap for reuse until trimmed. `std.rt.trim_heap()` (`std/rt/libc.blood`) stays fenced out of `pkg/*`, while callers can invoke `std.mem.trim_heap()` (`std/mem.blood`) to return freed `brk` pages promptly.

## 4. Call-Site Examples

```blood
let cfg: vt.Config = vt.Config {
    size: vt.GridSize.new(24u64, 80u64),
    scrollback: .Lines(5000u64),
    color_scheme: .Dark,
}
let t: vt.Terminal = vt.Terminal.with_config(cfg)
t.feed_str("hello \x1b[1;4:3;31mworld\x1b[0m\r\n")
let st: vt.Style = t.style_at(0u64, 6u64)
assert st.has_attr(vt.ATTR_BOLD) && st.underline() == vt.Underline.Curly
assert !st.has_attr(vt.ATTR_UNDERLINE)

t.scroll(.PageUp)
t.scroll(.Bottom)
let bytes: std.bytes.Bytes = t.encode_color_scheme_report()
let snap: vt.Snapshot = vt.Snapshot.empty()
t.snapshot_into(mut snap)
t.clear_dirty()
```
