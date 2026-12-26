# Windows: handover

For whoever goes on with the branch `windows`. The design and its reasons are in [WINDOWS.md](WINDOWS.md).

## Where each package meets Windows

| Package | Windows code | What it answers |
| --- | --- | --- |
| `biblioteca`, `fuentes` | in the package `ventanas_sistema` | Data folder, Steam's folders (from `STEAM_PATH`, which `gestor` fills from the registry), `curl.exe`, `tar.exe`, `certutil`, `rundll32` |
| `traductor` | in the package `ventanas_hlsl` | GLSL of Wallpaper Engine to HLSL |
| `grafica` | `gpu_win.c`, `font_win.c`, `video_win.c` | Direct3D 11.1, DirectWrite, the videos inside of a scene. `hlsl/` has the shaders of ours for every package |
| `escena`, `live2d`, `sonando` | none | They hand on their Metal source, and `own_shader` of `gpu_win.c` finds the HLSL that says the same by the names of its entry points: a change goes in both |
| `guion` | `host_win.c`, `quickjs_win.c`, `quickjs/` | Scripts in a second process of the same program, in an AppContainer |
| `audio` | `audio_win.c`, `ventanas` | WASAPI, media sessions, Media Foundation |
| `app` (`fondo`) | `host_win.c`, `image_win.c`, `video_win.c`, `shader_win.c`, `host_web_win.c`, `system_win.h`, `ventanas` | The window behind the icons and what is in it |
| `gestor` | `host_app_win.c`, `host_page_win.c`, `host_child_win.c`, `host_update_win.c`, `windows/` | Events, tray, hotkeys, dialogs, WebView2 window, child processes, updates; texts, icon, resources, installer. In Blood, the package `ventanas_gestor`: start with the session, the manifest and the downloads of an update, the ZIP of a wallpaper |

`fondo.exe` must not import `user32.dll` or anything that does, or the process of the scripts dies with 0xC0000142: its functions
are looked up by name (`system_win.h`). `gestor` has no scripts and imports what it likes.

## macOS stays the same

The rules, from experiments with fresh builds (delete `.blood` first; the incremental store changes the result):

- A new declaration (`fn`, `const`) in a package that macOS has moves LLVM's inlining, used or not. Windows declarations go in packages of their
  own whose names sort last (`ventanas`), and take and give plain data.
- Trap messages hold line numbers: a shared file keeps the lines of `main`, so a branch goes on the line of the next statement:
  `if std.os.target() is .Windows { ... }; <the line of main>`.
- `package.blood`, tests and empty files are free.

`scripts/macos_unchanged.sh [branch]` builds the last commit of `main` that this branch has and this tree at the same path, compares the two
applications byte for byte, and names the functions that differ. What works and what does not, each measured:

- `if W { return ... };` in front of the first statement of a function, or around a whole condition (`a || (if W { b } else { c })`), keeps the bytes
  more often than a branch inside of an argument. When no shape does, branch in the callers.
- What moves the inliner is a function that had one call and gets a second one, also inside of the branch that only Windows compiles, and generic
  code of the standard library for a type that had it (`BTreeMap<str, i64>` as an argument, `for` over a constant list). Branch on the argument
  and keep one call, compare texts with `match` or `||`, and build a value in the branch instead of calling the function that makes it.
- No service more in the `needs` of a shared function: `gestor` reads the registry in C and hands it over in environment variables
  (`STEAM_PATH`, `SANGUINA_STARTS_WITH_SESSION`), and writes it with `reg.exe`.
  An `extern service` of a `ventanas_*` package is the exception: `ventanas_gestor.CodePages` in four of them changed nothing.
- A module of the standard library that macOS does not use, also behind the branch: `std.compress.gzip`, which `ventanas_gestor/zip.blood` needs,
  gives other bytes to the manager of macOS, in the same size and with the same functions. The rest of that file changes nothing.
- The length of the path and of the output's name are in the signature of the file, so both builds need the same.

## On the PC

