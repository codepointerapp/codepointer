# pkg/ui — the one frame engine (`ui` / `ui.engine`): layout, motion, accessibility, theming.

## The first check
Branch in Git (`git checkout -b <topic>`, using a separate `--db` per worktree) and run the tests that reach the change:
```sh
blood test pkg/ui/slab_tests.blood pkg/ui/slab_layout_tests.blood pkg/ui/slab_motion_tests.blood pkg/ui/a11y_tests.blood
```

## Landing and traps
- **Ratchet:** Edit files on disk and run `blood check pkg/ui/` (zero new refusals). An edit that leaves a new rejected definition is not finished.
- **Check callers:** after a signature or trait change, inspect `blood show --callers SYM` and run targeted tests.
- **Stage headless first:** prove a frame by stepping it into `ui.FakeShell` and replaying a `ui.Tape` (`pkg/ui/slab_tests.blood`), with no terminal or window; `warm_frames` enforces `@budget(max_heap_allocs: 0)` at runtime.
- **Motion, theme, text:** retarget mid-flight springs from current `(x, v)` (`motion` /
  `ui.motion`), read colors from `ui.Theme`. Text on a spring is a run at its rest,
  `TextRun.shifted` by what is left: a run rect moved every frame steps a whole pixel at a time.
- **Run size units, markers & overlay bit:** `TextRun.size_milli` and `IconRun.size_milli` encode
  1/64 pt (`ui.engine.RUN_SIZE_UNITS_PER_PT = 64.0`, max `1023.984375` pt; changed from 1/16 pt in
  v0.0.26, while `EV_MOVE`/`EV_DOWN`/`EV_UP`/`EV_RESIZE`/`EV_SCROLL` stay 1/16 pt). Decode with
  `TextRun.size_pt()` and `IconRun.size_pt()` (never divide by `16.0`). `size_milli == 0` marks a
  non-positive/`NaN` size (note `+Inf` saturates to `65535` in `text_run`/`icon_run`) or a
  transparent locale-marker `TextRun` (`rgba[3] == 0`, `clip` lane 0 `"LOC\0"`); on `IconRun` it
  means size from `rect`. Mask overlay text runs with `ui.engine.RUN_OVERLAY` (`128u8`). Under
  presentation scale `!= 1.0`, `TextRun.shift` holds only the scaled slide offset (`loose == 1.0`)
  unless `Shown.snap_scaled_text_origin` is true on a uniformly scaled live run (which stores the
  unscaled resting origin in `rect.xy`, folds scale displacement into `shift`, and keeps
  `loose == 0.0`).

## Pointers
- `pkg/ui/slab/slab.blood`, `slab/layout.blood`, `slab/motion.blood`, `step.blood`, `a11y.blood`, `slab/fenwick.blood` — the 4-phase engine, its layout kernel, motion tracks, window step, accessibility tree, and the virtual list index.
- `pkg/motion/{motion,spring,motion_tokens}.blood` - the canonical `motion` namespace
  (`Spring`/`Token`/`Value`/`Pose`/`Form`/`Segment`) every widget samples; `ui.motion` owns
  `Track`/`Curve`/`Pair`/`Clock`/`bounded_spring` (`pkg/ui/motion/track.blood`).
- `pkg/ui/abi.blood` + `pkg/ui/gpu/abi.blood` + `pkg/ui/host/abi.blood` + `pkg/ui/window/shell.blood` + `pkg/ui/window/display.blood` - the `@repr(C, nopad)` GPU ABI structs, single `encode_gpu` encoder (`IconRun` via `View.icon`/`View.system_symbol`, custom `GlassRim`/`CornerShape`/`Gradient`/`QUAD_FROST` optics, full `FACE_*` typography including `FACE_LIGHT` & `FACE_TABULAR_MONO`), and in-process `Window.open` (`SurfaceMode.{Standard,FloatingPanel,OverlayHud,Headless}`, `screenshot`, external textures via `ImageId.external`).
- `pkg/ui/inspect/audit.blood` — pure-Blood post-encode layout auditor (`audit_frame_panes`).
- `pkg/ui/canvas.blood` — strokes and their `Drift`, which phase 3 (`paint_live`) moves to each frame's time.
- `pkg/ui/mac/` & `pkg/ui/win/` — after any change, run `blood test pkg/ui/mac_smoke_tests.blood` on macOS (clang `-fobjc-arc -Werror`, ARC refusal, then `smoke_mac.m` headless through real Metal) and `blood test pkg/ui/win_shell_tests.blood` on Windows (clang `-std=c23 -Wall -Wextra -Wshadow -Werror`, `smoke_win.c`, `smoke_shell_win.c`); `blood build ui.smoke.main -o ui-smoke` builds the cross-platform showcase (`ui.smoke.main` -> `ui.smoke.run()` in `pkg/ui/examples/smoke.blood`) against the active OS host through `package.blood`'s `ffi`. The derived `ui_types.h`/`ui_types.metal.inc` must equal what `gpu_abi_tests.blood` derives. C23 `#embed` joins the Metal types and shaders; their `.inc` suffix keeps both in the native object cache key.

