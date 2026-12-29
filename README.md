[![BloodPkg](https://bloodpkg.org/badge/ismaelosuna7824/sanguina.svg)](https://bloodpkg.org/pkg/ismaelosuna7824/sanguina/)

<p align="center"><img src="docs/images/icon.png" width="112" alt="Sanguina icon"></p>

<h1 align="center">Sanguina</h1>

<p align="center">
  Live wallpapers for macOS and Windows, written in <a href="https://blood-lang.org/">Blood</a>.<br>
  Video, web pages, shaders, Live2D and Wallpaper Engine scenes, on half the memory of the app it was rewritten from.
</p>

<p align="center">
  <a href="https://github.com/ismaelosuna7824/sanguina/releases/latest"><b>Download</b></a> ·
  Benchmarks: <a href="docs/BENCHMARKS.md">macOS</a>, <a href="docs/BENCHMARKS-WINDOWS.md">Windows</a> ·
  <a href="#build-it">Build it</a>
</p>

<p align="center">
  <a href="https://github.com/ismaelosuna7824/sanguina/releases/download/v1.0.0/sanguina.mp4"><img src="docs/images/video.png" width="720" alt="Watch the 33 second video"></a><br>
  <sub>33 second video. It was rendered by a Blood program too: see <a href="trailer/">trailer/</a>.</sub>
</p>

Sanguina is a rewrite of [frame-rust](https://github.com/aliumutidiz/frame-rust) and its
[macOS fork](https://github.com/ExorTek/frame-rust-for-mac) in the Blood language. *Sanguine* is the art of drawing in red chalk.

| | |
|---|---|
| ![Installed wallpapers](docs/images/installed.png) | ![Finding a wallpaper](docs/images/discover.png) |

## Performance on macOS

Against the published build of frame-rust for Mac 3.2.0, on the same Mac with the same wallpapers. Lower is better.

| While playing | Memory, Sanguina | Memory, frame-rust | CPU, Sanguina | CPU, frame-rust | Energy, Sanguina | Energy, frame-rust |
|---|---:|---:|---:|---:|---:|---:|
| Picture | **33 MB** | 159 MB | 0.01 % | 0.02 % | 0.0 mW | 0.0 mW |
| GIF | **11 MB** | 334 MB | **3.5 %** | 8.0 % | **3.3 mW** | 7.0 mW |
| 4K video | **201 MB** | 713 MB | **5.8 %** | 23.4 % | **5.2 mW** | 16.4 mW |
| 720p video | **44 MB** | 305 MB | **5.6 %** | 16.7 % | **3.8 mW** | 13.2 mW |
| WebM | **147 MB** | 369 MB | **8.0 %** | 17.3 % | **7.3 mW** | 12.8 mW |
| Web page | 220 MB | 224 MB | 15.8 % | 15.0 % | 14.1 mW | 13.7 mW |
| Workshop scene 1959836574 | **232 MB** | 398 MB | **4.8 %** | 8.6 % | **3.2 mW** | 6.3 mW |
| Workshop scene 3477054430 | **375 MB** | 411 MB | **8.1 %** | 13.4 % | **5.5 mW** | 9.7 mW |
| Workshop scene 2447397404 | **270 MB** | 486 MB | **10.7 %** | 30.5 % | **9.8 mW** | 33.1 mW |
| Workshop scene 3085606089 | **408 MB** | 596 MB | **11.3 %** | 26.8 % | **10.4 mW** | 29.6 mW |
| Live2D model | **192 MB** | 289 MB | **4.7 %** | 8.5 % | **4.0 mW** | 7.2 mW |
| **Mean** | **194 MB** | 389 MB | **7.1 %** | 15.3 % | **6.1 mW** | 13.5 mW |

M4 Pro, macOS 27.2.1, one 3024×1964 display, 30 fps, muted. Medians of three to five alternated rounds, adding every helper
process. 100 % CPU is one core. Energy is what macOS charges to the processes, which as far as we know leaves the GPU out.

**Where it does not win**

- Web pages are a tie: both apps show them in the system's WebKit.
- GPU time is slightly higher in two scenes and in Live2D (for example 5.5 against 4.9 %).
- The processor wakes up more often in scenes with scripts (71 to 82 against 40 to 55 times a second) and in WebM.

**When you cannot see the desktop, it stops.** Once windows cover it, a 4K video falls from 5.8 % of a core to 0.2 %. A setting can
also give the memory back while paused: the scenes above drop from 231–408 MB to about 40 MB.

[All the tables and the method](docs/BENCHMARKS.md)

## Performance on Windows

Against frame-rust 3.2.0, on a Ryzen 7 5700X with an RTX 3080, covering two displays (3440×1440 and 1920×1080), 30 fps. Medians of
three alternated rounds with every helper process. Lower is better.

| While playing | Memory, Sanguina | Memory, frame-rust | CPU, Sanguina | CPU, frame-rust | Graphics card, Sanguina | Graphics card, frame-rust |
|---|---:|---:|---:|---:|---:|---:|
| Picture, 4K | **4 MB** | 310 MB | **0** | 9 | 44 W | 45 W |
| GIF | **62 MB** | 585 MB | **94** | 185 | 46 W | 47 W |
| Video, 1080p | **98 MB** | 303 MB | **65** | 260 | 48 W | 51 W |
| Video, 4K | **129 MB** | 756 MB | **61** | 312 | **53 W** | 97 W |
| WebM | **88 MB** | 226 MB | **55** | 215 | 48 W | 49 W |
| Web page | 242 MB | 237 MB | 267 | 305 | 49 W | 51 W |
| Live2D model | **68 MB** | 157 MB | **89** | 116 | 50 W | 51 W |
| Workshop scene 1959836574 | **106 MB** | 207 MB | **84** | 153 | 53 W | 54 W |
| Workshop scene 3477054430 | **151 MB** | 256 MB | **109** | 149 | 54 W | 56 W |
| Workshop scene 2447397404 | **164 MB** | 281 MB | **113** | 266 | 56 W | 61 W |
| Workshop scene 3085606089 | **225 MB** | 366 MB | **133** | 196 | **62 W** | 90 W |

Memory is private commit. CPU is in millions of cycles per second. The card takes about 37 W with no wallpaper at all.

**Where it does not win:** web pages are a tie, in the same WebView2. Videos, pages and Live2D show a higher share of the 3D engine,
although the card takes no more power. Next to the clock, without a wallpaper, the application commits 4.7 MB against 2.3 to 3.3.

## Storage

| | Sanguina 1.1.0 | frame-rust 3.2.0 |
|---|---:|---:|
| macOS, app on disk | **8.6 MB** | 43.9 MB |
| macOS, download (DMG) | **4.5 MB** | 23.0 MB |
| Windows, app on disk | **10.8 MB** | 125.4 MB |
| Windows, installer | **5.6 MB** | 43.9 MB |

## Features

- **Wallpapers:** MP4, MOV, WebM, GIF, pictures, web pages, WGSL shaders, Live2D models, a Now Playing wallpaper, and Wallpaper
  Engine scenes with their effects, particles, puppets, 3D models and scripts.
- **Find them in the app:** NASA, Wikimedia Commons, Wallhaven, MotionBGs, a small catalog of our own, and the Steam Workshop
  (it needs your Steam account and Wallpaper Engine).
- **Quiet by design:** pauses when the desktop is hidden, in Low Power Mode, when the screen is locked, or by app.
- **Displays:** one wallpaper on each, the same on all, or one across all of them.
- **Playlists**, own music, colour adjustments, shortcuts and a menu bar item.
- **Eight languages** (six of them new in 1.3.0): English, Spanish, German, French, Japanese, Brazilian Portuguese, Russian and
  Simplified Chinese. It starts in the one of your system. No native speaker has reviewed the six new ones yet: corrections are
  welcome, and each language is one file in [`gestor/assets/i18n`](gestor/assets/i18n).
- **Updates itself** from the releases of this repository. Every update is signed, and if a new version does not start, the one
  before comes back.
- **Private:** no account, no telemetry. Listening to the sound of the Mac, for wallpapers that react to music, is off until you
  turn it on.

![Settings](docs/images/settings.png)

## On the lock screen (experimental)

macOS lets no other app draw on the lock screen, but it plays its own aerial wallpapers there. **Settings > Display & Performance >
Lock screen** records a loop of about 15 seconds of the wallpaper on your main display and adds it to them. It is off by default.

- It is a loop: no sound and no interaction. Scenes, shaders, Live2D, videos and most pages move; Now Playing is not recorded.
- It is recorded once, when a wallpaper has stayed for half a minute, and not on battery unless you ask for it. The recordings take
  at most 500 MB, or the limit that you choose.
- macOS needs one aerial of its own as a model: choose any in **System Settings > Wallpaper** once and let it download.
- The loop also becomes the wallpaper of macOS, under the one that Sanguina draws. Turning the switch off removes it and brings back
  what you had. If you choose another wallpaper in the settings of macOS, yours stays and the switch goes off.
- **Turn it off before you delete Sanguina**: once the app is gone, nothing can clean up after it.

## Install on macOS

For Apple silicon, macOS 15 or later. It was tested by hand on macOS 27.2 only.

1. Download the DMG from the [latest release](https://github.com/ismaelosuna7824/sanguina/releases/latest) and drag **Sanguina** into
   **Applications**.
2. Open it. Sanguina is not notarized by Apple, so the first time macOS says that it was not opened. Click **Done**.
3. In **System Settings > Privacy & Security**, click **Open Anyway** next to the message about Sanguina.

Later versions arrive from inside the app: **Settings > About**.

## Install on Windows

For Windows 10 or 11, x86-64. It was tested on Windows 11 only.

1. Download the `-setup.exe` from the [latest release](https://github.com/ismaelosuna7824/sanguina/releases/latest). It installs for
   you alone and does not ask for an administrator.
2. It has no certificate, so SmartScreen may stop it the first time: **More info > Run anyway**.

It needs WebView2, which Windows 11 includes. The lock screen feature is only for macOS.

Wallpaper Engine scenes also need the shared files that come with Wallpaper Engine. Sanguina includes nothing from it.

## Known limits

- Tested with one real display; layouts for several were only checked by splitting one.
- H.264 inside MKV or AVI does not play, because macOS cannot open it.
- The memory figure in the app is hidden for web pages and WebM, because WebKit runs them in processes of its own.
- The lock screen relies on files of macOS that Apple does not document. An update of macOS can break it; it was tried on 27.2.1 only.
- Wallsflow stops automatic downloads, so its wallpapers may have to be downloaded in the browser.

## Build it

With [Blood](https://github.com/anomalyco/blood) 0.0.22 and the Xcode command line tools:

```sh
blood pkg fetch
blood check && blood test
scripts/package.sh 1.1.0   # out/release: the app as DMG and ZIP
```

| Folder | What it is |
|---|---|
| `app` | `fondo`, the player: displays, pause rules, video, pages, scenes |
| `gestor` | The application: library, downloads, settings, updates |
| `escena`, `simulacion`, `guion`, `traductor` | Wallpaper Engine scenes: renderer, particles and puppets, SceneScript, shaders to Metal |
| `live2d`, `sonando` | Live2D models and Now Playing |
| `grafica`, `audio` | The bridges to Metal and to the sound of macOS |
| `formatos`, `biblioteca`, `fuentes` | File formats, library and settings, download sources |
| `bloqueo` | The loop for the lock screen: its video format, and adding it to the aerials of macOS |
| `trailer` | The program that renders the video above |

The logic is in Blood. Objective-C and C are only the bridge to each system, and the folders `ventanas*` are only for Windows.

## License and credits

[GPL-3.0-only](LICENSE), like frame-rust, from which it derives. See [NOTICE](NOTICE).

- [frame-rust](https://github.com/aliumutidiz/frame-rust) by aliumutidiz, and
  [frame-rust for Mac](https://github.com/ExorTek/frame-rust-for-mac) by ExorTek.
- [Mocari](https://github.com/Eatgrapes/Mocari) by Eatgrapes, for Live2D.
- The look follows [blood-lang.org](https://blood-lang.org/). Sanguina is an independent project, not affiliated with Blood,
  Wallpaper Engine, Valve, Live2D or Apple.
- The pictures of the Sun are from NASA, which does not endorse this app.
