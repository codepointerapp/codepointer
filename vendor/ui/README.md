# ui

`ui` draws native desktop windows on the GPU. It has layout, text, controls, keyboard and screen reader support, and animation. You describe the window in a `draw` function and change your state in an `on` function when the user does something.

## A first app

This window shows a count and two buttons:

```blood
namespace counter

@derive(Copy, Eq) enum Msg { Add, Reset }
@derive(Copy) struct State { count: u64 = 0 }

fn draw(s: State, mut v: ui.View<Msg>) {
    let t = ui.Theme.dark()
    let root = v.style(ui.Style { bg: .Some(t.bg), pad: ui.Insets.all(24.0) })
    v.col("root", ui.Box { h: .Fill, gap: 12.0, style: root }) { mut v =>
        v.text("count", "Clicked ${s.count} times", ui.StyleId.none())
        v.row("buttons", ui.Box { gap: 8.0 }) { mut v =>
            v.button("add", "Add one", .Add)
            v.button("reset", "Reset", .Reset)
        }
    }
}

fn on(mut s: State, move msg: Msg, move cmds: ui.Cmds<Msg>) -> ui.Cmds<Msg> {
    match msg {
        .Add => s.count += 1
        .Reset => s.count = 0
    }
    move cmds
}

pub fn main() -> u8 {
    provide { ui.WindowHost } { ui.run("Counter", 320.0, 160.0, State {}, draw, on) }
}
```

`ui.run` opens a dark window, calls `draw` whenever the window needs a new frame, and calls `on` with each message. It returns `0` when the window closes, or `2` if the window could not be opened.

To try a larger app from a clone of the Blood repository:

```sh
blood run ui.checklist.main
```

The [examples](examples/) folder has that checklist, a [showcase](examples/smoke.blood) of text, canvas drawing, images and icons, and a motion lab.

## Add it to a project

`ui` includes native code, so the dependency must allow it:

```blood
Package {
    name: "counter"
    entry: "counter.main"
    deps: [
        Dep { name: "ui", source: .Blood, allow_ffi: true, allow_callbacks: ["blood_ui_live_relayout_cb"] }
    ]
}
```

Or run `blood pkg add ui --allow-ffi --allow-callback blood_ui_live_relayout_cb`. The callback lets the window redraw while you drag its edge. `allow_callbacks` is accepted only on `.Blood` and `.Git` dependencies. See [Packages](../../docs/guide/packages.md) for the rest of the manifest.

Your program needs these to build and open a window:

| Platform | Needs |
|---|---|
| macOS | Xcode Command Line Tools 16.3 or newer |
| Linux | Clang 19 or newer, a Vulkan driver, `wgpu-native` v29, and the development packages for Wayland, XCB, xkbcommon, FreeType, HarfBuzz and Fontconfig |
| Windows | Experimental. `ui` uses Win32, Direct3D 12 and DirectWrite. See the [Windows guide](../../docs/windows-bootstrap.md). |

On Linux, a build without the development packages still supports headless tests. Opening a native window or rendering a PNG needs the renderer; without it, `ui.run` returns `2`.

### Linux: install wgpu-native outside the system search paths

Blood clears `CPATH` and `C_INCLUDE_PATH` when compiling native packages. To use an unpacked wgpu-native v29 release, point `BLOOD_CC` at a Clang wrapper. Save this as `wgpu-clang` (with no `.sh` suffix, so Blood recognizes it as Clang for LTO, PGO, and linking) and set `prefix` to the directory containing `include/webgpu/` and `lib/libwgpu_native.so`:

```sh
#!/bin/sh
prefix="$HOME/.local/wgpu-native"
exec clang -DUI_LINUX_HAS_WGPU=1 -I"$prefix/include" -L"$prefix/lib" -Wl,-rpath,"$prefix/lib" "$@"
```

`UI_LINUX_HAS_WGPU=1` makes missing headers a build error. The runtime search path lets the executable find the shared library. If you customize the wrapper to filter flags by invocation, keep passing `-L` and `-Wl,-rpath,...` through on `-###` linker probes so Blood's direct `ld.lld` probe either falls back to the wrapper or keeps those flags instead of bypassing the wrapper without them. To check the setup from the repository root:

