# State of `app` (handover)

`fondo` plays one wallpaper on one display or on all of them. It is started by hand with arguments, or by the
manager, which talks to it through its standard input (`gestor/PROTOCOL.md`, version 1).

## Where things are

- `main.blood` arguments. `run.blood` chooses the player and has those of video, image and shader; `paginas.blood`
  pages and WebM, `escenas.blood` scenes, `modelos.blood` Live2D, `musica.blood` the music wallpaper (`sonando`).
- `sesion.blood` is what all of them share: a player asks `Session.turn` for what changed (`Changes`) and draws the
  displays that `Watch.is_due` names. `ajustes.blood` settings and their differences, `mensajes.blood` the pipe,
  `pantallas.blood` displays and cursor, `pausa.blood` when a display stops, `sonido.blood` who may be heard.
- `disposicion.blood` layouts, `lienzos.blood` the layers and the picture that several displays share, `color.blood`
  colours, `abrir.blood` what a path is (presets too), `textos.blood` every text in English and Spanish and the codes
  of the failures, `web.blood`, `medios.blood` and `web_shim.blood` the scripts of pages.
- `grabar.blood` records a wallpaper for the lock screen (`bloqueo=folder`) through the package `bloqueo`.
- `host_mac.m`, `host_web.m` and `host_record.m` are the bridge: they decide nothing.

## Facts that are not obvious

- Windows start transparent and show with the first frame, so the wallpaper before stays visible.
- One `AVPlayer` feeds every display, so `un_solo_video` changes nothing. A display that pauses alone keeps a still.
- Colours: scenes grade their last pass, still pictures their pixels, pages use CSS, the rest Core Animation filters,
  which are converted to and from sRGB because they work on linear light.
- `modo=fill` shows a whole Live2D model: the default cannot be told from a choice.
- A still wallpaper wakes up for nothing but notifications (`Session.rests`).
- The program starts itself again with `MallocLargeCache=0`: loading leaves up to 50 MB in a cache that nothing empties.
- Metal keeps some 113 MB while a process draws and frees them when it stops; many overlapping triangles add more.
- `liberar_en_pausa`: after 2 s of pause a scene, model, shader or music player ends like at the end of the program, but
  the layers stay with their last picture; `Session.sleep` waits, and the player opens again. `Kept` carries the clock
  and the sounds of a scene across. Some 39 MB stay: 23 are the picture on a 3024x1964 screen, the rest is the program.
- The picture that several displays share is not `compact`: lossy targets change sharp edges visibly.
- A display also pauses when windows hide `pausar.tapado` % of its work area (`tapado=95`; 50 to 100, and 100 is only
  when nothing is seen). The union of the windows is read with the list that the other rules already need, twice a
  second. It pauses after 1 s and goes on at 5 points less. A window's own transparent background is not known, only its
  overall opacity.
- `.webm` and `.mkv` with VP8, VP9 or AV1 play in WebKit. `.avi`, `.wmv`, `.ogv` and `.mkv` with H.264 play nowhere in
  macOS 27.
- Pages answer `no_aplicado` to another resolution, to another layout on several displays, and to a change of the
  redirect rule after they went, or tried to go, to another site.

## Recording for the lock screen

`fondo <wallpaper> bloqueo=<folder> [segundos=15] [ancho=<px> alto=<px>]` leaves `loop.mov`, `still.png` and `thumb.png` in
the folder. It takes the usual arguments, `property=value` for what `project.json` declares, and the manager's first
`ajustes`. `fps` and `escala` change nothing.

- Output: `{"evento":"progreso","valor":0..1}`, then `{"evento":"listo","quieto":bool,"segundos":n,"bytes":n}` or an error.
  The end of the input, SIGINT and SIGTERM cancel: exit 1, no event. Everything is made in `<folder>/.part`; a second
  after a cancel `fondo_watch` ends whatever macOS call is still going on.
- Scenes, shaders and models draw every one of the 240 frames per second. The end turns into a second instance that ends
  where the first began. Both go through the same moments (`Pace`), and a scene is opened `steady`, so that its scripts'
  clock and chance are the same in both. Scenes refuse steps under 1/240 s, so slower speeds hold frames.
- A clock in a scene shows the time of the recording. Effects that advance with every frame run as on a 240 Hz display.
- Now Playing gives a still picture.

### Pages

`grabar_web.blood` moves a page with the clock of `reloj_web.blood`, which goes into every frame of the page before its own
scripts: `performance.now`, `Date`, timers, `requestAnimationFrame`, a seeded `Math.random`, the animations of CSS and of
scripts, `<video>` (by seeking), iframes and classic workers. One step, one picture (`WKSnapshot`, 15 to 20 ms at 3024x1964).

- Before recording, the page goes the same time in one step and in eight. If it changes the same, it follows the clock, and
  every one of the 240 frames per second is real. If it changes more, it moves a little with every frame: it is filmed at
  the desktop's rate and `bloqueo` makes the frames between. The same is done when a picture costs too much.
- `.webm` and `.mkv`: one picture for each frame of the file, by the times that the file gives them.
- A page that does not answer is filmed in real time. One that does not move even then is a still, and `listo` says why:
  `"codigo":"still_page"`, or `page_not_captured` if no film was possible.
- WebKit asks the window whether anybody sees the page; if not, it draws no frames, loads no media, and after half a minute
  the page's process gets the lowest priority. `FondoUnshown` says yes and is never put on the screen.
- A promise that nothing holds can be collected while `callAsyncJavaScript` waits for it: keep it in `window`.
- A snapshot has no `backdrop-filter`, and flattens 3D perspective. Module workers and `OffscreenCanvas` keep the real clock.

## Trying it

- `FONDO_DIVIDIR=2` splits every screen into two displays; then `SIGUSR1` adds one and `SIGUSR2` takes one away.
- `FONDO_VENTANAS=<program>` counts only the windows of that program, to try the pause rules on a Mac in use.
- `pausa=no` draws also where nobody sees it.
- `../out/app/aislar.sh [test|build]` works on a copy with the dependencies only. `../out/app/conducir.py` drives
  `fondo` through a pipe with every kind of wallpaper, `../out/app/pantallas.py` tries the layouts,
  `../out/app/liberar.py` measures `liberar_en_pausa`, `../out/app/graba.py` and `cancela.py` try the recording, and `../out/app/eficiencia.py` compares it with the Rust port (`../out/eficiencia.md`).

## Never exercised

Real additional displays, sleep and wake, sound that can be heard, listening to the system or to the players (it asks
for permission), clicks of a real cursor on wallpapers.
