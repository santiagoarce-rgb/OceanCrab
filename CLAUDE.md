# OceanCrab — guía para Claude

Recompilación estática (AOT) de **SpongeBob: Truth or Square** (PSP, `ULUS10478`)
sobre el framework **PSPRecomp**. El código MIPS Allegrex del EBOOT se traduce a
C++ antes de compilar; un runtime propio emula el SO/hardware de la PSP (HLE).

## Reglas de trabajo

- **Commits chicos**: un cambio lógico por commit, estilo Conventional Commits
  como el historial (`fix(io): ...`, `feat(ctrl): ...`, `docs: ...`).
- **No subir `profiles/spongebob/generated/`**: es el corpus AOT derivado del
  ejecutable del juego (copyright). Ya está en `.gitignore`; la única excepción
  rastreada es `generated/generated_units.hpp`. Tampoco subir `profiles/*/original/`
  (EBOOT y assets), `dumps/` ni `out/`.
- **Explicar antes de tocar el codegen** (`tools/codegen_main.cpp`,
  `src/program_analysis.cpp`, `src/decoder.cpp`): describir el cambio propuesto y
  por qué, y esperar visto bueno. Un cambio ahí obliga a regenerar el corpus y
  recompilar las 20 units (~1 h).
- Preferir arreglos en el perfil (`profiles/spongebob/host/`, HLE/hooks) sobre
  cambios en el framework, salvo que el bug sea genérico (esos son candidatos a
  upstream).
- El usuario usa **fish**; los comandos que ejecute Claude pueden ser bash.
- `NOTES.md` es la bitácora de sesiones (en español): leerla para contexto
  histórico y añadir hallazgos relevantes ahí.

## Compilar

```bash
cmake -S . -B out/crab -DPSPRECOMP_PROFILE=spongebob -G Ninja -DCMAKE_BUILD_TYPE=Release -DPSPRECOMP_NATIVE_CPU=ON
cmake --build out/crab -j$(nproc)
```

Requiere CMake 3.20+, C++20, Ninja, Vulkan, SDL2 y `glslangValidator`.

### Regenerar el corpus AOT (solo si cambió el codegen/análisis)

Necesita `profiles/spongebob/original/ULUS10478_EBOOT.ELF` (descifrado, del usuario):

```bash
./out/crab/psp_recomp profiles/spongebob/original/ULUS10478_EBOOT.ELF \
    --auto profiles/spongebob/generated 0x08804000 0x4000
```

(El README usa `out/spongebob-config-test/psp_recomp`; cualquier build de
`psp_recomp` sirve.) Si `generated/` está vacío, el perfil compila con
`SPONGEBOB_NO_GENERATED`.

### Launcher / AppImage

`packaging/appimage/build.sh out/appimage` arma el AppDir (motor + `psp_recomp` + clang, **nada del juego**);
`.github/workflows/appimage.yml` lo empaca en GitHub (Ubuntu 22.04). El launcher (`profiles/spongebob/launcher/`,
`-DSPONGEBOB_LAUNCHER=ON`) compila el juego del usuario como `.so` que el motor carga con `--game-library`.
Probar sin tocar los datos del usuario: `OCEANCRAB_DATA=<carpeta>`, `AppRun --disc <iso> --eboot <elf> --build --play`,
`OCEANCRAB_SHOT=<bmp>` (captura de la ventana; `OCEANCRAB_SHOT_AT=<cuadro>`, default 30).
**Look del XMB y películas** (`launcher/media.*`): PIC1/ICON0/ICON1.PMF/SND0.AT3 del disco y reproductor de `.bik`; necesita
FFmpeg (CMake `OCEANCRAB_FFMPEG=AUTO|ON|OFF`; los paquetes llevan uno mínimo de `packaging/ffmpeg/build.sh`). Probar:
`OCEANCRAB_MOVIE=<bik>`, `OCEANCRAB_SHOT_MOVIES=1`, con `SDL_AUDIODRIVER=dummy`.
**Visor de modelos** (`launcher/models.*`, botón Models): todos los `.msh` del disco; `OCEANCRAB_SHOT_MODEL=<nombre.msh>[,unnamed][,anim=<nombre>[@<s>]]`.
Animaciones (`launcher/animation.*`, `.ahf`/`.ang`, `docs/formats/models.md`); `animation.cpp` también entra al juego (lo usa `models.cpp`).
*Export for Blender* (`launcher/export.*`) escribe `.glb` en `<datos>/exports`; `OCEANCRAB_SHOT_EXPORT=1` exporta lo que muestra
`OCEANCRAB_SHOT_MODEL`/`_LEVEL`. **Museum** (botón junto a History; tarjetas a cada página). **Text** (`launcher/texts.*`): `strdb_<idioma>.pkg` (UTF-16, `@CLAVE<tab>texto`)
y los Lua 5.1 compilados de `scripts.pkg` como listado (desensamblador propio); voz de cada línea por los pares
`Sound.PlayLocalized("X.wav")` → `Dialogue.Set("<archivo>_<CLAVE>")` de los scripts. `OCEANCRAB_SHOT_TEXT=<archivo>:<CLAVE> | scripts:<x.lua>[:<filtro>] | museum`.
**Extraer** (`launcher/extract.*`): `AppRun --extract <carpeta> [--models] [--levels] [--raw]` (~15 s; modelos ~2.5 min);
formatos documentados en `docs/formats/` (mantenerlos al día al descubrir algo).
**Unused** (`launcher/unused.*`): nombres que ningún otro archivo (ni el EBOOT) menciona; sonidos sueltos y `.rtf`/`.bmp`
(los textos no: el EBOOT arma sus nombres), niveles cortados (botón al visor), modelos `!named` y cadenas del EBOOT;
`OCEANCRAB_SHOT_TEXT=unused[:<pestaña 0-4>]`.
**Your collection** (`launcher/collection.*`): escaneos del usuario en `<datos>/collection` (PNG/JPEG/BMP; `load_png` ahora
lee JPEG y aplica la orientación EXIF), `OCEANCRAB_SHOT_TEXT=collection[:<n>]`.
**Sounds** y **Textures** (`launcher/archive.*`): sound test de los 864 VAG (`sound/` y los `.wav` de los paquetes), WAV a
`<datos>/exports/sounds`; galería de las `.rtf`/`.bmp` de los paquetes (se guardan de cabeza: se voltean; magenta = transparente;
rectángulos de las `.spx`), PNG a `<datos>/exports/textures`. `OCEANCRAB_SHOT_SOUNDS=<nombre>`, `OCEANCRAB_SHOT_TEXTURES=<x.rtf>|gallery[:<filtro>]`.
Página **History** (`launcher/history.*`, texto en capítulos con tablas `@dates`/`@platforms`/
`@scores`, del documento de investigación del usuario); `OCEANCRAB_SHOT_HISTORY=<capítulo>` la abre en headless. Fondo del launcher: cinemáticas sin audio a 1.25× (`launcher.ini` `MovieBackground`) y música
elegible (`MusicTrack`, o `shuffle`: una al azar tras otra, ~2 min cada una, log `[music]`; VAG decodificado sin FFmpeg). Probar el launcher: `OCEANCRAB_DATA=<carpeta>` con `game/PSP_GAME` y
`game/EBOOT.ELF` como enlaces y `out/appimage/OceanCrab.AppDir/AppRun` (el binario suelto de `out/launcher` no arranca).
**Actualizador** (`launcher/update.*`): "Check for updates" consulta el último release de GitHub con el `curl` del sistema
(CMake `OCEANCRAB_UPDATE_REPO`, `off` lo quita), verifica el SHA-256 que publica GitHub y reemplaza `$APPIMAGE` o abre
`OceanCrab-Setup.exe`; sin AppImage solo enlaza la página. Probar con un release falso: `OCEANCRAB_UPDATE_URL=file://<json>`
(con `browser_download_url` `file://` y `digest`), `APPIMAGE=<copia>`, `AppRun --check-update|--update`, `OCEANCRAB_SHOT_NOTES=1`.

