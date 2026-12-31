# Cadence 3.3.2 - tester guide

Thanks for testing! Cadence is a frame limiter for Windows that focuses on **even frame pacing**
(consistent frametimes) rather than maximum FPS, like RTSS or framepacer. This is a test build.

**New in 3.3.2** (fixes only, found by a code review and tests on other Windows versions):
- **Safer around anti-cheat:** also finds it when it sits further up in the game's folder, and when a game ships two kinds.
- **Survives a graphics driver update or crash** while it is open. Before, the window stayed dead until you ended it.
- **Remote and virtual displays** that report 1 Hz no longer lead to a 1 FPS limit.
- **Your games are safe** if `profiles.ini` is locked while Cadence starts. The previous file is also kept as `profiles.ini.bak`.
- **Restarting a game while Cadence is in the tray** works properly, and recordings keep all their frames there.
- Names in Cyrillic, Greek, Chinese, Japanese, Korean and more are shown instead of "???".
- Works when Cadence runs as administrator and the game does not. The window always fits the screen.
- In games: the limiter finds its way back to the main window, and Cadence no longer gets in the way when a game rebuilds
  its graphics device.

**New in 3.3.1:**
- First public version. Cadence is now open source under the MIT license: https://github.com/LERENNA/Cadence.
  The program works the same as 3.3.0.

**New in 3.3.0:**
- **Overlay and mini window.** The window-in-a-corner button at the top shows FPS, 1% and 0.1% lows, frame time and
  VRR while you play: as an overlay in a corner of the game, or as a small window you can drag anywhere.
  **Ctrl+Alt+O** shows or hides it. Works with borderless and normal fullscreen; old "exclusive" fullscreen may cover it.
- **Less flicker** returns to the full frame rate within seconds after a loading screen.

**New in 3.2.0:**
- **Limiter types**, under the suggested frame rates: *VRR optimized*, *Reflex*, *Frame generation*, *Precision*,
  *Refresh-aligned* and *Uncapped*. Use *Frame generation* whenever DLSS or FSR frame generation is on in the game.

**New in 3.1.0:**
- **New look:** a compact 16:9 window made of glass, in light and dark. The sun/moon button switches; *Settings →
  App → Appearance* can follow Windows. The blurred desktop needs Windows 11 with *Transparency effects* on;
  elsewhere the window is solid.
- **New logo**, and a simpler frame-time graph: a flat line is good. Green means limited, grey means not.
- In the simple view, *Less flicker* is "Reduce VRR flicker" and *Auto* is "Limit automatically".

**New in 3.0.1:**
- **Single-player games that ship with anti-cheat now work**, for example GTA V story mode, as long as the
  anti-cheat is not running. Cadence asks once per game.

**New in 3.0.0:**
- **New design with two views.** *Simple* (default): game, frame rate, Start. *Advanced*: all graphs,
  statistics and options. Switch at the top of the window.
- **Suggested frame rates for your display.** Cadence reads the refresh rate and VRR range. The first
  suggestion, with the green dot, is the recommended one. Click the big number to type your own, for
  example 59.94.
- **VRR light.** Shows whether G-SYNC is really on in your game (NVIDIA only for now).
- **Reduce VRR flicker.** Keeps the frame rate at a level the game can hold.
- **The program is now `cadence.exe`.** Your games and settings from 2.x are kept. If an older Cadence is
  still running, the new one asks to close it.

## Requirements

- Windows 10 (version 1803 or newer) or Windows 11, 64-bit
- Games that use **DirectX 10, 11 or 12**. Vulkan, OpenGL and DirectX 9 games are not supported yet.
- Any GPU (NVIDIA, AMD, Intel)

## Install

1. Before extracting, right-click the zip → **Properties** → tick **Unblock** → OK.
2. Extract the folder anywhere, e.g. `C:\Tools\Cadence`. There is no installer, and nothing else
   to install.
3. Run **`cadence.exe`**.

**"Windows protected your PC" (SmartScreen):** the program is not code-signed, so Windows warns
on first launch. Click **More info → Run anyway**.

**Antivirus:** Cadence works by loading a small DLL into the game (the same technique RTSS and
overlays use). Some antivirus products flag that pattern. If `cadence64.dll`, `cadence32.dll` or
`cadence-inject32.exe` gets quarantined, add an exception for the Cadence folder, and please tell
me which antivirus did it.

## ⚠️ Anti-cheat

**Only use Cadence in single-player / offline games.** It refuses to load while anti-cheat is running. To use
it in a story mode, start the game with the anti-cheat turned off:
- **GTA V:** add `-nobattleye` to the launch options (Steam/Epic), or switch BattlEye off in the Rockstar launcher.

Never go online while Cadence is active, you could be banned. Close the game first, and turn the anti-cheat back on
for online play.

## Quick start

1. Start your game.
2. In Cadence, click **Choose a game** and pick it. You can type part of its name.
   - **Not in the list?** Open a command prompt in the Cadence folder and run `cadencectl ps`. It prints
     exactly what Cadence sees; send that output along.
3. Pick a frame rate and press **Start**.
4. Turn on **Auto** if Cadence should do this every time the game runs.
5. Turn off other frame limiters (in-game cap, RTSS, NVIDIA/AMD driver cap) for that game.

With G-SYNC / FreeSync: driver V-Sync **on**, in-game V-Sync **off**.

`cadence-classic.exe` is the old version 1 window. Use one or the other, not both at once.

## What to test, and what to send back

Things that help most:
- Does it attach and limit your games? Which ones fail (game name and DirectX version)?
- Does the game feel smoother than with your usual limiter (RTSS, framepacer, in-game cap)?
- With frame generation on: is *Frame generation* smoother than *VRR optimized*? Does Cadence show the right multiplier?
- With *Reflex*: does aiming feel more direct in heavy scenes?
- Is the overlay visible in your game, and does the game feel the same with it on?
- Does the VRR light match what your monitor shows (its own FPS / refresh counter)?
- On an OLED: is there less flicker with *Less flicker* on?
- Crashes, stutters, or anything odd in Cadence or the game.

To record data: switch to **Advanced**, press **Record**, play for about 30-60 seconds, then press **Save**.
That writes a `.csv` file and a `.summary.txt` file.

Please send:
1. **The recordings:** the `.csv` and `.summary.txt` files.
2. **Your system:** GPU, driver version, monitor model and refresh rate, G-SYNC/FreeSync on or off,
   V-Sync settings.
3. **What you tested:** game name, Cadence mode and FPS, and what you noticed.
4. **If something broke:** a screenshot of the Cadence window.

## If something doesn't work

Please send **`%APPDATA%\Cadence\cadence.log` and `cadence.prev.log`**. Paste
`%APPDATA%\Cadence` into the Explorer address bar to find them. If you already restarted Cadence,
the problem session is in `cadence.prev.log`. The log records:
- your display and scaling setup;
- whether Cadence is drawing its window;
- whether mouse clicks reach it.

It contains no personal data beyond your monitor/GPU names.

Also mention:
1. Which view you were in (Simple or Advanced).
2. Your Windows display scaling (Settings → Display → Scale), and how many monitors you have.
3. Whether buttons light up when you hover over them.

## Uninstall

1. Under **Settings → App**, turn off *Start with Windows* (if you turned it on).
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
