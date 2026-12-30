# Cadence - frame pacing for Windows games

Cadence is a frame limiter built for **even frametimes**, not maximum FPS. It loads into a D3D10/11/12 game (only when
you ask it to), paces `Present` on an absolute deadline grid, and shows what it did: present timing measured in the
game, OS-reported display timing, and PresentMon ground truth in the benchmark.

Modes ([details](docs/MODES.md)):

| Mode | What it does |
|---|---|
| **Precision** - front edge | Present calls on an exact grid. Equivalent to RTSS *Front edge sync*. |
| **Precision** - predictive | Same Present precision, game released just in time, so less input latency. |
| **Precision** - back edge | Frame *starts* on the grid. Lowest latency; Present timing follows the game's CPU jitter. |
| **Refresh-aligned** (experimental) | Presents placed a set time before a measured vblank. For fixed-refresh displays (Scanline-Sync-like). |
| **VRR optimized** | Precision limiter capped below the VRR ceiling (`Hz - Hz²/3600` or N FPS headroom). |
| **Off** | Uncapped, telemetry only (benchmark baseline). |

## Two apps, same engine

| | |
|---|---|
| **`cadence2.exe` - Cadence 2** | Minimal, framepacer-style window. Pick the game under **Limiting**, type the FPS (0 = uncapped), press **Apply**: it applies live, attaches, or arms auto-attach for the next launch. The live graph shows frametime, latency and (OS-reported) display interval; **Details** holds the full statistics and CSV recording. **☰** opens Windows 11 style settings with every option of v1. It also has a tray icon, *Start with Windows* and *Always on top*. |
| **`cadence.exe` - Cadence v1** | The original single-window UI: everything on one screen. |

Both use the same profiles (`%APPDATA%\Cadence\profiles.ini`) and the same in-game DLL. You can use either, but don't run both with auto-attach on for the same game.

## Install

1. Unzip `Cadence` anywhere, for example `C:\Tools\Cadence`. There is no installer, service or
   driver, and no admin rights are needed.
2. Run `cadence.exe`.

Requirements: Windows 10 1803+ or Windows 11, x64. 32-bit games are supported through
`cadence32.dll` + `cadence-inject32.exe`, which ship in the same folder.

## Use

1. **Add game...** and pick the game's `.exe`, or start the game and use **Attach to running game...**.
2. Choose a mode and FPS. **Save**.
3. **Launch** starts the game with Cadence. With *Attach automatically* enabled, Cadence loads itself
   whenever that game starts, after a 3 s delay so the game can initialise.
4. The **Live** panel shows:
   - what the hook sees: API, swap-chain model, the game's V-Sync, the refresh model;
   - a frametime graph;
   - avg / median / p95 / p99 / p99.9, SD, pacing deviation, 1% / 0.1% lows, missed deadlines and
     the limiter's CPU cost. Present timing (application-side) and display timing (OS-reported)
     are kept in separate columns.
5. **Apply to running game** changes settings live. **Stop limiter** makes Cadence a pass-through.
   **Record CSV** saves per-frame data plus a summary.

Profiles live in `%APPDATA%\Cadence\profiles.ini`. **Import / Export** exchanges them as `.ini`
files.

Recommended starting points:
- **G-SYNC / FreeSync display:** *VRR optimized*, predictive, auto headroom. Driver V-Sync on,
  in-game V-Sync off, no other cap. Enable Reflex if the game has it.
- **Fixed-refresh display:** *Precision*, predictive or front edge, at the refresh rate or an
  integer fraction of it (e.g. 72 on 144 Hz). Try *Refresh-aligned* for refresh-locked
  presentation.
- **Lowest latency, single-player:** *Precision*, back edge.

### Command line

```
cadencectl run --mode precision --placement predictive --fps 60 -- "C:\Games\Foo\foo.exe"
cadencectl attach --profile --name foo.exe          (uses the saved profile)
cadencectl set --fps 90 --name foo.exe              (live)
cadencectl status --watch --name foo.exe
cadencectl record --seconds 30 --out run.csv --name foo.exe
cadencectl scan --exe "C:\Games\Foo\foo.exe"        (anti-cheat check only)
cadencectl displays                                 (refresh rates + measured vblank model)
```

## Safety

- Cadence never injects into games protected by anti-cheat (EAC, BattlEye, Vanguard, FACEIT, ACE, …).
  It checks modules, game folders, the launcher and a list of protected titles, and refuses. There
  is no override.
- No game files, registry, driver or global Windows settings are changed.
- The optional D3D11 frame-latency override is restored when you switch it off.

## Benchmark

`RUN-BENCHMARK.bat` (see [docs/BENCHMARK.md](docs/BENCHMARK.md)) compares uncapped, a conventional
`Sleep()` deadline limiter, every Cadence mode, RTSS (front edge / async / back edge) and framepacer
at 30-144 FPS. It uses a deterministic test game, repeated runs and PresentMon display capture.
[Results so far](docs/RESULTS.md).

## Build from source

Requirements: Visual Studio 2022 or the VS 2022 Build Tools, with *Desktop development with C++*,
the Windows 11 SDK and "C++ CMake tools". Nothing else; Dear ImGui is vendored in `third_party/`.

```
powershell -ExecutionPolicy Bypass -File build.ps1            # x64 + x86 Release, runs unit tests
powershell -ExecutionPolicy Bypass -File build.ps1 -Package   # + dist\Cadence
build\x64-release\bin\cadence_hwtests.exe                     # timer/display/vblank tests on your PC
powershell -ExecutionPolicy Bypass -File tests\integration.ps1  # every mode against paceprobe
powershell -ExecutionPolicy Bypass -File make-release.ps1     # tester zip + SHA-256 in dist\release
```

The tester zip contains both apps, the DLLs, `TESTERS.md` (install, SmartScreen/antivirus notes,
what to report) and `THIRD-PARTY-NOTICES.txt` (Dear ImGui's MIT license, required when
redistributing). It leaves out the benchmark tools.

Layout: `src/core` (platform-independent engine), `src/win` (Windows layer), `src/hook` (in-game
DLL), `src/app` (GUI), `src/cli`, `src/probe`, `src/rtssctl`, `tests`. Design rationale:
[docs/DESIGN.md](docs/DESIGN.md). Limitations: [docs/LIMITATIONS.md](docs/LIMITATIONS.md).

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| "Refused: …anti-cheat…" | Protected game. Use the game's own limiter or the driver's. |
| "cannot open the process" / "CreateRemoteThread failed" | The game runs elevated. Run Cadence elevated too, or not the game. |
| "No DXGI Present seen" | Vulkan/OpenGL/D3D9 game; not supported. |
| FPS lower than the cap, many "missed deadlines" | The game can't reach the cap (CPU/GPU-bound). Lower the cap. |
| Refresh-aligned shows "unstable" | VRR is active. Use *VRR optimized*, or disable VRR for that game. |
| Display column shows "-" | Windows gives no frame statistics for this swap chain (common when windowed). Use the benchmark for display timing. |
| Stutter with frame generation | The cap applies to generated frames too. Cap at 2× your intended base rate, or use the game's limiter. |
| Two limiters active | Disable in-game caps, RTSS and framepacer for that game. |