**Windows**: `packaging/windows/build.sh out/windows` compila desde Linux con llvm-mingw (lo descarga, versión fija) y mete
en el paquete el compilador para Windows; el juego del usuario sale como `.dll` que enlaza contra `engine/game-imports.a`.
`.github/workflows/windows.yml` arma `OceanCrab-Setup.exe` (NSIS) y lo prueba en un Windows real (`check.ps1`).
Probar con Wine en un `WINEPREFIX` del scratchpad, sin `DISPLAY` (o con `gamescope --backend headless` para ver la ventana).

## Correr

```bash
PSPRECOMP_AUDIO=1 ./out/crab/profiles/spongebob/SpongeBobNative
```

Los assets se leen de `profiles/spongebob/original/PSP_GAME/USRDIR/`.
Config de host: `profiles/spongebob/config/SpongeBobNative.ini`.

## Fases del proyecto

El roadmap completo está en el `README.md` (sección *Roadmap*). En resumen, son
tres etapas grandes:

1. **Recompilar bien (Corrección)** — 🚧 *actual*. El juego tiene que correr
   con código traducido fiel, sin hacks: VFPU completo en el codegen y quitar
   los workarounds de video/alloc.
2. **Entender el código** — 🔜. Nombrar funciones y estructuras (player,
   actores, cámara, cargador de niveles) en Ghidra y pasarlas a overrides
   nativos en C++ (`register_function`).
3. **Extras** — 🔜/🔭. Menú de opciones, widescreen, alta resolución, 60 FPS,
   remapeo, mods y **co-op online** (jugadores remotos como "puppets"), luego
   Windows/macOS.

Al proponer arreglos: preferir la causa raíz y documentar las estructuras del
juego. Los workarounds (hooks que fingen resultados) son **deuda técnica** y hay
que marcarlos así.

## Estado actual (2026-11-20)

- **El juego se puede terminar de principio a fin** (verificado por el usuario el
  2026-11-20: niveles, jefe final, créditos y minijuegos).
  Hub = casa de Bob Esponja.
- Render (2026-11-21, verificado por el usuario): láseres, cielos, agua, lava, ácido,
  nubes, sombras, lámparas y el objeto del nivel 1 ya se ven (matriz de textura 0x40/0x41
  y blend con alfa sin cuantizar). Los peces del hub que parpadeaban se arreglaron el 2026-12-07 (checksum de CLUT4). Velocidad: el pacing a reloj real está en `pace_virtual_time_to_wall_clock()`.
- Heap del motor: `CPSPSystem::InitializeHeap` usa `sceKernelMaxFreeMemSize() - 1 MiB`.
  La memoria libre se calcula de verdad (arena después del módulo, `0x08B70000`,
  hasta los stacks). `[0x08B61000, 0x08B70000)` es scratch del host.
- Bink: colores correctos (blend genérico en Vulkan, `generic_blend()`) y **con audio**
  (2026-11-21, verificado por el usuario): mutex reales, args de `StartThread` copiados
  a la pila del hilo y `sceAudioOutput2*` implementado.
- Bink corre nativo. Auditoría VFPU (2026-11-22): los ~2 240 sitios `vfpu*/cop2 not lowered`
  del corpus están todos en `.rodata`/`.data` (datos desensamblados); el VFPU de `.text` ya se
  traduce completo. Lo que falta es verificar la fidelidad de lo traducido.