```sh
chmod +x wgpu-clang
BLOOD_CC="$PWD/wgpu-clang" blood build ui.smoke.main -o smoke
./smoke --headless-render out.png --frames 2
```

### Linux: use less GPU memory

The official wgpu-native v29 builds reserve GPU memory in large blocks, starting at 128 MiB on the device and 64 MiB visible to the CPU, however small the window. The C API cannot change this. To reserve less, build wgpu-native from source with this line in `src/conv.rs` in place of `memory_hints: Default::default(),`:

```rust
memory_hints: wgt::MemoryHints::MemoryUsage,
```

The first blocks are then 8 MiB and 4 MiB.

## Layout

Containers take a key, a `ui.Box` and a block with the children. A key names a node among its siblings. Use the same key each frame so the node keeps its state, such as focus and animation.

```blood
v.col("list", ui.Box { gap: 4.0 }) { mut v =>
    for i in 0..3u64 {
        v.row_ix(i, ui.Box { align: .Center, gap: 8.0 }) { mut v =>
            v.label("Item ${i}")
        }
    }
}
```

| Call | Lays out children |
|---|---|
| `v.col(key, box)` | top to bottom |
| `v.row(key, box)` | left to right |
| `v.stack(key, box)` | on top of each other |
| `v.scroll(key, box)` | in a scrolling column |
| `v.grid(key, box, cols)` | in columns of `ui.GridTrack.Fixed`, `.Fr` or `.Auto` |
| `v.list(key, box, at)` | as the visible window of a long virtual list |
| `v.row_ix(i, box)`, `v.col_ix(i, box)` | like `row` and `col`, keyed by a loop index |
| `v.vstack(gap)`, `v.hstack(gap)`, `v.zstack()` | like `col`, `row` and `stack`, with an automatic key. `hstack` centers its children vertically and `zstack` fills the height. |
| `v.col_rev(key, rev, box)`, `v.row_rev(key, rev, box)` | like `col` and `row`, reusing the whole container from the last frame while `rev` is unchanged |

`ui.Box` sets `w` and `h` (`.Fill`, `.Hug` or `.Fixed(pt)`), `gap`, `align`, `justify`, `pad`, the `min_*` and `max_*` sizes, and `style`. By default a box fills the width and hugs its content in height.

With `col_rev` and `row_rev`, change `rev` whenever anything inside changes, including the messages it sends. Otherwise the window shows the old content.

## Content

| Call | Draws |
|---|---|
| `v.text(key, text, style)`, `v.label(text)` | text |
| `v.button(key, label, msg)` | a button that sends `msg` |
| `v.toggle(key, label, checked, on_toggle)` | an on/off button. `on_toggle` is a plain function; `v.toggle_on` takes a closure. |
| `v.field(key, label, value, spec, send)` | a single-line text field. `spec` is a `ui.FieldSpec`, and `send` turns the new text into a message. |
| `v.text_field(key, label, field, spec, send)` | a text field that keeps a `ui.TextField` with undo and selection. `send` gets a `ui.FieldChange`. |
| `v.editor(key, label, doc, owner)` | a multi-line editor over a `ui.SharedDocument` |
| `v.image(key, size, image)`, `v.icon(key, name, size, spec)` | an image or an icon |
| `v.canvas(key, size, paint)` | vector strokes and shapes from a paint function |
| `v.rect(key, box)` | an empty styled box |
| `v.space()`, `v.spacer(key, w, h)` | empty space |

Most of these have a `*_styled` form that takes a style.

## Style

Pass a `ui.Style` through `v.style(...)` to get a `ui.StyleId` for this frame. `hover_bg` and `pressed_bg` change the fill while the pointer is over or pressing the node. `overlay: true` draws a node above the rest of the window, and an overlay container blocks clicks and focus behind it unless you also set `blocks_input: false`.

```blood
let t = ui.Theme.dark()
let row = v.style(ui.Style {
    pad: ui.Insets.xy(10.0, 6.0)
    radius: 6.0
    bg: .Some(t.surface)
    hover_bg: .Some(ui.Color.over_srgb(t.surface, t.text, 0.06))
    pressed_bg: .Some(ui.Color.over_srgb(t.surface, t.text, 0.12))
})
```