Everything is below one folder with the sources, Blood, LLVM, caches, the scenes, and `probe\` with what is tried. Nothing else of the machine
is touched, and what changes is written down in the list kept outside of the repository. Nothing that shows the user's desktop is kept.

- Build: `blood build fondo.main --release -o ..\probe\fondo.exe` with the environment of Visual Studio and `BLOOD_CC` set.
- Tests: `blood test <package>`. `GRAFICA_WARP=1` draws on the processor.
- A session over SSH has no desktop. A visible run goes through a scheduled task: `schtasks /create /tn <name> /tr <command> /sc once /st 00:00 /it
  /ru <user> /f`, `/run`, wait for a file, `/delete`. A program that is started hidden never shows its first window (`STARTUPINFO`).
- Captures of the window include the icons of the desktop for everything but pictures: read colours by number and delete them.

## Looking at the screen

A window can be there, and every call succeed, with nothing on the screen: in 1.1.1 still pictures were like that on Windows 11 24H2. So
`scripts/windows/screen.ps1` plays a wallpaper of each kind with the packaged `fondo.exe`, reads the pixels of the desktop before, while
it plays, on a pause that gives back its memory and after it, and says what it saw. CI runs it on Windows Server 2025, whose desktop is
the one of 24H2, and on 2022, which has the one before; `scripts/screen_macos.py` does the same on macOS 26 for each release. The
wallpapers are flat colors of ours in `scripts/wallpapers`. Those machines have no graphics card, so videos go there through the processor
and the drawn way: a card is not tried.

## Measuring

`scripts/windows/measure.ps1` alternates both programs and writes a CSV; its head explains the columns. Traps:

- frame-rust draws on one display unless it gets `--all-displays`: compare the last column first.
- It empties its working set by itself, so only private commit and private working set can be compared. Ours does not do that any more.
- CPU time comes in ticks of 15.6 ms: use the cycles. The clock of the GPU goes down when there is little to do, so its percentages need medians.
- `playing` on stderr is not the first frame: the script waits until our window is visible, and for the `--ready-event` of frame-rust.
- Files and not arguments carry options through SSH and the task: quotes and `|` do not arrive.
- Deleting the task does not end what it started. Look for processes of an interrupted round before the next one.
- `bench\busy` exists while a round runs and `bench\building` while somebody builds: each waits for the other.
- `-c:v` without quotes in a PowerShell function loses its `v`.

## Videos

`app/video_win.c` reads the file with `IMFSourceReader` in one thread and shows each picture at its time. Two ways to the screen:

- **Plain**, for what has eight bits and the usual colors: the picture goes as it is (NV12) into one swap chain for all displays, and Windows
  gives it color and size. It only shrinks to the half, because Windows looks at two points for each one.
- **Drawn**, for high dynamic range, ten bits, files that lie on their side, full range and larger reductions: a shader draws one picture for each
  display of another shape, at its size.

Both gave the same colors point by point for BT.709 and BT.601. Sound is a media engine of its own, opened when the volume is above zero.
`play` asks `Host.video` first for a WebM, and takes the page when Windows cannot decode it.

- `MF_LOW_LATENCY` saves 26 MB at 1080p and 84 MB at 4K, and no thread of the driver saves 20 % of the processor. No picture came out of order.
- A decoder can take NV12 for a file of ten bits and fail at the first picture: then it is asked for P010.
- The textures of the VP9 decoder cannot be read by shaders, so the drawn way copies them first.

## The GPU counters of Windows

The share of the 3D engine that Windows gives by process misses work that arrives in one piece after a rest: one millisecond at 210 MHz, by time
stamps, showed as 0.08 %. Take the clock multiplied by the time that it was busy, and the energy, both of the driver (`measure.ps1` has them), and
use the counter only to compare with the Task Manager. All displays are presented together at the end of a frame, so that the GPU wakes once.

## Not tried

- The sound of a video through loudspeakers, how well it stays with the picture, and the gap when it starts again: the PC had to be silent.
- Whether an animated WebP or APNG looks right: both start without a failure, nobody compared their frames with others.
- WMV, ASF, AVI and MPEG go to Media Foundation, and no file of those was opened.
- A real display that is unplugged, a computer that sleeps and a real new Explorer: only their messages were sent.
- A video that Windows cannot decode and that ends in the page.
- Other graphics cards. The plain way needs swap chains in NV12: without them the drawn one is used, and that was only seen by forcing it.

## Next

- A scene keeps the memory of the most displays that it had until the next change or pause (302 MB instead of 165 MB in one of them).
- Drawing a scene for the second display at its own size would save most of its cost, but the picture is not the same: a decision of the owner.
- The page costs what it costs in frame-rust: both are WebView2 with the same page. Its options and its kind of window change nothing.
- `.exe` wallpapers fail with a typed error that says so. The lock screen is a feature of macOS.
- `FONDO_DIVIDIR=1` lets messages add and take displays (`WM_USER + 1` and `+ 2`): `scripts/windows/messages.c` sends those and the ones of the system.

## `gestor`

- It is installed in `%LOCALAPPDATA%\Programs\Sanguina`. There is no program to uninstall it: the list of programs starts `sanguina.exe
  --desinstalar` (`host_remove_win.c`), or `--desinstalar-callado`, which asks nothing and keeps the wallpapers.
- An update changes the files one by one, because Windows renames a program that runs but not its folder. A marker beside them says that it goes
  on, `sanguina.exe` is the last and takes its place in one step, and the next start undoes a change that did not get there
  (`host_update_win.c`). `scripts/windows/try-swap.c` ends it at every step, and the repair too; CI runs it.
- The updater downloads `Sanguina-<version>-windows-x86_64.zip`, which `update-windows.json` describes: like the one of macOS, with `minimum_windows`
  (`MINIMUM` in `ventanas_gestor/update.blood`, which the scripts read too). `scripts/package-windows.ps1` makes and signs it.
- Data is in `%LOCALAPPDATA%\Sanguina`, and in another folder with `--raiz`. Such a run keeps its hands off everything else: no hotkeys, and
  starting with the session is only written in its own folder.
- A page of the interface for tests: start it with `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9333` and drive it from outside with
  the protocol of the browser's tools, also through SSH. That is how every screen was looked at.
- A `.zip` wallpaper is unpacked by `ventanas_gestor/zip.blood`: `tar.exe` (bsdtar 3.8.9) ends with 0xC0000005 at names in UTF-8 that its code page
  does not have, and no option of it reads GBK. A `.7z` still goes through `tar.exe`.
- A text that only Windows has is a key `phrase.windows.*` in `windows/i18n`; any other key there takes the place of one of macOS.
- The window is painted by the processor, and its lists are layers of their own (`windows.css`): without that a scroll paints everything again.
- `WEBVIEW2_BROWSER_EXECUTABLE_FOLDER` names another WebView2, or none, to see the message.
- The page is the one of macOS: `empaquetar.ps1` puts the texts of `windows/i18n` over its own, hides what Windows has not (`windows.css`) and changes the
  keys and the command for yt-dlp. It stops when a text that it changes is no longer there.
- Not there: the lock screen (a feature of macOS); a signature of the programs, so SmartScreen warns; Windows on ARM.
