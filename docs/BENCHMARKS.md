# Efficiency: Sanguina against frame-rust for Mac

`fondo` is the player inside Sanguina. The other side is [frame-rust for Mac](https://github.com/ExorTek/frame-rust-for-mac) 3.2.0, the published build.

Every cell is `fondo` / Rust, medians. Lower is better.

## Where `fondo` does not win

- **WebM, wakeups while playing: 163 against 65 per second. First frame: 0.42 s against 0.25 s.** It plays in WebKit, in three
  more processes; Rust decodes it by itself. `fondo` uses less than half of the memory and CPU. Covered, 11 against 10 wakeups.
- **Scenes with scripts, wakeups while playing: 71, 82 and 77 per second against 40, 55 and 51.** They were 243 to 269. The script
  process no longer adds any; what is left is in the player. Rust runs scripts in its own process, `fondo` in a separate, sandboxed one.
- **Pages: a tie.** Both show the same page in the system's WebKit. CPU 15.8 against 15.0 %, energy 14.1 against 13.7 mW, GPU 6.7
  against 6.0 %, memory 220 against 224 MB, wakeups 343 against 356.
- **GPU time in three cases:** scene 1959836574 5.5 against 4.9 %, scene 2447397404 13.2 against 11.7 %, Live2D 4.3 against 3.6 %. It is
  the share of time that the GPU was busy, which also depends on the clock that macOS gives it. The cause was not looked into.
- **Live2D, covered: 71 against 70 MB.**
- **Still image, first frame: 0.17 against 0.16 s** (covered runs: 0.18 against 0.15 s).
- **MP4 video, wakeups: 64 and 66 against 64 and 65 per second,** a tie.
- **Paused by the user:** the Rust manager ends its player, which then uses nothing; `fondo` stays. See the last table, and
  `liberar_en_pausa` below.

In everything else `fondo` uses less: memory in every playing case, and CPU and energy in every one but the page.

## Playing

| Wallpaper | Memory MB | CPU % | Energy mW | GPU % | Wakeups/s | First frame s | Rounds |
|---|---|---|---|---|---|---|---|
| image | 33 / 159 | 0.01 / 0.02 | 0.00 / 0.01 | 0.00 / 0.00 | 0.67 / 0.67 | 0.17 / 0.16 | 5 / 4 |
| gif | 11 / 334 | 3.53 / 7.97 | 3.33 / 7.00 | 0.00 / 5.25 | 19.00 / 48.12 | 0.11 / 0.28 | 4 / 4 |
| video-4k | 201 / 713 | 5.80 / 23.42 | 5.15 / 16.37 | 0.00 / 8.95 | 64.25 / 63.55 | 0.23 / 0.30 | 4 / 4 |
| video-nasa | 44 / 305 | 5.64 / 16.73 | 3.79 / 13.21 | 0.00 / 5.12 | 66.17 / 64.84 | 0.23 / 0.25 | 4 / 4 |
| webm | 147 / 369 | 8.04 / 17.33 | 7.28 / 12.81 | 0.00 / 7.22 | 162.62 / 64.84 | 0.42 / 0.25 | 4 / 4 |
| page | 220 / 224 | 15.77 / 15.03 | 14.12 / 13.72 | 6.70 / 6.00 | 343.30 / 355.83 | 0.34 / 0.36 | 4 / 5 |
| scene-1959836574 | 232 / 398 | 4.80 / 8.57 | 3.19 / 6.34 | 5.48 / 4.87 | 37.58 / 38.67 | 0.16 / 0.26 | 3 / 3 |
| scene-3477054430* | 375 / 411 | 8.10 / 13.38 | 5.48 / 9.67 | 8.62 / 10.53 | 70.66 / 39.91 | 0.15 / 0.23 | 4 / 4 |
| scene-2447397404* | 270 / 486 | 10.66 / 30.54 | 9.82 / 33.14 | 13.24 / 11.68 | 82.25 / 54.58 | 0.16 / 0.21 | 3 / 3 |
| scene-3085606089* | 408 / 596 | 11.25 / 26.75 | 10.43 / 29.59 | 11.72 / 14.94 | 77.25 / 50.58 | 0.17 / 0.28 | 3 / 3 |
| model | 192 / 289 | 4.73 / 8.50 | 3.97 / 7.15 | 4.32 / 3.58 | 35.75 / 38.21 | 0.12 / 0.15 | 4 / 4 |

## Covered by a window

| Wallpaper | Memory MB | CPU % | Energy mW | GPU % | Wakeups/s | First frame s | Rounds |
|---|---|---|---|---|---|---|---|
| image | 32 / 159 | 0.00 / 0.02 | 0.00 / 0.01 | 0.00 / 0.00 | 0.42 / 0.67 | 0.18 / 0.15 | 3 / 3 |
| gif | 11 / 192 | 0.15 / 0.34 | 0.13 / 0.21 | 0.00 / 0.00 | 2.00 / 9.83 | 0.11 / 0.39 | 3 / 3 |
| video-4k | 188 / 496 | 0.22 / 0.36 | 0.13 / 0.21 | 0.00 / 0.00 | 1.92 / 10.17 | 0.23 / 0.27 | 3 / 3 |
| video-nasa | 39 / 206 | 0.24 / 0.37 | 0.15 / 0.23 | 0.00 / 0.00 | 4.08 / 10.17 | 0.23 / 0.25 | 3 / 3 |
| webm | 132 / 259 | 0.25 / 0.35 | 0.21 / 0.24 | 0.00 / 0.00 | 11.17 / 10.25 | 0.44 / 0.24 | 3 / 3 |
| page | 73 / 77 | 0.21 / 0.38 | 0.17 / 0.26 | 0.00 / 0.00 | 7.25 / 13.67 | 0.34 / 0.38 | 3 / 3 |
| scene-1959836574 | 111 / 181 | 0.16 / 0.32 | 0.13 / 0.23 | 0.00 / 0.00 | 2.33 / 9.83 | 0.16 / 0.22 | 3 / 3 |
| scene-3477054430* | 166 / 177 | 0.17 / 0.33 | 0.11 / 0.23 | 0.00 / 0.00 | 2.92 / 9.83 | 0.16 / 0.24 | 3 / 3 |
| scene-2447397404* | 134 / 195 | 0.17 / 0.33 | 0.11 / 0.24 | 0.00 / 0.00 | 2.92 / 9.92 | 0.17 / 0.21 | 3 / 3 |
| scene-3085606089* | 193 / 293 | 0.17 / 0.34 | 0.11 / 0.22 | 0.00 / 0.00 | 2.92 / 9.92 | 0.18 / 0.30 | 3 / 3 |
| model | 71 / 70 | 0.15 / 0.35 | 0.13 / 0.21 | 0.00 / 0.00 | 2.33 / 9.75 | 0.13 / 0.15 | 3 / 3 |

## Paused by the user (`fondo` only)

| Wallpaper | Memory MB | CPU % | Energy mW | GPU % | Wakeups/s | First frame s | Rounds |
|---|---|---|---|---|---|---|---|
| image | 32 / - | 0.00 / - | 0.00 / - | 0.00 / - | 0.42 / - | 0.17 / - | 3 / 0 |
| gif | 11 / - | 0.08 / - | 0.05 / - | 0.00 / - | 2.00 / - | 0.11 / - | 3 / 0 |
| video-4k | 186 / - | 0.17 / - | 0.08 / - | 0.00 / - | 2.00 / - | 0.22 / - | 3 / 0 |
| video-nasa | 40 / - | 0.18 / - | 0.10 / - | 0.00 / - | 4.00 / - | 0.23 / - | 3 / 0 |
| webm | 126 / - | 0.18 / - | 0.12 / - | 0.00 / - | 10.50 / - | 0.38 / - | 3 / 0 |
| page | 74 / - | 0.14 / - | 0.09 / - | 0.00 / - | 6.67 / - | 0.32 / - | 3 / 0 |
| scene-1959836574 | 88 / - | 0.09 / - | 0.04 / - | 0.00 / - | 2.25 / - | 0.15 / - | 3 / 0 |
| scene-3477054430* | 142 / - | 0.10 / - | 0.05 / - | 0.00 / - | 2.83 / - | 0.16 / - | 3 / 0 |
| scene-2447397404* | 111 / - | 0.09 / - | 0.04 / - | 0.00 / - | 2.83 / - | 0.16 / - | 3 / 0 |
| scene-3085606089* | 170 / - | 0.09 / - | 0.05 / - | 0.00 / - | 2.83 / - | 0.17 / - | 3 / 0 |
| model | 48 / - | 0.08 / - | 0.04 / - | 0.00 / - | 2.25 / - | 0.12 / - | 3 / 0 |

## `liberar_en_pausa`

After 2 s of pause the wallpaper gives back its memory and keeps its last picture. MB, at 3024x1964; 20 cycles each.

| Wallpaper | Playing | Paused | Freed | Playing again | Freed, cycles 1 / 10 / 20 |
|---|---|---|---|---|---|
| Scene 1959836574 | 231 | 117 | 39 | 231 | 40 / 40 / 40 |
| Scene 3477054430* | 382 | 180 | 41 | 381 | 42 / 42 / 42 |
| Scene 3085606089* | 408 | 206 | 44 | 407 | 45 / 45 / 45 |
| Live2D | 192 | 80 | 40 | 191 | 41 / 41 / 41 |
| Shader | 185 | 73 | 40 | 176 | 40 / 40 / 40 |
| Now Playing | 50 | 50 | 40 | 72 | 40 / 40 / 40 |

No black frame on resume. Of the 40 MB, 23 are the picture on screen, some 7 are Metal's index of its shader cache, about 8 are
what any program with a window has, and 1 or 2 are ours.

## Compact render targets

Against an exact build, offscreen at 3024x1964, t = 9 s. Largest difference of a channel (of 255) and pixels that differ by more
than 4. Memory is of the whole player, one run each.

| Which targets are lossy | 3477054430 | 3085606089 | 2447397404 |
|---|---|---|---|
| All (before) | 18, 0.23 %, 367 MB | 56, 1.60 %, 400 MB | 25, 0.83 %, 259 MB |
| All but the scene image | 10, 0.09 %, 378 MB | 56, 1.46 %, 409 MB | 25, 0.83 %, 259 MB |
| Only blurred ones | 2, none, 404 MB | 1, none, 439 MB | 0, none, 267 MB |
| None | 404 MB | 476 MB | 290 MB |
| **Chosen: only blurred ones, and no unused targets** | **2, none, 375 MB** | **1, none, 408 MB** | **0, none, 270 MB** |

1959836574 is the same in all of them. The differences were at sharp edges; the crop at 200 % of the worst spot of each scene showed no
banding with all targets lossy. Gradients and dark areas were only compared by numbers. The figures of the
last row are Escena's (at t = 2 s) for the picture, and the table above for the memory.

## Before and after

The first player of this package against the final one, alternating, 3 rounds. The first one could not open the Live2D folder nor
this page.

| Wallpaper | Memory MB | CPU % | Energy mW | Wakeups/s | Rounds |
|---|---|---|---|---|---|
| 1959836574 | 287 / 232 | 4.83 / 4.77 | 3.99 / 4.28 | 38.00 / 38.50 | 3 / 3 |
| 3477054430* | 418 / 376 | 9.07 / 7.52 | 6.47 / 7.22 | 268.50 / 71.62 | 3 / 3 |
| 2447397404* | 298 / 270 | 10.84 / 10.87 | 11.76 / 10.58 | 242.50 / 77.00 | 3 / 3 |
| 3085606089* | 579 / 408 | 11.77 / 10.43 | 11.26 / 10.91 | 244.00 / 80.38 | 3 / 3 |
| nasa | 43 / 42 | 5.24 / 5.45 | 4.76 / 4.66 | 66.50 / 68.25 | 3 / 3 |
| mb-9390 | 200 / 199 | 6.07 / 6.23 | 7.09 / 6.08 | 64.62 / 64.88 | 3 / 3 |
| wh-9oee7x | 90 / 33 | 0.18 / 0.02 | 0.13 / 0.02 | 3.12 / 1.12 | 3 / 3 |
| wm-c1d9eac | 144 / 148 | 7.86 / 7.93 | 8.33 / 7.15 | 162.38 / 163.12 | 3 / 3 |
| page | - / 220 | - / 15.44 | - / 16.46 | - / 340.75 | 0 / 3 |
| cielo.wgsl | 149 / 146 | 4.26 / 4.17 | 3.35 / 3.16 | 35.88 / 35.75 | 3 / 3 |
| foto.png | 101 / 32 | 0.16 / 0.02 | 0.09 / 0.01 | 2.12 / 0.50 | 3 / 3 |

## How it was measured

- M4 Pro, macOS 27.2.1, one 3024x1964 display, 30 fps, muted. The engines alternate; 12 s per run after 6 to 8 s of rest, with all
  helper processes (WebKit, video decoder, scripts). Three to five clean rounds per cell. 197 runs, 14 left out; load 1.02 to 4.4.
  Runs with a compiler at work, or with the wallpaper covered by the user's own windows, were left out.
- `*`: copies of the scenes without their listening scripts, for both engines, so that nothing asks for permission.
- Energy is what macOS charges to the processes. As far as we know it does not include the GPU.
- CPU % of one binary moved between 3 and 10 % from one session to another, with the clock of the cores. Compare only
  within a table.
- One earlier reading of Rust with Live2D gave 76.5 MB. It did not come back: 4500 samples in two runs were between 288.9 and 289.5 MB,
  and the rounds above say 289.
- The player of these rounds is one build older than the final one, which has later changes of `guion`. The table before and after
  is of the final one, and agrees: 376, 270 and 408 MB and 72, 77 and 80 wakeups in the scenes with scripts.
- Not measured: a sleeping display, which would have disturbed whoever uses this Mac; shaders and Now Playing against Rust.
