# Sanguina on Windows

How the Windows x86-64 version is built, why, and what is missing. Memory first, then energy, then
size: the reason to exist here is to be lighter than frame-rust, which is already light.

## Rules

- **macOS pays nothing.** No Windows code, text, table or asset is in the macOS binaries or in its
  bundle, and nothing of Objective-C is in the Windows ones, which only carry the Metal source of our own
  shaders (some 25 KB), as shared code hands it on. The `macos unchanged` job builds both sides and fails
  if one byte differs (`scripts/macos_unchanged.sh`).
- **One application, two hosts.** Blood code is shared. What touches the system is C behind the same
  `extern service` of each package, chosen by the `macos` and `windows` links in `package.blood`.
  Blood code that differs is in packages of its own (`ventanas*`), reached through `if std.os.target() is .Windows`,
  which the compiler resolves before it emits anything.
- **One executable per role, and nothing that Windows already has.** No runtime, no `libmpv`, no shader
  translator, no browser: Media Foundation, Direct3D, DirectWrite, WASAPI and WebView2 come with the
  system.
- **Libraries are loaded when they are used.** The process of the scripts is a second start of the same
  executable in a container without a desktop: it cannot start if the executable imports `user32.dll`
  or anything that needs it. So Direct3D, DirectWrite, the shader compiler and `user32` are opened by
  name, and a process that does not draw does not pay for them either.

## Design

| Part | Choice | Why | New code |
| --- | --- | --- | --- |
| Graphics | **Direct3D 11.1**, `grafica/gpu_win.c` | Its driver keeps less memory than Direct3D 12 or Vulkan: no heaps, descriptor pools or pipeline caches of ours. The scenes make a few hundred draws, so the lower CPU cost of 12 buys nothing. BC textures go to the GPU as they are | 1,150 lines of C |
| Shaders | `traductor` writes **HLSL 5.0** from the GLSL of the scene, FXC compiles it | FXC (`d3dcompiler_47.dll`) is part of Windows; DXC would be 20 MB more. It is only loaded during a load, and gives its memory back | 1,000 lines of Blood |
| Hand-written shaders | a second copy in HLSL, `grafica/hlsl/` | Translating our own MSL would be a second translator to keep | 600 lines of HLSL |
| Text | **DirectWrite** rasterizes, the layout stays ours | Same metrics from the font tables as on macOS, so a text has the same size in both | 200 lines of C |
| Scripts | **QuickJS-ng** in a second process, `guion/host_win.c` | See below | 400 lines of C |
| Desktop window | a child of `Progman` or `WorkerW`, below the icons | See below | about 900 lines of C |
| Video | **Media Foundation** decodes on the GPU once for all displays; its picture goes as it is into a swap chain that Windows composes | No copy to memory and no draw of ours. A shader only for high dynamic range, rotated files and large reductions. `libmpv` of frame-rust is 40 MB of its download | about 700 lines of C |
| Pages | **WebView2**, one environment for all the displays | Installed with Windows 11. One browser process instead of one per display | about 500 lines of C |
| Sound | **WASAPI** loopback of the default output, event-driven | No virtual device. Nothing runs while nobody asks for the spectrum | about 350 lines of C |
| Now playing | **SMTC** (`GlobalSystemMediaTransportControls`) | The system tells of changes; nothing is polled | about 400 lines of C |
| Application window | **WebView2** with the same page as macOS | The page is most of the application. Closed to the tray, its whole browser ends | about 700 lines of C |
| Tray, start with Windows | `Shell_NotifyIcon`, a `Run` value of the user | No service, no scheduled task | with the window |
| Updates | their own file, `update-windows.json`, signed as on macOS; the macOS one keeps its name and format | Each system only downloads its own | about 200 lines |
| Installer | per user, without an administrator, and a portable zip | Nothing outside of the folders and keys of the user | a script |
| Signing | unsigned at first: SmartScreen warns until a certificate signs it | A decision of the owner: Azure Trusted Signing needs an identity check and about 10 $ a month | none |

### Desktop window

`Progman` gets the undocumented message `0x052C`, which every wallpaper engine sends and which makes
Explorer split the desktop.

- **Before Windows 11 24H2** it creates a top-level `WorkerW` behind the one that has the icons. The
  wallpaper is its child.
- **Since 24H2** the icons (`SHELLDLL_DefView`) and one `WorkerW` are children of `Progman`, which has no
  bitmap of its own (`WS_EX_NOREDIRECTIONBITMAP`). The wallpaper is a child of `Progman` too, just below
  the icons and above that `WorkerW`, and also without a bitmap. Explorer can put its `WorkerW` above it,
  so its place is checked when Explorer says something changed.

Explorer can restart: then the windows are made again (`TaskbarCreated`). Displays that change send
`WM_DISPLAYCHANGE`.

### Scripts

