# Protocol between the manager and `fondo`

The manager (`gestor`) starts one `fondo` process per display, or one for all of them, and talks to it
through its standard input. `fondo` answers on its standard output. In both directions each message is
**one JSON object on a single line**, in UTF-8 and ending in `\n`. Standard error stays free for text:
its last line is what the user sees if the process fails (`fondo: <reason>`).

Protocol version: **1**. Message and field names are in Spanish and are part of the protocol.

## Start

```
fondo <file or folder> modo=fill|fit|stretch|center fps=1..120 escala=0.5..1 volumen=0..1 velocidad=0.25..2 escuchar=si|no [recursos=<folder>] [espejo=x|y|xy]
```

These are the arguments that `fondo` accepts by hand, with the initial values. The first line of the
input is always a complete `ajustes` message; where it contradicts an argument, `ajustes` wins.

On receiving it, `fondo` writes `{"evento":"hola"}`. That tells the manager that it can change things
without a restart. A `fondo` that does not write it is treated as one that only understands its
arguments: it counts as visible after 3 s, is replaced on every change and is closed during a pause.

A `fondo` started by hand, without a manager, must not wait for input: without messages it works from
its arguments alone. If the input was a pipe and it closes (EOF), `fondo` ends: the manager is gone.

## From the manager to `fondo`

| Message | Effect |
|---|---|
| `{"op":"ajustes","version":1, ...}` | All the settings (below). May be repeated; replaces the earlier ones completely. |
| `{"op":"pausa","activa":bool}` | Stops drawing and sound, or goes on where it was. It adds to the automatic pauses: with `activa:false` the rules in `pausar` still apply. |
| `{"op":"silencio","activo":bool}` | Removes or restores the sound without touching the volume. |
| `{"op":"volumen","valor":0..1}` | Volume of the wallpaper. |
| `{"op":"propiedades","valores":{...}}` | Options chosen by the user, by key of `project.json`. It is the complete set: a missing key returns to the project's value. |

A line that cannot be understood is ignored. To end the process, the manager closes the input and sends
`SIGTERM`; if it is still alive after 3 s, `SIGKILL`.

### Fields of `ajustes`

| Field | Value |
|---|---|
| `volumen`, `silencio`, `pausado` | As in the single messages. `silencio` is also `true` when another process already plays the sound of the same wallpaper. |
| `propiedades` | Object, like `valores` above. |
| `pantalla` | `"todas"` (all) or the `CGDirectDisplayID` in decimal (`"1"`). With an id, only that display is drawn. |
| `disposicion` | `"cada_una"` (each its own), `"clon"` or `"extendido"` (a single picture across all of them). Only counts with `"todas"`. |
| `modo` | `"fill"`, `"fit"`, `"stretch"`, `"center"`. |
| `velocidad` | 0.25 to 2. |
| `espejo_x`, `espejo_y` | bool. |
| `color` | `{"saturacion":0..2,"tono":-180..180,"brillo":0..2,"contraste":0..2,"gamma":0.25..2.5}`; neutral: 1, 0, 1, 1, 1. |
| `fps` | 1 to 240. |
| `fps_bateria` | 1 to 240, the most while the computer runs on its battery. |
| `escala` | 0.5 to 1, drawing resolution. |
| `calidad` | `{"nivel":"low|medium|high|ultra|custom","particulas":0.25..1,"bloom":bool,"sombras":"off|medium|high","reflejos":bool,"oclusion":bool}` |
| `pausar` | `{"pantalla_completa":bool,"maximizada":bool,"bajo_consumo":bool,"bateria":bool,"tapado":80|95|100}`. `tapado`: percentage of a display that other windows have to cover before its wallpaper pauses. |
| `reglas` | `[{"app":"<bundle id>","accion":"pause|keep_running|mute"}]`, for the active application. The first match counts; the case of the id does not matter. |
| `silenciar_con_otro_audio` | bool. |
| `escuchar` | bool, `false` by default. The wallpaper may hear the system's sound and read the current song. Without it `fondo` asks for neither: macOS shows a permission dialog the first time. |
| `idioma` | `"en"` (default) or `"es"`: for what the wallpaper itself writes, such as the texts of Now Playing. |
| `liberar_en_pausa` | bool, `false` by default. After a moment on pause, gives back the graphics memory and loads it again to go on. |
| `ocultar_iconos_min` | Minutes without use before the desktop icons are hidden; 0 is never. |
| `un_solo_video` | With `"clon"`, decode the video only once. |
| `web` | `{"redirecciones":bool,"puntero":bool}` |
| `recursos_we` | The user's Wallpaper Engine `assets/` folder, or `null`. |
| `musica` | Music file that plays instead of the wallpaper's sound, or `null`. |
| `reproductor` | "Now Playing" wallpaper: `{"fuente":"all|spotify|apple_music","espectro":bool,"estilo_espectro":"bars|mirror|wave","fondo":"blur|gradient|minimal","caratula":bool,"datos":bool,"progreso":bool,"sin_navegadores":bool,"controles":bool}` |

An unknown field is ignored and a missing one keeps its default, so that the manager and `fondo` can
change version separately.

## From `fondo` to the manager

| Message | When |
|---|---|
| `{"evento":"hola"}` | It read the first `ajustes`. |
| `{"evento":"listo"}` | The first frame is on the desktop, on all its displays. Only once, also when it starts on pause (then, on drawing the first still frame). This is when the manager closes the previous process. |
| `{"evento":"no_aplicado"}` | The last change needs a new process. The manager replaces it without leaving the desktop empty. |
| `{"evento":"error","codigo":"...","mensaje":"...","detalle":"..."}` | The reason to show if the process ends afterwards. `codigo` is stable and the manager translates it with the text `worker.<codigo>`; without it the manager shows `mensaje`, which is in English. `detalle`, optional, is the file or name. |

Any other line is ignored.

## Recording for the lock screen

```
fondo <file or folder> <the usual arguments> bloqueo=<folder> [segundos=1..60] [ancho=<px> alto=<px>]
```

This `fondo` shows no window and makes no sound: it records a loop of the wallpaper (15 s unless `segundos` says otherwise) for a
display of that size, and ends. The first line of its input is a complete `ajustes` message, as always; later ones are ignored, and so
are the pause rules, `fps` and `escala`. `<folder>` exists and is empty.

| Message | When |
|---|---|
| `{"evento":"progreso","valor":0..1}` | While it records. |
| `{"evento":"listo","quieto":bool,"segundos":n,"bytes":n}` | `loop.mov`, `still.png` and `thumb.png` are complete in the folder, and it ends with 0. `quieto`: the picture does not move. Then an optional `codigo` says why, for pages and WebM: `still_page` (nothing in the page moved) or `page_not_captured` (it could not be recorded in motion). A code that is not known counts as none. |
| `{"evento":"error", ...}` | As above, and it ends with 1. `recording_failed`: the movie could not be made or written. |

Closing its input or `SIGTERM` cancels the recording: it removes what it wrote and ends without a message. The manager deletes the folder
too, by its exact name.

## Failures

If the process ends before `listo` and the previous one is still alive, the manager returns to the
previous one. Otherwise it restarts the process after 1, 2, 4… s (60 s at most): up to 8 attempts in a
row, or 3 if it never drew anything. One minute of running clears the count.