- Los hooks de `register_function` **deben** poner `ctx.pc = ctx.gpr[31]` al
  regresar; si no, el dispatcher los vuelve a llamar en loop.
- `PSPRECOMP_SKIP_BIK` se eliminó (2026-11-21): Bink corre nativo con audio. La
  tarjeta de memoria es real desde el 2026-12-10 (`spongebob_savedata.cpp`).
- `PSPRECOMP_NULL_JUMP_CHECK` (commit `cf37156`) atrapa `jr`/`jalr` a 0 y vuelca
  los registros.

## Estructura

| Ruta | Qué es |
|---|---|
| `include/psprecomp/`, `src/` | Framework: decoder, ELF, memoria guest, runtime/dispatch, análisis |
| `tools/codegen_main.cpp` | Generador AOT (`psp_recomp`) |
| `tools/analyzer_main.cpp`, `tools/dump_function.cpp` | Análisis y volcado de funciones |
| `tools/ghidra/` | Script de Ghidra para exportar funciones |
| `profiles/spongebob/host/` | Perfil: HLE (`spongebob_profile.cpp`), Vulkan GE, SDL, audio SAS, `main.cpp` |
| `profiles/spongebob/analysis/` | Reportes de funciones/seeds/imports del EBOOT |
| `profiles/spongebob/analysis/symbols/` | **Fase 2**: símbolos automáticos (clases RTTI, vtables, Lua, ctors). Regenerar con `tools/symbolize/run.sh` |
| `tools/symbolize/`, `tools/dump_image.cpp` | Pipeline de simbolización; `tools/ghidra/ImportSymbols.java` los carga en Ghidra |
| `profiles/spongebob/generated/` | Corpus AOT (ignorado por git) |
| `docs/CODE_GUIDE.md` | Guía del código para humanos (mantenerla al día al añadir módulos) |
| `tests/test_main.cpp` | Tests del framework (`psprecomp_tests`, vía ctest) |
| `profiles/vcs/` | Perfil heredado de VCS (ignorado; no es parte de OceanCrab) |

## Variables `PSPRECOMP_*`

### Opciones de CMake

| Opción | Efecto |
|---|---|
| `PSPRECOMP_PROFILE` | Perfil a compilar (`spongebob`) |
| `PSPRECOMP_NULL_JUMP_CHECK` | Atrapa `jr`/`jalr` a 0 en código generado (ON por defecto en Debug) |
| `PSPRECOMP_GENERATED_OPT_LEVEL` | Nivel `-O` de las units generadas (0–3, default 2) |
| `PSPRECOMP_BUILD_TESTS` / `PSPRECOMP_BUILD_PROFILE_TESTS` | Tests del framework / del perfil |
| `PSPRECOMP_AOT_ASSUME_NO_WRITE_WATCH`, `PSPRECOMP_AOT_PRODUCTION_FASTPATHS` | Producción: ON por defecto en Release (−30 % de tiempo del juego), OFF en Debug (conserva `WATCH_WRITE` y contadores) |
| `PSPRECOMP_NATIVE_CPU` | `-march=native` (no portable; usar en builds locales) |
| `PSPRECOMP_LTO` | LTO (no probado: el corpus es enorme) |
| `PSPRECOMP_NATIVE_AVX2`, `PSPRECOMP_HOST_AVX`, `PSPRECOMP_MSVC_*` | Solo MSVC/Windows |

### Variables de entorno (runtime)

**Juego / workarounds**
- `PSPRECOMP_AUDIO` — activa salida de audio.
- `PSPRECOMP_CONFIG` — ruta alternativa al `.ini`.
- `PSPRECOMP_SIMULATE_BUTTON=<mask>` — OR de botones PSP en cada lectura de pad (pruebas headless).
- `PSPRECOMP_INPUT_SCRIPT=<first-last=mask[@lx:ly[:rx:ry]],...>` — botones (y stick izquierdo y derecho/cámara opcionales, 128 = centro) por rango de frames presentados.
  Llegar a gameplay en headless (saltando las cinemáticas de New Game con X; el hub aparece hacia el frame ~2340 en vez de ~7400):
  `1300-1305=0x8,1500-1505=0x4000,1700-1705=0x4000,1900-1905=0x4000,2100-2105=0x4000,2300-2305=0x4000,2500-2505=0x4000,2700-2705=0x4000,2900-2905=0x4000,3100-3105=0x4000`.
- `PSPRECOMP_MEMORY_STICK=<carpeta>|off` — tarjeta de memoria (`host/spongebob_savedata.cpp`). Default
  `~/.local/share/oceancrab/memstick`; con `PSPRECOMP_INPUT_*` o `SIMULATE_BUTTON` **no hay tarjeta** salvo que se indique
  (guardar cambia lo que ve una grabación). **En pruebas usar una carpeta del scratchpad, nunca la del usuario.**
- `PSPRECOMP_VERBOSE` — trazas por frame/cambio de hilo (`[thread] switch`, `[ge] enqueue`…), apagadas por defecto (~100 líneas/frame).
- `PSPRECOMP_FRAME_PROFILE` — ms por frame: juego / listas GE / Vulkan+copia / presentar / sueño del pacing / tiempo de GPU (+ comandos GE). Con `PSPRECOMP_GE_PHASE_DIAG` desglosa las listas GE. **Primer recurso para rendimiento** (no hay `perf` instalado).
- `PSPRECOMP_GE_LIST_DIAG` — histograma de opcodes GE, END que enlazan, FINISH+END y flujo de control de una lista.
- `PSPRECOMP_INPUT_RECORD=<file>` / `PSPRECOMP_INPUT_REPLAY=<file>` — graba cada lectura del control en una partida real y la
  reproduce en headless. **El juego es determinista** (verificado: grabación con pacing = reproducción sin pacing, posiciones
  idénticas). Pedirle al usuario grabaciones hasta niveles concretos para probar ahí en headless.
