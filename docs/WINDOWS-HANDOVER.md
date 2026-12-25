# Windows: handover

For whoever goes on with the branch `windows`. The design and its reasons are in [WINDOWS.md](WINDOWS.md).

## Where each package meets Windows

| Package | Windows code | What it answers |
| --- | --- | --- |
| `biblioteca`, `fuentes` | in the package `ventanas_sistema` | Data folder, Steam's folders (from `STEAM_PATH`, which `gestor` fills from the registry), `curl.exe`, `tar.exe`, `certutil`, `rundll32` |
| `traductor` | in the package `ventanas_hlsl` | GLSL of Wallpaper Engine to HLSL |
| `grafica` | `gpu_win.c`, `font_win.c`, `video_win.c` | Direct3D 11.1, DirectWrite; videos inside a scene fail with a typed error |
| `escena`, `live2d`, `sonando` | in the package `ventanas` | Their shaders in HLSL |
| `guion` | `host_win.c`, `quickjs_win.c`, `quickjs/` | Scripts in a second process of the same program, in an AppContainer |
| `audio` | `audio_win.c`, `ventanas` | WASAPI, media sessions, Media Foundation |
| `app` (`fondo`) | `host_win.c`, `image_win.c`, `video_win.c`, `host_web_win.c`, `system_win.h`, `ventanas` | The window behind the icons and what is in it |
| `gestor` | `host_app_win.c`, `host_page_win.c`, `host_child_win.c`, `host_update_win.c`, `windows/` | Events, tray, hotkeys, dialogs, WebView2 window, child processes, updates; texts, icon, resources, installer. In Blood, the package `ventanas_gestor`: start with the session, the manifest and the downloads of an update |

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
- No service more in the `needs` of a shared function: `gestor` reads the registry in C and hands it over in environment variables
  (`STEAM_PATH`, `SANGUINA_STARTS_WITH_SESSION`), and writes it with `reg.exe`.
- The length of the path and of the output's name are in the signature of the file, so both builds need the same.

## On the PC

Everything is below one folder with the sources, Blood, LLVM, caches, the scenes, and `probe\` with what is tried. Nothing else of the machine
is touched, and what changes is written down in the list kept outside of the repository. Nothing that shows the user's desktop is kept.

- Build: `blood build fondo.main --release -o ..\probe\fondo.exe` with the environment of Visual Studio and `BLOOD_CC` set.
- Tests: `blood test <package>`. `GRAFICA_WARP=1` draws on the processor.
- A session over SSH has no desktop. A visible run goes through a scheduled task: `schtasks /create /tn <name> /tr <command> /sc once /st 00:00 /it
  /ru <user> /f`, `/run`, wait for a file, `/delete`. A program that is started hidden never shows its first window (`STARTUPINFO`).
- Captures of the window include the icons of the desktop for everything but pictures: read colours by number and delete them.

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

## Unfinished in `app`

- WebM and MKV play in the media engine; when it cannot, in a page. The page has been fixed and not seen since.
- Next for speed: fewer passes in scenes, NV12 for videos after a comparison of colours, and why a page costs more of the 3D engine than in
  frame-rust. A branch on an environment variable in the C files and `-vary` of the measuring script compare variants in minutes.
- One run in twenty of a 1080p video had 450 MB of private commit instead of 126 MB. Not explained.
- WGSL wallpapers, animated WebP and APNG, and `.exe` wallpapers fail with a typed error. The lock screen is a feature of macOS.
- Numbers against frame-rust: see `BENCHMARKS-WINDOWS.md` once it is there.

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
- The window is painted by the processor, and its lists are layers of their own (`windows.css`): without that a scroll paints everything again.
- `WEBVIEW2_BROWSER_EXECUTABLE_FOLDER` names another WebView2, or none, to see the message.
- The page is the one of macOS: `empaquetar.ps1` puts the texts of `windows/i18n` over its own, hides what Windows has not (`windows.css`) and changes the
  keys and the command for yt-dlp. It stops when a text that it changes is no longer there.
- Not there: the lock screen (a feature of macOS); a signature of the programs, so SmartScreen warns; Windows on ARM.
