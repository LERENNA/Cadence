# Pacing modes - how each one works

Every mode runs **inside the game**, on the thread that calls `IDXGISwapChain::Present`, in
Cadence's Present hook. The GUI and CLI only write settings to shared memory; nothing they do can
delay a frame.

Common to all limiting modes:

- **Absolute deadlines.** `next = previous_deadline + period`, never `now + period`. The period
  is kept as a fractional tick count, so 144 FPS averages 144.000 and a late wake-up never shifts
  later frames. (Unit test `deadlines_never_drift`.)
- **Missed deadlines re-anchor.** A frame that arrives more than 50 µs after its deadline is
  presented at once and the grid restarts from it. One slow frame costs one long interval, never a
  long interval followed by a burst of short "catch-up" frames. (`missed_deadline_reanchors_without_catchup`,
  `long_pause_does_not_burst`.)
- **Hybrid waiting.** A high-resolution waitable timer sleeps until a margin before the deadline,
  then the thread spins on QPC. The margin is the largest timer oversleep seen in the last 128
  waits + 50 µs, clamped to `[min spin, min(max spin, 25 % of the frame)]`. The spin is never
  close to a full frame: on the development machine it was 0.3-0.8 ms per frame (2-5 % of one core
  at 60 FPS). No thread-priority change unless you enable it.

## Off / Uncapped (mode D)

No waiting. Cadence stays loaded as a pass-through and still records per-frame telemetry, which is
what the benchmark uses as its uncapped baseline (same hook overhead as the limited runs).

## Precision limiter (mode A)

A fixed-FPS deadline grid. Where the wait happens relative to Present is the *placement*:

| Placement | Waits | On the grid | Input/animation age at Present | When to use |
|---|---|---|---|---|
| **Front edge** | before Present | Present calls | ~1 frame (sampled right after the previous Present) | maximum Present regularity; RTSS "Front edge sync" equivalent |
| **Predictive** | after Present (+ a short guard before) | Present calls *and* a just-in-time frame start | predicted CPU time + guard | default recommendation: front-edge precision with less latency |
| **Back edge** | after Present | frame starts | the game's own CPU time | lowest latency; Present times inherit the game's CPU jitter |

**Predictive** learns the game's CPU time between Present returning and the next Present call. It
budgets for the peak of the last ~1000 frames, kept as 8 block maxima. The output jumps up at once
when a heavier frame appears, but drops by at most 20 µs per frame (configurable) when an old peak
expires. The release point is `deadline - predicted - guard (300 µs)`. Two lessons from testing
shaped this:

- A 128-frame window missed deadlines on periodic heavy frames. paceprobe's every-61st-frame spike
  meant only two spikes were remembered, and a heavier one became a miss. The miss rate was 14 per
  6000 frames at every rate; the long window cut it to 1.
- Slow decay keeps the frame-start grid smooth, so the animation clock never jumps by milliseconds.
  (`predictive_frame_start_moves_smoothly`.)

The release wait itself is *coarse*: a timer-only sleep that wakes slightly early, with no spin.
The guard and the precise pre-Present wait absorb the imprecision. A precise release wait cost 17 %
of a core at 144 FPS for no pacing benefit; the coarse wait costs about the same as front edge,
in exchange for roughly 0.5 ms more latency.

Measured on paceprobe, in-game telemetry, windowed: frame start → Present was about 6.5–7 ms at
every rate, against a full frame for front edge (33.3 ms at 30 FPS). Present precision was the same
as front edge. See [RESULTS.md](RESULTS.md).

## Refresh-aligned (mode B, experimental)

This is the spec's "front-edge synchronization to the refresh cycle". It is **not** RTSS Front
edge sync, which is a timing grid like the precision limiter above. It is closer to RTSS Scanline
Sync.

1. **Observe the display.** A thread in the game waits on `D3DKMTWaitForVerticalBlankEvent` for the
   game's monitor and timestamps each wake with QPC.
2. **Model the display clock.** It fits `t = t0 + n·P` (least squares, outliers removed). It then
   moves the line down to the 5th percentile of the residuals, because wake latency only ever makes
   samples late. The fit is redone every vblank, so it follows the display clock drifting against
   QPC (17 ppm on the development machine: 239.995 Hz measured vs 239.999 Hz nominal). Confidence
   comes from residual spread, sample count and freshness. A sudden mismatch, such as a mode change
   or VRR kicking in, resets the model.
3. **Schedule.** The rate snaps to `refresh / N`. For example, 60 FPS on 240 Hz means every 4th
   refresh. Present is issued at `vblank_k - offset`, and the next target is `vblank_{k+N}`,
   re-snapped to the current model.
4. **Fall back honestly.** With no vblank signal, a learning model, or an unstable cadence
   (typically VRR), frames use the precision grid, are flagged `fallback`, and the UI says why.
   Alignment resumes at the vblank nearest the running grid, so the cadence never jumps by a
   refresh. That bug was found live and is covered by the test
   `refresh_aligned_survives_signal_dropouts_without_phase_jumps`. Hysteresis stops a confidence
   value hovering at the threshold from toggling alignment.
