# Sanguina and frame-rust on Windows

Both cover two displays, 3440x1440 and 1920x1080. Lower is better everywhere.

## Where Sanguina does not win

| | | Sanguina | frame-rust 3.2.0 | |
| --- | --- | ---: | ---: | ---: |
| Page, 2D canvas | Private commit, MB | 242 | 237 | +2 % |
| Page, 2D canvas | Private working set, MB | 84 | 25 | +243 % |
| Page, 2D canvas | GPU 3D, % | 12.5 | 10.0 | +25 % |
| Live2D model | GPU 3D, % | 9.4 | 7.8 | +21 % |
| Video, all three | GPU 3D of the player, % | 1.1 to 1.8 | 0.4 to 1.4 | +0.4 to +0.8 points |
| Video, all three | GPU 3D of the desktop (`dwm.exe`), % | 5.5 to 7.7 | 0.5 to 4.7 | |
| Scene 3085606089 | GPU 3D, % | 25.4 | 26.0 | only 2 % less |
| Scene 1959836574 | GPU 3D, % | 9.7 | 11.3 | only 14 % less |

- **Page.** Both show the same page in WebView2 at 30 frames, in the same number of processes. The browser options of frame-rust, fewer
  options and a layered window were each tried, two rounds: none changes the cost. The working set is smaller there because frame-rust
  empties the one of the browser; the commit, which that does not change, is the same. The whole graphics card takes 48.8 W against
  50.6 W. This is a tie, and it cannot be more while both are the same browser.
- **The share of the 3D engine.** It is a share of the time at whatever clock the card runs, and the counter of Windows misses work that
  comes in one piece after a rest (a millisecond by time stamps showed as 0.08 %). In videos Windows gives the picture its colors and size, so the
  work is in the desktop. The power of the whole card counts everything and is not higher with Sanguina in any type: 48.0 W against 50.7 W
  at 1080p, and 53.3 W against 97.0 W at 4K.
- **Live2D model.** The same counter, with less power (49.7 W against 51.0 W) and less of everything else.
- **Scenes.** The effects are part of the scene, and both have to draw them. In scenes 3085606089 and 1959836574 hardly any effect
  seems to be shared by two displays, so both programs shade the same pixels.

## All

Sanguina / frame-rust, medians of three rounds.

| | Private commit, MB | Private working set, MB | GPU memory, MB | CPU, Mcycles/s | Switches/s | GPU 3D, % | GPU decoder, % | Graphics card, W | Processor, W | First frame, ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Picture, 4K PNG | 4 / 310 | 1 / 11 | 0 / 167 | 0 / 9 | 0 / 25 | 0.0 / 0.0 | 0 / 0 | 44 / 45 | 31 / 31 | 143 / 421 |
| GIF, 960x540 at 15 fps | 62 / 585 | 17 / 21 | 15 / 359 | 94 / 185 | 115 / 1345 | 0.9 / 5.7 | 0 / 0 | 46 / 47 | 32 / 33 | 211 / 398 |
| Video, 1080p H.264 | 98 / 303 | 42 / 124 | 54 / 317 | 65 / 260 | 668 / 1263 | 1.1 / 0.5 | 18 / 37 | 48 / 51 | 33 / 34 | 264 / 446 |
| Video, 4K H.264 | 129 / 756 | 68 / 454 | 179 / 972 | 61 / 312 | 564 / 1264 | 1.8 / 1.4 | 50 / 49 | 53 / 97 | 33 / 35 | 270 / 474 |
| WebM, 1080p VP9 | 88 / 226 | 38 / 80 | 65 / 250 | 55 / 215 | 461 / 1065 | 1.2 / 0.4 | 8 / 18 | 48 / 49 | 33 / 34 | 258 / 430 |
| Page, 2D canvas | 242 / 237 | 84 / 25 | 143 / 143 | 267 / 305 | 2160 / 2596 | 12.5 / 10.0 | 0 / 0 | 49 / 51 | 34 / 34 | 388 / 552 |
| Shader (`.wgsl`) | 56 / — | 11 / — | 25 / — | 34 / — | 106 / — | 6.9 / — | 0 / — | 48 / — | 33 / — | 359 / — |
| Live2D model | 68 / 157 | 17 / 26 | 72 / 146 | 89 / 116 | 310 / 491 | 9.4 / 7.8 | 0 / 0 | 50 / 51 | 33 / 34 | 207 / 323 |
| Now Playing, nothing playing | 63 / 181 | 15 / 22 | 62 / 138 | 2 / 4 | 103 / 127 | 0.0 / 0.0 | 0 / 0 | 45 / 45 | 31 / 31 | 436 / 781 |
| Scene 1959836574 | 106 / 207 | 16 / 23 | 112 / 188 | 84 / 153 | 311 / 493 | 9.7 / 11.3 | 0 / 0 | 53 / 54 | 34 / 35 | 265 / 414 |
| Scene 2447397404 | 164 / 281 | 22 / 78 | 143 / 204 | 113 / 266 | 396 / 636 | 14.8 / 22.7 | 0 / 0 | 56 / 61 | 34 / 35 | 270 / 498 |
| Scene 3085606089 | 225 / 366 | 28 / 61 | 216 / 297 | 133 / 196 | 405 / 515 | 25.4 / 26.0 | 0 / 0 | 62 / 90 | 34 / 34 | 382 / 1021 |
| Scene 3477054430 | 151 / 256 | 21 / 30 | 147 / 224 | 109 / 149 | 372 / 512 | 10.2 / 13.8 | 0 / 0 | 54 / 56 | 34 / 34 | 281 / 598 |

At rest, without any wallpaper, the card takes some 37 W and the processor 31 W. frame-rust 3.2.0 has no command to
start a shader. Both draw 30 frames a second, and videos at their own rate, without a lower resolution anywhere.

