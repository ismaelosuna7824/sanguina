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
- `host_mac.m` and `host_web.m` are the bridge: they decide nothing.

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

## Trying it

- `FONDO_DIVIDIR=2` splits every screen into two displays; then `SIGUSR1` adds one and `SIGUSR2` takes one away.
- `pausa=no` draws also where nobody sees it.
- `../out/app/aislar.sh [test|build]` works on a copy with the dependencies only. `../out/app/conducir.py` drives
  `fondo` through a pipe with every kind of wallpaper, `../out/app/pantallas.py` tries the layouts,
  `../out/app/liberar.py` measures `liberar_en_pausa`, and `../out/app/eficiencia.py` compares it with the Rust port (`../out/eficiencia.md`).

## Never exercised

Real additional displays, sleep and wake, sound that can be heard, listening to the system or to the players (it asks
for permission), clicks of a real cursor on wallpapers.
