# Cadence — technical design

Project codename *FramePacer*. Binaries keep the name **Cadence** so results tables are never
confused with the third-party "framepacer" tool we benchmark against.

## 1. Environment (inspected 2026-10-18)

| Item | Value |
|---|---|
| OS | Windows 11 Pro 10.0.26200 |
| GPUs | NVIDIA RTX 4090 (drives the display, 239 Hz reported) + AMD Radeon iGPU (no display) |
| Installed limiters | RTSS (`C:\Program Files (x86)\RivaTuner Statistics Server`). framepacer: not found |
| Toolchain | none before this stage → VS 2022 Build Tools (MSVC, CMake, Ninja, Win11 SDK) installed |
| Python | none (Store stub only) → benchmark analysis is reimplemented in C++ |

The hybrid GPU matters: any test load must select the adapter that owns the display, or every
frame takes a cross-adapter copy and the measurements describe the copy, not the limiter.

## 2. What is technically feasible

### 2.1 Gating another process's frames
A frame limiter must delay the game's render thread at a well-defined point in its frame loop.
An **external process cannot do that**: it can only suspend/resume threads (no frame boundary,
catastrophic pacing) or change priorities. Every serious limiter (RTSS, Special K, NVIDIA's
driver limiter) runs **inside** the frame loop. Cadence therefore uses an **opt-in, in-process
hook**: a DLL loaded into the game that intercepts `IDXGISwapChain::Present` / `Present1`.
This is the "interception mechanism" the spec requires before any synchronization claim.

Consequences:
- Works for D3D10/11/12 titles (all present through DXGI). D3D9, OpenGL and Vulkan are not
  covered (documented, detected, reported as "no DXGI presents seen").
- Injection is refused while anti-cheat is running (§4). No override exists.

### 2.2 What RTSS "Front edge sync" actually is
RTSS's three limiter modes (Async, Front edge sync, Back edge sync) all act inside its Present
hook. Front edge sync applies the limiter delay immediately before the original Present call,
so presents land on a fixed time grid. It does **not** synchronize to the display's refresh
cycle; RTSS's refresh-locked feature is **Scanline Sync**. Cadence mirrors this split:

- `Precision` mode with *front edge* placement == RTSS Front edge sync equivalent.
- `Refresh-aligned` (experimental) == the spec's "front-edge synchronization to the refresh
  cycle", closer in spirit to Scanline Sync.

### 2.3 Refresh-cycle timing sources

| Source | Where | Gives | Limits |
|---|---|---|---|
| `D3DKMTWaitForVerticalBlankEvent` (gdi32) | any process | wake-up at each vblank of a specific output | wake latency adds positive jitter (tens of µs); filtered with a lower-envelope line fit |
| `D3DKMTGetScanLine` (gdi32) | any process | current scanline + in-vblank flag | used to report where a tear line lands at Present time |
| `DwmGetCompositionTimingInfo` | any process | DWM's last vblank QPC + refresh period | DWM's clock only (one display), coarse; used as a cross-check / fallback |
| `IDXGISwapChain::GetFrameStatistics` | **in-process only** | `PresentCount ↔ SyncRefreshCount ↔ SyncQPCTime` for presents the OS reports as shown | flip-model / exclusive fullscreen only; may report disjoint; reported as "available/unavailable" |
| `QueryDisplayConfig` | any process | exact rational refresh rate of each path | nominal mode, not the live VRR rate |

The refresh model fits `t_vblank(n) = t0 + n·P` to vblank timestamps (robust fit, lower
envelope to cancel wake latency), continuously re-fit to follow display-clock vs QPC drift.
Its residual spread and sample age give a **confidence** value. Under VRR, vblank spacing
follows the game instead of a fixed clock; the fit residual explodes, confidence drops, and
the status says *"refresh cadence unstable — VRR likely active; refresh alignment disabled"*.
This is an estimate, labelled as such. It is never presented as scanout control.

### 2.4 Measurements available

| Measurement | Source | Label in UI / CSV |
|---|---|---|
| Present-call interval, wait time, CPU spin time, missed deadlines | hook (QPC) | *application-side* |
| Game CPU work between presents | hook | *application-side* |
| Present SyncInterval/flags, swap effect, FSE state, buffer count | hook (DXGI) | *swap chain info* |
| Display time of presents | `GetFrameStatistics` when available | *OS-reported display timing* |
| Display time of every frame (flip/display/dropped) | PresentMon (ETW, admin) during benchmarks only | *ground truth (PresentMon)* |
| Photon timing | not measurable without hardware (LDAT, high-speed camera) | not claimed |

## 3. Limitations imposed by the platform

- **DWM composition (windowed / non-independent-flip):** a frame is shown at the next
  composition after it is ready. Presents are queued to DWM; frame pacing at Present maps
  to display pacing only up to composition quantisation.
