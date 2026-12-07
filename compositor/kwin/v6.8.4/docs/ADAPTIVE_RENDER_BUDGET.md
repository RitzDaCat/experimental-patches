# Refresh-relative compositor timing controller

Patch `0003` (revision 39; originally designed in revision 3.8) provides an
exact-kernel-gated controller for the two timing terms KWin learns inside each
output's `RenderLoop`: render prediction and timer wake reserve. The live
policy has no fixed millisecond tuning constant. All durations are stored and
evaluated as integer nanoseconds.

## Design boundary

The controller changes when KWin starts a compositing cycle. It does not change
game render queues, DRM atomic-commit semantics, NVIDIA fences, scanout
eligibility, cursor handling, or the output backend's presentation safety
margin. Those remain separate terms in KWin's deadline:

```text
compositor start = presentation target
                 - adaptive render budget
                 - backend presentation safety margin
                 - adaptive wake reserve
```

Starting later can let KWin consume a newer client buffer and reduce compositor
buffer age. It cannot guarantee an equal input-to-photon gain, and it must not
be allowed to increase missed presentation deadlines.

## Per-output, per-path state

KWin already owns one `RenderLoop` per output. Patch `0003` stores four fixed
state records in each loop, one for each presentation path:

- VSync;
- adaptive sync (VRR);
- async (tearing);
- adaptive async.

The 4K 240 Hz primary output therefore cannot learn from the 60 Hz secondary
output. Changing an output's refresh rate resets both controllers for that
output. Direct-scanout completions with no measured render work (`rawDuration <= 0 ns`)
do not bootstrap or raise the render budget, but they still age the emergency
reserve and advance the 128-sample decay window so a prior composited spike
cannot stay latched forever during direct scanout.

## Refresh-derived bounds

Let `R` be the current output refresh duration in nanoseconds. The live bounds
are:

| Term | Formula |
| --- | ---: |
| Wake floor | `max(min(R / 512, 10 us), 1 ns)` |
| Wake guard | `max(R / 2048, 1 ns)` |
| Wake hysteresis | `max(R / 1024, 1 ns)` |
| Wake ceiling | `max(R / 4, 1 ns)` |
| Render floor | `max(min(R / 256, 20 us), 1 ns)` |
| Render guard | `max(R / 1024, 1 ns)` |
| Render hysteresis | `max(R / 256, 1 ns)` |
| First-frame render bootstrap | `max(R / 2, 1 ns)` |
| Render sample ceiling | `2 * R` |

Example values, rounded only for display:

| Output mode | Wake floor | Wake guard | Wake ceiling | Render floor | Render guard | First-frame bootstrap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 240 Hz | 8.1 us | 2.0 us | 1.042 ms | 16.3 us | 4.1 us | 2.083 ms |
| 60 Hz | 10.0 us | 8.1 us | 4.167 ms | 20.0 us | 16.3 us | 8.333 ms |

The displayed microsecond/millisecond values at 240 Hz are results of the refresh
formulas; the 10 us wake floor and 20 us render floor caps keep low-refresh
displays from carrying oversized floors.

## Render-budget update

KWin 6.8 applies its 2 ms render-time minimum in
`RenderLoopPrivate::notifyFrameCompleted`, before the stock render journal.
The controller is fed the raw span from the same frame, before that floor, and
the stock journal keeps the floor for stock, shadow, kernel-mismatch, and
recovery behavior. Exact-gated live mode never applies that floor:

1. Before the first measured composited frame, use `R / 2`.
2. Adopt the first raw span plus the refresh-derived guard.
3. Track the largest and second-largest values in a time-normalized window
   (`128` samples @ 240 Hz, `32` samples @ 60 Hz) using a fixed array-free state
   record.
4. Use the second-largest value as the persistent tail estimate, rejecting one
   isolated spike per window.
5. Give a new single overrun an emergency reserve for a time-normalized window
   (`8` completed frames @ 240 Hz, `2` @ 60 Hz, composited or direct scanout).
6. If a second high observation arrives, raise the persistent budget
   immediately.
7. After a clean window, remove one quarter of the excess, but at least one
   refresh-derived guard.

When `RenderBudgetMode == 2` and debug output is disabled, the redundant stock
`renderJournal.add()`/`result()` work is skipped. After `> 500 ms` of wall-clock
idle time, the loop uses the measured `coldWakeRenderBudget` instead of a
full-frame early wake, and triple buffering exits in `4` frames once render
duration stays below `0.85 * vblankInterval`.

The hot update contains bounded integer arithmetic and comparisons. It performs
no allocation, sorting, locking, file I/O, environment lookup, or clock read.

## Wake-margin update

The wake controller uses a time-normalized (`256` samples @ 240 Hz, `64` @
60 Hz), second-largest-tail policy with external-stall rejection, starting each
path at stock's 1 ms allowance (clamped to the refresh-derived floor and
ceiling) rather than fixed millisecond bounds. Clean-window descent removes half
(`/ 2`) of the excess per clean window rather than a fixed time step.

## Modes and kernel gate

Both controls are active only when the running kernel matches root-owned
`/etc/kwin-latency/allowed-kernel` (overridable via
`KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE`) AND `[LatencyExperiment] Enabled`
in `kwinrc` is true (default on since revision 32). Each control defaults to
`2` (adaptive, active) when enabled and can be changed live via `kwinrc`
(`SchedulerMarginMode`, `RenderBudgetMode`) or at startup via environment
variables:

| Environment variable / `kwinrc` key | `0` | `1` | `2` (default when active) |
| --- | --- | --- | --- |
| `KWIN_ADAPTIVE_COMPOSITOR_MARGIN` / `SchedulerMarginMode` | Fixed wake reserve (`SchedulerMarginUs`, stock 1 ms) | Learn only (shadow) | Apply refresh-relative wake reserve |
| `KWIN_ADAPTIVE_RENDER_BUDGET` / `RenderBudgetMode` | Stock render prediction | Learn only (shadow) | Apply refresh-relative render prediction |

On a kernel mismatch (such as an unapproved LTS or recovery kernel), KWin fails
closed to stock KWin 6.8.4 behaviour: stock `PreciseTimer`, the stock 1 ms
fixed wake allowance (ignoring `KWIN_COMPOSITOR_SCHEDULING_MARGIN_US`), and
stock render prediction. Telemetry is not required for either live controller
and remains off by default.

## Test progression

Use shadow mode first to validate raw durations and state transitions. Then run
fixed/live/fixed blocks with identical game scene, output topology, VRR policy,
frame cap, power state, and background load. Reject the candidate if live mode
worsens target misses, page-flip lateness, p99/p99.9 delivery, direct scanout,
VRR behavior, or GPU/DRM errors. An external high-speed or LDAT-style
input-to-photon measurement is required for a latency claim.