To make a variant of a style, write `ui.Style { radius: 10.0, ..base }` or use a `with_*` helper such as `base.with_bg(c)`.

## Clicks and keys

`v.on_click(msg)` makes the preceding leaf or container clickable, by pointer and by keyboard. Call it either first inside a container or immediately after the container closes to make the whole container clickable. `v.key(key, mods, msg)` adds a shortcut.

```blood
v.row_ix(i, ui.Box { style: row, gap: 8.0 }) { mut v =>
    v.on_click(.Open(i))
    v.label("Item ${i}")
}
v.key(ui.KeyIn.Char { ch: 's' }, ui.Mods { cmd: true }, .Save)
v.key(ui.KeyIn.Escape, ui.Mods {}, .Close)
```

## Controls

`ui.kit` has ready-made controls. Each takes the view and a key first, and most take a theme (`.Dark` or `.Light`), but the order of the other arguments differs, as here:

```blood
ui.kit.switch(mut v, "dark", "Dark mode", s.dark, .Toggle, .Dark)
ui.kit.button(mut v, "save", "Save", ui.kit.ButtonStyle { kind: .Primary }, .Dark, .Save)
```

It also has accordions, avatars, badges, cards, checkboxes, dialogs, dividers, drawers, menus, popovers, progress bars and meters, radio groups, segmented controls, selects, skeletons, sliders, spinners, tabs, toasts and tooltips.

## Commands

`on` gets a `ui.Cmds` to ask for things after the update. Some commands take an id, which names a node by its path of keys, such as `ui.key("root").child("buttons")`.

```blood
fn on(mut s: State, move msg: Msg, move cmds: ui.Cmds<Msg>) -> ui.Cmds<Msg> {
    match msg {
        .Save => cmds.after(std.time.millis(500), .Saved)
        .Close => cmds.quit()
        _ => {}
    }
    move cmds
}
```

| Call | Does |
|---|---|
| `cmds.send(msg)` | sends another message |
| `cmds.after(delay, msg)` | sends a message after a delay |
| `cmds.focus(id)` | moves keyboard focus to a node |
| `cmds.animate(id, prop, to, token)` | animates a `ui.Prop` such as `.Alpha` toward `to`, with a motion token such as `motion.SETTLE` |
| `cmds.quit()` | closes the app |
| `cmds.fullscreen()` | enters or leaves full screen |
| `cmds.push(effect)` | queues any other `ui.Effect` |

## Animation

Set `scale` on a style to scale the whole group after layout. The anchor is a fraction of the group's bounds: `anchor_x: 0.0, anchor_y: 0.0` fixes the top left and both default to 0.5 (center). A scale of 1 keeps the natural size. Picking and accessibility follow the presented bounds. For example, `ui.Style { scale: if down { 0.97 } else { 1.0 }, animate: true }` springs a button and its contents together. Use `.Scale` for an explicit track.

Set `animate: true` or `transition: .Curve(spring)` with a `motion.Spring` on a style to animate its changes. `fade_enter` and `fade_exit` fade nodes in and out. `v.spring_size()` animates changes to a fixed width or height. Call it right after a leaf such as `v.rect`, first inside a container, or immediately after a container closes. `v.spring(name, target, token)` returns a number that springs toward `target`, for use in `draw`.
To name `motion.*` types or tokens directly (such as `motion.Spring` or `motion.SETTLE`), add
`Dep { name: "motion", source: .Blood }` to your `package.blood`.

## Test without a window

The same `draw` and `on` run in a test with no window. `ui.FakeShell` stands in for the GPU and `ui.OutlineText` for fonts.

```blood
test "clicking Add counts up" {
    let s = State {}
    let w = ui.Scene.open<Msg>(64, 320.0, 160.0)
    let sh = ui.FakeShell {}
    let _ = w.step_with(s, mut sh, ui.OutlineText {}, draw)
    let add = ui.key("root").child("buttons").child("add")
    w.input_with(mut s, .Activate { id: add }, draw, on)
    assert s.count == 1
}
```

`w.input_with` also takes pointer and key events, such as `.Down { x, y }` and `.Key { key }`.