- **Independent flip / exclusive fullscreen:** presents reach the display directly; this is
  where both pacing and refresh alignment have full effect.
- **Present queue (render-ahead):** with V-Sync on and a full queue, `Present` blocks; the
  wait then happens inside the driver, not in the limiter. Cadence can lower D3D11's
  `IDXGIDevice1::SetMaximumFrameLatency` (opt-in, restored on mode change). D3D12 frame
  latency belongs to the game (waitable objects); not changed.
- **VRR (G-SYNC/FreeSync):** below the ceiling the panel refreshes when a frame arrives; there
  is no refresh cycle to align to, so the right tool is a precise cap a few FPS below the
  ceiling. No public Windows API reports whether VRR is active; the app asks NVAPI
  (`NvAPI_Disp_GetVRRInfo`) on NVIDIA GPUs and otherwise knows only the EDID range. Inside
  the game, NVAPI is only used by the Reflex and frame generation limiter types.
- **Frame generation (DLSS-FG via Streamline, FSR3):** the hook sees the final output stream.
  The cap then applies to output frames. Detected by module name and reported.
- **Reflex:** NVIDIA's sleep functions can be called for any D3D11/12 device, so the *Reflex* limiter type
  adds it, or works with the game's own (`src/hook/reflex.h`). Latency markers belong to the game and are not faked.
- **Protected games:** kernel anti-cheat (EAC, BattlEye, Vanguard, FACEIT, ACE, …) forbids
  code injection; injecting risks bans. Cadence refuses while it is running (§4).

## 4. Safety model

- Nothing is injected unless the user starts/attaches a game or enables a per-game profile.
- Before injecting, Cadence decides between *none*, *installed* and *active* anti-cheat
  (`core/anticheat.h`) from loaded modules, the parent process, running services, the game folder and a list of
  online-only titles. *Active* → refusal with the reason shown. *Installed* → needs the user's one-time
  single-player confirmation, and a second scan once the game has run for 12 s.
- Processes that cannot be opened (protected, elevated) are reported as inaccessible.
- No game files, registry keys, driver or global Windows settings are written. The only
  in-game state Cadence touches is the opt-in D3D11 frame-latency value (restored) and the
  game process's own power-throttling opt-out (process-scoped, ends with the process).
- Benchmark scripts that change RTSS's limit restore it in a `finally` block.
- No service, no admin rights (PresentMon benchmark capture is the one admin-only step).

## 5. Pacing modes

All modes run on the game's render thread inside the Present hook, on an **absolute grid**
(`next = previous_deadline + period`, fractional periods kept), with miss handling that
re-anchors instead of bursting short catch-up frames.

| Mode | Waits | What lands on the grid | Purpose |
|---|---|---|---|
| Off / Uncapped (D) | nothing | — | baseline, telemetry only |
| Precision — front edge (A) | before Present | Present calls | RTSS Front-edge equivalent |
| Precision — back edge (A) | after Present | frame starts | lowest jitter at frame start |
| Precision — predictive (A) | mostly after Present, a guard before | Present **and** a just-in-time frame start | front-edge precision with less queued latency |
| Refresh-aligned (B, experimental) | before Present | `vblank(k·N) − offset` | refresh-locked presentation on fixed-refresh displays |
| VRR optimized (C) | as Precision | Present calls | cap = ceiling − headroom (fixed FPS or Reflex-style `Hz − Hz²/3600`) |