## Reference notes

Retained UI toolkit layered over `abi`, `color`, `gpu`, `motion`, `ui.authority`, `ui.doc`,
`ui.handoff`, `ui.render_plan`, and `ui.tokens` (`caps: []`). Namespaces: `ui`, `ui.engine`,
`ui.kit`, `ui.motion`, `ui.canvas`, and `ui.ios` (runnable examples live in the nested
`ui.examples` package). Native builds link the target OS host from `mac/`, `linux/`, or `win/`.

### Key files

- `ui.blood`, `style.blood`, `memo.blood`, `app.blood`, `step.blood`, `view.blood`, `slab/slab.blood`, `slab/layout.blood` - core geometry and identity, `Effect`/`Cmds`, frame phases, and retained slab layout
- `abi.blood`, `gpu/abi.blood`, `gpu/encode.blood`, `gpu/render_queue.blood`, `canvas.blood` - GPU ABI structs, frame encoder, resource ledger, and 2D vector canvas
- `motion/track.blood`, `motion/book.blood`, `motion/morph.blood`, `slab/motion.blood`,
  `motion/style.blood`, `motion/size.blood` - motion tracks, spring books, and commit-phase
  transitions (closed-form springs and tokens live in `pkg/motion`)
- `text/edit_core.blood`, `field/field.blood`, `text/metrics.blood`, `host/text.blood` — shared editing core, single-line `TextField`, and font/text metrics
- `sem.blood`, `a11y.blood`, `interaction.blood`, `inspect/audit.blood`, `inspect/layout_lint.blood` -
  accessibility diffing, key chords, and layout auditing
- `host/abi.blood`, `window/core.blood`, `window/shell.blood`, `window/run.blood`, `ios/surface.blood` — `WindowHost` ABI, in-process `Window` shell, event-loop helpers, and UIKit host bridge
- `inspect/tape.blood`, `inspect/test.blood` — headless host (`FakeShell`, `OutlineText`, `Tape`) and deterministic text metrics
- `kit/` — reusable `ui.kit` widgets and widget tests
- `mac/`, `linux/`, `win/`, `ios/` — native shells, renderers, shaders, and accessibility bridges (paired with `ui_host_abi.h`, `ui_host_abi_gen.h`, `ui_clips.h`, `ui_ime.h`)
- `android/`, `app/`, `terminal/` — separate packages: Android surface driver (`ui.android`) with `AndroidApp.h` and C23 NDK host/Vulkan/JNI sources under `android/host/`, desktop pull-yield application runner (`ui.app`), and embeddable terminal pane widget library (`ui.terminal`)
- `examples/`: separate package (`ui.examples`, no default `entry`: `ui.smoke.main`, `ui.checklist.main`, `ui.motion_lab.main`) with `smoke.blood`, `checklist.blood`, `settings_profile.blood`, `motion_lab.blood`, and `motion_lab_views.blood`
- `*_tests.blood` — unit, integration, and platform-shell tests

### Conventions & caveats

