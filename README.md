<div align="center">
  <img src="https://capsule-render.vercel.app/api?type=waving&color=0:0d1117,55:1e1b4b,100:7c3aed&height=200&section=header&text=ramclean&fontSize=54&fontColor=ffffff&fontAlignY=40&desc=Windows%20memory%20trimmer%20%C2%B7%20C%2B%2B20%20%C2%B7%20Win32&descAlignY=62&descSize=16&animation=fadeIn" alt="ramclean banner" />
</div>

<div align="center">
  <img src="https://readme-typing-svg.demolab.com?font=Fira+Code&weight=600&size=20&pause=1000&color=A78BFA&center=true&vCenter=true&width=560&lines=Trim+working+sets.+Purge+standby.+Reset+the+cache.;C%2B%2B20+%C2%B7+Win32+%C2%B7+CLI+%2B+animated+GUI" alt="Typing animation" />
</div>

<div align="center">

![C++20](https://img.shields.io/badge/C%2B%2B20-7c3aed?style=for-the-badge&logo=cplusplus&logoColor=white&labelColor=0d1117)
![Win32](https://img.shields.io/badge/Win32-7c3aed?style=for-the-badge&logo=windows&logoColor=white&labelColor=0d1117)
![CMake](https://img.shields.io/badge/CMake-22d3ee?style=for-the-badge&logo=cmake&logoColor=0d1117&labelColor=0d1117)
![MinGW-w64](https://img.shields.io/badge/MinGW--w64-22d3ee?style=for-the-badge&labelColor=0d1117)
![Windows](https://img.shields.io/badge/Windows-22d3ee?style=for-the-badge&logo=windows11&logoColor=0d1117&labelColor=0d1117)

</div>

---

Windows memory trimmer in C++20, Win32 API only, static single-exe builds.

## Why I built this

Windows keeps cached pages and working sets around long after an app has finished with them, so the memory counter creeps toward full even when nothing heavy is running — and the built-in options don't give you a way to just ask for that memory back.

I built ramclean to do the three things that genuinely free memory on Windows — trim working sets, purge the standby list and reset the file cache — in one small native tool with no dependencies and no background service. It started as a CLI and grew a small animated desktop card, plus a **Trim Roblox** button for the client I most often want to trim without closing it.
Shared core in `memtrim.h`; two front ends:

- **`ramclean_ui.exe`** — borderless dark GUI (GDI+ custom drawn)
- **`ramclean.exe`** — CLI with flags

Both trim process working sets (`K32EmptyWorkingSet`), purge the standby list
(`NtSetSystemInformation(SystemMemoryListInformation, MemoryPurgeStandbyList)`),
and reset the system file cache (`SetSystemFileCacheSize(-1, -1, 0)`).

## Build

- `build.bat` — builds both exes with MinGW-w64 g++
- or `cmake -B build && cmake --build build`

## GUI

```
ramclean_ui.exe
```

- **Memory card** — live memory-in-use %, used / total GB, progress bar, refreshed every second.
- **Clean memory** — trims working sets, purges standby list, resets file cache; runs on a worker thread (UI stays responsive) and reports freed bytes and pass time.
- **Trim Roblox** — trims working sets of `RobloxPlayerBeta.exe` / `RobloxStudioBeta.exe` only. Dimmed when no Roblox client is open.
- **Automatic cleaning** — toggle (default off, remembered), threshold stepper 50–95% (default 80%), runs once per high-memory spell (again after usage drops 5 points below, or after 10 min, 60 s minimum between fires). Toggling on or editing the threshold re-arms with the 60 s minimum so a click at high load can't fire instantly. Auto-clean only trims apps.
- **Trim safety** — self, the current foreground process, and any process that was foreground within the last 3 s are skipped. A session-wide `Local\RamCleanTrim` mutex serialises trims across the CLI and GUI.
- Card footer — Roblox client count and last clean ("Not cleaned since start" / "Cleaned just now · freed 1.93 GB").
- Bottom row — elevation note (standard user vs administrator) and a transient status message for the last action.
- Drag the card by empty space to move; `Esc` or the × closes.
- **Minimize (−)** — top-right, left of ×. Collapses toward the taskbar (see Motion), then `ShowWindow(SW_MINIMIZE)` with `WS_MINIMIZEBOX` so the taskbar button stays live; click it (or Alt+Tab) to restore. Hover/press state clears and the animation pump parks itself while minimized, then resumes on restore. The memory card keeps refreshing in the background.

### Motion

The window is layered (`WS_EX_LAYERED` + `UpdateLayeredWindow`, 32bpp premultiplied ARGB drawn with GDI+ each frame).

- **Open** — 300 ms easeOutCubic: opacity 0→1, scale 0.94→1.0 (center anchored), 16 px slide into place. The memory percentage counts up from 0 and the bar fills as it arrives.
- **Close** — 190 ms easeInCubic: fade out, scale to 0.965, 8 px slide down, then destroy and exit. ×, `Esc` and `WM_CLOSE` all animate.
- **Minimize** — 280 ms easeInOutCubic, bottom-center anchored: fade to transparent, collapse to 74% size, slide down toward the taskbar edge by the window-to-taskbar gap (capped at 150 px DIP; 0 extra travel when the taskbar is hidden). The DWM shell transition is disabled per-window (`DWMWA_TRANSITIONS_FORCEDISABLED`) so this is the only motion; `SW_MINIMIZE` fires on the final fully transparent frame, making it invisible.
- **Restore** — 260 ms easeOutCubic, exact mirror: grows from 74% at the taskbar edge back to full size while fading in, replaying `WM_SIZE(SIZE_RESTORED)` whenever `SW_RESTORE` / taskbar click / Alt+Tab brings the window back.
- During minimize/restore, hover and clicks are ignored until the motion ends.
- **Hover fades** on every button/control (~55 ms in, ~90 ms out), **toggle knob** slides with color blend, **memory % and bar** glide to each new reading, **status note** fades in/out with a 3 px rise.
- **Smoothness** — the animation clock is QueryPerformanceCounter (`NowMs()`, sub-ms) instead of `GetTickCount64` (which only advances on the 15.6 ms system tick). While a window motion plays, frames are resampled on the CPU (`ResampleToFrame`, premultiplied bilinear) from a cached full-size GDI+ render instead of re-rendering GDI+ each tick: ~3 ms per frame versus ~20 ms, at ~66 fps (`timeBeginPeriod(1)` + 8 ms timer via `winmm`). Idle/micro-animation frames still do a full GDI+ paint for crisp text and mirror it into the cache for the next motion.
- Outer window corners are rounded with alpha-0 pixels so they stay click-through.
- **DPI change** — `WM_DPICHANGED` rescales fonts to the new monitor DPI and snaps to the suggested rect.

### Icon

- `ramclean.ico` — dark rounded tile with the white sparkle mark, 9 entries (16, 20, 24, 32, 40, 48, 64, 128, 256; DIB entries below 256, PNG at 256).
- `ramclean.rc` — embeds the icon as resource `1` plus VERSIONINFO; linked with `windres` by `build.bat` and automatically by CMake.
- `make_icon.ps1` — regenerates the `.ico` from code (no binary editor needed): `powershell -File make_icon.ps1`.
- The exe shows the icon in Explorer, the taskbar and alt-tab; the window loads DPI-sized big/small variants in `WM_CREATE` and on the window class.

Run elevated for full effect: without admin, working-set trim still works
(1.9 GB freed on test) while standby purge returns `NTSTATUS 0xC0000061`
(STATUS_PRIVILEGE_NOT_HELD) and file cache reset returns error 5 or 1314 —
the UI labels that as "Partial clean" with a "run as admin" hint.

## CLI

```
ramclean.exe                 # all three passes
--no-working-sets | --no-standby | --no-file-cache
--dry-run                    # report only, change nothing
--json                       # one machine-readable JSON object (implies --quiet)
--quiet | -q                 # summary only
--help | -h
```

Exit code 0 when every requested pass succeeded, 1 if any failed (or another
trim holds the gate), 2 on bad arguments. Working-set output includes
trimmed/skipped split into access-denied vs other failure and per-pass timing;
`--json` carries the same shape (`workingSets`, `standby`, `fileCache`, `ms`).

## Notes

- The app in front and ramclean itself are never trimmed by a full clean.
- "Freed" memory is not a speed boost: trimmed apps reload what they need.
- Only one GUI window can run at a time; settings live in `HKCU\Software\ramclean` with a `Version` DWORD (currently 2).
- Only one trim pass runs at a time across CLI and GUI (`Local\RamCleanTrim` mutex); a concurrent caller gets "another trim is already running".
- Working set trim skips PID 0/4, tries `PROCESS_QUERY_INFORMATION` then `PROCESS_QUERY_LIMITED_INFORMATION`, counts skipped handles instead of failing.
- PID enumeration grows the buffer until `EnumProcesses` returns a short count, capped at 65536 entries.
- Roblox matching is case-insensitive on the executable name via a Toolhelp32 snapshot.
- Reserved memory and pagefile are untouched; only resident/cached pages are released and fault back in on demand.

<div align="center">
  <img src="https://capsule-render.vercel.app/api?type=waving&color=0:7c3aed,45:1e1b4b,100:0d1117&height=120&section=footer" alt="Footer wave" />
</div>
