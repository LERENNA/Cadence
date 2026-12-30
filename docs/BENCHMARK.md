# Benchmark guide

The benchmark answers one question with repeatable numbers: **does a limiter deliver frames at
even intervals, how much latency does that cost, and does the display actually show them evenly?**

## The test load: paceprobe

`paceprobe.exe` is a deterministic D3D11 (or `--d3d12`) "game":

- CPU work of 1.5 ms + uniform 0-2 ms jitter per frame, plus a 2.5 ms spike on every 61st frame,
  from a fixed seed. Every limiter sees exactly the same workload.
- A GPU pixel-shader load (`--gpu-iters`), and a moving bar driven by simulation time, so judder is
  also visible to the eye.
- It picks the high-performance GPU explicitly and logs both the render and the display adapter.
  On hybrid systems (like the development PC: RTX 4090 + AMD iGPU) the default adapter can be the
  wrong one.
- Per frame it logs `sim_qpc` (when it sampled animation time), `call_qpc` (Present called) and
  `ret_qpc` (Present returned).

## Running it

```
RUN-BENCHMARK.bat                                       full run, all limiters, PresentMon (admin)
RUN-BENCHMARK.bat -NoPresentMon                         application-side only, no admin
RUN-BENCHMARK.bat -Fps 60,144 -Repeats 5 -Limiters cadence-front,cadence-predictive,rtss-front
RUN-BENCHMARK.bat -GSync on -DriverVsync on -Notes "OLED 240 Hz, HAGS on"
```

| Parameter | Default | Meaning |
|---|---|---|
| `-Fps` | 30,40,60,90,120,144 | target rates |
| `-Seconds` / `-Warmup` | 20 / 4 | measured / discarded seconds per run |
| `-Repeats` | 3 | runs per (limiter, rate); results are mean ± sd across repeats |
| `-Limiters` | see `bench.ps1` | `uncapped baseline-sleep cadence-front cadence-predictive cadence-back cadence-refresh rtss-front rtss-async rtss-back framepacer` |
| `-Windowed` | off | 1280×720 window (DWM-composed) instead of borderless fullscreen (independent flip) |
| `-NoPresentMon` | off | skip display capture: no admin needed, application-side metrics only |
| `-GSync`, `-DriverVsync`, `-Notes` | unknown | recorded in `conditions.json`; software cannot detect them |
| `-Interleave` | off | **recommended for comparisons:** each repeat runs every limiter at each rate (order rotated), RTSS loaded throughout. Without it, limiters run in separate blocks, and blocks tens of minutes apart differed in GPU behaviour by more than the limiters did (see RESULTS.md) |

**PresentMon:** download the console build, `PresentMon-<version>-x64.exe`, from
https://github.com/GameTechDev/PresentMon/releases and put it in `tools\`. The script uses its
`--v1_metrics --qpc_time` CSV so that display times share the QPC clock with paceprobe's log.

**RTSS:** the script sets RTSS's global limit and limiter mode (`FramerateLimit`, `SyncLimiter`)
through RTSS's own profile API (`rtssctl.exe`). It asks you to confirm the mode in RTSS's UI, and
restores your previous values in a `finally` block, even if you abort.
`SyncLimiter` 0/1/2 = Async/Front edge/Back edge is inferred from RTSS's profile file, which is why
the script asks you to confirm.

RTSS needs two things that are easy to miss. The benchmark's preflight checks both and refuses to
start if either is missing:
- **Admin rights.** RTSS stores its profiles under `Program Files`. Without elevation the limit is
  silently not saved.
- **The framerate limiter switched on.** RTSS has an on/off toggle (and hotkey), separate from the
  limit value. With it off, RTSS stores the limit and hooks the game, but does not limit. The
  preflight runs paceprobe for 10 s and requires a measured 60 FPS cap. Don't open or click the
  RTSS window, or press its hotkeys, during the RTSS block.

Every run is also checked after the fact: a limited run whose measured FPS is more than 5 % off its
target is flagged in `invalid_runs.txt`, and an invalid RTSS run stops the RTSS block.

**framepacer:** has no automation interface. The script prompts you to set the FPS before each run.

Before running:
- Close overlays and other limiters (the script tells you which block needs what).
- Pick the display state you want to test (G-SYNC on/off, driver V-Sync) and pass it with `-GSync` /
  `-DriverVsync`.
- Don't touch the PC during runs (Esc in paceprobe aborts the current run).

## Output

`results\<timestamp>\`:

- `conditions.json`: GPU and driver, CPU, OS build, HAGS, power plan, displays and refresh,
  RTSS version, your declared G-SYNC/V-Sync state, parameters.
- `probe_*.csv`, `pm_*.csv`, `cadence_*.csv`: raw data per run (see the file header comments).
- `summary.csv`: one row per run.
- `summary.md`: mean ± sd across repeats per (rate, limiter).

Re-analyze any folder with `cadencectl analyze <folder>`.

## Metrics

| Metric | Clock | Meaning |
|---|---|---|
| present SD / p99 dev | PresentMon Present start, or paceprobe Present return without PresentMon | regularity of frame submission (limiter precision) |
| display SD / p99 dev | PresentMon on-screen time | what the display actually showed. **The** pacing metric when PresentMon is available |
| frame-start SD | paceprobe sim clock | regularity of the game's animation clock |
| anim err p99 | sim step vs display step | judder you see: motion time advanced vs screen time advanced (PresentMon only) |
| latency | sim → display (or sim → Present return) | how old the frame's input/animation is when it is shown |
| 1% / 0.1% low | as above | 1000 / mean of the worst 1% / 0.1% intervals |
| dropped % | PresentMon | frames never shown |

The first 3 s of every run are discarded on top of the warm-up.

## Reading results honestly

- Application-side numbers show limiter precision, not what the display showed. Under DWM
  composition (windowed), display intervals are quantized to the refresh rate, and a 60 FPS frame on
  240 Hz can land on the 3rd, 4th or 5th refresh depending on phase.
- Don't compare runs across different conditions (`conditions.json`).
- One run is not a result. Use `-Repeats 3` or more and look at the ± column.
