# Cadence 2.0.2 - tester guide

Thanks for testing! Cadence is a frame limiter for Windows that focuses on **even frame pacing**
(consistent frametimes) rather than maximum FPS, like RTSS or framepacer. This is a test build.

**New in 2.0.2:**
- **Fixed: the window not responding to clicks.**
  - Attaching to a game no longer freezes the window. While Cadence loads into the game you see
    "Attaching to …" and the window stays usable.
  - If an older Cadence 2 is still running, often hidden in the system tray, 2.0.2 now asks to
    close it and start itself. Before, the new version silently did nothing and you were left
    with the old one.
- **The game list shows every running program.** That includes minimised/alt-tabbed games, with a
  search box at the top. Type part of the game's name or window title.
- **No double limiting.** If two Cadence copies or versions try to attach to the same game, the
  second one reuses the first instead of stacking a second limiter.
- The diagnostic log now also keeps the previous session (`cadence2.prev.log`), so restarting
  after a problem doesn't erase it.

## Requirements

- Windows 10 (version 1803 or newer) or Windows 11, 64-bit
- Games that use **DirectX 10, 11 or 12**. Vulkan, OpenGL and DirectX 9 games are not supported yet.
- Any GPU (NVIDIA, AMD, Intel)

## Install

1. Before extracting, right-click the zip → **Properties** → tick **Unblock** → OK.
2. Extract the folder anywhere, e.g. `C:\Tools\Cadence`. There is no installer, and nothing else
   to install.
3. Run **`cadence2.exe`**.

**"Windows protected your PC" (SmartScreen):** the program is not code-signed, so Windows warns
on first launch. Click **More info → Run anyway**.

**Antivirus:** Cadence works by loading a small DLL into the game (the same technique RTSS and
overlays use). Some antivirus products flag that pattern. If `cadence64.dll`, `cadence32.dll` or
`cadence-inject32.exe` gets quarantined, add an exception for the Cadence folder, and please tell
me which antivirus did it.

## ⚠️ Anti-cheat

**Only use Cadence in single-player / offline games.** Cadence refuses to load into games it
recognises as protected (Easy Anti-Cheat, BattlEye, Vanguard, FACEIT, VAC trusted mode, …), but
don't rely on that check for online games.

## Quick start

1. Start your game (or skip to step 2 and let Cadence wait for it).
2. In Cadence 2, click **Limiting: ▾** and pick the game. You can type part of its name in the
   search box, or use *Browse for a game* if it isn't running yet.
   - **Game not in the list?** Open a command prompt in the Cadence folder and run
     `cadencectl ps`. It prints exactly what Cadence sees; send that output along.
3. Type an FPS in the box (**0 = uncapped**) and press **Apply** or Enter.
   - **Game running:** the cap applies immediately.
   - **Game not running:** Cadence remembers it and applies the cap automatically the next time
     the game starts.
4. Turn off other frame limiters (in-game cap, RTSS, NVIDIA/AMD driver cap) for that game.

The graph shows:
- **Frametime** (green): flat = smooth.
- **Latency** (blue): how old each frame is when the game submits it.
- **Display** (orange, when Windows provides it).

**Details** shows FPS, 1% / 0.1% lows, percentiles and more. **☰** opens all settings.

Good starting points:
- **G-SYNC / FreeSync display:** Mode *VRR optimized*, *Predictive*. Driver V-Sync **on**, in-game
  V-Sync **off**.
- **Normal (fixed refresh) display:** Mode *Precision*, *Predictive*, at your refresh rate or half
  of it (e.g. 60 on 120 Hz).

`cadence.exe` is the older single-window interface (version 1) with the same features. Use one or
the other, not both at once.

## What to test, and what to send back

Things that help most:
- Does it attach and limit your games? Which ones fail (game name and DirectX version)?
- Does the game feel smoother than with your usual limiter (RTSS, framepacer, in-game cap)?
- Crashes, stutters, or anything odd in Cadence or the game.

To record data: open **Details** → **Record CSV**, play for about 30-60 seconds, then **Stop & save**.
That writes a `.csv` file and a `.summary.txt` file.

Please send:
1. **The recordings:** the `.csv` and `.summary.txt` files.
2. **Your system:** GPU, driver version, monitor model and refresh rate, G-SYNC/FreeSync on or off,
   V-Sync settings.
3. **What you tested:** game name, Cadence mode and FPS, and what you noticed.
4. **If something broke:** a screenshot of the Cadence window.

## If something doesn't work

Please send **`%APPDATA%\Cadence\cadence2.log` and `cadence2.prev.log`**. Paste
`%APPDATA%\Cadence` into the Explorer address bar to find them. If you already restarted Cadence 2,
the problem session is in `cadence2.prev.log`. The log records:
- your display and scaling setup;
- whether Cadence 2 is drawing its window;
- whether mouse clicks reach it.

It contains no personal data beyond your monitor/GPU names.

Also mention:
1. Which app: `cadence2.exe` or `cadence.exe`, and whether the other one works.
2. Your Windows display scaling (Settings → Display → Scale), and how many monitors you have.
3. Whether buttons light up when you hover over them.

## Uninstall

1. Under **☰ → App**, turn off *Start with Windows* (if you turned it on).
2. Exit Cadence: right-click its tray icon → **Exit**.
3. Delete the Cadence folder, plus `%APPDATA%\Cadence` (your profiles and settings).

Cadence does not change game files, drivers or global Windows settings.

## Known limitations

- **DirectX 10/11/12 only.**
- **Frame generation (DLSS-G / FSR 3):** the cap applies to the generated output frames.
- **Elevated games:** a game started "as administrator" needs Cadence started as administrator
  too.
- **Refresh-aligned mode** is experimental and only useful with G-SYNC/FreeSync off.
- More detail: `docs\LIMITATIONS.md` and `docs\MODES.md`.
