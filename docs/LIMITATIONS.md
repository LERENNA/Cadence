# Known limitations and compatibility

## What works

| | Status | Evidence |
|---|---|---|
| D3D11 games (flip and blt model) | supported | integration test, paceprobe D3D11 |
| D3D12 games | supported | integration test, paceprobe `--d3d12` (same DXGI swap-chain vtable) |
| D3D10 games | expected to work (same DXGI path), untested | - |
| 64-bit and 32-bit games | supported (`cadence64.dll` / `cadence32.dll`, `cadence-inject32.exe`) | 32-bit paceprobe launched and attached from the 64-bit CLI: 60.000 FPS, SD 0.012 ms |
| Launch with Cadence (`Launch`, `cadencectl run`) | supported | integration test |
| Attach to a running game | supported | integration test (attach + live change 60 → 45 FPS) |
| Live setting changes | supported | seqlock-protected config, applied on the next frame |
| Exclusive fullscreen, borderless, windowed | supported; display feedback depends on the mode (below) | windowed + borderless tested |

## What does not work, and why

- **Vulkan, OpenGL, D3D9 games.** Cadence hooks DXGI only. The DLL loads, but the UI reports "No DXGI
  Present seen". Supporting Vulkan would need a layer or `vkQueuePresentKHR` hook, and OpenGL a
  `SwapBuffers` hook.
- **Games with anti-cheat.** What counts is whether anti-cheat is running, not whether it is installed:
  - *Not running* (story mode, anti-cheat switched off): works after you confirm once per game that you use it
    for single player. Cadence attaches at the earliest 12 s after the game started and checks again
    first. It does not launch such games itself.
  - *Running*: refused, with no override. Signs: an anti-cheat module in the game, its launcher as the parent
    process, its service or BattlEye's `<game>_BE.exe` running, or a process that cannot be inspected.
  - *Online-only and always-protected titles* (Valorant, CS2, Fortnite, Call of Duty, ...): refused by name.

  Cadence cannot see whether you go online later in the same session. Close the game first. A list of names and
  file patterns can never be complete, so "no anti-cheat found" is not a guarantee.
- **Elevated games.** Cadence runs as a normal user. A game started "as administrator" cannot be
  opened, so Cadence refuses with that reason. Run both elevated if you must.
- **Frame generation (DLSS-G, FSR 3 FG).** The hook sees the final output stream, so the cap applies
  to output frames including generated ones. The *Frame generation* limiter type handles this. The multiplier
  comes from the NVIDIA driver; for FSR it may have to be set by hand. Not yet tested in a DLSS or FSR game.
- **Overlay.** It is a window drawn by Windows, so exclusive fullscreen (mostly older games) can cover it. On systems
  without hardware overlay planes, any window on top of a game can add a little delay.
- **Reflex.** Without latency markers from the game, Reflex can only place its wait after Present. Whether the game has its
  own Reflex is decided when settings are applied, so apply again after changing it in the game.
- **Unloading.** The DLL pins itself and stays loaded until the game exits. Removing vtable hooks
  while another thread may be inside them is not safe. *Stop limiter* switches it to a pass-through
  (Mode Off).

## Measurement limits

- **Application-side vs display.** Cadence's own telemetry measures when Present was called and
  returned, using QPC. That is exact for the CPU timeline, but it is not what the display showed.
- **OS-reported display timing** comes from `IDXGISwapChain::GetFrameStatistics`:
  - It is available for flip-model and exclusive-fullscreen swap chains when Windows provides it.
    It is often intermittent when composed by DWM; Cadence probes about once a second while it is
    unavailable.
  - It is the vblank at which Windows says a present was shown, not a photon measurement.
  - It is labelled "OS-reported" everywhere.
- **Ground truth** for display timing is PresentMon (ETW), used by the benchmark. It needs admin
  rights.
- **Photon latency** (input → light) needs hardware such as NVIDIA LDAT or a high-speed camera. It
  is not claimed anywhere.
- **VRR state.** Windows has no public API that says whether G-SYNC/FreeSync is active. On NVIDIA GPUs
  (driver 525 or later) Cadence asks NVAPI, which reports it per display, not per game: another program using
  VRR on the same display also counts. Checked on an RTX 4090 with a Samsung S90F, desktop vs. fullscreen game. On
  AMD and Intel GPUs Cadence knows only the range the display declares in its EDID, and says so.
- **VRR flicker** is a property of the panel. *Reduce VRR flicker* removes one cause, a swinging frame
  rate, at the cost of some average FPS. Loading screens, menus and single long hitches can still flicker.
- **Display line in the graph.** With VRR on, `GetFrameStatistics` times are derived from a fixed refresh
  grid that no longer exists, so they are not usable. Use the frametime line, or PresentMon.

## Refresh-aligned mode (experimental)

- It is meaningful on fixed-refresh displays, or VRR displays running at their ceiling. Below the
  ceiling, VRR has no refresh cycle; Cadence detects the unstable cadence and falls back.
- The rate snaps to `refresh / N`: 45 FPS on 240 Hz becomes 48 FPS, every 5th refresh. The UI shows
  the snapped rate.
- Auto-offset calibration needs OS display feedback and in-game V-Sync. Without V-Sync the offset
  positions the tear line instead; the scanline is recorded per frame.
- In DWM-composed windowed mode, the compositor's own latch adds a deadline that Cadence cannot
  observe directly, so the default 1.5 ms offset is a starting point.

## Platform

- Windows 10 1803+ for high-resolution waitable timers. Older builds fall back to a classic timer
  (less precise; the spin covers it). Windows 11 is the development and test platform.
- The process power-throttling opt-out (EcoQoS / timer-resolution throttling) applies to the game
  process only and ends with it. Cadence changes no global, registry, driver or game-file settings.
- The `Sleep()` baseline wait method calls `timeBeginPeriod(1)`, which affects only the game process
  on Windows 10 2004+. It exists only as the "conventional limiter" comparison.

## Not verified on the development machine

These are handled in code, and partly covered by unit tests, but were not exercised end to end:

- **System sleep/resume and display sleep.** The vblank model reports "no signal" after 100 ms
  without vblanks (unit test), the pacer re-anchors after long gaps (unit test), and the GUI refreshes
  display info on resume.
- **A refresh-rate change while a game runs.** The model resets on a nominal-rate change (unit test),
  and the DLL re-reads the mode once a second.
- **Exclusive fullscreen** with real games, G-SYNC on vs off, and NVIDIA Reflex games. Only paceprobe
  (windowed and borderless) was used.
- **Real commercial games.** Every measurement so far uses paceprobe.
