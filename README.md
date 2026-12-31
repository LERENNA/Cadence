<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/logo-dark.svg">
  <img src="assets/logo-light.svg" alt="Cadence logo" width="96" height="96">
</picture>

# Cadence - frame pacing for Windows games

[![Tests](https://github.com/LERENNA/Cadence/actions/workflows/test.yml/badge.svg?branch=main)](https://github.com/LERENNA/Cadence/actions/workflows/test.yml)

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
| **Reflex** | Precision limiter plus NVIDIA Reflex: fresher input when the graphics card is busy. Uses the game's Reflex or adds it. |
| **Frame generation** | Limits the final rate; with DLSS the rendered frames are limited and generated ones left evenly spaced. |
| **Off** | Uncapped, telemetry only (benchmark baseline). |

## The app

`cadence.exe` has two views. Switch at the top of the window at any time. Light and dark mode: the
sun/moon button, or follow Windows (Settings, App). The glass needs Windows 11 22H2 with transparency effects on.

| | |
|---|---|
| **Simple** (default) | Pick a game, pick a frame rate, press **Start**. Cadence reads your display (refresh rate, VRR range, whether VRR is on) and suggests frame rates for it; the first one is the recommendation. Click the number to type any rate, decimals included. |
| **Advanced** | Everything: pacing modes, wait placement, live graph of frametime / latency / display, percentiles, limiter statistics, session details, CSV recording. |

`cadence-classic.exe` is the original v1 window. Both use the same profiles
(`%APPDATA%\Cadence\profiles.ini`) and the same in-game DLL; don't run both with automatic limiting on
for the same game.

### Overlay and mini window

The window-in-a-corner button shows FPS, 1% and 0.1% lows (last minute), frame time, VRR and a small graph while you play:
an *in-game overlay* whose clicks reach the game, or a *mini window* to drag anywhere (double-click opens Cadence,
right-click for its menu). **Ctrl+Alt+O** shows or hides it; the shortcut is only taken once you have used the overlay.
Nothing is drawn inside the game. Measured over a borderless fullscreen test game with G-SYNC: VRR stayed on, 138.23 FPS
with and without the overlay.

### Suggested frame rates

- **VRR display:** `Hz - Hz²/3600`, for example 138.23 on 143.99 Hz and 116 on 120 Hz. This is the
  community-derived rule for the cap NVIDIA Reflex applies with G-SYNC; NVIDIA does not publish a formula.
- **Fixed refresh:** a hair below the refresh rate, so V-Sync does not build up a queue, then exact halves,
  thirds and quarters.

### Is VRR on?

The VRR light asks the NVIDIA driver once a second whether a game's frames drive the display, and remembers what it saw
while the game was in front (switching to another window can end VRR). On AMD and Intel GPUs only the display's VRR
range is known, and Cadence says so.

### Less flicker (Reduce VRR flicker in the settings)

OLED panels shift slightly in brightness when their refresh rate changes, which shows as flicker when the frame rate
swings. With this switch on, Cadence lowers the cap to a rate the game can hold, keeps away from the rate where the
display starts repeating frames, and raises the cap again when there is room. Measured on the test game with a load that could not reach the
138 FPS cap (one 12 s run each): frametime SD 1.06 ms without, 0.23 ms with; average 92 vs. 83 FPS. It cannot remove
flicker in loading screens and menus.

## Install

1. Unzip `Cadence` anywhere, for example `C:\Tools\Cadence`. There is no installer, service or
   driver, and no admin rights are needed.
2. Run `cadence.exe`.

Requirements: Windows 10 1803+ or Windows 11, x64. 32-bit games are supported through
`cadence32.dll` + `cadence-inject32.exe`, which ship in the same folder.

## Use

1. Start the game, then pick it at the top of the window. The list shows every running program; *Browse for a game*
   adds one that is not running.
2. Choose a suggested frame rate or type your own, and press **Start**. Changes apply live.
3. **Auto** makes Cadence limit the game whenever it runs (3 s after it starts, so it can initialise).
4. **Stop** makes Cadence a pass-through. **Record** (Advanced) saves per-frame data plus a summary.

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

- **Anti-cheat:** Cadence never loads into a game while its anti-cheat (EAC, BattlEye, Vanguard, …) is running, and
  there is no override. A game that only has it installed, such as GTA V in story mode with BattlEye off, works after
  you confirm once that you play it in single player. Never go online with Cadence active.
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
powershell -ExecutionPolicy Bypass -File tests\package.ps1 -Package <unzipped release> -Part start   # the packaged app
```

Every change is also built and tested on clean Windows Server 2022 and 2025 machines by GitHub
([workflow](.github/workflows/test.yml)): app start, all limiter types in 64- and 32-bit games, crashes and restarts, the
anti-cheat rule, and a five-minute run that looks for leaks. Those machines have no graphics card or real monitor, so
smoothness, VRR, Reflex and frame generation can only be judged on a real PC.

The tester zip contains both apps, the DLLs, `TESTERS.md` (install, SmartScreen/antivirus notes,
what to report) and `THIRD-PARTY-NOTICES.txt` (licenses of Dear ImGui, Inter and NVAPI, required when
redistributing). It leaves out the benchmark tools.

Layout: `src/core` (platform-independent engine), `src/win` (Windows layer), `src/hook` (in-game
DLL), `src/app2` (app), `src/app` (classic app), `src/cli`, `src/probe`, `src/rtssctl`, `tests`. Design rationale:
[docs/DESIGN.md](docs/DESIGN.md). Limitations: [docs/LIMITATIONS.md](docs/LIMITATIONS.md).

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| "BattlEye is running…" (or another anti-cheat) | Start the game with it turned off. GTA V: `-nobattleye` in the launch options, or the switch in the Rockstar launcher. Online: use the game's or the driver's limiter. |
| "cannot open the process" / "CreateRemoteThread failed" | The game runs elevated. Run Cadence elevated too, or not the game. |
| "No DXGI Present seen" | Vulkan/OpenGL/D3D9 game; not supported. |
| FPS lower than the cap, many "missed deadlines" | The game can't reach the cap (CPU/GPU-bound). Lower the cap. |
| "VRR not used" | The game runs without VRR. Try fullscreen or borderless, or allow G-SYNC for windowed games in the NVIDIA app. |
| Refresh-aligned shows "unstable" | VRR is active. Use *VRR optimized*, or disable VRR for that game. |
| Display line jumps between 0 and high values | VRR is on. Windows reports display times on a fixed refresh grid, so this line is not usable then. |
| Display column shows "-" | Windows gives no frame statistics for this swap chain (common when windowed). Use the benchmark for display timing. |
| Stutter with frame generation | Pick the limiter type *Frame generation*, and keep Reflex on in the game. |
| Two limiters active | Disable in-game caps, RTSS and framepacer for that game. |

## License

Cadence is released under the [MIT License](LICENSE). It includes third-party work under its own licenses: see
[THIRD-PARTY-NOTICES.txt](release/THIRD-PARTY-NOTICES.txt).

The program files are not code-signed, so Windows SmartScreen may warn when you first start a downloaded copy.

Cadence is an independent project, not affiliated with or endorsed by NVIDIA, Valve or the makers of RTSS and framepacer.