- `PSPRECOMP_FRAME_RATE=30|60|60@<frame>` — límite del motor (`[Timing] FrameRate`, F1 › Game): 60 (default) o el original de
  38.5 fps. **Las grabaciones `INPUT_REPLAY` anteriores al 2026-12-10 (p. ej. `hasta_nivel9.bin`) necesitan `30`**, o
  `60@2700` para pasar a 60 al terminar.
- `PSPRECOMP_GE_VERTEX_WORKERS=<n>` — hilos que decodifican vértices (default 3, o 1 con ≤ 4 hilos de hardware; 0 = en el hilo principal).
- `PSPRECOMP_PRESENT=sdl` — no presentar con Vulkan (por defecto la ventana es Vulkan y el backend hace blit + menú en el
  swapchain; offscreen y `PSPRECOMP_DUMP_FRAME` usan SDL). `PSPRECOMP_SDL_RENDERER=software|accelerated` elige el renderer de
  SDL en ese caso. **Probar la ruta Vulkan en headless:** `gamescope --backend headless -- env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=x11 ...`.
- `PSPRECOMP_NO_FRAME_PACING` — sin límite a tiempo real (**usar en pruebas headless**, van ~1.7× más rápido);
  `PSPRECOMP_PACE_DIAG` — imprime la razón tiempo virtual / reloj real.
- `PSPRECOMP_GE_UNSUPPORTED_DIAG` — trabajo del GE que el renderer descarta (incluye puntos/líneas que no llegan a Vulkan).
- `PSPRECOMP_GE_TEXTURE_LOG` — cada textura/estado de blend distinto la primera vez que se dibuja
  (con uvgen, matriz de textura, formato de framebuffer, alpha/depth test) y cada `WHITE FALLBACK`.
- `PSPRECOMP_GE_SKIP_TEXTURE=<addr,...>` — omite los draws con esas texturas (identificar objetos).
- `PSPRECOMP_GE_DUMP_TEXTURE=<addr>[,dir]` — vuelca la textura decodificada a `.pam`.
- `PSPRECOMP_GE_TRACE_TEXTURE=<addr,...>|all` — imprime cada draw de esas texturas (vértices, vtype, UV, paleta,
  material/luces, hash de huesos) para comparar cuadros buenos y malos.
- `PSPRECOMP_GAME_LOG` — imprime el log de debug del motor (`[game] ...`). **Primer recurso para depurar.**
  Cada línea termina con la función que la imprimió (símbolos de fase 2).
- `PSPRECOMP_SYMBOLS=<csv>` — mapa de símbolos para crash dumps/trazas (default `analysis/symbols/symbols.csv`; `0` lo apaga).
- `PSPRECOMP_OBJECT_DUMP=<vtable>:<size>:<every>[:dir]` — vuelca objetos vivos de una clase (mapear campos).
- `PSPRECOMP_PLAYER_RECORD=<file>` / `PSPRECOMP_OBJECT_RECORD=<file>:<vtable>:<size>[:...]` — graban botones + objetos cada frame mientras el usuario juega; analizar con `tools/symbolize/player_record.py`.
- `PSPRECOMP_PLAYER_LOG` — posición/yaw/velocidad del jugador cada segundo. Layout en `host/game/spongebob_player.hpp`.
- `PSPRECOMP_CAMERA_LOG[=all]` — rumbo/elevación/distancia de `CCameraStory` cada 30 actualizaciones (o cada una), con el
  stick derecho y el ángulo `+0x1C0`. **Cámara con el stick derecho** (`host/spongebob_camera_stick.*`): el stick viaja en
  `rx/ry` de la muestra del pad (grabaciones y co-op en línea); el hook de la cámara se instala la primera vez que se mueve.
- `PSPRECOMP_DISCORD=0|1`, `PSPRECOMP_DISCORD_IPC=<socket>`, `PSPRECOMP_DISCORD_LOG` — Discord Rich Presence
  (`host/spongebob_discord.*`, `[Discord] RichPresence`, F1 › Ocean Crab; CMake `OCEANCRAB_DISCORD_APP_ID`). Solo lee el juego;
  apagado en corridas headless salvo `=1`. **En pruebas usar `PSPRECOMP_DISCORD_IPC` con un Discord falso, nunca el del usuario.**
- `PSPRECOMP_MAX_DISPATCHES` — tope de dispatches (default 4 000 000 000).
- `PSPRECOMP_SPIN_YIELD_TICKS` — ticks con el mismo PC antes de forzar yield (default 4).

