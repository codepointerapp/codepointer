# verify

Pure Blood verification library (`caps: []`; `test_caps: [.Clock, .Env, .Scheduler, .Stdio]` for its own test
batch). Bind a model once with `verify.spec<M, S, A>(model)` and drive every engine as a method on
it, or run single-closure property, differential, and simulation tests over `std.Tape`. Those
engines share one `FailureId`, one `std.Tape`, one `bt1_` replay token codec, one `std.tape.ShrinkCursor`,
and one `Proof<A>` verdict.

## Core vocabulary (`model.blood`)

- `Model<S, A>`: `init`, `actions`, `step` (`Option<S>`), and `check` (safety invariants `[]P`).
  `actions` and `check` write into caller-owned `mut Vec` buffers so walks reuse storage without
  allocating per state. `check` defaults to an empty no-op (so models without safety invariants only
  implement `init`, `actions`, and `step`); `actions` stays required so omitting transitions cannot
  pass vacuously when `deadlock: false`.
- `Symmetric<S>`: optional `canonical(m, s) -> S`. Call `spec.fold()` to obtain a
  `Spec<M, S, A, Folded<M, S>>`.
- `Named<A>`: stable action name used in `FailureId` and witnesses (kept separate from `std.Show` so
  failure identity does not shift while payloads shrink).
- `Spec<M, S, A, C>` / `verify.spec<M, S, A>(move m)`: fixes the model, state, action, and symmetry
  mode (`Exact<M, S>` or `Folded<M, S>`) once so later driver calls need no type arguments. All
  exhaustive/liveness/conformance methods borrow `Spec`, keeping non-`Copy` models reusable
  (`Spec.{try_,}linearizable`, `Spec.{try_,}campaign`, and `Spec.sweep` move `Spec` and require
  `Exact<M, S>`).
- `Proof<A>`:
  - `Proved { stats: ProofStats }` (`Graph { states, edges, depth, folded, sccs, fair }` or
    `Linear { calls, configs, keys }`)
  - `Bounded { states, edges, depth, reason: StopReason }` (stopped early on `MaxStates` or
    `MaxDepth` — never a proof)
  - `Sampled { accepted, rejected, masked }` (randomized trials passed — evidence, never a proof)
  - `Violated { id: FailureId, detail: str, witness: Witness<A>, secondary: Vec<FailureId> }`
  - `Unknown { reason: UnknownReason, detail: str }` (`NoTrials`, `AllRejected`, `EmptyProperties`,
    `IncompleteSpace`, `BudgetExceeded`, `DriftedReplay`, `FoldedLiveness`, `InvalidSpec`,
    `Internal`)
- `Witness<A>`: `Trace { steps, root }`, `Lasso { stem, cycle, root }`, `Edge { steps, stutters, root }`,
  or `Tape { witness: TapeWitness }` (with `WitnessOrigin.Trial { attempt, trial_seed, campaign_seed,
  rejected_before, draws, token, steps }` — where `campaign_seed: Option<u64>` is `.Some` on fresh
  runs and `.None` on strict `bt1_` replays — or `WitnessOrigin.CampaignEnd { seed, attempted }`,
  `ShrinkReport`, `masked`, and `Option<RenderedInput>`).
- `FailureKind`: typed built-in kinds (`DiffDiverge`, `Conform*`, `HistoryMalformed`,
  `Linearizability`, `InitNone`, `StepNone`, `Deadlock`, `Liveness`, `DuplicateLawBit`,
  `Symmetry*`, `Reach*`) plus `Custom(str)` (formatted
  with a `custom:` prefix so user labels never collide with built-in names).
- `Replay<F>`: `Fails { draws, info }`, `Passes`, or `Refused { reason: RefusalKind, why }`.