- **`v.on_click(move msg)`** - attaches to the current target node in `View.scope` (the innermost
  open container before any children, the node/container just closed including memo replays, or the
  preceding leaf), makes it pointer- and keyboard-focusable, and replaces any prior message in
  place; it is a no-op with no node in scope, on a `Scroll` container, or on a text-field `Button`.
  `v.on_right_click(move msg)` matches `on_click` targeting, also skips unnamed nodes, replaces in
  place without affecting `on_click`, and dispatches on right-button `Input.Down` with 0 probe
  draws when no `InputMask.Flag.Down` `on_input` handler sits at or above it (if one sits at or
  above and returns `.Pass`, right-button traversal continues to same-node `on_right_click` or
  lower `.Down` handlers and `on_right_click`; right-button presses stop at modal blockers and
  revoked or stale-frozen controls, including right-click-only ones), and a right-click-only node
  does not enter `Tab`/focus order or intercept primary clicks; native desktop shells (macOS, X11,
  Wayland, and Win32) deliver right-button `EV_DOWN`/`EV_UP` via `HostEvent.mods` bits 16-17.
- **Multi-window `ui.app.Runner` & `Shell`** — `Runner.next<WinId, S, Msg>(mut r, mut state, shell, draw, update) -> bool needs { ui.WindowHost }` takes `shell: |S, mut ui.app.Shell<WinId, Msg>| -> ()`, `draw: |WinId, S, mut ui.View<Msg>| -> ()`, and `update: |mut S, move Msg, mut ui.Cmds<Msg>| -> ()` (`update` does not take `WinId` while `Runner.send` takes `id: WinId`; `ui.app.run` is unchanged). `ui.app.Shell` (`pkg/ui/app/sinks.blood`) declares windows and wakes via `window`, `window_with`, `on_close`, `on_change(|ui.WindowInfo| -> Msg)` (`w`, `h`, `scale`, `focused`), `on_quit`, `every`, `at`, `fd`, and `frame`, replacing the removed `Windows`/`Wakes`/`WakeId`/`Runner.new_wake`/`woke`/`close_requested` helpers.
- **`v.on_input(send)`** - `View.on_input<Msg>(mut v, send: |move ui.InputEvent| -> ui.Reply<Msg>)`
  (using `ui.Button`, `ui.InputKind`, and `ui.Reply` variants `.Send`/`.Take`/`.Pass`;
  `InputEvent.x`/`y` are local to `rect`, or `(0.0, 0.0)` for non-positional events) attaches to the
  node just closed (including memo replays), is ignored on empty containers/scopes and `Scroll`, and
  keeps the first handler when called twice on the same node. A `Down` returning `.Send`/`.Take`
  captures the pointer until the matching `Up` or `Cancel` and moves focus; non-left presses skip
  built-in click/drag controls and walk to the nearest `on_input` covering `.Down` below (for
  right-button presses, continuing past `.Pass` to same-node `on_right_click` or lower `.Down`
  / `on_right_click` handlers, stopping at modal blockers and revoked or stale-frozen controls);
  key precedence is `on_key` > non-`Hotkey` `on_input` (unless it returns `.Pass`) >
  eligible focused single-line field keys (see **Shortcuts**) > `key` > remaining toolkit built-in
  keys (`Hotkey` bypasses `on_input`). Bind the closure parameter as `move e` (since `InputEvent`
  owns `str` in `Text`/`Composing`), omit `needs` on the callback type, and end `match e.kind` with
  `_ => .Pass` for future variants; `View.canvas_static`/`canvas_static_styled` skip `paint` during
  probe draws. Scratch probe draws (`on_input`, `on_drag`, and single-line fields) skip
  closure-based container `body` callbacks outside the target's strict ancestor path (keeping the
  target container itself for `on_drag`) and after the probe is answered (memos included), so
  `View.node_count()` and `View.last_id()` report only nodes emitted in the current pass;
  `begin_probe_draw` skips pruning when the prior declaration is stale (pending rebuild without a
  staged backup, pending `.Open`/`.Viewport` rebuild, or `reads_hover`/`reads_viewport` mismatch),
  falls back to an unpruned probe when the target is absent, duplicated, or has an unnamed ancestor,
  and leaves explicit `open_*`/`end` as the unpruned escape hatch. If a pruned probe finishes
  unanswered (`!request_consumed && !probe_target_seen && reply is .None`), `InputDriver.after_draw`
  retries once unpruned (`retry_unpruned_probe`), rescuing conditional registrations such as
  `v.node_count()` checks or un-invalidated `scope -> col` transitions. `Spacer`/`Icon` `on_input`
  nodes expose `Role.Group`, `Effect.Focus` / `pending_focus` work on non-`Button` `on_input` nodes,
  focused offscreen `on_input` nodes retain keyboard/IME routing, and the native desktop shells
  (macOS, X11, Wayland, and Win32) pack left, right, and middle buttons into `EV_DOWN`/`EV_UP`
  `HostEvent.mods` bits 16-17 (`UI_BUTTON_SHIFT`/`UI_BUTTON_MASK`), so right and middle presses
  reach `on_input` (extra mouse buttons above middle are not delivered as `EV_DOWN`/`EV_UP`).
  `v.on_input_masked(mask, send)` takes a `ui.InputMask` (`ui.InputMask.Flag` variants
  `.Down`..`.Blur` via `of`/`with`/`without`/`union`/`difference`, plus `pointer()`, `keys()`,
  `ime()`, `focus_change()`, `all()`, `empty()`, `from_kind()`, and checked `from_bits()`), skips
  probe draws for unselected `InputKind`s, treats an empty mask as a no-op, keeps the first
  non-empty handler and mask, and still latches capture until `Up`/`Cancel` when `Down` returns
  `.Send`/`.Take` even without `.Up`/`.Cancel`. `.Leave`-only handlers (without `.Move`) still
  track uncaptured hover exits without running `Move` probes.
