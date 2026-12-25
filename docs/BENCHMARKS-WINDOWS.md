# Sanguina and frame-rust on Windows

## Where Sanguina does not win

| | | Sanguina | frame-rust 3.2.0 | |
| --- | --- | ---: | ---: | ---: |
| Video, 1080p H.264 | CPU, Mcycles/s | 296 | 264 | +12 % |
| Video, 1080p H.264 | GPU 3D, % | 3.9 | 0.5 | +702 % |
| WebM, 1080p VP9 | GPU memory, MB | 286 | 250 | +14 % |
| WebM, 1080p VP9 | CPU, Mcycles/s | 329 | 213 | +54 % |
| WebM, 1080p VP9 | GPU 3D, % | 3.4 | 0.4 | +805 % |
| Page, 2D canvas | Private commit, MB | 241 | 236 | +2 % |
| Page, 2D canvas | Private working set, MB | 82 | 24 | +238 % |
| Page, 2D canvas | GPU 3D, % | 13.5 | 11.0 | +23 % |

- **Scenes, GPU time.** It is 7 to 16 % less than frame-rust's, not a quarter, which was the aim. Both shade the same pixels: with
  a time stamp around every pass, the cost is in the effects of the scene itself (scene 2447397404: 1.28 ms of 1.57 ms are 19
  effect passes at 1920x1080, while the graphics card runs fast). The timer queries, the fence, the count of buffers and the way
  to present were each switched off or changed: none lowers it. Fewer passes is the only way left, and it is not done.
- **Video, CPU and 3D engine.** The media engine of Windows gives RGB here, which it probably converts on the 3D engine. Asking it for NV12 instead
  measured 280 against 326 Mcycles/s and 3.6 % against 3.9 % of the 3D engine in two rounds; the colours have to be compared before it
  is used.
- **Page, 3D engine.** Both show the same page in WebView2, with the same pacing script and as many processes. The browser options of
  frame-rust change nothing (12.4 % against 12.6 %). The reason is not known yet.
- **Page, private working set.** frame-rust empties the working sets of the browser by itself. The private commit is the same.

## All

Sanguina / frame-rust, medians of three rounds.

| | Private commit, MB | Private working set, MB | GPU memory, MB | CPU, Mcycles/s | Switches/s | GPU 3D, % | GPU decoder, % | First frame, ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Picture, 4K PNG | 4 / 311 | 1 / 11 | 0 / 167 | 0 / 9 | 0 / 27 | 0.0 / 0.0 | 0.0 / 0.0 | 143 / 402 |
| GIF, 960x540 at 15 fps | 62 / 579 | 17 / 21 | 15 / 359 | 98 / 188 | 113 / 1377 | 0.9 / 5.6 | 0.0 / 0.0 | 216 / 397 |
| Video, 1080p H.264 | 152 / 289 | 100 / 124 | 274 / 300 | 296 / 264 | 895 / 1269 | 3.9 / 0.5 | 21.8 / 33.8 | 298 / 444 |
| Video, 4K H.264 | 326 / 753 | 262 / 454 | 490 / 972 | 240 / 320 | 891 / 1262 | 1.7 / 1.6 | 33.1 / 51.0 | 343 / 529 |
| WebM, 1080p VP9 | 113 / 226 | 63 / 81 | 286 / 250 | 329 / 213 | 707 / 1064 | 3.4 / 0.4 | 12.2 / 17.4 | 303 / 463 |
| Page, 2D canvas | 241 / 236 | 82 / 24 | 143 / 143 | 291 / 305 | 2490 / 2592 | 13.5 / 11.0 | 0.0 / 0.0 | 390 / 554 |
| Scene 1959836574 | 106 / 208 | 16 / 23 | 112 / 188 | 82 / 152 | 251 / 490 | 9.7 / 11.0 | 0.0 / 0.0 | 270 / 417 |
| Scene 2447397404 | 143 / 280 | 22 / 78 | 126 / 204 | 115 / 273 | 305 / 638 | 21.1 / 22.6 | 0.0 / 0.0 | 269 / 498 |
| Scene 3085606089 | 226 / 367 | 28 / 61 | 216 / 297 | 128 / 195 | 313 / 514 | 21.8 / 26.1 | 0.0 / 0.0 | 407 / 1045 |
| Scene 3477054430 | 150 / 255 | 22 / 31 | 147 / 224 | 109 / 149 | 311 / 511 | 12.7 / 13.6 | 0.0 / 0.0 | 290 / 598 |

## The manager

One run each on the same PC, 30 seconds at rest without a wallpaper (20 for Sanguina), with every process of the web view. A single run, so
small differences mean nothing.

| Sanguina / frame-rust | Private commit, MB | Working set, MB | Private working set, MB | CPU, Mcycles/s | Switches/s |
| --- | ---: | ---: | ---: | ---: | ---: |
| Started next to the clock | 4.6 / 3.3 | 0.8 / 15.9 | 0.2 / 1.8 | 0.11 / 0.25 | 0 / 1.0 |
| Window open | 226 / 201 | 375 / 108 | 96 / 39 | 7.2 / 21.4 | 13 / 77 |
| Window closed again | 6.2 / 4.9 | 1.5 / 3.5 | 0.6 / 1.1 | 0.11 / 0.18 | 0 / 2.0 |

frame-rust has less private commit in every state, and less memory with its window open, where it empties working sets. The two windows did not
show the same screen. Sanguina empties its own working set once, three seconds after it starts or its window closes, so its two small working
sets are the result of that and not of needing less.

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
- The power of the whole graphics card (`nvidia-smi`) differs by less than 5 % in scenes. The processor gives its own only to a driver.
- No picture test yet: the scenes were not compared with captures of macOS by number.
- Not measured: covered, paused, shaders, Live2D, Now Playing, an hour without growth.