## Covered

A black window over each display, both programs with their pauses on, two rounds. Sanguina draws nothing, and that is also what it does when the
user pauses it, the session is locked or the displays sleep. frame-rust did not notice these windows, which cover a display without being the
application in front: this says what it does here, not that it never pauses.

| | CPU, Mcycles/s | Switches/s | GPU 3D, % | Graphics card, W | Processor, W |
| --- | ---: | ---: | ---: | ---: | ---: |
| GIF, 960x540 at 15 fps | 3 / 182 | 72 / 1308 | 0.0 / 4.8 | 36 / 46 | 31 / 32 |
| Video, 1080p H.264 | 3 / 120 | 52 / 698 | 0.0 / 0.3 | 35 / 46 | 31 / 33 |
| Page, 2D canvas | 8 / 184 | 22 / 1790 | 0.0 / 7.4 | 36 / 46 | 31 / 32 |
| Live2D model | 3 / 60 | 71 / 253 | 0.0 / 6.6 | 36 / 46 | 31 / 32 |
| Scene 2447397404 | 3 / 157 | 70 / 354 | 0.0 / 29.2 | 35 / 49 | 32 / 32 |

## Also tried

- **59 minutes of scene 2447397404** on both displays, looked at once a minute: the private commit stayed between 158.8 and 159.2 MB, the
  memory of the graphics card at 143.4 MB, and the handles went from 568 to 469.
- **Messages of Windows** (`scripts/windows/messages.c`), with a video, two scenes, a page and a picture: a display more and one less, one after
  the other 20 times, displays that change, a locked session, displays that sleep, windows that disappear with Explorer and an Explorer that
  comes back. It went on each time, with the same windows, memory and handles as before. A scene that loses a display keeps the
  memory of the larger set until the next change of displays or pause (302 MB instead of 165 MB). No real display was unplugged.
- **Scenes against macOS**, by number, four scenes at three moments and 1920x1080: PSNR of 55.6 to 57.5 dB in three of them and 47.6 dB in
  3085606089, where 10 % of the values differ by more than one of 255 and none by more than 14. Scene 3477054430 has 135 points with more than
  12, up to 105. Probably the decoders of BC textures and the edges of layers, which round in another way in each GPU. Drawing with less work changed
  no value by more than 1.
- **Colors of videos**: a chart in BT.709 and in BT.601 is the same point by point whether Windows or our shader converts it. frame-rust differs by
  up to 42 of 255 in the most saturated bars of one display, probably because mpv adapts to its profile. High dynamic range is not the same as in
  mpv: each has its own way to bring it to a normal display.
- **The variant with 450 MB** of a 1080p video belonged to the media engine of Windows, which plays no pictures any more. It was not
  explained. In all runs since, the commit has been between 85 and 99 MB.

## The manager

Both with the same 96 wallpapers, the same page and the same size of the window, 100 % scale, no wallpaper playing. Every process of the
web view is counted. Sanguina does not touch its working sets; frame-rust empties its own and those of the browser, three seconds after its
window opens and later. So only the private commit compares like with like.

| Sanguina / frame-rust 3.2.0 | Private commit, MB | Private working set, MB | Working set, MB | GPU memory, MB | CPU, Mcycles/s |
| --- | ---: | ---: | ---: | ---: | ---: |
| Window in front, at rest | 120-129 / 256-289 | 84-92 / 26-31 | 350-365 / 62-73 | 0 / 89-124 | 0.3-6 / 1-12 |
| Window, scrolling without a pause | 130 / 288 | 96 / 73 | 440 / 165 | 0 / 101 | 1378 / 1030 |
| Window behind another one | 121-132 / 250-255 | 57-66 / 62-67 | 278-295 / 157-161 | 0 / 70-78 | 7-8 / 24-32 |
| Started next to the clock | 4.7 / 2.3-3.3 | 1.7 / 0.3-1.8 | 12.6 / 0.8-15.9 | | 0.05 / 0.14-0.25 |
| Window closed again | 6.5 / 4.0-4.9 | 3.1 / 1.0-1.1 | 26.0 / 3.4-3.5 | | 0.02 / 0.18 |

Two or three rounds, except for scrolling and the tray: one. **frame-rust needs less next to the clock, and less processor while its list is
scrolled.** Sanguina paints its window with the processor (`--disable-gpu`), because the driver of the graphics card kept 80 to 160 MB of
private commit for it.

Next to the clock, 2 MB of the 4.7 are two blocks that the runtime of Blood takes at the start and hardly uses (a slab chunk and an arena,
1 MiB each): `VirtualAlloc` commits them whole. After the window the browser's library stays in the process.

## How

- Windows 11, Ryzen 7 5700X, GeForce RTX 3080, displays of 3440x1440 and 1920x1080, both covered by the wallpaper, 30 fps, without sound,
  never paused.
- frame-rust 3.2.0, the portable release checked against its SHA-256, with its own data folder: `run-video`, `run-web` and `run-scene` of its
  tools, as its README does, with `--all-displays`.
- `scripts/windows/measure.ps1`: both in turns, the order changes with each round. Eight seconds to settle, twelve of measuring. Every
  helper process is counted, those of WebView2 too.
- The private working set and commit, the cycles and the switches come from `NtQuerySystemInformation`; the GPU from Windows' counters by
  process. The clock of the graphics card follows its load, so a share of its time is not a fixed amount of work.
- The first frame is when the window of Sanguina is visible, which waits for it, and the `--ready-event` of frame-rust.
- The energy of the whole graphics card is the counter of its driver (NVML), and that of the processor the "Energy Meter" of Windows. Both count
  the rest of the desktop too.
- Now Playing was measured without a player. A battery was not measured: the PC has none.