Core drivers follow the **fail-by-default shell / pure `try_*` core** split: ordinary tests call
the asserting entry point (requiring `std.test.Asserts`), while mutation gates (`verify.breaks`)
and tests inspecting `ProofStats` or negative outcomes call `try_*` (or `verify.check` /
`verify.check_compare`). `simulate`, `simulate_with`, free `campaign`, free `sweep`, and
`Spec.sweep` are pure-only with no asserting shell. `Spec.walk` is the exception among asserting
drivers: it has no separate pure `try_walk` core, takes `needs { std.Gen, std.test.Asserts }`,
requires an exact `Spec<M, S, A, Exact<M, S>>`, returns without failing on a pre-rejected, drifted,
or draw-limited tape (marking drift and draw limits as rejected on the tape), and tags failures
with a deterministic 64-bit `(domain, suite, op, kind)` identity (`"bug"` for model failures,
`"internal"` for `tape.missing`) via `std.test.fail_tagged` (for downstream runner/shrinker
failure locking).
When `options.name` is empty, suite names
default to `"property"` (`property` / `check`), `"compare"` (`compare` / `check_compare`),
`"explore"`, `"liveness"` (`{try_,}liveness{,_of}`), `"conform"`, `"refine"` (`{try_,}refine{,_out}`),
`"linearizable"`, `"campaign"` (`Spec.{try_,}campaign`), `"sweep"` (`Spec.sweep`), and `"walk"`
(`Spec.walk`). Free
`campaign`, `sweep`, `simulate`, and `simulate_with` take a positional `name` overridden by a
non-empty `options.name`, falling back to `"campaign"` (`"sweep"` for free `sweep`) only when both
are empty.

## Drivers