- **Padding & bounds** — `Insets.specified` defaults `true`, so `Insets.zero()` clears default padding while `Insets.unset()` leaves it to `Style.pad` or the control default; `Box.min_w`/`min_h` win over `max_w`/`max_h`, `Style.clip_children` clips both drawing and hits inset by `border_w`, and window minimums come from `SurfaceMode` or `Window.set_min_size`.
- **Styles & state colors** — `ui.Style` is reusable across frames, whereas a 4-byte `ui.StyleId` is frame-scoped and must not be cached across rebuilds; `Style.with_*` helpers are not `@inline` and return whole-`Style` copies, and fields without `with_*` helpers (such as `overlay`, `blocks_input`, `clip_children`, `frost`, `glass`, `glass_rim`, `gradient`, `radii`, `squircle`, and `shadow_*`) use literals or `ui.Style { ..., ..base }`, so hoist reused values and `StyleId`s out of loops. Explicit `bg` paints exact with no auto-tint, `bg: .None` leaves containers transparent and steps buttons through `ui.Theme` `bg`/`surface`/`border`, and pressed or visibly focused (pointer-suppressed focus is stripped first) `bg`/`border`/`color` overrides fall back to `hover_*` when `pressed_*` is `.None`.
- **Shortcuts** - `v.key(key, mods, msg)` matches `mods` exactly. Key precedence is matching
  `v.on_key` on the focused node, then non-`Hotkey` `v.on_input` (unless it returns `.Pass`), then
  an admitted, unoccluded, focused scene-edited single-line field (not behind a full-viewport
  modal, excluding `v.platform_field`) for typing, caret (including Up/Down on macOS), delete,
  select-all, paste, undo, redo, and non-empty-selection copy/cut keys (empty-selection copy/cut
  fall through), then `v.key`, then remaining defaults (Tab traversal, Enter/Space button
  activation, Escape selection collapse, and non-editable caret keys). Topmost admitted overlay
  beats base bindings, the first admitted base binding in declaration order wins, and disabled or
  duplicate-id bindings never shadow another. Use `ui.engine.mac_mods` for host modifier bits
  (Linux and Windows map Ctrl to Cmd and Super/Win to Ctrl).
