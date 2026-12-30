# Benchmark results

Raw data, per-run CSVs and the full tables: [`results/full-20261018-1208/`](../results/full-20261018-1208/)
(`summary.md`, `summary.csv`, `conditions.json`, and `probe_*`, `pm_*`, `cadence_*` per run).

## Test conditions

| | |
|---|---|
| Date | 2026-10-18 |
| GPU / display | NVIDIA RTX 4090 (render and display adapter, as logged by paceprobe), AMD iGPU present but unused · Samsung Odyssey G95SC 5120×1440, 239.999 Hz |
| Sync | **G-SYNC on, driver V-Sync on** (declared by the user; software can't detect it) · in-game V-Sync off, `ALLOW_TEARING` |
| Presentation | borderless fullscreen → *Hardware: Independent Flip* in every run (PresentMon) |
| OS | Windows 11 Pro 10.0.26200 |
| Load | paceprobe D3D11: 1.5 ms + U(0, 2 ms) CPU + 2.5 ms every 61st frame, seed 1234; 200-iteration full-screen pixel shader |
| Capture | PresentMon 2.6.0 (`--v1_metrics`, QPC), Cadence in-game telemetry, paceprobe frame log |
| Protocol | 3 repeats × 12 s measured (3 s warm-up + 3 s trimmed) per limiter and rate. Values are mean ± sd across repeats |
| Cadence build | v2.0.0 Release, default settings (hybrid wait, guard 300 µs) |

Limiters:
- `uncapped`: Cadence loaded in pass-through mode, so the hook overhead is the same.
- `baseline-sleep`: a conventional deadline limiter using `Sleep()` at 1 ms resolution.
- `cadence-front`, `cadence-predictive`, `cadence-back`: the precision limiter in each placement.
- `cadence-refresh`: refresh-aligned mode.

## Cadence vs RTSS 7.3.5 (summary)

RTSS was measured in the same session, with the same workload, display state and PresentMon
capture: 3 repeats per rate, all 36 runs validated at their target FPS. The RTSS block ran about
40 minutes after the Cadence block.

| | RTSS Front edge | Cadence front edge | Cadence predictive |
|---|---|---|---|
| Present SD (PresentMon) | **0.001–0.010 ms** | 0.008–0.017 ms | 0.014–0.019 ms |
| Display SD, 30 / 40 / 60 FPS (blocks 40 min apart, see A/B) | 0.57 / 0.65 / 0.88 ms | 0.98 / 1.03 / 1.06 ms | 1.15 / 0.91 / 0.89 ms |
| Display SD, 90 / 120 / 144 FPS (blocks 40 min apart) | 0.99 / 1.07 / 1.21 ms | 1.00 / 0.98 / 1.19 ms | 1.03 / 0.85 / 1.24 ms |
| Display SD, 30 / 60 FPS, **interleaved A/B** | 0.98 / 0.96 ms | 0.99 / 0.89 ms | not in A/B |
| Frame start → display, 30 / 60 / 90 FPS | 40.4 / 22.0 / 15.1 ms | 40.7 / 22.2 / 15.2 ms | **13.3 / 11.8 / 10.6 ms** |

- **Present precision:** a tie at the microsecond level; RTSS is a few µs tighter.
- **Display evenness:** a **tie** in the interleaved A/B below. The block comparison above made
  RTSS look better at 30–60 FPS. That was a session-timing artefact: the RTSS block ran 40 minutes
  after the Cadence block, under different GPU clock behaviour.
- **Latency:** Cadence predictive shows frames with a third to a half of RTSS front edge's frame
  start → display time at 30–90 FPS (13.3 vs 40.4 ms at 30 FPS, 11.8 vs 22.0 ms at 60 FPS).
- **RTSS Async** behaves like Cadence back edge: low latency, uneven display (13–17 % within ±0.25
  ms).

**framepacer** is not installed on the test machine and has not been measured.

### Interleaved A/B: RTSS front edge vs Cadence front edge variants

Data: [`results/ab-20261018-1323/`](../results/ab-20261018-1323/). Six variants ran interleaved,
with the order rotated every repeat, in one 14-minute session at 30 and 60 FPS, 3 repeats each. RTSS
stayed loaded in every run (limit 0 for the Cadence runs), so all runs had the same hooks present.
All 36 runs were validated at their target.

| Variant | Display SD 30 FPS | Display SD 60 FPS | within ±0.25 ms (30 / 60) | Present SD |
|---|---|---|---|---|
| RTSS front edge | 0.983 ± 0.363 | 0.957 ± 0.175 | 33.6 / 54.8 % | 0.001 |
| Cadence front edge (default) | 0.987 ± 0.373 | 0.885 ± 0.273 | 39.4 / 46.9 % | 0.019 |
| …without frame statistics | 1.191 ± 0.435 | 1.024 ± 0.036 | 33.4 / 38.4 % | 0.020 |
| …without spin (timer only) | 0.958 ± 0.285 | 0.816 ± 0.134 | 29.1 / 41.0 % | 0.214 |
| …without power-throttling opt-out | 0.665 ± 0.113 | 1.038 ± 0.104 | 40.7 / 37.6 % | 0.018 |
| …without both | 0.905 ± 0.533 | 1.086 ± 0.088 | 45.6 / 32.7 % | 0.022 |

- **Cadence front edge and RTSS front edge produce equally even displays.** Every difference is
  well inside the run-to-run spread (± is the sd across the 3 repeats).
- **None of Cadence's per-frame side effects measurably affects the display.** No switch improves
  both rates, and the GPU-completion autocorrelation that seemed to explain this morning's gap
  varies from 0.52 to 0.94 between repeats of the *same* variant. Defaults are unchanged.
- **The spin is what buys Present precision** (0.02 vs 0.21 ms SD without it). Here the gain is
  invisible on the display, because the GPU's own completion jitter (about 1 ms) dominates.
- **Lesson for the method:** compare limiters only within an interleaved session. Blocks run tens
  of minutes apart differ in GPU behaviour by more than the limiters do. `bench.ps1 -Interleave`
  does this.

## 1. Present timing: does the limiter put frames on time?

From Cadence's in-game telemetry: real Present calls, timed with QPC.

| FPS | limiter | Present SD ms | within ±0.25 ms | frame start → Present ms | spin CPU (one core) |
|---|---|---|---|---|---|
| — | uncapped (≈389 FPS) | 0.661 | 24 % | 2.6 | 0 % |
| 30 | baseline-sleep | 0.726 ± 0.038 | 33 % | 33.3 | 0 % |
| 30 | **front** | **0.015** ± 0.004 | **100 %** | 33.3 | 1.1 % |
| 30 | **predictive** | **0.020** ± 0.004 | **100 %** | **5.9** | 1.0 % |
| 30 | back | 1.007 ± 0.001 | 22 % | 2.6 | 0.9 % |
| 60 | baseline-sleep | 0.733 ± 0.060 | 33 % | 16.6 | 0 % |
| 60 | **front** | **0.007** ± 0.003 | **100 %** | 16.6 | 1.9 % |
| 60 | **predictive** | **0.014** ± 0.011 | **99.9 %** | **6.4** | 2.0 % |
| 60 | back | 0.941 ± 0.001 | 26 % | 2.5 | 2.2 % |
| 144 | baseline-sleep | 0.776 ± 0.034 | 26 % | 6.9 | 0 % |
| 144 | **front** | **0.017** ± 0.002 | **100 %** | 6.9 | 4.8 % |
| 144 | **predictive** | **0.015** ± 0.003 | **100 %** | 6.8 | 6.5 % |
| 144 | back | 0.937 ± 0.001 | 25 % | 2.5 | 4.8 % |

All six rates (30, 40, 60, 90, 120, 144) follow the same pattern; see `summary.md`.

- Front edge and predictive hold Present intervals to 7–20 µs SD at every rate. That is **35–100×
  tighter than the conventional `Sleep()` limiter** (0.65–0.83 ms), with 99.9–100 % of frames within
  ±0.25 ms against 24–44 %.
- **Predictive gets the same precision with far less latency.** Frame start → Present is 5.9–6.8 ms
  at every rate, against a full frame for front edge (33.3 ms at 30 FPS, 16.6 ms at 60 FPS).
- **Back edge** puts frame *starts* on the grid (frame-start SD 0.010–0.055 ms) and has the lowest
  latency (2.5 ms). Its Present times inherit the game's CPU jitter, as expected.
- The spin costs 1–6.5 % of one core, rising with frame rate.
- No missed deadlines, apart from the probe's own overload frames: at most 1 per run, in predictive.

## 2. Display: what the screen actually showed (PresentMon)

| FPS | limiter | display SD ms | display p99 dev ms | within ±0.25 ms | anim err p99 ms | frame start → display ms |
|---|---|---|---|---|---|---|
| 30 | baseline-sleep | 1.069 | 2.93 | 19.6 % | 3.48 | 40.6 |
| 30 | front | 0.981 | 3.32 | 31.4 % | 3.32 | 40.7 |
| 30 | predictive | 1.147 | 3.31 | 37.4 % | 3.41 | **13.3** |
| 30 | back | 1.467 | 4.09 | 17.2 % | 4.08 | 10.0 |
| 60 | baseline-sleep | 1.420 | 3.69 | 16.7 % | 4.71 | 22.2 |
| 60 | front | 1.059 | 2.93 | 36.7 % | 2.93 | 22.2 |
| 60 | predictive | **0.889** | **2.69** | **48.4 %** | **2.60** | **11.8** |
| 60 | back | 1.537 | 3.69 | 12.9 % | 3.69 | 8.2 |
| 144 | baseline-sleep | 1.504 | 4.16 | 17.2 % | 4.77 | 10.0 |
| 144 | front | 1.187 | 3.80 | 51.8 % | 3.79 | 9.9 |
| 144 | predictive | 1.240 | 4.00 | 52.3 % | 4.07 | 9.9 |
| 144 | back | 1.596 | 4.32 | 16.8 % | 4.32 | 5.7 |
| — | uncapped (≈389 FPS) | 0.689 | 2.42 | 23.7 % | 2.97 | 3.7 |

At 60 FPS (±sd across repeats), predictive's display share within ±0.25 ms was 48.4 ± 20.2 % and
front's 36.7 ± 5.1 %. Run-to-run spread on the display side is large; the Present-side numbers
are very stable.

**What this shows**

- **Cadence's precise Presents give a more even display than the conventional limiter, but much
  less dramatically than on the Present side.** Front and predictive put 2–3× more frames within
  ±0.25 ms of the target (31–58 % against 14–24 %). At 60–120 FPS they cut display p99 deviation
  by 19–31 % and animation-error p99 by 31–45 %. The gain shrinks at 144 FPS (4–21 %), and at
  30 FPS the conventional limiter's display p99 is slightly lower (2.93 vs 3.3 ms).
- **Why the display is not as even as the Presents.** With G-SYNC the panel shows each frame when
  the GPU finishes it. Display time tracks GPU completion almost exactly: SD(Present → display) was
  1.09 ms against SD(Present → GPU done) of 1.04 ms. And GPU completion varies:
  - The same shader took about **1 ms of GPU time uncapped** (SD 0.09 ms) but about **5 ms with SD
    about 1 ms** whenever the frame rate was capped.
  - The likely cause (not measured directly) is the GPU clocking down between frames. That jitter is
    added after Present, identically for every limiter. No Present-side limiter can remove it.

  Retesting with NVIDIA Control Panel → *Power management mode: Prefer maximum performance*
  should isolate the limiter's share. It is a driver setting, so Cadence does not change it.
- **Predictive is the best overall trade-off on this setup.**
  - It had the most frames within ±0.25 ms at 30, 60 and 120 FPS; front edge was ahead at 90 FPS.
  - Its frame start → display time (animation/input sample age; not a photon measurement) was
    about a third to a half of front edge's and the `Sleep()` limiter's at 30–60 FPS: 13.3 vs
    40.6 ms at 30 FPS, 11.8 vs 22.2 ms at 60 FPS. At 144 FPS all three are about 10 ms.
  - Back edge has the lowest latency but the least even display.
- **Refresh-aligned behaved as designed under VRR.** The vblank model saw a game-driven, variable
  cadence on every frame (100 % fallback, 0 aligned), so it ran as the precision limiter. It needs a
  fixed-refresh test (G-SYNC off) to measure its intended behaviour.

## 3. Earlier application-side runs (windowed, DWM-composed)

[`results/appside-20261018-0058/`](../results/appside-20261018-0058/) is from a pre-final build.
Its predictive release wait was still a precise spin: same Present precision, about 2× the CPU cost.
It shows the same Present-side pattern in a 1280×720 window. A 3-repeat re-run on the final build
was stopped at 31/93 runs (`appside-final-20261018-0127`, partial). It is superseded by the
fullscreen PresentMon run above.

## RTSS: how the first attempt went wrong

The first RTSS block recorded uncapped runs (about 390 FPS); they are kept in
`invalid-rtss-run1/` and excluded. There were two causes:
1. RTSS was not running during that block.
2. RTSS's framerate limiter has an on/off toggle, separate from the limit value. With it off, RTSS
   stores the limit and hooks the game but does not limit.

Also, writing RTSS's profile needs admin rights. `bench.ps1` now runs a preflight that checks
RTSS is running, the limit write reads back, and a 10 s functional test shows a real 60 FPS cap. It
also validates every run's measured FPS against its target.

## Still to measure

1. A full interleaved comparison (`-Interleave`): all Cadence modes, RTSS front/async, at all six
   rates, in one session. The block comparison above is confounded by session time.
2. framepacer, once installed.
3. G-SYNC off (fixed 240 Hz), for the refresh-aligned mode.
4. *Prefer maximum performance* power mode, to separate GPU clock jitter from limiter behaviour.
5. Real games. Everything here uses paceprobe.