| File | Public API | Notes |
| --- | --- | --- |
| `space.blood` | `Spec.explore`, `Spec.try_explore`, `ExploreOptions`, `Space<S, A, C>`, `Explored<S, A, C>`, `StateId`, `Arrival<A>` | Breadth-first exploration over `Arena<StateId, S>` + `Map`. `Space` exposes `states_len`, `get_cloned`, `generated_edges`, `is_exhausted`, and `trace`. Folded mode (`spec.fold()`) certifies concrete safety, deadlocks, `canonical` idempotence, and 1-step canonical-successor multiset equivalence up to `max_states` / `max_depth` (returning `Bounded { reason: StopReason.MaxStates | MaxDepth, .. }` if hit) and the internal `SYM_CONCRETE_LIMIT = 32,768` concrete-state cap (returning `Unknown(.BudgetExceeded)` if hit). |
| `liveness.blood` | `Spec.liveness`, `Spec.try_liveness`, `Spec.liveness_of`, `Spec.try_liveness_of`, `LivenessOptions`, `Temporal<S, A, P, K>`, `Property<P>`, `Fairness<K>` | Decides temporal properties under fairness; see [Liveness semantics](#liveness-semantics) below. |
| `conform.blood` | `Spec.conform`, `Spec.try_conform`, `Spec.refine`, `Spec.try_refine`, `Spec.refine_out`, `Spec.try_refine_out`, `ConformOptions`, `RefineOptions`, `Sut<S, A>`, `Refused`, `Snapshot<Snap>` | Exact-only conformance replay and refinement; see [Conformance and refinement](#conformance-and-refinement) below. |
| `linear.blood` | `Spec.linearizable`, `Spec.try_linearizable`, `LinearOptions`, `Call<A>` (`Call.completed`, `Call.indeterminate`) | Wing–Gong search with Lowe's memo over coupled key components, enforcing real-time and per-client program order (including tied timestamps). Indeterminate calls have `return_t: .None` (`:info`). Malformed calls (`return_t < invoke_t`) yield `Violated` (`HistoryMalformed`). Set `LinearOptions.replay` to strictly replay a saved `bt1_` witness. |
| `pbt.blood` | `verify.property`, `verify.check`, `TrialOptions` | Single-closure tape property testing (`(mut std.Tape) -> bool`) with ShortLex shrinking, `replay:`, and `regress:`. Zero total accepted trials return `Unknown` (`AllRejected` or `NoTrials`). |
| `compare.blood` | `verify.compare`, `verify.check_compare` | Differential testing of `fast` vs `full` oracle sharing `TrialOptions`, shrinking, `replay:`, and `regress:`. |
| `run.blood` | `Spec.campaign`, `Spec.try_campaign`, `Spec.sweep`, `Spec.walk`, `campaign`, `sweep`, `simulate`, `simulate_with`, `replay_simulate`, `SweepMode`, `Harvest`, `Check` (takes `CampaignOptions` and `WalkOptions` from `model.blood`) | Randomized tape-backed campaigns and bug-harvesting sweeps over `Spec`, custom `Judge` impls (using `Trial` and returning `Check`), or closure-based simulations paired with `ReachTracker`. `Spec.walk` runs one `std.Gen` tape walk with `WalkOptions` (`max_steps = 64`, `deadlock = false`, `name = ""`), defaulting the suite name to `"walk"`. |
| `shrink.blood` | `Judge`, `shrink` | Identity-locked ShortLex shrink driver over `std.tape.ShrinkCursor` (in `std/tape/shrink.blood`, with `std.tape.ShrinkCursor.Stats` and `std.tape.ShrinkCursor.Stage`). Shrinking is heuristic (bounded by `std.tape.ShrinkCursor`'s internal scan limit of 64 and the replay budget), so witnesses are small rather than guaranteed globally minimal. |
| `reach.blood` | `ReachTracker` (`new`, `expect`, `always`, `always_or_unreachable`, `sometimes`, `reachable`, `unreachable`, `maximize`, `minimize`, `failed`, `immediate_failure`, `site`, `watermark`, `sites_len`, `merge`, `check_all`, `summary`), `SwarmMask` (`all`, `from_bits`, `bits`, `count`, `enabled`, `active_count`, `pick_enabled`), `swarm_mask`, `swarm_fault_mask` | Zero-ambient-state Antithesis-style reachability tracking, guidance watermarks, and Groce swarm masks (max 64 bits, enforced via private fields). Predeclare required sites with `rt.expect(.Always, name)` / `rt.expect(.Sometimes, name)` / `rt.expect(.Reachable, name)` to catch vacuous passes. |
| `break_gate.blood` | `breaks`, `all_break`, `BreakOptions`, `BreakVerdict` (`render`), `SurvivedKind` | Fail-first mutation gate. Any non-`Violated` verdict (`Proved`, `Bounded`, `Sampled`, `Unknown`) reports `Survived`. `BreakOptions { op, kind }` pins the expected `FailureId`. |
| `assert.blood` | `Proof.assert_ok`, `Proof.assert_proved`, `Proof.assert_violated`, `BreakVerdict.assert_caught`, `assert_all_break`, `ReachTracker.assert_all` | Consolidated test assertions delegating to `std.test.fail_msg` (`needs { std.test.Asserts }`). `assert_ok` accepts `Proved` or `Sampled`. |
| `statechart.blood`, `mermaid.blood`, `trace.blood` | `@derive(verify.Statechart)`, `Statechart`, `ChartMark`, `ChartNode`, `StatechartAttrs`, `render_enum_statechart`, `Spec.render_statechart`, `Spec.replay_trace`, `Spec.format_proof`, `Spec.format_tape`, `ReplayTrace` | Projects enums/phase structs onto Mermaid `stateDiagram-v2` diagrams (`Statechart.chart_detail` defaults to `""`) and formats step-by-step graph and `bt1_` traces. Unreachable nodes are annotated only on `Proved` exact spaces; folded spaces are marked `representative-only`. |

### Liveness semantics

- `liveness.blood` decides `Eventually` (`<>P`), `AlwaysEventually` (`[]<>P`), `EventuallyAlways` (`<>[]P`), and `LeadsTo` (`P ~> Q`) under `Weak`/`Strong` fairness via iterative Tarjan SCCs.
- `Temporal.{law, law_bit, properties}` default to `.None`, `0u8`, and empty: unfair models using `liveness_of` only implement `holds`, `liveness` callers also implement `properties`, and single-law fair models only omit `law_bit` (two distinct laws sharing bit `0` in `fair` or checked graph edges fail closed with `DuplicateLawBit`).
- Precondition failures return `Unknown` (`.EmptyProperties`, `.IncompleteSpace`, or `.InvalidSpec` for fairness law bits above 63) or `Violated` (`FailureKind.DuplicateLawBit` for shared bits or duplicate `fair` entries).
- Folded spaces can never return `Proved` (so asserting `liveness`/`liveness_of` require `Exact<M, S>`; `try_liveness*` accept folded spaces and return `Violated` only when a quotient lasso replays concretely while staying fair and violating the property, otherwise `Unknown(.FoldedLiveness)` or the defensive `Unknown(.Internal)` fallback).

### Conformance and refinement

- Exact-only (`Exact<M, S>` on both `Spec` and `Space`; folded spaces and mismatched model types are rejected at compile time).
- `conform` replays every reachable edge (and offered illegal action) from a fresh `Sut.reset`.
- `refine` explores every reachable concrete `(Snapshot, observe)` realization via BFS with one `reset`, checking legal edges (up to `max_stutter` stuttering retries), illegal actions (`Model.step == None` -> `Refused`), and `Snapshot.restore` soundness (capped at 64 realizations per abstract state and `max(16 * states, 4096)` total -> `Unknown(.BudgetExceeded)`).
- `Sut.apply` returns `()`; to verify per-step outputs, store the latest output on the SUT (excluded from `Sut.observe` and `Snapshot.save` identity, overwritten or cleared on every accepted `apply`) and inspect it via `refine_out` / `try_refine_out`.

## Examples

### Exhaustive check, liveness, refinement, and mutation gate

```blood
let sp = verify.spec<MyModel, MyState, MyAct>(MyModel {})
let space = sp.explore(.{ name: "my_proto", deadlock: true })
sp.liveness(space, .{ name: "my_proto" })
sp.conform(space, mut sut, .{ name: "my_proto" })

sp.refine(space, mut snap_sut, .{ name: "my_proto", max_stutter: 1 }) { i: ImplState =>
    i.to_model()
}

// With per-step output verification:
sp.refine_out(
    space,
    mut snap_sut,
    .{ name: "my_proto" },
    { i: ImplState => i.to_model() },
    { s: MyState, a: MyAct, code: MySut => code.last_out == expected(s, a) },
)

// Symmetry folding:
let folded = sp.fold().try_explore(.{ name: "my_proto_folded", deadlock: true })
assert folded.verdict is .Proved { stats: .Graph { folded: n, .. } } && n > 0

// Fail-first mutation gate:
let mutant_proof = verify.spec<MyModel, MyState, MyAct>(MyModel { bug: true })
    .try_explore(.{ name: "my_proto", deadlock: true }).verdict
verify.assert_all_break([
    verify.breaks("planted_bug", mutant_proof, op: .Some("state"), kind: .Some(.Deadlock)),
])
```

### Property and differential testing

Draw choices directly on `std.Tape` using its companion methods (`t.draw<T>()`, `t.bool()`,
`t.pick(n)`, `t.uint_span(lo, hi)`, `t.int_span(lo, hi)`, `t.bytes(max)`, `t.ascii(max)`,
`t.utf8(max)`, `t.vec(max, elem)`, `t.assume(cond)`, and final-replay-only `t.show(name, val)`):

```blood
test "zigzag round-trips" {
    verify.property(seed: 494, trials: 200) { mut t =>
        let bits = t.draw<u64>()
        zigzag_decode(zigzag_encode(bits)) == bits
    }
}

test "fast matches reference oracle" (seed: u64) {
    verify.compare<Vec<u64>, u64>(
        .{ name: "fast_max", seed, trials: 64, shrink_replays: 512 },
        { mut t: std.Tape => t.vec<u64>(16) { mut t => t.draw<u64>() } },
        { xs: Vec<u64> => max_fast(xs) },
        { xs: Vec<u64> => max_oracle(xs) },
    )
}
```

### Replay tokens

In-process asserting shells and formatters (`verify.property`, `verify.compare`, `Spec.campaign`,
`Spec.linearizable`, `Proof.assert_*`, `BreakVerdict.render`, `all_break`, `assert_all_break`,
`Spec.format_proof` /
`Spec.format_tape`, and `Spec.render_statechart`; pure drivers like `simulate` return the token inside
`Proof`) emit `replay token: <quoted>` rather than `blood test --replay`, because the
test runner replays only tests whose signature takes `(seed: u64)` (plus optional trailing
`mut t: std.Tape`) with a token matching the exact test root name. Pass an in-process token back via
`replay:` or `regress:` in `TrialOptions`, `LinearOptions.replay`, `verify.replay_simulate`, or
`Spec.replay_trace`. Empty-suite and drifted tokens are omitted; `trial_seed` and `campaign_seed`
are printed separately on fresh runs, and `campaign_seed` is `.None` (omitted when printed) on
strict `bt1_` replays because the token encodes only `trial_seed`. `simulate`, `simulate_with`
(including each shrink replay), and `replay_simulate` call `std.tasks.fiber_seed` with `trial_seed`
before invoking `body` (a no-op natively and during `const` evaluation; under the BIR VM this
reproduces scheduler choices given the same runnable fibers, without adding a tape draw,
reconstructing unrelated live fibers, or rewinding `std.tasks.fiber_now()`).

## Allocation contract & caching

- `pkg/verify/budget_tests.blood` checks `@budget(max_heap_allocs: 0)` on:
  1. Reused `Model.actions` and `Model.check` buffers with reserved capacity.
  2. `ReachTracker.{always, sometimes, maximize}` on already-registered sites.
  3. `SwarmMask.enabled` and in-range `std.Tape.pick` on pre-reserved storage.
  4. `verify.spec` and `Spec.fold` on a `Copy` model.
- Cacheable (`needs {}`, fiber-free) tests are remembered in the store's verdict cache keyed by the compiler
  image, target, `BLOOD_*` settings, and transitive cone digest (`BLOOD_NO_VERDICT_CACHE=1` forces
  re-execution).