- **Virtual lists & viewport reads** — `ui.VList.from` takes `heights` in 1/64-point list units (`ui.engine.units(pt)`) and `view`/`over` in points, requiring `heights.len() == heads.len()`, `cap < std.u64.MAX`, and `front <= cap && heights.len() <= cap - front`; `scroll_to` also takes list units. `v.width()`, `v.height()`, and `v.list`/`v.open_list` mark the frame viewport-dependent (forcing resize rebuilds and disabling synchronous live relayout), while `v.vp()` reads dimensions without setting that flag.
- **Local paint & memoization** — `v.paint_rect` works only on an open `row`, `col`, or `stack` before its first child (returning `false` otherwise or on an invalid mark) and adds no layout, hit target, or accessibility node. In `v.begin_memo(key, stamp)`/`v.end_memo(move g)`, `stamp` must cover all inputs and action payloads, only leaf regions of nested memos are cached, and capture is skipped when fields, `v.canvas`, drifting canvases, or extras targeting an earlier or ancestor node are present (non-drifting `View.canvas_static` is captured; `v.editor_in` cancels enclosing memo recording even when absent).
- **Canvas limits & edge flags** - `ui.canvas.Ctx` caps strokes at `CTX_STROKES` (256) and
  triangles at `CTX_TRIS` (128; use `View.tris` for larger meshes). Both increment the private
  `dropped` counter (read via `Ctx.dropped()`, copied to the public `Rec.dropped`, and reset
  by `Ctx.begin`) and are reported by `ui.lint_layout` as `LayoutRule.CanvasOverflow`.
  `ui.engine.TRI_SHARP_AB`/`TRI_SHARP_BC`/`TRI_SHARP_CA` request exact top-left shared-edge coverage
  on Metal and D3D12; Linux `wgpu` ignores them and does not antialias exposed triangle edges.