**Depuración del runtime / dispatch**
- `PSPRECOMP_TRACE`, `PSPRECOMP_TRACE_PC=<addr>`, `PSPRECOMP_TRACE_MEM`, `PSPRECOMP_TRACE_ON_ERROR`
- `PSPRECOMP_STRICT_PC_PROGRESS`, `PSPRECOMP_PROGRESS_EVERY=<n>`
- `PSPRECOMP_COUNT_PC=<lista de PCs>` (máx. 8; imprime `[count-pc]` al terminar; con `PSPRECOMP_NO_CHAIN=1` o no ve las llamadas encadenadas), `PSPRECOMP_REPORT_DISPATCH_COUNT`
- `PSPRECOMP_PROFILE_DISPATCH`, `PSPRECOMP_PROFILE_DISPATCH_START`, `PSPRECOMP_PROFILE_DISPATCH_COUNT`
- `PSPRECOMP_HLE_HISTOGRAM` — histograma de llamadas HLE por NID.
- `PSPRECOMP_CHAIN_DEPTH=<n>`, `PSPRECOMP_NO_CHAIN` — límite / desactivar encadenado directo.
- `PSPRECOMP_WATCH_WRITE=<addr>`, `PSPRECOMP_WATCH_WRITE_SIZE=<n>` — vigila escrituras a memoria guest.
- `PSPRECOMP_HEAP_DIAG`, `PSPRECOMP_REQUEST_ALLOC_DIAG`
- `PSPRECOMP_ENGINE_HEAP_DIAG[=<n>]` — heaps del motor (`CMHeapLocal`) en cada carga de nivel (y cada n cuadros): usado,
  bloques, libre y el hueco libre más grande. El heap principal mide ~18.8 MB; en el nivel 1 quedan ~4 MB.
  `PSPRECOMP_ENGINE_HEAP_BLOCKS=<bytes>` lista los bloques en uso de al menos ese tamaño en cada cambio de nivel y tras el
  `AllAssetClear` del motor (con `GAME_LOG`, que imprime `---MME: Post AllAssetClear: ... used: 2407556 blocks: 3` = sano).
- `PSPRECOMP_FILE_OBJECT_DIAG`, `PSPRECOMP_FILE_OBJECT_STOP_ON_NULL`
- `PSPRECOMP_WORLD_STREAM_DIAG`, `PSPRECOMP_WORLD_STREAM_STOP_AT_CALLBACK`, `PSPRECOMP_WORLD_STREAM_MANAGER=<addr>` (default `0x08E91200`)
- `PSPRECOMP_REALTIME_SPEED_DIAG`, `PSPRECOMP_REALTIME_SPEED_INTERVAL`

**Video / GE**
- `PSPRECOMP_DUMP_FRAME=<dir>` — vuelca frames presentados a `<dir>/frame_N.ppm`;
  `PSPRECOMP_DUMP_FRAME_AT=<n,n,...>` elige cuáles.
- `PSPRECOMP_GE_BACKEND`, `PSPRECOMP_INTERNAL_WIDTH`, `PSPRECOMP_INTERNAL_HEIGHT` (normalmente vienen del `.ini`)
- `PSPRECOMP_GE_STRICT`, `PSPRECOMP_GE_PHASE_DIAG`, `PSPRECOMP_GE_DIRECT_NONINDEXED_DRAW`
- `PSPRECOMP_GE_PARALLEL_VERTEX_DECODE`, `PSPRECOMP_GE_PARALLEL_VERTEX_THRESHOLD`, `PSPRECOMP_GE_PARALLEL_VERTEX_MAX_WORKERS`, `PSPRECOMP_GE_PARALLEL_TEXTURE_DECODE`
- `PSPRECOMP_GE_GPU_*`: `HW_TRANSFORM`, `HW_LIT`, `HW_CULL`, `STAGE_VERTICES`, `TEXTURE_CACHE_MB`, `TEXTURE_DECODE_LIMIT`, `COLOR_PREVIEW`, `GEOMETRY_DEBUG_COLORS`, `DUMP_VBLANK`, `FORCE_WHITE_VERTEX`, `SKIP_SOFTWARE_RASTER`, `SKIP_OWNED_RASTER`, `SKIP_DISPLAYED_RASTER`
- `PSPRECOMP_RASTER_THREADS`, `PSPRECOMP_RASTER_PARALLEL_PIXELS`
- `PSPRECOMP_DX12_*` — heredadas de VCS/DX12, no aplican en Linux.

**Audio**
- `PSPRECOMP_AUDIO_DIAG` (incluye bloques/pico de `sceAudioOutput2` por video), `PSPRECOMP_SAS_DIAG`, `PSPRECOMP_AUDIO_SUMMARY`
- `PSPRECOMP_MUTEX_DIAG` — create/lock/unlock/bloqueos de los mutex del kernel
- `PSPRECOMP_AUDIO_PREBUFFER_BLOCKS=<n>`, `PSPRECOMP_AUDIO_WAV=<ruta>` (graba la salida a WAV)

**Menú F1** (`host/spongebob_menu.cpp`, Dear ImGui v1.91.9b vía FetchContent, backend SDL_Renderer):
guarda en `SpongebobNative.ini` junto al ejecutable (`save_spongebob_setting`). Ojo: ese es el
.ini que el juego lee; `config/SpongeBobNative.ini` del repo NO se carga salvo con `PSPRECOMP_CONFIG`.
Barra: Ocean Crab | Settings (Audio, Controls, Graphics) | Game | Cheats | Character | Co-op | Developer.
- Character (`host/spongebob_appearance.cpp`, `[Appearance] Player1Skin = RRGGBB`…): colores por jugador. Repinta la
  textura de 16 colores de Bob; a qué jugador toca cada draw se sabe por la posición.
- Developer › Fly (F6, `host/spongebob_fly.cpp`, `PSPRECOMP_FLY=<cuadro>`): vuelo sin colisiones.
- Settings › Audio: volumen maestro / juego / cinemáticas (`[Audio] Volume, GameVolume, VideoVolume,
  MuteWhenUnfocused`), aplicado en `audio_output_submit`. Música de los niveles (`[Audio] LevelMusic` = vacío | `shuffle` |
  `SL05_bgm2.wav`; `host/spongebob_music.*`): el juego sigue leyendo **su** archivo (uno más grande deja al siguiente nivel sin
  memoria: "problem reading the disc") y el SAS cambia los datos de la voz que lo toca. Log `[music]`. No en co-op en línea.
