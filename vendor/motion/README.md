# motion

Pure-Blood, zero-FFI motion primitives reusable across UI, terminal apps, games
and WASM. `caps: []`, no dependencies and no `unsafe`; every file is namespace `motion`.

| File | Holds |
|---|---|
| `motion.blood` | `Spring`, `Token`, `TAU`, `omega`, `zeta`, `flat`, and the sprung `Value` (`rest`, `retarget`, `moving`, `advance`) |
| `spring.blood` | Closed-form `Pose`, `Form`, `Segment`, `segment`, `pose`, `sample`, `retarget_at`, `settle_within`, `settle_after`, `settling`, `MAX_SETTLE` |
| `motion_tokens.blood` | Designer spring tokens (`INSTANT` through `CAMERA`), generated from the motion-preset source |
| `ease.blood` | Analytic `Ease` curves, presets (`snap`, `whip`, `glide`, `crisp`, `exit`), `ease_eval`, `ease_at`, and eased windows |
| `flow.blood` | Measured `Reach` paths (`Knot`, `Mark`) and `Pulse` timing, with `FlowError` |
| `odometer.blood` | Continuous decimal `Odometer` (`Odometer.Wheel`, `Odometer.Faces`) |

```blood
let s = motion.POP.enter
let v = motion.rest(0.0)
motion.retarget(mut v, 100.0)
let moving = motion.advance(mut v, s, 1.0 / 60.0, 0.5)
let u = motion.snap_window(t_ns, start_ns, dur_ns)
```

`motion.blood`, `spring.blood` and `motion_tokens.blood` are the shared spring types, fields and
token values used directly by `pkg/ui` and other callers. `spring.blood` is the
closed form for every damping regime; a `Pose` is a pure function of elapsed seconds, and a
retarget starts a new segment from the exact current position and velocity. `ease.blood` mirrors
the standalone `ease.blood` kernel with a local `clamp01` and `ramp` so it has no dependency on
`ui` or the rest of `motion`. `flow.blood` mirrors the standalone `flow.blood` kernel with a local
one-variant `FlowError.Timeline`. Tests live in `motion_tests.blood`, `ease_slope_tests.blood`,
`flow_interp_tests.blood`, and `odometer_tests.blood`.