- **Commands** — `cmds.after(delay, msg)` clamps negative durations to zero; `cmds.focus(key)` works in the same update that reveals an enabled target (dispatch refreshes the draft declaration before running effects), or clears focus when passed `ui.Id.none()`. Consecutive `cmds.send` calls drain depth-first (FIFO within each frame) before `draw`, stopping at any non-`Send` effect so `cmds.focus`/`animate`/`authority` still see the refreshed draft declaration.
- **Single-line `TextField`** — `set`, `paste`, and `commit` normalize through `ui.field_single_line` (tabs and line breaks — CR, LF, CRLF as one, U+0085, U+2028, U+2029 — become spaces; other C0, DEL, and C1 controls are dropped). `set` moves the caret to the end and clears undo/redo; a changing `paste` adds a separate undo step and clears redo (pre-edit values exceeding `ui.FIELD_HISTORY_BYTES` clear the entire undo stack instead of being retained), and an empty normalized paste returns `.Handled` without changing selection.
- **Two-layer rendering & frost** — frames render in two layers (base and `Style.overlay: true`), each assigning ascending 8-bit draw bands (`0..=ui.engine.MAX_DRAW_BAND`, 255) and advancing the band when a later lower-rank primitive overlaps an earlier higher-rank primitive's clipped bounds, so `quad -> tri -> image -> stroke -> icon -> glyph` holds within each band (or once band 255 saturates). On macOS (`UI_CAP_QUAD_FROST`, bit 18), `ui.engine.QUAD_FROST` blurs the base layer once between the base pass and the overlay render pass, paints the `PIPE_FROST` backdrops before the overlay bands in that same pass, applies only to overlay quads, caps at `MAX_FROSTED` (8) per frame, skips `kind == 1`, opaque `kind == 0` (`fill[3] >= 0.996`), frost alpha not `> 0.004`, and sub-1 pt extents, and uses per-corner `radii`.
- **Host events & wheel input** — `Window.post_event` takes raw `i32` `a`/`b` arguments carrying `ui.engine.EV_MOVE`/`EV_DOWN`/`EV_UP` coordinates, `EV_RESIZE` sizes, and `EV_SCROLL` deltas in sixteenths of a point, and native hosts coalesce adjacent queued `EV_MOVE` events with matching `mods`. `ui.engine.HostEvent.input` negates `EV_SCROLL` deltas into `ui.Input.Wheel` (`dx`, `dy`, `phase`, `momentum_phase`, `precise`), while the default wheel handler consumes only `x`, `y`, and `dy`; `Input.Wheel` omits modifiers, so decode `ui.engine.HostEvent.mods` with `ui.engine.mac_mods` (on macOS and iOS `EV_SCROLL` also packs wheel-phase and `precise` bits into the upper bits).
- **Text overflow, wrapping & measurement** — `lint_layout_frame` passes empty `run_advances` and skips `AuditKind.TextOverflow`; call `ui.audit_frame_panes` with one advance in points per `fb.runs` entry (and `check_all_text_runs: true` to cover left-aligned single-line runs). Text runs taller than `size_pt * 2.2` take the wrapped multiline path unless `Style.text_trim: .Cap` is set on a non-field label; single-line fields keep `RUN_TRIM_CAP` unset and instead clamp and vertically center their encoded `TextRun.rect` below that threshold (scaled by effective vertical presentation scale `zoom_y`); `TextRun.clip` stays on the full inner text rect, while native backends still intersect it with the clamped `TextRun.rect` when `fade_y <= 0.0`. `v.measure_text`/`v.measure_bytes` cache strings up to 4096 bytes and may trigger up to 3 resolve-and-redraw retries (4 passes total), so avoid making stateful-control existence depend on an uncached measurement; snap manual fit offsets with `ui.snap_utf8_cluster`.
- **Layout helpers** — `v.hstack` adds `align: .Center` and `v.zstack` sets `h: .Fill` on top of the plain `ui.Box` defaults (`w: .Fill, h: .Hug, align: .Start`). `v.col_rev`/`v.row_rev` open the container inside `begin_memo`, so the container's own `Box` and style are also replayed until `rev` changes. `v.list` ignores `Box.gap`. `v.spring(...)` and `v.editor` (even an absent one) also cancel enclosing memo recording.
- **Small API traps** — `v.toggle` takes `fn(bool) -> Msg`; capturing closures need `v.toggle_on`. `v.spring_size()`, `v.on_click`, `v.on_right_click`, `v.on_drag`, `v.on_key`, `v.shared`, `v.decorative`, and `v.describe*` attach to the most recently closed node/container (or the innermost open container before its first child) in the current `View.scope`. Only `transition: .Curve(_)` or `animate: true` opts a style into animation; `.Inherit` is the default and `.Snap` cancels tracks and exit ghosts. `ui.app`'s `on` takes `mut ui.Cmds<Msg>` and returns `()`, unlike `ui.run`'s `move`/return form. `Style.overlay: true` defaults `blocks_input: true`. `Style.glass` encodes `QUAD_GLASS`/`QUAD_GLASS_PILL` with no capability bit and is shaded on Metal, D3D12, and Linux `wgpu`; only `Style.frost` / per-quad `QUAD_FROST` blur (`UI_CAP_QUAD_FROST`) is macOS-only (unset on Linux and Windows). `UI_CAP_GLASS` gates whole-window `Window.set_glass`: set on macOS, probed process-wide on Windows 11 22H2+ via a one-time hidden `1x1` probe `HWND` using `DWMWA_SYSTEMBACKDROP_TYPE` (`DWMSBT_TRANSIENTWINDOW`), and unset on Linux and pre-22H2 Windows; on Windows, `Window.set_glass` applies Acrylic only on non-overlay DirectComposition windows (with Windows 11's standard opaque-when-unfocused fallback) and must be called on a windowed surface's owning UI thread.
- **Linux host gaps** — the Linux libraries are `optional=` in `package.blood` and gated by `__has_include`, so a build without Wayland/XCB/xkbcommon headers succeeds and `ui.run` returns `2` when the window fails to open. AT-SPI is compiled off (`UI_LINUX_A11Y_ENABLED 0`), Wayland has no `text-input-unstable-v3` IME, and horizontal scroll is dropped on both Wayland and X11.
- **`ui.kit` signatures** — every widget takes `(mut v, key, ...)`, but argument order varies: `switch`, `switch_compact`, `checkbox` and `radio_row` take the message before the theme; `button`, `icon_button`, `select`, `menu`, `tabs`, `slider` and most interactive widgets take the theme first; display widgets take no message; `avatar_*`, `spinner` and `rolling_number` take no `ui.tokens.Theme`.

### Check & test

The README examples were checked in a staged workspace with a separate `demo` package. `allow_callbacks` is refused on a `.Path` dependency, so drop it there; it is only accepted on `.Blood` or `.Git` dependencies with `allow_ffi: true`.

```sh
blood check pkg/ui/
blood test pkg/ui/
```