- Settings › Controls: cámara con stick derecho/mouse (`[Controls] CameraStick`, `CameraStickSpeed`, `InvertCameraY`) y remapeo de teclado (`host/spongebob_keymap.cpp`, `[Keyboard]
  cross = Space, K`; teclas raras como `Scancode 51`).
- Game: pausa (bucle en el HLE de `WaitVblank`), avanzar cuadro, velocidad 25–300 % (el pacer ancla tiempo
  virtual a reloj real × velocidad), sin límite. `[Timing] PauseWhenMenuOpen`.
- Developer (`host/spongebob_menu_tools.cpp`): overlay de stats, Player, Entities (enemigos vivos vía
  `host/spongebob_world.cpp`), Textures (texturas del cuadro con Hide/Solo/Blink en vivo, vista previa y
  volcado; `host/spongebob_texture_inspector.cpp`), Game log (requiere `PSPRECOMP_GAME_LOG` o `[Diagnostics] CaptureGameLog`,
  al reiniciar) y visor de memoria. El menú corre en el hilo del guest: puede leer memoria directo.
- `PSPRECOMP_MENU_OPEN=1|<panel>[,<ventana>...]` (paneles: graphics, audio, controls, game, cheats, character, coop, developer;
  ventanas: stats, player, entities, log, memory, textures), `PSPRECOMP_WINDOW_SHOT=<bmp>`,
  `PSPRECOMP_WINDOW_SHOT_AT=<n>` (default 600) — probar el menú en headless.
- **Pruebas headless sin ventana: `SDL_VIDEODRIVER=offscreen`** (si no, se abre una ventana real en el
  escritorio del usuario).
- `PSPRECOMP_GAME_SPEED=<porcentaje>`, `PSPRECOMP_PAUSE_TEST=1` (pausa en el VBlank 100, avanza 5, sigue).
- `PSPRECOMP_TURBO=<primero>-<último>` mantiene Tab (turbo) en esos cuadros: con Tab el juego solo dibuja un cuadro cada
  16 ms de reloj real (`turbo_skip_next_frame`, `ge_draw_advance` salta los draws), ~3×.
- `PSPRECOMP_SETTING_AT=<cuadro>:<Sección>.<Clave>=<valor>[,...]` cambia ajustes a mitad de la corrida
  (`apply_spongebob_setting`, sin guardar). Los gráficos se aplican en vivo: `ge_gpu_backend_apply_live_settings()` rehace
  targets, readback y (si cambia el MSAA) render pass y pipelines entre cuadros.
- Reiniciar (F1 › Game › Restart, `game_control().restart`): el VBlank para la corrida y `main.cpp` vuelve a lanzar el
  programa, como el co-op; no en línea. `PSPRECOMP_RESTART_AT=<cuadro>` lo prueba (se borra al usarse).
- Dispositivos (F1 › Settings › Controls › Devices, `[Controls] Player1Device/Player2Device = auto|keyboard|controller1-4`):
  `pad_for_player`/`keyboard_is_player2` en `display_window_sdl.cpp`; hasta 4 controles abiertos.
- Ultrawide: solo en el renderer (`widen_for_ultrawide`). El juego recorta el escenario a ~1.4× su vista 16:9, así que el menú
  ofrece hasta 21:9; agrandar el aspecto del viewport (`+0x2C`, slot 9 `0x0899A498`) recortaba arriba y abajo.

**Co-op** (`host/spongebob_coop.cpp`, NOTES 2026-12-10 (6)): un solo mundo, jugador 2 = segundo `CSpongeBobEnt`
(`spongebob_puppet.cpp` + `spongebob_shared_world.cpp`). `PSPRECOMP_COOP=local[@<frame>] | host[:port] | join:<addr|código>[:port]` o
F1 › Co-op. **Online = lockstep**: las dos PCs corren el mismo juego desde el arranque y solo intercambian controles, así que
**nada propio de una PC (ajustes, trucos, reloj) puede cambiar la memoria del juego** (`coop_online()`; si cambia el protocolo,
subir `kProtocol`). Códigos de sala: `server/rooms/` (Worker de Cloudflare, solo presenta; STUN + hole punching en `host/spongebob_rooms.*`), `PSPRECOMP_COOP_ROOMS=<url>` / `[Coop] RoomServer` / CMake `OCEANCRAB_ROOM_SERVER`; probar con `npx wrangler dev`. Depuración: `PSPRECOMP_COOP_TEST_LAG=<ms>[:<% pérdida>]`, `PSPRECOMP_COOP_DELAY=<cuadros>`,
`PSPRECOMP_COOP_DUMP=<carpeta>@<tick>` (RAM de cada lado, para comparar tras un `DESYNC`), `PSPRECOMP_COOP_FROM=<frame>`
(el jugador 2 entra desde ahí; con `INPUT_REPLAY`), `PSPRECOMP_COOP_RESTART_TEST=<frame>`. `PSPRECOMP_INPUT_SCRIPT2` = guion
del jugador 2 local. El puppet se crea en cada carga de nivel (nunca a mitad: rompe el checkpoint).
**Pantalla dividida** (por defecto; `[Coop] Camera = split|shared`, `PSPRECOMP_COOP_CAMERA`; online decide el host y viaja en
el `Welcome`, y cada PC muestra su propia vista a pantalla completa: `coop_own_view()`): el `CCameraStory`
se actualiza dos veces por cuadro alternando la vista guardada de cada jugador; el backend Vulkan compone las mitades
(`ge_gpu_backend_set_split_view`) y el HUD ortográfico se corre con el viewport. `PSPRECOMP_SPLIT_LOG` traza la cámara.
Los aparatos (plataformas, trampolines, láseres, arcos) se enganchan por vtable en `kHooks`; `PSPRECOMP_VTABLE_PROBE=<vtable>,...`
cuenta las llamadas por slot de una clase (para encontrar por dónde se actualiza). Triggers con altura de salto
(`CTriggerEnt` +0x1E8, `CTriggerStatic` +0x1D0) ven al J2 (`Pick::Bouncy`, log `[coop] trampoline`), pero **los trampolines
de sl03 no son esos** (NOTES 2026-12-13 (2)): siguen sin funcionar para el J2.
El J2 recibe daño; a salud 0 (estado 15) vuelve junto al J1 a los 2 s. Reiniciar cámara: F10 / F1 › Co-op
(`PSPRECOMP_CAMERA_RESET_AT=<cuadro>` en headless).
Llamadas host→guest en
`host/spongebob_guest_call.hpp`. Depuración: `PSPRECOMP_FIND_STRING`, `PSPRECOMP_OBJECT_STRINGS`,
`PSPRECOMP_DUMP_WORDS` (ver `host/spongebob_world.cpp`).