### Waiting strategy
High-resolution waitable timer (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`) up to a margin
before the deadline, then a QPC spin. The margin is the peak timer oversleep of the last 128
wakes + 50 µs, clamped to `[min_spin, min(max_spin, 25 % of period)]` (a p99 window was tried
first and left ~1 % of presents 0.1–0.35 ms late by construction). No thread
priority changes by default. Spin and sleep time per frame are recorded (CPU overhead).

### Predictive release
The game's CPU time between Present return and the next Present call is tracked; the
release point is `deadline − predicted_work − guard`. The predictor is *fast attack, slow
decay* (rises immediately to a new peak, falls by at most a slew limit per frame) so that the
frame-start grid moves smoothly and spikes do not cause misses.

### Refresh-aligned scheduling
Target rate is snapped to `refresh / N`. Each frame picks the next vblank slot on the N-grid
that is at least `offset + lead` in the future and waits until `t_vblank − offset`.
`offset` is manual (µs) or auto-calibrated when `GetFrameStatistics` is available (raise
when a present misses its target vblank, lower slowly after a run of hits). Low confidence or
no vblank signal → falls back to the Precision limiter at the same rate and says so.

## 6. Architecture

```
src/core     platform-independent C++20: pacer, predictor, refresh model, stats, profiles (INI)
src/win      Windows layer: RAII handles, waiter, display/vblank, process + anti-cheat scan,
             injector, shared-memory protocol
src/hook     cadence64.dll / cadence32.dll — DXGI hooks, uses core + win
src/app2     cadence.exe — the main app, Win32 + Dear ImGui (simple and advanced view, settings)
src/app      cadence-classic.exe — the v1 GUI; its session/watcher code is shared with app2
src/cli      cadencectl.exe — scripting / benchmark CLI (run, attach, set, status, record, analyze)
src/probe    paceprobe.exe — deterministic D3D11 test load for benchmarks
src/rtssctl  rtssctl.exe — sets RTSS's limit for automated comparisons
tests        unit tests (core, waiter, scan logic) + hook integration test
```

- The GUI never runs in the game; pacing cannot be disturbed by UI work. In-game work per
  frame is: two QPC reads, the wait, one 48-byte telemetry record into a lock-free ring.
- Shared memory per game (`Local\Cadence.v2.<pid>`): config (sequence-numbered), status,
  SPSC telemetry ring. Readers detect overrun and count lost records.
- Only the primary swap chain (the one presenting most recently) is paced; others bypass the
  pacer without taking any lock.
- Hook installation: a WARP (CPU-only) D3D11 device and a hidden-window swap chain locate the
  DXGI swap-chain vtable without touching the GPU driver; the factory's `CreateSwapChain*`
  methods are also hooked so any swap-chain class with a different vtable is patched when the
  game creates it.
- Process start detection: a 1 s toolhelp snapshot in the GUI (event-driven alternatives need
  WMI or admin-only ETW). Process exit is event-driven (wait on the process handle).

## 7. Changes forced by testing

Each was found by a failing test or a live measurement, fixed, and is covered by a test now.

| Finding | Evidence | Change |
|---|---|---|
| A 128-frame peak predictor misses periodic heavy frames | 14 misses / 6000 frames at every rate, all on the every-61st-frame spike | 8 × 128-frame block maxima (~1000 frames) with slow decay → 1 miss |
| A p99 spin window leaves ~1 % of presents late by design | paceprobe: 0.1–0.35 ms late presents, all with zero spin (timer woke after the deadline) | spin window = peak oversleep of the last 128 waits (+50 µs), still capped at 1 ms / 25 % of the frame |
| Re-entering refresh alignment after a fallback frame jumped the cadence by whole refreshes | live GUI: ±4.17 ms spike pairs on 240 Hz while the model's confidence hovered at the threshold | resume at the vblank nearest the running grid + confidence hysteresis (`refresh_aligned_survives_signal_dropouts_without_phase_jumps`) |
| DWM shows windowed frames one refresh after the targeted vblank | OS-reported Present→display 5.6 ms with a 1.5 ms offset on 4.17 ms refresh; display id always = present id − 1 | the offset calibrator scores against the observed best-case delay, not against zero (`offset_calibrator_ignores_constant_compositor_delay`) |
| D3D12 swap chains share the D3D11 swap-chain vtable in dxgi.dll | paceprobe `--d3d12` paced correctly with only the WARP-located vtable patched | no dummy D3D12 device needed; factory hooks remain as a safety net |
| `ID3D12CommandQueue` is not returned by `GetDevice(IID)` directly | D3D12 game reported no API | query `IUnknown` from `GetDevice`, then `QueryInterface` |
| Predictive's release wait spun with full precision for no benefit | 17 % of a core at 144 FPS (vs 7.4 % front edge) | release uses a coarse timer-only wait that wakes slightly early: 7.9 % at 144 FPS, +0.6 ms latency, same Present precision |
| Vblank thread priority (HIGHEST vs NORMAL) | A/B, refresh-aligned 60 FPS, 2 × 2 runs: p99 0.31/0.76 ms vs 0.81/0.38 ms - no difference | NORMAL (least interference with the game) |
| Probe-side "Present return" is not Present timing for limiters that wait after Present | back edge looked as regular as front edge; predictive latency looked like a full frame | analysis uses Cadence's in-game telemetry (true Present calls) for Cadence runs; PresentMon for everything else |

## 8. Implementation plan

1. CMake + presets (x64 and x86), RAII helpers, skeleton targets.
2. Core pacer/predictor/stats/refresh model + unit tests (simulated clock with realistic
   timer noise models, not an ideal waiter).
3. Windows waiter + display detection + hook DLL with Precision modes; integration test on
   paceprobe.
4. Profiles, injector with anti-cheat refusal, GUI.
5. Telemetry ring, CSV recording, C++ benchmark analysis (PresentMon + probe logs).
6. Refresh-aligned mode, vblank model, offset calibration, confidence.
7. Test, profile, fix; release build; docs (README, MODES, BENCHMARK, LIMITATIONS).