## More windows and other platforms

- Several windows, panels and overlays: `ui.app.Runner` in the [`ui.app`](app/) package. Add it with `Dep { name: "ui.app", source: .Blood, allow_ffi: true }`. Its `on` takes `mut cmds: ui.Cmds<Msg>` and returns nothing.
- File dialogs, notifications, the clipboard for files and PNG images, and stored credentials: [`ui.desktop`](desktop/README.md). On Linux it returns `Unsupported`, and Windows has no notifications or stored credentials.
- Browser: [`ui.web`](web/README.md). Android: [`ui.android`](android/README.md). iOS: `ui.ios.Surface`.
- A terminal pane inside a `ui` window: [`ui.terminal`](terminal/README.md).
- Terminal apps use the separate [`tui`](../tui/README.md) package.

## Limits

- A `ui.StyleId` lasts one frame. Keep `ui.Style` values across frames, not ids.
- `v.on_click` does nothing on a scroll container or a text field.
- Reading `v.width()` or `v.height()`, or using `v.list`, rebuilds the whole frame on every resize. `v.vp()` reads the size without that.
- The heights passed to `ui.VList.from` and the offset passed to `scroll_to` use 1/64-point units. Convert with `ui.engine.units(pt)`. `push`, `prepend` and `resize` take points.
- `v.canvas` draws at most 256 strokes and 128 triangles; extras are counted in `Ctx.dropped()`
  (and `Rec.dropped`) and reported by `ui.lint_layout`. Use `v.tris` for larger triangle meshes.
- Key order is `v.on_key`, then `v.on_input` (unless it returns `.Pass`; `Hotkey` skips it), then a
  focused editable single-line `v.field` or `v.text_field`'s own typing, caret (including Up and
  Down on macOS), delete, select-all, paste, undo, redo, and selected-text copy and cut keys, then
  `v.key`, then Tab, Enter, Escape, and other defaults. Empty-selection copy and cut fall through
  to `v.key`, as do keys on `v.platform_field`. `Backspace` and `Delete` stay claimed even when the
  field is empty, so holding a key does not spill into a window-level `v.key`. Attach `v.on_key`
  right after the field to override it (for example, `.Up` and `.Down` for a picker, or
  `v.on_key(.Backspace, ui.Mods {}, msg)` guarded by `if query.is_empty()` for a scope chip).
- `v.key` matches modifiers exactly. On Linux and Windows, Ctrl maps to `cmd` and Super or the Windows key maps to `ctrl`.
- On the desktop (macOS, X11, Wayland, and Windows), left, right, and middle mouse buttons reach
  `v.on_input` and `v.on_input_masked`, and right-button presses also reach a reachable
  `v.on_right_click` when no covering `v.on_input` or `v.on_input_masked` claims `.Down` with
  `.Send` or `.Take`;
  built-in controls and text fields act only on the left button, and extra buttons beyond middle
  are not delivered.
- Single-line text fields turn tabs and line breaks into spaces and drop other control characters.
- The `frost` style works only on macOS. It needs `overlay: true` and a fill that is not fully opaque, and at most 8 frosted nodes draw per frame.
- On Linux there is no screen reader support, no input method under Wayland, and no horizontal scrolling. Triangle edges are not antialiased.

## Further reading

- [Native UI guide](../../docs/guide/ui.md): the short reference, also printed by `blood guide ui`.
- [`ui.tokens`](tokens/README.md): shared themes, keys and text measurement.

### Paragraph spacing

Set `ui.Font.line_height` to the baseline interval in points. With `trim_line_height: true` (the default), one line has its natural height and each additional line adds one interval. Set it to false for a full line box on every line. Zero keeps host metrics.

On Android, `letter_spacing` is additional space in points. Paint shapes each run with that spacing, including emoji and joining scripts. Pass the same font to measurement and drawing. The host key uses the low byte for the face and the next eleven bits for tracking (steps of 1/4096 em up to 1/16 em and 3/4096 em above it, sign in bit 18) and `tabular_digits` (bit 17). Set `tabular_digits: true` for aligned numbers. Android requests OpenType `tnum` without changing the typeface.