**Minijuegos en red** (`host/spongebob_adhoc.*`, NOTES 2026-12-15 (9), F1 › Co-op › Mini games): ad hoc de la PSP emulado
(sceNet/sceNetAdhoc PDP/sceNetAdhocctl + `sceUtilityMsgDialog` que responde solo) sobre UDP; corre el código de red del propio
juego (menú Mini Games › Host a Game / Join a Game, hasta 4). El anfitrión reenvía paquetes y balizas entre invitados.
`PSPRECOMP_ADHOC=host[:port] | host-online | join:<dirección[:port] | código> | local` (27313; códigos con el servidor de salas,
versión `<ver>+mini`). **Local** = segunda copia del juego (`PSPRECOMP_SEAT=2`: se une por 127.0.0.1, segundo control aunque
no tenga el foco, sin sonido, tarjeta copiada a `<memstick>-player2`, mitad derecha); `PSPRECOMP_SEAT2_<X>` pasa
`PSPRECOMP_<X>` solo a esa copia (pruebas: su `INPUT_SCRIPT`, `DUMP_FRAME`). `PSPRECOMP_ADHOC_LOG` traza cada llamada.
Navegar en headless: `CHEAT_EVENT=4000:level=20` (menú Mini Games), anfitrión abajo+X, invitado abajo×2+X (ver `NOTES`).
**Post-procesado** (`host/spongebob_post_process.*`, `[PostProcess]`, F1 › Settings › Graphics): motion blur, bloom, FXAA,
color, viñeta, scanlines, tinte (`TintColor`), ondulación (`Warp`) y latido (`Pulse`)…, con presets normales y de miedo; solo en la ruta Vulkan.
**Accesibilidad** (`host/spongebob_accessibility.*`, `[Accessibility]`, F1 › Settings › Accessibility): filtros de daltonismo (Machado 2009 + daltonización) y alto contraste (Sobel + color) en `post.frag`; corren aunque `[PostProcess] Enabled` esté apagado (`record_post` usa ajustes neutros), solo Vulkan. **Subtítulos** (`host/spongebob_subtitles.*`): el disco no trae texto para 249 de 295 voces; se leen de
`<datos>/subtitles/<en|de>.txt` (`VOZ<tab>texto`, plantilla escrita a la primera voz, recarga al guardar) y salen al abrir
`sound/<nivel>_<idioma>/<VOZ>.wav` (`cut_level_file` → `subtitles_file_opened`), tanto como dura el VAG. **No escribir
transcripciones nosotros.** Fuente Roboto de ImGui embebida (`host/embed_font.cmake`). `PSPRECOMP_SUBTITLE_LOG` traza cada voz.
**Dificultad** (`host/spongebob_difficulty.*`, `[Difficulty]`, F1 › Game): `difficulty_tick` desde `cheats_tick`; salud del
jugador (tope 2/1, fácil devuelve un golpe de cada dos), vida de enemigos ×2/×3 la primera vez que se ven a 2, vidas que no
bajan. Apagada en co-op en línea (escribe memoria). `PSPRECOMP_DIFFICULTY_LOG`. `hasta_nivel9.bin` no recibe golpes: fácil y
KeepLives están sin probar en headless.
**Speedrun** (`host/spongebob_speedrun.*`, `[Speedrun] Timer/Splits/LiveSplit`): `speedrun_tick` desde `cheats_tick`; empieza al
entrar a un nivel, split al cambiar `world_level_name()`, termina con la película `gameoutro*` (session+0xCC); cliente TCP de
LiveSplit Server (`starttimer`/`split`/`reset`/`setgametime`). Solo lee memoria.
**Logros** (`host/spongebob_achievements.*`, F1 › Game): 16 propios, `achievements_tick` desde `cheats_tick`, guardados en
`<datos>/achievements.txt` (`PSPRECOMP_ACHIEVEMENTS`, `PSPRECOMP_ACHIEVEMENTS_LOG`). Enemigo derrotado = vida a 0 o desaparece
tras un golpe en el mismo nivel; `hasta_nivel9.bin` solo los golpea una vez (2→1): sin verificar.
**Gamepad** (`host/spongebob_gamepad.*`, `[Gamepad] cross = a`…, `Rumble`, `Gyro`): remapeo en `pad_buttons`
(`display_window_sdl.cpp`; -2/-3 = gatillos), vibración desde `gamepad_tick` (lee salud/vidas/enemigos), giroscopio sumado a
`camera_x/y` (`add_gyro_camera`). En headless no hay controles: vibración y giroscopio sin probar con hardware.
**Paquetes de texturas** (`host/spongebob_texture_pack.*`, `[Mods] TexturePack/DumpTextures`): en `prepare_texture` del backend
Vulkan; nombre = FNV-1a de tamaño + píxeles RGBA del nivel 0 (`<16 hex>.png`), `<datos>/mods/textures/**` (`PSPRECOMP_TEXTURE_PACK`),
volcado a `mods/dump` (`PSPRECOMP_TEXTURE_DUMP`, PNG con alfa: `write_png(..., alpha)`); cambiar de paquete sube la generación y las
texturas se decodifican otra vez al dibujarse. Sin imágenes en el paquete no se calcula el hash.
**Experiencia original** (F1 › Settings › Graphics, `apply_original_experience` en `spongebob_menu.cpp`): 1x, nearest, escala entera, sin efectos, 38.5 fps y la rejilla del LCD (`[Display] LcdGrid`, `record_lcd_grid` en `ge_gpu_backend_vulkan.cpp`: se multiplica sobre el swapchain tras el blit, antes del menú). **Oclusión ambiental y rayos de luz** (`AmbientOcclusion`, `LightRays`; `DepthEffects` en `ge_gpu_backend_vulkan.cpp`): se dibujan
dentro del cuadro, entre el mundo 3D y el HUD (primer draw plano/ortográfico tras los de perspectiva en el target mostrado), desde
la profundidad: distancia a media resolución (R32F) → AO + rayos (RGBA8) → mezcla `color*ao + luz*rayos`. La dirección de la luz
sale de `ge_gpu_backend_observe_camera`; ~1 ms de GPU. No en pantalla dividida. `PSPRECOMP_DEPTH_FX_LOG` imprime sol/cámara.
**Shaders propios** (`host/spongebob_user_shader.*`, F1 › Settings › Graphics › Custom shader, `[PostProcess] Shader`,
`ShaderParam1..4`): GLSL de `<datos>/shaders` (`PSPRECOMP_SHADERS`; se crea con 4 ejemplos y un README) compilado al vuelo con
glslang (FetchContent, estático) y dibujado como pasada extra tras el posprocesado (`record_user`); se recompila al guardar
(revisa el archivo cada 0.5 s), acepta `mainImage` de Shadertoy. Log `[shader]`. **Distancia de dibujo** (F1 › Settings › Graphics): `[Rendering] DrawDistance` = escenario (far del `CPSPViewport` `+0x34`,
puntero en `0x08BC573C`, + far/niebla del GE), `ObjectDistance` = entidades (globales `0x08A7D514/24`; 0 = igual), ambas del
anfitrión en línea; `DistantDetail` salta mallas lejanas pequeñas antes de decodificarlas (`ge_draw_is_distant_detail`,
`PSPRECOMP_DISTANT_DETAIL_LOG`). **Colisión de los niveles cortados**: se genera desde el escenario (`scenery_triangles`/`merge_collision` en `host/spongebob_cut_levels.cpp`, NOTES 2026-12-16; `PSPRECOMP_CUT_COLLISION_LOG`). **Niveles y checkpoint** (`host/spongebob_level.*`, F1 › Game): F3 vuelve
al último checkpoint, "Level select" carga cualquier nivel; online van como eventos de truco
(`PSPRECOMP_CHEAT_EVENT=<cuadro>:checkpoint|level=<índice>`). **Modo foto** (`host/spongebob_photo.*`, F2): cámara libre en el
renderer (no toca la memoria), sin HUD, mundo congelado (online viaja en `kCheatFreeze`), filtros propios y PNG en
`<datos>/photos` (`PSPRECOMP_PHOTOS`); `PSPRECOMP_PHOTO_TEST=<cuadro>` lo prueba en headless.

