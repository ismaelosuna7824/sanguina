# Windows: handover

For whoever goes on with the branch `windows`. The design and its reasons are in [WINDOWS.md](WINDOWS.md).

## Where each package meets Windows

| Package | Windows code | What it answers |
| --- | --- | --- |
| `biblioteca` | `windows.blood` | Data folder, registry, Steam's folders. `steam_clients()` has to be added to `STEAM_PATH` by the entry points: `gestor` does not do it yet |
| `fuentes` | `windows.blood`, constants for tools | `curl.exe`, `tar.exe`, `certutil`, `rundll32` |
| `traductor` | `hlsl.blood`, `hlsl_runtime.blood` | GLSL of Wallpaper Engine to HLSL |
| `grafica` | `gpu_win.c`, `font_win.c`, `video_win.c`, `windows.blood` | Direct3D 11.1, DirectWrite; videos inside a scene fail with a typed error |
| `escena`, `live2d`, `sonando` | `windows.blood` | Their shaders in HLSL |
| `guion` | `host_win.c`, `quickjs_win.c`, `quickjs/` | Scripts in a second process of the same program, in an AppContainer |
| `audio` | `audio_win.c`, `windows.blood` | WASAPI, media sessions, Media Foundation |
| `app` (`fondo`) | `host_win.c`, `image_win.c`, `video_win.c`, `host_web_win.c`, `system_win.h`, `windows.blood` | The window behind the icons and what is in it |
| `gestor` | `host_app_win.c`, `host_page_win.c`, `host_child_win.c`, `host_update_win.c`, `windows/` | Events, tray, hotkeys, dialogs, WebView2 window, child processes, updates; texts, icon, resources, installer |

`fondo.exe` must not import `user32.dll` or anything that does, or the process of the scripts dies with 0xC0000142: its functions
are looked up by name (`system_win.h`). `gestor` has no scripts and imports what it likes.

## macOS stays the same

Measured with fresh builds (delete `.blood` first; the incremental store changes the result):

- No difference, to the byte: branches on `std.os.target() is .Windows`, edits inside a function, changes of `package.blood`, an
  empty new file, and Blood code in a **package of its own** that shared code calls from such a branch.
- About 50 functions and up to ±7 KB of LLVM's inlining: **any new declaration** (`fn`, `const`) in a package that macOS has, used
  or not. `@target` is only for foreign functions.

So Windows declarations belong in packages of their own that take and give plain data. That move is pending for `biblioteca/windows.blood`,
`fuentes/windows.blood`, the constants there, the HLSL files and `traductor/hlsl.blood`. Today `gestor` has 3.5 KB and `fondo` 7 KB more code
on macOS than `main`, all of it inlining, and `scripts/macos_unchanged.sh` still has its old limit of a page: tighten it after the move.

## On the PC

Everything is below one folder with the sources, Blood, LLVM, caches, the scenes, and `probe\` with what is tried. Nothing else of the machine
is touched, and what changes is written down in the list kept outside of the repository. Nothing that shows the user's desktop is kept.

- Build: `blood build fondo.main --release -o ..\probe\fondo.exe` with the environment of Visual Studio and `BLOOD_CC` set.
- Tests: `blood test <package>`. `gestor` as a whole never ends there: some test spins inside `blood` itself, whose own limit does not reach
  it. File by file it ends. `GRAFICA_WARP=1` draws on the processor.
- A session over SSH has no desktop. A visible run goes through a scheduled task: `schtasks /create /tn <name> /tr <command> /sc once /st 00:00 /it
  /ru <user> /f`, `/run`, wait for a file, `/delete`. A program that is started hidden never shows its first window (`STARTUPINFO`).
- Captures of the window include the icons of the desktop for everything but pictures: read colours by number and delete them.

## Measuring

`scripts/windows/measure.ps1` alternates both programs and writes a CSV; its head explains the columns. Traps:

- frame-rust draws on one display unless it gets `--all-displays`: compare the last column first.
- It empties its working set by itself, so only private commit and private working set can be compared. Ours does not do that any more.
- CPU time comes in ticks of 15.6 ms: use the cycles. The clock of the GPU goes down when there is little to do, so its percentages need medians.
- `playing` on stderr is not the first frame: the script waits until our window is visible, and for the `--ready-event` of frame-rust.
- `-c:v` without quotes in a PowerShell function loses its `v`.

## Unfinished in `app`

- WebM and MKV go to a page that never shows.
- WGSL wallpapers, animated WebP and APNG, and `.exe` wallpapers fail with a typed error. The lock screen is a feature of macOS.
- Numbers against frame-rust: see `BENCHMARKS-WINDOWS.md` once it is there.

## What `gestor` needs

- From `app`: the same `display_id` in both `host_win.c` and `host_app_win.c`. Commands go through stdin in lines, and its end quits.
- Works: window with the page and its messages, tray, single instance, children, `--comprobar`, `--salir`.
- Written and not tried: dialogs, dropped files, small pictures, hotkeys, updates, `empaquetar.ps1`, `windows/setup.iss`.
- Missing: starting with the session (typed error; `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`), YouTube import (typed error), the end of
  stdin as the sign to cancel a helper (`interrupted` in `task.blood` only knows signals, so a cancelled one is ended after three seconds),
  Windows' own field for the least version in `update-windows.json` (it is `minimum_macos` with a version of Windows now), the group in CI.
- Tests: `playlist`, `request`, `serve`, `supervisor`, `i18n` and `wire` pass. Of the rest, those with links need a privilege that Windows gives only to
  administrators and developers, those of updates expect a bundle of macOS, and `app_tests` has 15 failures that have not been looked at.