The other candidate was the V8 of WebView2. It would cost a browser (4 to 6 processes, over 100 MB) for
any scene with a clock. QuickJS-ng is 1 MB in the executable, starts in 4 ms and takes less than 1 MB of
private memory. It has no JIT, so long calculations are slower than on macOS: 3,000 iterations with
nine vectors each take 14 ms. frame-rust uses QuickJS too.

The process has no rights at all:

- an **AppContainer** without capabilities: no files of the user, no network, no other processes;
- a **job** with one process, 512 MB, no clipboard, desktop or window handles, which ends with ours;
- no code generated at run time, no libraries from the network, no extension points.

The limits are the ones of macOS, and decided by the same Blood code: a loop is interrupted after 50 ms
of processor, and the process ends after 250 ms without a loop to interrupt or with 256 MB.

Windows wants a profile for the container the first time: a folder in `%LOCALAPPDATA%\Packages` and a
key of the user. The uninstaller deletes both.

### Energy

- A frame is paced by a fence and an event of Direct3D, never by asking again.
- A still scene draws one frame and stops. A covered, paused or locked desktop draws nothing.
- Shader compilation uses half of the cores and then ends its threads.

## Numbers to beat

Published by frame-rust for Windows 11 (Ryzen 9 8945H, Radeon 780M; 1920×1080 at 30 FPS, 2.x build):

| Scene | Working set | Private | GPU | Cold load |
| --- | ---: | ---: | ---: | ---: |
| In The Early Morning Forest (`1959836574`) | 18.3 MB | 145.2 MB | 3.8% | 261 ms |
| Cat with Headphones on Roof (`3477054430`) | 31.4 MB | 169.8 MB | | 314 ms |
| LoFi/Chill, Cozy Dreams (`2447397404`) | 36.7 MB | 242.0 MB | | 353 ms |
| Stray Feline (`3085606089`) | 44.9 MB | 226.0 MB | 13.8% | 527 ms |

| State | Published |
| --- | --- |
| Closed to the tray | 10.7 MB working set, 2.0 MB private, for the manager |
| Fullscreen or maximized application | 0% GPU |
| Download, version 3.2.0 | 43.9 MB installer, 53.7 MB portable |

Those working sets are read after `SetProcessWorkingSetSize` empties them, which moves pages out
without freeing them. So the figure that counts here is **private memory**, and working sets are
compared with the same call made in both.

How each is measured, both applications on the same PC, display, scene, size and rate, one after the
other, with nothing else running:

| Number | How |
| --- | --- |
| Private memory and working set | `PrivateUsage` and `WorkingSetSize` of `GetProcessMemoryInfo`, added over every process of the application, scripts and WebView2 included, 60 s after the first frame |
| GPU | `\GPU Engine(*)\Utilization Percentage` of those processes plus the difference in `dwm.exe`, average of 60 s |
| GPU memory | `\GPU Process Memory(*)\Dedicated Usage` and `Shared Usage` |
| CPU | `GetProcessTimes` over 60 s, as part of one core |
| Cold load | from the start of the process to its first presented frame, median of 5 |
| Size | of the download and of the installed folder |

## What is tested, and where

| | macOS | Windows, CI (WARP) |
| --- | ---: | ---: |
| `formatos` | 40 | 40 |
| `biblioteca` | 78 | 78 |
| `fuentes` | 56 | 56 |
| `simulacion` | 35 | 35 |
| `traductor` | 28 | 28 |
| `grafica` | 56 | 56 |
| `live2d` | 80 | 80 |
| `sonando` | 30 | 30 |
| `guion` | 53 | 53 |
| `escena` | 79 | 79 |

WARP is the Direct3D of Windows on the processor, so the machines of CI draw every test. Two tests end
at once on the other system: one that reads the pictures of macOS, and the sampling in
loops, which only HLSL limits.

## Missing on Windows

Each fails with a typed error, never in silence:

- a shader that skips the rest of a loop pass that has calls after it in its step, or in a `do…while`;
- wallpapers that are programs (`.exe`): they have a window of their own, and frame-rust puts it behind the icons;
- the lock screen, a feature of macOS.

Different, by design:

- a texture that a shader reads in a loop that cannot be unrolled uses its largest level: shader model 5
  has no gradients there;
- `compact` render targets are ordinary ones: Direct3D 11 has no lossless compression to ask for;
- after Windows resets the GPU, the process of the wallpaper starts again;
- dates and numbers in scripts follow the table of the preamble, as QuickJS has no `Intl`;
- `trailer`, the tool that records the video of the web page, is only for macOS.

## Only the PC of the user can answer

- Where Explorer puts its windows in that build of Windows, and whether the wallpaper keeps its place
  when icons, displays and Explorer change.
- Whether the driver shows videos in a hardware plane, and at which sizes.
- Every number of the tables: the machines of CI have no GPU.
- Whether text and blending look the same on a GPU of NVIDIA. The tests of `grafica` pass there with the
  tolerances of its BC decoder.