**Cheats** (`host/spongebob_cheats.{hpp,cpp}`, aplicados en `cheats_tick`, que vive en `spongebob_cheats.cpp`): salud/vidas infinitas, moon jump (J: saltos infinitos; `PSPRECOMP_MOON_JUMP=1`),
llevar al jugador 2 al 1 / al 1 al 2 (F8/F9),
turbo (Tab, sin pacing), guardar/cargar posición (F5/F7), velocidad de movimiento (suma (k−1)× el
desplazamiento propio del jugador: `kMaxSpeed` se reescribe cada cuadro desde una constante compartida),
un golpe derrota (enemigos reales a 1 de vida), editor de vidas/puntos y teletransporte. La posición
autoritativa está en el `CSPRigidBody` (`player+0x138`), no solo en la matriz del jugador.
**Online** viajan en el `Pad` de cada jugador (`PlayerCheats`: banderas, velocidad, un evento por tick con valor) y las dos
PCs los aplican en el mismo tick, cada uno a su Bob Esponja; `PSPRECOMP_CHEAT_EVENT=<cuadro>:save|load|p2top1|p1top2|camera|lives=N|score=N|health|moon,...`
los dispara en headless (también online). Turbo, vuelo y el teletransporte de Developer siguen siendo solo locales.
`PSPRECOMP_CHEAT_TEST=1` los prueba en headless (con `PSPRECOMP_INPUT_REPLAY=hasta_nivel9.bin`, desde el
cuadro 5100: velocidad `PSPRECOMP_CHEAT_TEST_SPEED` (200), un golpe, vidas 42 / puntos 1234).

**Host (`SPONGEBOB_*`)**: `SPONGEBOB_WINDOW_SCALE`, `SPONGEBOB_VULKAN_VALIDATION`,
`SPONGEBOB_HUD_DIAG`, `SPONGEBOB_GE_NO_DEFER`.

Para la lista exacta: `grep -rn 'getenv("PSPRECOMP_' src include tools profiles/spongebob/host`.