5. **Offset.** The offset is the time between Present and the target vblank. It must cover GPU
   render time plus the compositor or flip deadline.
   - **Manual:** a slider from 200 µs to 8 ms.
   - **Auto-calibrated** when Windows provides DXGI frame statistics and the game uses V-Sync. For
     each present, Cadence compares the OS-reported vblank at which it was shown with the targeted
     vblank. A miss raises the offset by 250 µs; 240 consecutive hits lower it by 25 µs.
   - **Without V-Sync** (tearing), the offset positions the tear line. The scanline at Present time
     is recorded per frame (`scanline` column).

What it does **not** do: it does not control scanout, and it cannot make a frame finish rendering in
time. It does nothing useful under VRR below the ceiling, where the display has no fixed cycle;
Cadence detects that and falls back. Its timing is an estimate of the display clock, measured to
about 6 µs in simulation and about 15-25 µs jitter on real hardware.

## VRR optimized (mode C)

A precision limiter (any placement) whose cap is derived from the game's monitor:

- **Auto:** `Hz - Hz²/3600` (the community-derived rule for what NVIDIA Reflex does; NVIDIA publishes no formula). That gives 138.24 on 144 Hz and
  224.0 on 240 Hz.
- **Fixed:** `Hz - N` (e.g. 3 FPS of headroom).

It recalculates when the game moves to another monitor or the mode changes.

Optional **D3D11 max frame latency** (`IDXGIDevice1::SetMaximumFrameLatency`) shortens the render
queue. The game's original value is saved and restored when you set the option back to 0. D3D12
frame latency belongs to the game (waitable objects) and is not touched.

### Reduce VRR flicker (steady cap)

Works with Precision and VRR optimized. OLED gamma shifts with the refresh rate, so a swinging frame rate
flickers. The hook watches one-second windows:

- more than 15 % of frames late for two windows: the cap drops to a rate about 88 % of frames can meet;
- after three calm seconds the cap goes straight back to the target, since most slow phases are loading screens.
  If that fails, it climbs 6 % per step instead. Every failure doubles the wait before the next try (up to 4 min), so
  the cap does not oscillate;
- it never rests between 0.92 and 1.1 x the display's minimum VRR rate. Below that rate the display repeats
  frames, and crossing the boundary is a jump in refresh. A game at 43 FPS on a 48-144 Hz display is held just
  below the band, where every frame is shown twice;
- single hitches and pauses over 250 ms are ignored.

How the other settings interact. Cadence changes **none** of them; it only reports what it sees:

| Setting | Recommendation with G-SYNC/FreeSync | Why |
|---|---|---|
| Driver V-Sync (NVIDIA Control Panel) | On | Prevents tearing when a frame lands above the VRR ceiling |
| In-game V-Sync | Off | Avoids an extra queue/back-pressure; Cadence shows the game's SyncInterval |
| In-game frame cap / RTSS / framepacer | Off | Two limiters fight; the one with the lower cap wins and the other adds latency |
| NVIDIA Reflex (if the game has it) | On | Reflex reduces render-queue latency; Cadence's cap stays below the ceiling |
| NVIDIA Low Latency Mode Ultra | Either | With G-SYNC it also auto-caps; keep Cadence's cap lower or turn one off |

## Reflex

The precision limiter plus NVIDIA Reflex. Reflex lets the render queue drain before the next frame starts, so its input is
fresher; the rate stays with Cadence's own clock. The driver's own rate limit was measured first and is much less even: at a
target of 138.23 FPS it gave 133 FPS and SD 1.7 ms, the combination 138.23 FPS and SD 0.02 ms (RTX 4090, test game).

- The game has Reflex and it is on: Cadence works with it.
- It has none: Cadence calls Reflex for it, through NVIDIA's public NVAPI functions. DirectX 11 and 12.
- No NVIDIA card: own low-latency timing, and Cadence says so.
- *Boost* keeps GPU clocks up.

Effect in a GPU-bound test (about 45 FPS, two 5 s runs each): the input was 22 ms old when Present returned without
Reflex, 13 ms and 1 ms with it. This is not click-to-photon latency. Where the cap is easily reached there is no queue, and
nothing to gain. After switching Reflex on or off inside the game, press Apply again.

## Frame generation

The target is the final rate, generated frames included.

- **DLSS (the game's Reflex is on):** the rendered frames are limited to target / multiplier through the game's Reflex. The
  driver reports the multiplier. Generated frames are left alone, because the generator spaces them itself.
- **Others, for example FSR:** every output frame is placed on the grid before Present. Never after it, which would stall
  the generator's thread. Set the multiplier by hand if it is not detected.
- Frame generation off: works like Precision.

Tested with an imitation of 2x frame generation, not with a DLSS or FSR game yet.

## What "missed deadline" means

A frame reached its Present deadline more than 50 µs late, almost always because the game's own
work took longer than the frame period. Cadence then presents at once and restarts the grid. The
miss count is reported per frame (CSV `missed` column), and the live UI shows it.
