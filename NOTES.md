# PSPRecomp — SpongeBob Notes

## Estado actual (2026-09-28)

- El juego bota y ejecuta su main loop (40M+ dispatches sin crash).
- `madd`/`maddu`/`msub`/`msubu` lowered.
- Yield cooperativo rompe deadlocks de busy-wait (análogo al "blr yield" de Wii).
- **Aún NO renderiza** (frames=0, `fb=0x00000000`).

## Fix: yield cooperativo (commit `f273833`)

El starvation hook detecta un PC repetido `PSPRECOMP_SPIN_YIELD_TICKS` ticks
(default 4) y fuerza `activate_next_thread()`, cediendo al worker listo.
Rompió 3 busy-waits: `0x08971930`, `0x08909D64`, `0x08905C60`.

## Diagnóstico del ciclo de vida de threads (run 9)

### Secuencia observada
1. `module_start` (uid 1) crea el **main game thread** (uid 2, entry `0x08804238`,
   prio 32, stack 512KB), lo arranca y sale vía `jal 0x00000000` (a0=2 →
   exit_status=2). Hand-off limpio, ya rastreado (sin `WARN: untracked`).
2. El main thread (uid 2) crea dos workers:
   - uid 3: entry `0x08909C8C` (prio 19, stack 2048).
   - uid 4: entry `0x08971878` (prio 16, stack 3072) — worker de audio.
3. Se rompen 3 busy-waits con spin-yield; 732 switches round-robin uid 2 ↔ uid 3.
4. `all PSP threads completed` (EXIT=4) — pero uid 2/3/4 **NO logean "complete"**.

### Hallazgo clave
uid 2/3/4 salen **sin log "complete"** → probablemente por
`sceKernelExitDeleteThread` (`0x809CE29B`), que hace `erase` del thread y
**no tiene log**. Solo se instrumentó `complete_current_thread` y
`sceKernelExitThread` (`0xAA73C935`).

### Próximo paso
1. Añadir log a `sceKernelExitDeleteThread` (`0x809CE29B`) para confirmar
   por qué sale el main thread (uid 2).
2. Decidir: (A) idle-loop — no parar al quedarse sin threads, procesar
   callbacks/VBlank hasta que aparezca un thread nuevo; o (B) arreglar la
   salida prematura del main thread.

## Línea de tiempo de la sesión

- Run 5: fix `madd` → el juego ejecuta 10M dispatches (tope de seguridad).
- Run 6: tope configurable (`PSPRECOMP_MAX_DISPATCHES`, default 4B) → main loop.
- Run 7: instrumentación GE/display → **no renderiza** (frames=0), busy-wait en `0x08971930`.
- Run 8 (análisis): el busy-wait espera `[[0x8A82704]+224] != 2` (decode de audio asíncrono).
- Run 9: yield cooperativo + registro de uid 1 → main thread (uid 2) sí existe,
  pero sale sin "complete".

## Sesión 2026-09-29 — wiring de renderizado (command walker GE + present)

### Implementado
- **Command walker de display lists** en `spongebob_profile.cpp`:
  - Constantes de opcodes GE (`kGeCommand*`), `ge_relative_address()`,
    `execute_ge_list()`.
  - Decodifica NOP / VertexAddr / IndexAddr / Primitive / BBox / Jump / BBoxJump /
    Call / Return / End / Signal / Finish / Base / OffsetAddr / Origin; guarda
    `ge_state.commands[op]` y consume matrices/morph (0x2A–0x3F) vía
    `update_ge_transform_state`. Renderiza con `render_ge_primitive()`.
  - Ejecución **síncrona** en `ge_list_enqueue` (espejo del path sync de VCS).
- **Present wiring**:
  - `sceDisplaySetFrameBuf` → `ge_gpu_backend_set_display_framebuffer()`.
  - `sceDisplayWaitVblank*` → `spongebob_profile_tick()` (drain GE + present) antes
    de dormir.
  - `present_display_frame()`: prefiere el readback del backend GPU
    (`finish_color_frame` + `game_frame_rgba` + `display_window_present_rgba`);
    fallback al blit por software (`display_window_present` sobre VRAM).
- `spongebob_profile_tick()` ahora drena la cola GE y presenta.

### Validación
- `-fsyntax-only` OK, compilación + link de `SpongeBobNative` OK (ninja).
- Smoke test headless (`SDL_VIDEODRIVER=dummy`, 60M dispatches, 150s):
  - Bota, crea threads uid 2/3/4.
  - **`[ge] enqueue list=0x08A59300`** → el walker ejecuta la lista sin error
    (no hay `rasterizer failed` ni `safety limit`).
  - `[ge] sync` / `[ge] draw_sync` OK.
  - Después de `[thread] start uid=4` (worker de audio), **se queda girando**:
    `frames=0 enqueues=1 draws=1 fb=0x00000000` repetido.

### Bloqueador real para el primer frame (NO es el rendering)
El juego **nunca llama `sceDisplaySetFrameBuf` ni `sceDisplayWaitVblank*`**: se
queda esperando el decode de audio asíncrono tras crear el worker de audio
(uid 4, entry 0x08971878). Coincide con run 8: busy-wait en
`[[0x8A82704]+224] != 2`. Los stubs de `sceAtrac3plus`/`sceAudio` devuelven 0 y
probablemente el worker nunca marca el flag "decode completo", así que el main
thread no avanza al render loop.

### Próximo paso
1. Instrumentar los stubs de audio (sceAtrac3plus + sceAudio) para ver cuál NID
   llama el worker uid 4 y qué flag espera el main thread (`0x8A82704+224`).
2. Hacer que el stub apropiado señale "listo" (o que el poll avance) para
   desbloquear el paso al render loop → entonces sí entra SetFrameBuf + present.

## Sesión 2026-09-29 (2) — diagnóstico con histograma HLE + IoFileMgr

### Instrumentación
- Añadido `runtime.report_hle_histogram(100)` en `main.cpp` (gated por
  `PSPRECOMP_HLE_HISTOGRAM=1`). Resuelve el nombre de cada NID vía `nids_`.

### Resultado del histograma (3M dispatches)
El juego **NO** está girando en audio. Los NIDs dominantes son de **file I/O**:
- `sceIoGetstat` (0xACE946E8): **444k** llamadas.
- `sceIoWrite` (0x42EC03AC): 222k.
- `StdioForUser` 0xA6BAB2E9: 222k.
- `sceUmdGetDriveStat` (0x6B4A146C): 111k.

Audio apenas: `sceAudio:0x5EC81C55` (4×), `sceSasCore:0x42778A9F` (1×),
**cero `sceAtrac3plus`**. El worker uid 4 no es el cuello de botella.

### Qué sondea el main thread (uid 2)
`sceIoGetstat` en bucle sobre **`fonts.pkg`** en 4 rutas (ra=0x089AEAF8):
1. `disc0:/PSP_GAME/USRDIR/pkg/fonts.pkg`
2. `disc0:/PSP_GAME/USRDIR/sound/common/pkg/fonts.pkg`
3. `disc0:/PSP_GAME/USRDIR/sound/music/pkg/fonts.pkg`
4. `pkg/fonts.pkg`

### Fix aplicado
`sceIoGetstat` ahora rellena un `SceIoStat` real (mode/attr/size, 0x58 bytes) y
devuelve `ENOENT` (0x80010002) si el archivo no está en el host (port de VCS).

### Bloqueador real → **assets no extraídos**
`profiles/spongebob/original/` **solo contiene `ULUS10478_EBOOT.ELF`** — no hay
`PSP_GAME/USRDIR/`. El juego espera `fonts.pkg` en el disco (UMD) y reintenta
para siempre aunque `sceIoGetstat` devuelva ENOENT. Es un problema de **datos**,
no de código.

### Próximo paso
1. Extraer los assets del juego (contenido de `PSP_GAME/USRDIR`) a
   `profiles/spongebob/original/PSP_GAME/USRDIR/` — mínimo `pkg/fonts.pkg`.
2. Implementar `sceIoOpen`/`sceIoRead`/`sceIoClose` (Fase C) para que, una vez
   presente el archivo, el loader pueda leerlo y avanzar al render loop.

## Sesión 2026-09-29 (3) — extracción de assets + IoFileMgr mínimo

### Extracción de assets
- ISO UMD en `/run/media/arce/BIG_GAMES/.../Spongebob_Truth_Or_Square_USA_PSP.iso`
  (1.4 GB, ISO9660 en sector 16). `bsdtar` no lo lee; usado `pycdlib` (pip) para
  listar y extraer.
- Extraído `PSP_GAME/` (1.3 GB, 968 archivos) a `profiles/spongebob/original/`.
  `USRDIR/{movies,movies_de,moviescom,pkg,sound}` + `SYSDIR` + `PARAM.SFO`.
- `game_root` por defecto apunta a `out/.../profiles/spongebob/original/...`;
  creado symlink `out/spongebob-config-test/profiles/spongebob/original` →
  `profiles/spongebob/original` para que el binario encuentre los assets.

### IoFileMgr mínimo (Fase C)
- `sceIoOpen` (0x109F50BC), `sceIoRead` (0x6A638D83), `sceIoClose` (0x810C4BC3),
  `sceIoWrite` (0x42EC03AC) implementados con `std::fstream` + `FileTable`
  (fd → stream). Port mínimo de VCS.

### Resultado — el juego ya renderiza
- Carga en orden `fonts.pkg`, `scripts.pkg`, `common.pkg`, `strdb_en.pkg`,
  `logos.pkg`, ... (los 968 assets).
- Entra al main loop (uid 2/3/4 conmutando) y **enqueue 598+ display lists GE**
  (`enqueues=926 draws=926` y subiendo), con `sceGeDrawSync`.

### Bloqueador final para el primer frame → display no se presenta
- `[frame] frames=0 ... fb=0x00000000`: **`sceDisplaySetFrameBuf` NO se llama**
  (o con framebuf 0) y **`sceDisplayWaitVblank*` tampoco**. El path de present
  (`wait_vblank` → `spongebob_profile_tick` → `present_display_frame`) nunca
  dispara porque `display_state.frame_buffer == 0`.

### Próximo paso
1. Ver por qué el main loop no llama `SetFrameBuf`/`WaitVblank`: revisar
   `sceDisplayGetFrameBuf` (0xEEDA2E54) y los 8 NIDs de sceDisplay; quizá el
   swap de buffer va por callback (`WaitVblankStartCB`) o por `sceDisplaySetFrameBuf`
   con sync distinto.
2. Posible fix: presentar desde `sceGeDrawSync`/starvation hook en vez de
   `wait_vblank`, o inicializar `display_state.frame_buffer` a un buffer válido.

## Sesión 2026-09-29 (4) — 🎯 PRIMER FRAME RENDERIZADO

### Causa raíz del display muerto
`register_other_stubs()` (llamado **después** de `register_display_hle`) incluía
los 5 NIDs de `sceDisplay` en `kOtherStubs` y los **sobrescribía** con stubs
genéricos (return 0):
- `0x0E20F177` SetMode, `0x289D82FE` SetFrameBuf, `0x46F186C3` WaitVblankStartCB,
  `0x984C27E7` WaitVblankStart, `0x9C6EAAD7` GetVcount.

Como `register_hle` sobreescribe, el handler real de SetFrameBuf/WaitVblank nunca
se ejecutaba: `display_state.frame_buffer` quedaba en 0 y el present no disparaba.
(El histograma mostraba `count=4` en SetFrameBuf pero `[display] framebuf` = 0
porque iba al stub genérico.)

### Fix
- Quitados los 5 NIDs de `sceDisplay` de `kOtherStubs`.
- Añadido `sceDisplayGetVcount` (`0x9C6EAAD7`) en `register_display_hle`,
  devolviendo `virtual_time_us / kVblankPeriodUs` (contador monotónico).

### Resultado
- `[display] framebuf=0x04000000` ↔ `0x04044000` (doble buffering, 512×272).
- **191 frames presentados** (`frames=191`), 193 GE draws, pacing vblank
  (`wait_vblank count=100`), cero errores de rasterizer.

### Nota siguiente
Tras ~191 frames el main loop cede y el worker de audio (uid 4) queda girando
en `0x08A09B4C` — siguiente fase: audio (Fase E, sceSasCore/sceAudio ya semi-hechos).

### Tooling de verificación visual
- `PSPRECOMP_DUMP_FRAME=<dir>`: vuelca los frames presentados (en los counts
  1, 40, 80, 120, 160, 190) a `<dir>/frame_N.ppm` para inspeccionar el contenido
  sin display (headless). Confirma que se renderiza contenido real (texto/logos),
  no solo clear o pantalla negra. Los PNG se derivan con ffmpeg y van en `dumps/`
  (ignorado por git).

## Sesión 2026-09-29 (5) — sceAudio mínimo (Fase E) + gap de codegen

### sceAudio (reserve + output + pacing)
- Añadido `AudioChannelState` + `audio_channels[8]` y `register_audio_hle()`:
  - `sceAudioChReserve` (0x5EC81C55), `sceAudioOutputBlocking` (0x136CAF51),
    `sceAudioOutputPannedBlocking` (0x13F592BC), `sceAudioOutput` (0xE2D56B2D).
  - `audio_queue_buffer` (pacing en la línea de tiempo virtual) + `suspend_for_wakeup`
    para que el worker de audio duerma en vez de girar.
  - Envía PCM a `audio_output_submit` cuando `PSPRECOMP_AUDIO` está activo.
- Se registra **después** de `register_other_stubs` (sobrescribe los stubs).

### Resultado
- El worker de audio ya no gira: `sceAudioOutput*` 2081×, `__sceSasCore` 2081×.
- El juego avanzó de **191 → 713 frames** (mucha más carga/loading).

### Nuevo bloqueador → gap de codegen
- `Runtime stopped: Unsupported ... 0x00000000 at 0x0892802C: invalid internal
  function entry`. `0x0892802C` **no está** en `ULUS10478_report_functions_auto.csv`
  → el `--auto` codegen no generó esa entrada (probable salto computado / jump
  table no resuelto).

### Próximo paso
1. Investigar `0x0892802C`: añadir como seed en `functions.csv` y regenerar el
   corpus AOT (o ver si es un salto computado que el análisis perdió).

## Sesión 2026-09-29 (6) — detección de jump tables / funciones tras salto

### Causa raíz del gap de codegen
`0x0892802C` era una entrada de **jump table** (`j 0x0891C8D4`, precedida de otro
salto). El análisis (`collect_initial_seeds` en `program_analysis.cpp`) solo
sembraba targets de `jal` y punteros R_MIPS_32 relocados — NO detectaba entradas
de jump table ni funciones alcanzadas por salto computado (`jr $reg`).

### Fix (reusable en el framework)
En `collect_initial_seeds`:
1. Sembrar también targets de `j` (tail calls) — `direct_j_target`.
2. Sembrar la **dirección** de cualquier instrucción inmediatamente después de un
   salto sin enlace (`j`/`jr`, con su delay slot) — `after_jump_entry`. Cubre:
   - entradas de jump table (`j`/`jal` consecutivos);
   - funciones alcanzadas por puntero/computed jump (prólogo `addiu $sp,...` tras
     `jr $ra`).

### Resultado
- `0x0892802C` y `0x08828268` ahora están en el corpus (units 0009/0001).
- El juego avanza más allá de cada gap (719 frames), pero van apareciendo más
  gaps de salto computado — el fix general los cubre en una sola pasada de
  regeneración.

### Nota
Regenerar el corpus + recompilar las 20 units lleva ~1 h (units de ~3.4 MB con
-O2). Es un costo único por cambio en `program_analysis.cpp`.

## Sesión 2026-09-29 (7) — "problem reading the disc" (estado UMD)

### Síntoma
El juego mostraba su pantalla de error **"there was a problem reading the disc,
press any button to try again"**, con el font del juego (¡el text rendering
funciona perfecto!). NO es crash: es el error handling del propio engine.

### Causa raíz
`sceUmdGetDriveStat` devolvía `2` (solo "media presente", sin bit de "ready"), y
`sceUmdCheckMedium` devolvía `0` (stub genérico). El juego lo interpretaba como
"disco no listo" y mostraba el error.

### Fix
- `sceUmdGetDriveStat` (0x6B4A146C) → devuelve `0x32` (media + ready + reading),
  igual que VCS.
- `sceUmdCheckMedium` (0x46EBB729) → devuelve `1` (igual que VCS).

### Resultado
El juego avanza más (1712 frames) y el contenido evoluciona (loading → pantalla
con logo naranja + azul claro #73BDFF). El error de disco ya no bloquea.

### Próximo paso
`sceCtrl` (input): la pantalla de error pide "press any button", y el juego en
general necesita input. Los stubs de sceCtrl (0x1F4011E6, 0x1F803938, 0x3A622550)
devuelven 0.

## Sesión 2026-09-29 (8) — sceCtrl (input) + confirmación del estado

### Diagnóstico (logging UMD + ctrl)
- `[umd] CheckMedium/Activate/WaitDriveStat/GetDriveStat` se llaman **una sola
  vez** y pasan (0x32, 1, 0, 0). El fix de UMD funciona.
- `[ctrl] pad` se llama repetidamente (el juego sondea input). Confirma que el
  juego quedó esperando "press any button", NO re-chequeando el UMD.

### sceCtrl implementado
- `sceCtrlSetSamplingMode` (0x1F4011E6) → 0.
- `sceCtrlPeekBufferPositive` (0x3A622550) y `sceCtrlReadBufferPositive`
  (0x1F803938) → rellenan `SceCtrlData` (16 bytes) desde `display_window_input()`:
  TimeStamp, Buttons (bitmask PSP), Lx/Ly, rx/ry.

### Verificación visual (para el usuario)
Correr LIVE (sin SDL_VIDEODRIVER=dummy) y presionar un botón → el juego debería
salir de la pantalla "press any button" y continuar.

## Sesiones 2026-10-26/27 — menú principal y workarounds de Bink (resumen)

Reconstruido a partir de los commits; esas sesiones no se anotaron en su momento.

- `190f8d3`: se corrigió el mapeo de `game_root`, se añadió `sceIoLseek` y los
  `.bik` se saltan en modo headless → **llega al menú principal**.
- Bink (videos enlazados estáticamente en el EBOOT): pruebas sucesivas con un
  header falso (`db7bb46`, `5413cdb`, `b6ee145`: tamaño 44, frames 1 → 0). La
  solución estable fue `faef3e8`: hook a `sub_08943694` (accessor del Movie
  manager) que devuelve un objeto Movie falso en RAM guest, con una vtable que
  reporta "completo". Va condicionado a `PSPRECOMP_SKIP_BIK`.
- `63f7718`: Memory Stick falso; el diálogo de savedata termina al instante.
- `9f22e2d`: `sub_08943060` → 0. El fondo animado del menú lee la lista
  `obj+0x180`, que se llena desde `menu_bkg.pvs`, y ese archivo no existe suelto
  (las mallas están dentro de `mm.pkg`).
- Después de "New Game", los personajes 3D no se crean: en la cadena de
  constructores `0x0894C094 → 0x0894E4E4 → 0x08956928` llega `this = null`
  porque `operator new` (`0x089C4998`) devuelve 0. Pendiente: rastrear el heap.

## Sesión 2026-11-20 — docs, CI, null-jump check y VFPU vi2x

### Proyecto / docs
- Se reescribió el README (banner, estado, pasos de build, **roadmap**) y se
  añadieron `CLAUDE.md`, `CONTRIBUTING.md`, `THIRD_PARTY.md` y
  `docs/ENVIRONMENT.md`. CI con GCC y Clang en un contenedor Arch.
- **Fases del proyecto** (ver README → Roadmap): (1) recompilar bien
  (corrección: VFPU y quitar hacks), (2) entender el código (simbolizar
  estructuras y pasarlas a overrides nativos), (3) extras (mejoras, mods,
  co-op online, otras plataformas).

### Depuración
- `cf37156`: `PSPRECOMP_NULL_JUMP_CHECK` atrapa `jalr` y `jr $reg≠ra` a 0 y llama
  a `Runtime::null_indirect_jump`, que vuelca los GPR. `jr $ra` queda exento
  porque las entradas de thread regresan legítimamente a `ra=0`. ON por defecto
  en Debug.

### VFPU
- Un escaneo del `.text` con el decoder encontró que **`vi2s` era la única
  instrucción VFPU que el codegen no manejaba**: 64 sitios en
  `0x089D5DE8–0x089D6D68`, el camino de audio de Bink de float a PCM s16
  (`vscl → vf2iz → vi2s.q → sv.q`).
- `11c2c47`: `OpcodeKind::Vi2x` + `execute_vfpu_vi2x` (con prefijos de origen y
  destino) + codegen + tests.
- El corpus anterior es del 2026-11-15 (anterior a vi2x). Se regeneró y
  recompiló en esta sesión.

### Próximo paso
1. Probar "New Game" **sin** `PSPRECOMP_SKIP_BIK` para ver si Bink decodifica de
   verdad.
2. Si funciona, retirar uno por uno los hooks falsos de Movie/Bink.
3. Rastrear el `operator new` que devuelve 0 en la creación de personajes.

## Sesión 2026-11-20 (2) — Bink corre nativo; bugs del scheduler

- El corpus ya incluía `vi2x` (`rewritten units: 0`); se recompiló igual.
- **Sin `PSPRECOMP_SKIP_BIK`**, el main thread (uid 2) saltaba a 0 en el IDCT
  de Bink (`0x089E58C8`) y el runtime lo daba por terminado. Causa:
  `yield_current_thread` (que solo usa el spin-yield) guardaba
  `pc = $ra`, como si viniera de una HLE, cuando en realidad estaba en un
  boundary arbitrario. Eso forzaba un retorno prematuro. Fix: retomar en
  `ctx.pc` (`a48f903`).
- Ese bug era el que "hacía funcionar" los hooks de SKIP_BIK: no ponían
  `ctx.pc = ra` y se ejecutaban en loop hasta que el spin-yield los sacaba.
  Fix: retorno explícito (`6d1b87d`). **Regla: todo `register_function` debe
  setear `ctx.pc`.**
- Segundo cuelgue: `sceKernelExitDeleteThread` no despertaba a quien estaba en
  `sceKernelWaitThreadEnd`. Bink crea un helper por video (entrada `0x089CCAE4`)
  y el main lo espera. Fix en `a5e200b` (además, el waiter recibe el exit status
  en v0).
- Resultado: nick.bik → thq.bik → blt.bik → title screen "Press Start", sin
  hooks. Con SKIP_BIK también llega al title.
- **Abierto:** los videos se ven solo en luminancia y en un canal (verde en
  nick, rojo en Barking Lizards). Sospechas: la conversión YUV→RGB (¿VFPU mal
  bajado?) o el formato de textura/CLUT con el que el juego sube el frame al GE.
- **Abierto:** ~1 950 sitios `vfpu0/vfpu3/vfpu/cop2 not lowered` en el corpus,
  más ~6 900 `unknown`; probablemente sean datos decodificados como código.
  Auditarlos.
- Nuevo: `PSPRECOMP_DUMP_FRAME_AT=<n,n,...>` (`d579f2a`).

## Sesión 2026-11-20 (3) — 🎯 New Game llega a gameplay

- El usuario confirmó en vivo que los videos se ven (sin azul, sin audio) y que
  New Game reproduce la cinemática y truena al terminar.
- Para reproducirlo en headless se añadió `PSPRECOMP_INPUT_SCRIPT` (ver CLAUDE.md
  para el guion que llega a gameplay).
- Crash en `0x08943728`: `sub_08943694` dereferencia el 0 que devuelve
  `0x089A7690` (búsqueda de recurso; llama al printf de debug si falla).
- **`PSPRECOMP_GAME_LOG`**: hook a `sub_089C9E34`, el printf de debug del motor
  ("Whiptail Engine"). El log dijo directamente:
  `CWGraphics3D::LoadMesh - Could not load patrick.msh` (el archivo sí está en
  hub.pkg/lvlcmn.pkg).
- Causa raíz: `CPSPSystem::InitializeHeap` crea una FPL de
  `MaxFreeMemSize - 1 MiB`; el HLE devolvía 8 MiB fijos → heap de 6.6 MiB. Fix
  (`e023fe3`): memoria libre real (arena desde `0x08B70000`), reuso de stacks
  de threads borrados y objeto Movie falso movido a scratch. Heap: 19.5 MiB.
  Esto también explica el viejo `operator new` → 0 al crear personajes.
- Resultado: hub (la casa de Bob Esponja) con HUD y Patrick; 32k+ frames sin crash.
- Pistas falsas descartadas: `[io] open/read/getstat` se truncan tras 30 líneas
  (`traced < 30`); `sceIoReadAsync/PollAsync` (stubs) solo los usa el módulo de
  E/S de Bink (`0x089E9xxx`), no el cargador de paquetes.
- Abierto: Bink sin canal azul; "Bink audio thread" (entrada `0x089CCAE4`)
  termina al instante → videos sin audio. Overrides con `register_function` no
  atrapan llamadas que caen dentro de la misma unit (goto interno).

## Sesión 2026-11-20 (4) — 🏁 juego completable

- Crash al pegar en el nivel 1: `Unsupported 0x0043002E at 0x0897AA94`. El
  decoder tenía `msub/msubu` en SPECIAL funct `0x1E/0x1F`, pero en Allegrex van
  en `0x2E/0x2F` (`0x1E/0x1F` no aparece en el `.text`; `0x2E` aparece 9 veces).
  Fix en el decoder + tests (`680441d`), corpus regenerado (6 units, ~6 min de build).
  La msub está en `sub_0897AA30` (llamada por puntero), en un cálculo de índice
  envuelto (`LO = t1 - v0*v1`).
- El usuario jugó los 3 primeros niveles, usó el cheat de niveles desbloqueados,
  pasó el nivel final y llegó a los créditos y la cinemática final. Los minijuegos funcionan.
- Abierto (por prioridad): láseres de seguridad del museo (nivel 3) sin textura;
  velocidad del juego acelerada; agua y arcoíris raros; un modelo del nivel 1;
  Bink sin canal azul ni audio.

## Sesión 2026-11-21 — velocidad (pacing) y láseres

- Láseres del museo: `PSPRECOMP_GE_UNSUPPORTED_DIAG` no registró sprites 3D
  descartados. El log del motor muestra `PVS mesh not found: sl03_*.msh` (13
  mallas que de verdad no están en sl03_bms.pkg; probablemente también pasa en la
  PSP real). Sospecha viva: puntos/líneas solo pasan por el raster de software y
  nunca llegan a Vulkan (`gpu_lost_*` en el diag). El usuario lo pospuso; la
  primera captura se truncó (faltó `grep --line-buffered`).
- Velocidad: el tiempo virtual salta al siguiente VBlank cuando todo espera y
  nada lo amarraba al reloj real → 1.71× en menús. `precise_sleep_until` existía
  pero no se llamaba. Fix: `pace_virtual_time_to_wall_clock()` en cada espera de
  VBlank, más quitar la doble cuenta de `advance_system_time`. Medido: 1.00× en
  menús y en el hub (~15 % de margen en headless).

## Sesión 2026-11-21 (2) — colores de Bink

- `PSPRECOMP_GE_TEXTURE_LOG` mostró que Bink dibuja Y (480 px) y U/V (240 px) como
  sprites CLUT8 (`fmt=5`, `tfunc=3`) y hace YUV→RGB en el GE: cada plano de
  crominancia se dibuja dos veces, con `blend=0x0AA` (FIX/FIX ADD, suma la
  contribución positiva) y con `0x2AA` (FIX/FIX REVERSE_SUBTRACT, resta la
  negativa). FIXA = FIXB = blanco.
- Bug: `blend_variant()` en el backend Vulkan solo conocía 5 combinaciones ADD;
  todo lo demás → blending apagado (sobrescribe). La pasada de resta pisaba el
  frame y se perdía el azul.
- Fix (`f1271c4`): `generic_blend()` mapea las ops (add/sub/rev-sub/min/max) y
  los factores (FIX → ONE/ZERO/constante) para los estados no cubiertos. Las 5
  variantes viejas no cambian. Videos y cinemáticas con color correcto; menú y
  hub sin regresiones. Puede afectar al agua y los arcoíris (pendiente de ver).

## Sesión 2026-11-21 (3) — resolución interna (pendiente, fase 3)

- El renderer (heredado de lcs-recomp) soporta `InternalResolutionMode=Scale`
  + `InternalScale=N` en el .ini. En headless a 3× el dump sale a 1440×816 y el
  2D (logo del menú) se ve nítido.
- El usuario lo probó en vivo y **el 3D se sigue viendo en baja resolución**.
  Investigar en la fase 3 si la geometría 3D realmente se rasteriza al target
  escalado o si solo se escala la composición final.

## Sesión 2026-11-21 (4) — 🔊 audio de Bink

- El "Bink audio thread" (`0x089CCAE4`) hace en bucle
  `sceKernelLockMutex("Bink shutdown Mutex", 1, timeout=5000)`: mientras le da
  `WAIT_TIMEOUT` (el main lo tiene) decodifica y envía audio; si lo consigue, el
  video terminó y sale. Los mutex eran stubs que devolvían 0 → salía al instante.
  Fix (`bb9af3e`): mutex reales (dueño/cuenta, waiters FIFO, recursivo con attr
  0x200, timeout por el camino de deadlines del scheduler). `PSPRECOMP_MUTEX_DIAG=1`.
- El hilo de sonido del motor (`0x089E05C8`, mismo patrón con "Shutdown Mutex")
  recibía `StartThread(uid, 4, sp)`: `argp` apuntaba al frame del main, ya
  reutilizado cuando el hilo corría → mutex 0 → salía. Fix (`711826b`): copiar el
  bloque de args a la pila del hilo nuevo, como el kernel real.
- Bink sale por **`sceAudioOutput2*`** (canal SRC estéreo 44.1 kHz), que era un stub
  mudo. Fix (`1efe63a`): Reserve/OutputBlocking/GetRestSample/Release, mezclado en
  el canal 8 del host. Verificado: nick/thq/blt envían 38/73/64 bloques de 4096
  (= 3.5/6.8/6.0 s, igual que los headers); el usuario lo escuchó en vivo.
- Pendiente menor: el main hace `LockMutex(0)` en `0x089E0D0C` (struct sin mutex;
  devuelve UNKNOWN_MUTEX, inofensivo por ahora). Los event flags siguen siendo stubs.
- Ojo en pruebas: `timeout` (SIGTERM) no siempre mata el binario; usar `timeout -s KILL`.

## Sesión 2026-11-21 (5) — 🎨 matriz de textura y alfa del blend

- Reporte del usuario (nivel 9, "24 Hours of Fun at the Krusty Krab"): ácido
  estomacal y agua de color plano, lámparas con halo sólido; además láseres
  invisibles (nivel 3) y nubes blancas duras en el menú.
- `PSPRECOMP_GE_TEXTURE_LOG` + `WHITE FALLBACK` (nuevo) descartaron texturas
  faltantes: 19 materiales usaban `uvgen=1` (UV × matriz de textura).
- Bug 1 (`4dac56b`): `execute_ge_list` solo pasaba `0x2A–0x3F` al estado de
  transformación; TMS/TMD (`0x40/0x41`) se perdían y la matriz quedaba en ceros →
  UV (0,0) → un solo texel. Arregló agua, lava, ácido, cielos y láseres.
- Bug 2 (`ffc91aa`): el juego dibuja en framebuffer **5551**; `ge.frag`
  cuantizaba el alfa a 0/1 (≥0.5) *antes* de salir, y Vulkan usa esa salida como
  `SRC_ALPHA`. Con blend activo ahora se deja el alfa completo. Arregló nubes
  (textura `0x041A9A00`, alfa suave de 64 niveles), flores-nube del cielo,
  sombras, halos de lámparas, luces y un objeto del nivel 1.
- Herramientas nuevas (`333b053`): `PSPRECOMP_GE_SKIP_TEXTURE` (bisección de
  texturas comparando `PSPRECOMP_DUMP_FRAME`), `PSPRECOMP_GE_DUMP_TEXTURE` (.pam).
- Las nubes del menú salen en headless hacia el frame 1000 (escena de la isla,
  antes de que baje la cámara); el título con casas, hacia el 1250.
- Abierto: detalles estéticos en algunas texturas de los peces del hub.
- Se eliminó `PSPRECOMP_SKIP_BIK` (header Bink falso, objeto Movie falso en
  `sub_08943694`, `sub_08943060` → 0). `[0x08B61000, 0x08B70000)` queda libre.

## Sesión 2026-11-21 (6) — 🧭 fase 2: simbolización automática

- `tools/dump_image` vuelca la imagen reubicada; `tools/symbolize/symbolize.py`
  la analiza sin Ghidra. Primer resultado: **399 clases** (RTTI de GCC), 255 con
  padre, 399 vtables, **3 120 funciones nombradas** de 13 876.
- Fuentes: RTTI (`type_info`, `__si`/`__vmi`), vtables (`{0, &ti, vfuncs}`),
  ctors/dtors (guardan `&vtable`), mensajes `Clase::Método`, tablas `luaL_reg` y
  propagación de nombres por slot de vtable.
- Ojo: muchos mensajes empiezan con `\n`; los mensajes se copian y pegan
  (`AddStrike` dice ser `CCharType::AddAttack`), así que la tabla de Lua manda.
- Coincide con lo ya sabido: `0x0890A6FC` = `CPSPSystem::InitializeHeap`,
  `0x089A7690` = `CWGraphics3D::LoadMesh`, `0x089C9E34` = printf de debug.
- **API de Lua de los niveles** (39 tablas): `Ent`, `Char`, `CharType`, `Plat`,
  `Trig`, `Timer`, `Var`, `Game` (32), `Cam`, `Cheat`, `Sound`, `Laser`, `Wardrobe`,
  `Dialogue`, `PickUp`… más `math`/`string`/`table`/`debug`: motor con Lua 5.x
  embebido. Base para mods (fase 3).
- Jerarquía: `CWEntity` → `CWRenderable` → `CWStatic` → `CSBStatic` → entidades
  del juego (`CTikiEnt`, `CLaserEnt`, `CBombEnt`…); `CSBWorld` → `CWSceneMesh` →
  `CWWorld` → `CWScene`; armas `CWPWeaponBase` (11); enemigos
  `CStdEnemyControl` (11); UI `CLayerBase` (30).
- Runtime con nombres: `psprecomp/symbolizer.hpp` (fuera de `runtime.hpp` a
  propósito: tocarlo recompila las 20 units). Crash dumps, `TRACE_ON_ERROR` y
  `GAME_LOG` muestran `Clase::Método+0xN`. `sub_0890D7C8` = init del motor
  ("Whiptail Engine Version 1.1.0 Initializing").
- Tip: si un `git checkout` toca `runtime.hpp`, `touch -r` con un header viejo
  evita la recompilación completa (Ninja usa mtime).
- Siguiente: nombrar el jugador (`CCharEntBase`/`CCharControlBase`), la cámara
  (`CWStandardCamera`) y el cargador de niveles (`CWWorld::LoadManifest`
  `0x088143FC`) en Ghidra con `ImportSymbols.java`, y pasar los nombres al runtime
  (trazas con nombre).

## Sesión 2026-11-21 (7) — 🧽 CSpongeBobEnt (el jugador)

- Método: `PSPRECOMP_OBJECT_DUMP` (vuelca objetos con la vtable `0x08A74978`) +
  `PSPRECOMP_INPUT_SCRIPT` con stick (`mask@lx:ly`), y diff entre frames quieto
  vs. caminando. Layout en `host/game/spongebob_player.hpp`.
- Fábrica `0x08A195A4`: `new(0x928)` + ctor `0x0882A14C` (base `CCharEntBase`
  ctor `0x0882851C`). El ctor construye `CSpongeBobController` **embebido en
  +0x470** con back-pointer, `CWMorphController` en +0x7C0, `CEffectHandler` en
  +0x8EC, y se registra en el **gestor de sesión**: `[[0x08A82488] + 0x124] = this`.
  El gestor (316 B, sin RTTI) se crea en `0x08805680` y se borra en `0x08804704`.
- Confirmado en vivo (`PSPRECOMP_PLAYER_LOG`): posición `+0xE8` (fila 3 de la
  matriz del mundo `+0xB8`), yaw `+0x4C`, velocidad `+0x160` (~4.4 u/s caminando,
  y = -0.25/-0.51 en el suelo), stick `controller+0x94` (0..1).
- `sub_08943694` (el viejo hook "Movie manager" de SKIP_BIK) es en realidad
  `CWAnimated::vfunc_30`.
- En headless, el jugador aparece hacia el frame presentado ~3000–4900 según la
  corrida (la cinemática de New Game dura); el control responde poco después.
- Sesión jugada por el usuario (nivel 1) grabada con `PSPRECOMP_PLAYER_RECORD`
  y cruzada con `tools/symbolize/player_record.py`: salto (vy +5.07, doble +4.46,
  gravedad ~0.25/frame), estado de movimiento `controller+0x08` (0 quieto, 1
  camina, 3 aire, 7 espátula (△), 9 spin slap (□), 18 globo de agua (○)), acción `controller+0xD0`,
  flags `controller+0x64` (0x40 suelo, 0x10 moviéndose, 0x04 doble salto usado),
  combo `controller+0x6C` (1..3) y velocidad máxima `controller+0xA4` (4.40 →
  2.60 atacando).
- Cerrar la ventana ahora termina el juego limpio (antes `g_closed` no se leía).
- Salud: `controller+0x80` = 4 → 3 en el único golpe recibido (probablemente los
  calzoncillos del HUD). Al entrar al nivel el objeto se reinicializó en la misma
  dirección (no era una muerte); ver abajo: no siempre pasa.
- 2.ª grabación (2 muertes, 2 vidas ganadas): salud confirmada, 4→3→2→1→0 y
  vuelve a 4 al reaparecer en el checkpoint; golpes cada ~215 frames
  (invulnerabilidad ~3.6 s).
- Vidas/puntos NO están en el jugador: Lua `Lives.AddLives` (`0x088A00F8`) llama
  `SetLives(G, [G+4]+n)` (`0x0881CFE0`, tope 99) con `G = [0x08A8248C]`; la función
  vecina `0x0881CFFC` pone `G+8` con tope 999999 (los puntos del HUD). En New Game:
  vidas 3, puntos 0 (`PSPRECOMP_PLAYER_LOG`).
- La dirección del jugador NO es fija: en la 2.ª grabación (con créditos antes)
  el hub usó `0x08E81FE8` y el nivel creó uno nuevo en `0x08DF603C`. Buscarlo
  siempre por la sesión (`find_player`).
- Cámara de juego = `CCameraStory` (vtable `0x08A741D0`; `CWStandardCamera` vive
  desde el arranque y es la vista de plataforma). Ojo `+0x08`, objetivo `+0x84` =
  jugador + 1.3 en y, distancia fija ~3.11; L recentra detrás del jugador. Layout en
  `host/game/spongebob_camera.hpp` (`PSPRECOMP_OBJECT_RECORD`).
- Grabación del usuario (`camara.bin`): R + stick = órbita libre (x azimut
  ~4.5°/frame, y elevación con tope ~-4.4°; el jugador se detiene: 0.20 vs 3.57 u/s),
  L recentra. Distancia `+0x1D0`; no hay ángulos guardados: el estado es la propia
  posición del ojo. El nivel volvió a crear cámara y jugador en direcciones nuevas.
- Enemigos (`enemigos.bin`, nivel 1): `CStdEnemyEnt` (0x484 B) comparte base con el
  jugador (posición `+0xE8`); `ent+0x470` → `CStdEnemyControl` (objeto aparte),
  `control+0x10` → entidad. Salud `control+0x54` (2 → 0; la espátula mató a 3, a
  veces en un golpe). Ataque `control+0xB8` 0/1 preparando/2 golpe, a 1–2.5 u del
  jugador; al golpear, el jugador entra en estado 12 (daño), a veces 15. Los NPCs del
  hub son `CStdEnemyEnt` con `CDummyControl`. Layout en `host/game/spongebob_enemy.hpp`.
- Ojo: un objeto liberado conserva su vtable; el escaneo por vtable también los
  encuentra (61 "enemigos" en el nivel, 16 se movieron).
- Pelea con Squidbot (misma grabación, frames 9840–19298; el jefe `CSquidBoss` no se
  grabó): la salud también SUBE (1→4, recogiendo objetos); estado 23 = retroceso
  fuerte (~18 frames, baja salud); estado 22 = ~37 frames quieto en dos puntos
  simétricos del arena (¿mecánica del jefe?); 3 secuaces `CStdEnemyEnt` (salud 2)
  que reaparecen en oleadas (frames 13069, 15841).
- Pendiente: grabar `CSquidBoss`, vidas/puntos en una grabación, otros enemigos, la IA.

## Sesión 2026-11-21 (8) — 🤝 co-op: investigación y primer puppet

- Referencias (Crests of Courage para Dusklight, Anchor para Ship of Harkinian,
  sm64coopdx): relay genérico que no conoce el juego (Anchor, JSON por TCP),
  códigos de sala (Crests), al unirse se carga la partida del host, jugadores
  remotos como puppets, y enemigos/jefes al final ("Unfinished" en Crests).
- `PSPRECOMP_PUPPET_TEST`: un NPC del hub (`CStdEnemyEnt` + `CDummyControl`)
  recibe cada frame la matriz del mundo del jugador (+0xB8 y +0x404, posición
  +0x54), 30 frames tarde y +1.5 en z. **Se dibuja en esa posición** (frame 7540
  vs 7442 en headless). El primer NPC elegido no se veía; ahora se toma el más
  cercano. Ojo: delante del jugador, chocarlo dispara el diálogo del NPC.
- Siguiente: animación del puppet (frames de anim / modelo de Bob Esponja: crear un
  segundo `CSpongeBobEnt` con la fábrica `0x08A195A4`), desactivar su colisión y
  diálogo, y luego red (relay estilo Anchor).

## Sesión 2026-11-21 (9) — 🎛️ menú F1 (fase 3)

- Investigación: Dusklight usa RmlUi (vía Aurora); Ship of Harkinian usa Dear
  ImGui con F1 → elegimos ImGui (MIT). PPSSPP: resolución interna, MSAA,
  anisotrópico, filtrado/escalado de texturas (xBRZ es GPL-3.0: no usarlo en un
  proyecto MIT), post-procesado (FXAA, viñeta, scanlines), reemplazo de texturas,
  "lower resolution for effects".
- Menú F1 (barra Ocean Crab / Graphics): resolución interna, MSAA, anisotrópico
  (requieren reiniciar), filtro bilinear, aspecto, escalado entero, pantalla
  completa, FPS (en vivo). La entrada del juego se bloquea con el menú abierto.
- Bugs encontrados: el .ini del repo nunca se cargaba (nombre/ruta distintos); la
  imagen se estiraba siempre ignorando AspectRatio; título de ventana de GTA LCS.
- El pez con textura rara del hub (reportado antes) es un NPC `CStdEnemyEnt`.
- Siguiente: arreglar la resolución interna del 3D; filtrado de texturas forzado y
  post-procesado; luego reemplazo de texturas.

## Sesión 2026-11-21 (10) — ⚡ rendimiento

- `PSPRECOMP_FRAME_PROFILE` (no hay `perf`). Hub a 1×: juego 9.6 ms, listas GE 5.9,
  Vulkan+copia 6.4, presentar 0.5; va a tiempo.
- A 3× la copia GPU→CPU costaba 32 ms (20 fps): el buffer de readback era
  HOST_VISIBLE|COHERENT sin HOST_CACHED (memoria sin caché, lectura lentísima).
  Con memoria cached: 8 ms, 3× va a tiempo.
- Error propio durante la medición (ya corregido antes del commit): un
  `ProfileScope` como cuerpo de un `if` sin llaves sacó `execute_ge_list` del if y
  re-ejecutaba listas completadas desde después de su END (1.5 M comandos/frame,
  recorriendo código del juego). Lección: llaves siempre al envolver con scopes.
- Headless: pulsos de X tras New Game saltan las cinemáticas (hub en ~2340).
- La resolución interna SÍ escala el 3D (comparado 1× vs 3×); lo de "3D en baja"
  era que el .ini nunca se cargaba.
- Pipelining de frames (2 slots: buffers de comandos, fences, y una región por slot
  en los buffers de geometría/uniforms/readback; los descriptor sets apuntan al
  buffer de uniforms, por eso no se alternan buffers sino offsets). Se envía el
  frame N sin esperar y se presenta el N-1. 4× + MSAA 8×: Vulkan+copia 10.4 → 2.2 ms,
  sobran ~4.8 ms por frame (antes 0). Un frame más de latencia.
- Siguiente en rendimiento: presentar con swapchain Vulkan (quita copia ~2 ms +
  escalado por software ~2.4 ms a 4×), CPU de vértices (~5.5 ms), y opciones de
  producción de CMake (LTO, fastpaths; recompilar las 20 units).

## Sesión 2026-11-21 (11) — 🔭 distancia de dibujo (primera parte)

- El motor lee `nearplane`/`farplane` en `CWCamera::vfunc_04` (`0x08967240`,
  probablemente Load) y divide el mundo en celdas PVS (`CWPVSCell`).
- Proyección 3D estilo OpenGL: hub near ≈ 0.2, far ≈ 85 (de m22/m32;
  `PSPRECOMP_PLAYER_LOG` imprime la última perspectiva).
- `Rendering.DrawDistance` (menú F1, en vivo): recalcula m22/m32 con far × N solo
  para el render. Sin artefactos de profundidad a 8× en el hub.
- Prueba del usuario (nivel 1, 1× vs 8×): SÍ aparece geometría más lejana (paredes
  de la cueva que antes dejaban ver el cielo), pero en color de niebla plano: la
  niebla llega al 100 % justo en el far original. Se escala también la niebla
  (fin × N, pendiente / N; comandos GE 0xCD/0xCE) en una copia de los comandos.
- Usuario: con niebla escalada los niveles "cambian todo" (mucho detalle oculto en
  1×). Pide 32× (hecho, menú hasta 32×) y que aparezcan también objetos/enemigos:
  el escenario se extiende pero las entidades se descartan en CPU.
- Pistas para el descarte de entidades: propiedad `CamDistance` (string
  `0x08A6ED1C`), leída/serializada en `CWEntity::vfunc_18` (`0x08956C3C`); el float
  serializado NO está en `entidad+0x38` (valores basura en grabaciones).
  `spawnrange`/`spawnradius` en `CWSpawnPoint::vfunc_04` (`0x0896BC48`).
- Herramientas: `PSPRECOMP_FIND_FAR=1` (busca en RAM floats ≈ far actual) y
  `PSPRECOMP_POKE_FLOATS=<addr,...>:<factor>` (multiplica floats una vez). Los
  globales `.data` `0x08A7D514` y `0x08A7D524` valen 85 (= far del hub) pero NO son
  el far de la proyección; candidatos a distancia de descarte, por probar en el
  nivel 1.
- ✅ Confirmado por el usuario (nivel 1, `POKE_FLOATS` ×8): `0x08A7D514` y
  `0x08A7D524` son la distancia de descarte de entidades (objetos/enemigos).
  `entity_draw_distance_tick` las mantiene en base × DrawDistance (re-toma la base
  si el juego escribe otro valor). Menú hasta 64×.

## Sesión 2026-11-21 (12) — 🎮 cheats para testear

- Referencias: SoH (salud/munición infinitas, no clip, moon jump, map select,
  editor de partida, visor de actores) y Dusklight (cámara libre, saltos altos).
- Menú F1 → Cheats: salud infinita (`controller+0x80`=4), vidas infinitas
  (progreso+4 ≥ 9), moon jump (J), turbo (Tab: el pacing se re-ancla en vez de
  dormir), guardar/cargar posición (F5/F7).
- Escribir solo la matriz del jugador no basta: la física lo devuelve. La posición
  autoritativa está en el `CSPRigidBody` en `player+0x138` (copias en +0x14, +0x2C,
  +0x110, +0x19C). También hay copias en `CCharShadow` (`player+0x918`) y
  `CWHierarchy` (`player+0x184`). El moon jump sube la posición directamente
  (la velocidad la recalcula la física; el hub no permite saltar y frena el ascenso).

## Sesión 2026-11-21 (13) — ⚡ rendimiento de CPU

- El juego imprimía ~100 líneas por frame (cambios de hilo, GE, framebuffer):
  ahora solo con `PSPRECOMP_VERBOSE`. Log de headless al hub: 1.1 M → 3 k líneas.
- Opciones de producción (`ASSUME_NO_WRITE_WATCH`, `PRODUCTION_FASTPATHS`) +
  `-march=native`: código del juego 10.2 → 7.2 ms/frame (−30 %) en el hub a 4×.
  Ahora ON por defecto en Release; `-march=native` es `PSPRECOMP_NATIVE_CPU`
  (OFF por defecto, no portable). Corpus completo: ~12.5 min con 16 hilos.
- Queda: listas GE (~5.4 ms, casi todo procesamiento de vértices en CPU) y
  presentar (~2.6 ms a 4×, escalado por software de SDL).

## Sesión 2026-11-21 (14) — 🎬 grabar y reproducir partidas

- `PSPRECOMP_INPUT_RECORD`/`PSPRECOMP_INPUT_REPLAY`: se graba cada lectura del
  control (índice, frame, botones, stick) y se reinyecta lectura a lectura.
- Determinismo verificado: grabación a tiempo real vs reproducción sin pacing →
  posiciones idénticas; ninguna lectura cae en otro frame. Así headless puede llegar
  a cualquier nivel que el usuario haya jugado.
- ✅ Grabación real del usuario (`hasta_nivel9.bin`, local, sin rastrear: New Game →
  cheat de niveles → nivel 9) reproducida en headless: llega al mismo punto
  (confirmado por el usuario). Hubo una deriva de 1 frame en la lectura 453 (menús)
  sin consecuencias; si alguna grabación se desincroniza, buscar qué depende aún del
  reloj real.
- ❗ Confirmado por el usuario: el progreso NO se guarda (Memory Stick falso). Prioridad
  alta: persistir el savedata en disco.

## Sesión 2026-11-22 (15) — 🔍 auditoría VFPU

- Los 2 240 sitios `vfpu*/cop2 not lowered` del corpus están **todos fuera de
  `.text`** (código ejecutable `0x08804040–0x08A2C530`): son `.rodata`/`.data`
  desensamblados como código. ~1 080 son texto ASCII, ~600 codificaciones VFPU
  inválidas, el resto patrones de datos que parecen `lvl.q/svr.q/vwbn/vsbn`.
- Todo VFPU de código real ya se traduce. De los 22 k `rt.unsupported` del corpus,
  solo 107 caen en `.text` y todos son `break 7` (`0x000001CD`, trampa de división
  entre cero de GCC), nunca se ejecutan en condiciones normales.
- Causa: el análisis sigue "funciones" hacia `.rodata`/`.data` (p. ej. `0x08A30000`,
  `0x08A41344`). Mejora futura del framework (no urgente): no sembrar ni seguir
  funciones fuera de las secciones ejecutables → corpus más chico y compila más rápido.
- Verificación independiente del corpus: las 565 564 palabras de `.text` pasadas por
  `decode_allegrex()` → 0 VFPU genéricas/desconocidas (solo los 107 `break 7`). El juego
  usa poco VFPU real (~750 instrucciones): `lv.q/sv.q` (353), `vf2iz`/`vi2s`/`vscl`
  (64 c/u), `vmov` (83), `mfv/mtv` (80), algo de `vtfm/vmmov/vmmul`.
- Pendiente real de VFPU: verificar la **fidelidad** de lo ya traducido (prefijos,
  precisión de `vsin/vrsq`, etc.), no instrucciones faltantes.
- Script: `vfpu_audit.py` (scratchpad de la sesión, no rastreado).

## Sesión 2026-11-22 (16) — 🎛️ menú F1 completo (estilo Harbour Masters)

Pedido del usuario: completar el menú F1 con lo que tienen los menús tipo SoH. Todo probado en
headless **sin ventana** (`SDL_VIDEODRIVER=offscreen`; antes cada prueba abría una ventana real).

- **Settings › Audio**: `Audio.Volume` se leía pero nunca se aplicaba. Ahora maestro × (juego |
  cinemáticas Bink) en `audio_output_submit`, + silencio sin foco. WAV a 50 %: pico 7300 → 3562.
- **Settings › Controls**: remapeo de teclado (2 teclas por acción, `[Keyboard]`), cámara en vivo
  (sensibilidad/suavizado/invertir Y dejaron de estar cacheados en `static const`). Ida y vuelta al
  .ini probada con `;` (se guarda `Scancode 51` porque el parser corta comentarios en `;`/`#`).
- **Game**: pausa + avanzar cuadro (pausa en VBlank 100, 5 avances → sigue en 105) y velocidad
  (PACE_DIAG: 0.50× / 1.00× / 1.50× exactos).
- **Cheats**: un golpe (nivel 9: 50 enemigos, 3 `CEnemyGopherControl` con 8 de vida, jefes con 5; los
  `CDummyControl` se respetan), vidas/puntos, velocidad de movimiento (20.8 → 40.5 unidades en 180
  cuadros a 200 %). Hallazgo: `controller+0xA4` (kMaxSpeed) **se reescribe cada cuadro** desde una
  constante en `.rodata` (4.4), escribirlo no sirve. `0x08A7D62C/30/34` (8.4/4.4/0.5) son umbrales de
  `CModeWarPieces::Update` (minijuego), no del jugador.
- **Developer**: overlay de stats (mismos números que `PSPRECOMP_FRAME_PROFILE`), Player, Entities,
  Game log (hook opt-in), visor de memoria con tooltips de vtable/símbolo.
- Del log del motor en el nivel 9: `Saved Checkpoint Data: 68076, max: 80000` (sub_08817800+0x360) —
  pista directa para el **guardado real** (tamaño del savedata).
- Pendiente de verificar a mano (no se puede en headless): reasignar teclas con clics, el teletransporte
  desde Entities/Player (usa el mismo `set_position` que F5/F7) y cómo suena el audio a velocidad ≠ 100 %.

## Sesión 2026-11-22 (17) — 🤝 co-op: segundo Bob Esponja real por red

- **Red** (`host/spongebob_coop.cpp`): UDP par a par, host/join/loopback, estado cada VBlank
  (matriz, velocidad, estado, animación, vida, botones, nivel). Protocolo v3. F1 › Co-op o
  `PSPRECOMP_COOP=host[:puerto] | join:<ip>[:puerto] | loopback`. Puerto por defecto 27450/UDP.
- **Llamadas host→guest** (`spongebob_guest_call.hpp`): `invoke_isolated_aot` en bucle hasta un `ra`
  centinela (`0x08800010`), anidables; durante la llamada no hay cambios de hilo ni avanza el reloj.
- **Cómo nace Bob Esponja**: el cargador de nivel (`sub_08866C74`) llama `0x0880DAE0(sesión+0x6C)` →
  `0x0880D1BC("sb01.ent", "sb01_001", &out, 1)` + `out->vfunc_05` (post-carga: colisión). Repetirlo con
  `"sb01_002"` crea un segundo `CSpongeBobEnt` funcional (el prefab sigue en caché tras descargar
  `sb_main.pkg`). Su constructor se registra como jugador de la sesión: hay que restaurarlo.
- ❗ **Checkpoint**: guarda todas las entidades. Un clon creado después del guardado hace que la carga
  lea 36 bytes de más ("Loaded 68112 of 68076") y truene en `CCameraStory::vfunc_02`. Solución: crear el
  puppet en el primer VBlank con jugador nuevo (antes del primer guardado) → "68112 of 68112".
- **Entrada por objeto**: `CSpongeBobInput` embebido en `ent+0x480` (stick floats +0x0C/+0x10, botones
  como estados 2=presionado 3=mantenido 1=soltado, X en +0x30). Lo llena el update del controlador desde
  el pad global `CPSPController` (+0x270 stick x/y float, y=+1 adelante; +0x280 recién presionados;
  +0x284/+0x288 mantenidos; +0x28C bytes crudos). Update = `CSpongeBobController::vfunc_02` (1/cuadro,
  medido con trampolines). El clon tiene vtable propia (scratch del host `0x08B6F000`) cuyo update es un
  trampolín que cambia el pad por un stick virtual (hacia la posición remota, relativo a la cámara) +
  botones remotos y lo restaura → anima, salta y ataca solo.
- **Sesión** (`CGameSession`): +0x0C nombre del nivel (`hub`, `sl07` = nivel 9), +0x2C script,
  +0x6C punto de aparición, +0xEC paquete del personaje. El puppet solo sigue si ambos están en el mismo nivel.
- Herramientas nuevas: `PSPRECOMP_FIND_STRING`, `PSPRECOMP_OBJECT_STRINGS`, `PSPRECOMP_DUMP_WORDS`.
- Ojo en pruebas: con el puppet la grabación `hasta_nivel9.bin` deja de ser determinista (otro ente en el
  mundo). En zsh, `'VAR=x' cmd` NO asigna; usar scripts de bash para pares de instancias.
- Pendiente: probar con dos personas reales (con pacing); el puppet aparece solo tras cargar un nivel;
  interpolar en vez de teletransportar; sincronizar progreso/enemigos; build de Windows (el socket ya
  tiene `#ifdef _WIN32`); más de 2 jugadores.

## Sesión 2026-12-07 (18) — 🐟 peces del hub que parpadean

- Reporte del usuario: algunos peces del hub (el mimo de rayas, `CStdEnemyEnt`) "parpadean" de textura.
- Herramienta nueva: **F1 › Developer › Textures** (`host/spongebob_texture_inspector.cpp`): lista las
  texturas del último cuadro (dirección, CLUT, formato, draws, vértices) con Hide / Solo / Blink en vivo,
  vista previa decodificada y volcado a `texture_dumps/` (.bmp + .txt). Con ella el usuario encontró las
  texturas: mimo = `0x09641C50` (CLUT `0x0961A500`), el otro pez = `0x0965E050`. Ambas CLUT4 128×128
  swizzle, paleta 8888, en RAM principal.
- `PSPRECOMP_GE_TRACE_TEXTURE=<addr,...>|all`: cada draw de esas texturas (vértices, vtype, UV, paleta,
  material/luces, hash de huesos). Mostró que **los comandos del GE eran idénticos cada cuadro** y aun así
  9 de cada 10 cuadros el mimo salía verde (iluminación por GPU) o como ruido (por CPU); el bueno es el
  pálido azulado (cara blanca × luz ambiente `0x3F3030`).
- Causa: `clut_checksum` (parte de la clave de caché de texturas) hasheaba las 256 entradas de la ventana
  de la CLUT (`mask=0xFF`) aunque CLUT4 solo indexa 16. La memoria después de la paleta cambia cada cuadro
  → clave nueva cada cuadro → re-decodificación y re-subida por cuadro (+2 texturas vivas/cuadro hasta la
  eviction de 4096). Arreglo: hashear solo `min(mask, max_índice >> shift)` entradas. Ahora 1 sola subida.
- ❗ Abierto: por qué una re-subida por cuadro de una textura **idéntica** (md5 igual en 355 volcados) se
  dibujaba mal. Hay una carrera latente en el backend Vulkan (subida/descriptor de una clave nueva con
  cuadros en vuelo) que afectaría a texturas que cambian de verdad cada cuadro.

## Próxima sesión
**Plan de co-op (decidido por el usuario el 2026-12-10), en este orden:**
1. **Co-op local**: dos controles, una pantalla (rama `feat/local-coop`).
2. **Online de mundo compartido**: progreso (requiere guardado real), enemigos (los lleva la PC del jugador
   más cercano, como sm64coopdx) y al final jefes.
3. **Ad hoc original** de los minijuegos: el EBOOT trae sala y cliente/anfitrión (`Mini::CModeLobby`,
   `CPSPAdhoc`, `CNetHelper`); faltan los 19 imports `sceNet*`/`sceNetAdhoc*`.

Otros pendientes:
0. **Guardado real** (Memory Stick a disco): hoy no persiste nada.
1. Carrera latente al re-subir texturas por cuadro en Vulkan (ver sesión 18).
2. Fase 2: simbolización con ayuda de `PSPRECOMP_GAME_LOG`.

## Sesión 2026-12-10 — 🎯 60 fps estables

- **El límite era del propio juego**: `CApplication::vfunc_04` (`0x08804CCC`) gira leyendo el reloj hasta que pasen 26 ms
  (`sltiu 26` en `0x08804D28`/`0x08804D6C`) desde el cuadro anterior, cuyo inicio (ms, u64) está en `app+0x640`. 26 ms
  contra un VBlank de 16.7 = 38.5 fps, alternando cuadros de 16.7 y 33.4 ms (tirones).
- `frame_rate_tick` envejece esa marca 10 ms por cuadro: el límite baja a 16 ms y manda el VBlank (59.94 fps). Sin tocar
  el codegen. De paso desaparece la espera activa (~5 ms de CPU por cuadro).
- **La lógica usa dt medido**: nivel 9, mismas entradas en segundos a 38 y a 60 → recorrido, velocidad, salto (1.52/1.49),
  doble salto (2.64/2.61), cámara y enemigos (26.99/26.98) coinciden. Bink sigue a 30 (su tasa nativa). Sin verificar:
  partículas, texturas animadas, jefes y minijuegos.
- Vértices en hilos auxiliares (`ge_vertex_jobs.hpp`): listas GE 7.5 → 2.1 ms en el hub a 4×/MSAA 8/distancia 64×,
  imagen idéntica byte a byte con 0 y 3 hilos.
- Se presenta sobre la rejilla de VBlank (dormir **antes** de presentar): peor cuadro 18–22 → ~17 ms.
- Nivel 9 a ritmo real: ~2500 cuadros, 0 por encima de 20 ms. Trabajo ~9–10 ms por cuadro; tiempo virtual ≤ 3.6 ms.
- `PSPRECOMP_FRAME_PROFILE` ahora da también el peor cuadro y los tardíos (> 20 ms).
- Ojo: `PSPRECOMP_GE_PARALLEL_VERTEX_DECODE` (heredado) se cae al arrancar; `RowWorkerPool` tiene una carrera al variar
  el número de participantes (un hilo tardío puede descontar `pending_` dos veces). Sigue apagado.

## Sesión 2026-12-10 (2) — 🎮 co-op local (dos controles, una pantalla)

- **Uso**: `PSPRECOMP_COOP=local` o F1 › Co-op › Local co-op; el jugador 2 entra en la siguiente carga de nivel. Con un
  mando, es del jugador 2 y el 1 usa el teclado; con dos, en orden de conexión (`Swap controllers` los invierte).
  `local@<cuadro>` lo enciende a mitad de una grabación y `PSPRECOMP_INPUT_SCRIPT2` es el guion del jugador 2.
- **Entrada**: cambiar el pad de `CPSPController` (sesión 17) no servía, el puppet copiaba al jugador 1. Los botones viven en
  `CInputMgr` (`*0x08A825C8`: palabras `+0x80..+0xAC`, stick `+0x110/+0x114`) y los lee `CSpongeBobEnt::vfunc_39`, que se
  llama como acción de física por la **vtable secundaria** en `ent+0x454` (Bob `0x08A74A38`, enemigos `0x08A74B34`), slot 3.
- **"El jugador"** se busca en la sesión (`[0x08A82488]+0x124`, ~107 lecturas). `spongebob_shared_world.cpp` pone ahí al más
  cercano mientras corren enemigos, objetos, tikis y trampas. Triggers y jefes siguen siendo solo del jugador 1.
- **Cámara** (`CCameraStory::vfunc_02`, `0x0880B1B8`): sigue el punto medio y aleja las distancias de `.rodata` (`0x08A5C17C`,
  `0x08A5C188`, `0x08A5C204/208`). Si el punto medio cae en una pared (`+0x1D0` < 1) sigue 3 s solo al jugador 1; si colapsa
  sobre su objetivo no tiene dirección por donde salir, y se le da una.
- **Correa**: el jugador 2 reaparece junto al 1 si se aleja > 12 o cae > 5. No puede morir.
- El modo `offscreen` ignora los mandos conectados: un Pro Controller movía al jugador 2 en las pruebas.
- **Verificado en headless** (hub y `sl01`): jugador 2 independiente, un enemigo le pega y él le quita vida, recoge monedas;
  el jugador 1 vuelve al inicio con el 2 al lado. **Sin verificar**: mandos físicos, jefes, minijuegos, cinemáticas, fosos,
  cambio de nivel jugando, y entre dos PCs.
- Pendiente: con el jugador 2 muy adelante la cámara pica demasiado y el jugador 1 queda en el borde inferior.

## Sesión 2026-12-10 (3) — 🎨 colores por jugador y vuelo

- **Colores** (`spongebob_appearance.cpp`): los dos Bob usan la misma textura (256×256, CLUT4, 16 colores exactos) en mallas
  con `weight_count` 5 cuya matriz world es la de la entidad. Se reconoce al jugador por posición (historial de 4 cuadros),
  y la textura decodificada se repinta y se guarda con su propia clave (`GeGpuDrawDescriptor::recolor`). El retrato del HUD
  no cambia; el co-op online todavía no envía los colores.
- **Vuelo** (`spongebob_fly.cpp`): se salta la acción de física de Bob (vtable secundaria `0x08A74A38` slot 3). El cuerpo rígido
  sigue cayendo ~0.16 por cuadro, así que la posición la llevamos nosotros. La cámara salta su órbita y va directo a
  `0x08808628`, que arma la vista desde ojo `+0x08` y objetivo `+0x84`. Si se apaga bajo el mapa, Bob cae sin fin (no hay
  plano de muerte): para eso está "Back to where I took off".
- Se quitó el "Show FPS" de Graphics: nunca se dibujaba.

## Sesión 2026-12-10 (4) — 💾 guardado real

- **Causa raíz**: el juego nunca intentaba guardar. `[0x08A82699]` ("hay Memory Stick", lo lee `0x08909C14`) solo lo pone el
  callback `MemoryStickCallback` (`0x08909B70`), que el kernel dispara al registrarse (`sceIoDevctl` `0x02415821`) y nosotros
  nunca entregábamos. Los `sceUtilitySavedata*` falsos eran código muerto, y con tarjeta habrían colgado el bucle de
  `0x0890B088` (espera ver el estado 0, y respondían siempre 4).
- **Ahora** (`host/spongebob_savedata.cpp`): callback entregado, capacidad por `sceIoDevctl`, `sceIoDopen/Dread/Dclose` de
  `ms0:` y el diálogo con sus estados (Init → Visible → Quit → Finished → None).
- **Qué pide el juego**: un archivo, `ULUS10478SBTOS/SB09SAV0.DAT`, 892 bytes (3 ranuras de 0x120 desde `+0x14`; cada una con checksum
  en `+0x04..+0x0C`). Modos 8 (SIZES, primer guardado), 1 (AUTOSAVE), 0 (AUTOLOAD) y 9 (borrar). `Game.AutoSave` de Lua solo
  apila un `CLayerSave` ("Saving...").
- **Seguridad**: escribe a un temporal y renombra; el guardado anterior queda en `.bak`. El juego acepta un archivo recortado
  (Bob nace muerto) y borra sin preguntar lo que ve dañado: se rechaza por tamaño, se usa el `.bak`, y lo borrado se mueve
  a `memstick/deleted/`.
- **Referencias** (MIT): PortableKit, Purun y Yakumo (TeamGDB) usan la misma carpeta estilo PSP. No ciframos ni escribimos
  `PARAM.SFO`, así que una partida todavía no se puede intercambiar con una PSP o PPSSPP.
- **Verificado en headless**: partida nueva, guardar, cerrar y continuar (la ranura dice "JELLY FIELDS 1", 1234 puntos), archivo
  recortado con y sin respaldo, y borrar ranura. **Sin verificar**: guardado al terminar un nivel jugándolo.

## Sesión 2026-12-10 (5) — 🚀 launcher y AppImage

- **Idea**: el AppImage no puede llevar el juego traducido (copyright), así que lleva motor + `psp_recomp` + clang/lld + las
  cabeceras estándar justas, y compila en la PC del jugador una sola vez: ISO → `game/` → C++ → `.o` → `game-<clave>.so`.
- **El `.so` no enlaza contra nada** (`-nostdlib`): sus símbolos los pone el ejecutable (`ENABLE_EXPORTS`), por eso no hacen
  falta bibliotecas de desarrollo. La clave cubre `psp_recomp`, las cabeceras, las banderas y la CPU (`-march=native`).
- **Medido** (16 hilos): 6 min 37 s con clang `-O1` (gcc `-O2`: ~12), y el juego va igual: 1.6 ms/cuadro contra 1.75 del normal.
- Trampa: hay cabeceras de glibc que solo se leen con `-O1` (`bits/stdlib-bsearch.h`); se juntan con las banderas reales.
- `EBOOT.BIN` viene cifrado y `BOOT.BIN` en ceros: se pide el descifrado (PPSSPP lo vuelca; se busca solo en su carpeta `DUMP`).
  No incluimos claves de la consola.
- **Verificado**: ISO falso/cifrado/incorrecto rechazados, importar, compilar sin compilador en el PATH, jugar hasta el hub.
  **Sin verificar**: el diálogo de archivos, arrastrar y soltar, control en la ventana, otra distro, y un ISO de verdad (el de
  prueba se armó con `bsdtar` desde los archivos).

## Sesión 2026-12-10 (6) — 🌐 co-op en línea con mundo compartido

- **Lockstep**: el juego es determinista con la misma entrada, así que cada PC simula a los dos jugadores y solo viajan los
  controles (UDP, protocolo 4). Cada `WaitVblank` es un tick; lo que se pulsa en el tick t se usa en t + retardo (2–12 cuadros,
  según el ping) y nadie avanza sin los dos controles. Cada paquete repite lo no confirmado, así que perder paquetes no importa.
- **Tiene que empezar en el arranque**: F1 › Co-op reinicia el programa (`execv`) con `PSPRECOMP_COOP` puesto. El anfitrión manda
  su partida (el invitado usa una copia temporal), `FrameRate`, `DrawDistance` y colores. En línea no hay trucos ni pausa de F1.
- **Detección**: checksum de los 24 MiB de RAM cada 120 ticks → `DESYNC`. Así salió el único fallo: la distancia de dibujo
  (64) se recortaba a 16 en el invitado, dos palabras distintas en toda la RAM.
- El juego del launcher se compila con `-ffp-contract=off`: con FMA o sin él los flotantes cambian (gcc con `-std=c++20` ya es así).
- **Verificado** con dos procesos en esta PC: hub y `sl01` con ataques, imágenes idénticas en los dos, 0 desincronías, 40 ms por lado y 5 %
  de pérdida, partida del anfitrión, ajustes distintos, 1.00× de velocidad, reinicio desde el menú y salida del anfitrión.
  **Sin verificar**: dos PCs reales (CPUs distintas), Internet, jefes, minijuegos.
- Pendiente: cámara propia para el invitado (hoy ven lo mismo; la idea es cambiar la vista al dibujar, sin tocar la simulación);
  atravesar el router sin abrir puerto; volver a unirse a media partida.

## Sesión 2026-12-10 (7) — 🪟 Windows

- Se compila desde Linux con llvm-mingw; su compilador para Windows va dentro del instalador. El juego del usuario es un `.dll`
  que enlaza contra lo que exporta `SpongeBobNative.exe` (`game-imports.a`, hace falta `--export-all-symbols`).
- El manifiesto pone UTF-8 como página de códigos: rutas con acentos funcionan.
- **Lockstep entre sistemas**: `sinf/cosf` de glibc y de Windows difieren en 1 bit (VROT del VFPU) y eso desincronizaba. Ahora
  `portable_sin/cos` en `allegrex_context.hpp`.
- **Verificado**: con Wine, compilar el juego en una carpeta con espacio y ñ, llegar al hub, y co-op Linux (gcc) + Windows (clang)
  9 000 ticks sin diferencias de RAM; en un Windows real (GitHub), instalar y usar el compilador incluido.
  **Sin verificar**: jugar en un Windows real (imagen, sonido, control, diálogo de archivos).

## Sesión 2026-12-11 — códigos de sala (online sin VPN) y ayuda de terminal en el launcher

- **Launcher (niri):** arrastrar archivos no llega a la ventana en niri (también le pasa a Dusklight; probablemente
  XWayland/xwayland-satellite). En Linux el launcher ahora muestra `./OceanCrab-x86_64.AppImage --disc|--eboot <ruta>`
  con botón para copiar (ruta real del AppImage vía `$APPIMAGE`) y revisa cada segundo si se importó desde la terminal.
- **Cómo lo hacen otros:** Anchor (HM64) manda todo por su servidor TCP; sm64coopdx usa CoopNet (señalización) +
  libjuice (ICE/STUN, TURN de respaldo); Crests of Courage usa un Worker de Cloudflare que solo presenta + STUN + hole
  punching por UDP, UPnP, y Tailscale si la red es estricta. Elegimos el modelo de Crests (sin relay).
- **Implementado:** `server/rooms/` (Worker + Durable Object por código, API GET en texto plano: el juego habla
  HTTP/1.0 sin TLS; `workers.dev` responde por http). Cliente en `host/spongebob_rooms.*` (STUN desde el socket del
  juego, petición HTTP, endpoints) y en `spongebob_coop.cpp` (`room_poll`, paquete `kPunch`, protocolo 6). El invitado
  manda Hello a todas las direcciones del host y fija la primera que conteste con Welcome (así ambos usan el mismo
  camino). El host sigue aceptando invitados por dirección aunque el servidor falle.
- **Probado** con `wrangler dev` y dos copias en esta PC: código → conexión por LAN, checksums iguales. Forzando solo
  la IP pública no conecta (el router no hace hairpin): **falta probar entre dos redes de verdad**.
- **Publicado** en la cuenta de Cloudflare del usuario: `http://oceancrab-rooms.oceancrab-rooms.workers.dev` (default de
  `OCEANCRAB_ROOM_SERVER`; vacío = ese, `off` = sin códigos). Probado: dos copias en esta PC se unen con código a través
  del servidor real. Redesplegar con `cd server/rooms && npx wrangler deploy`. UPnP no se implementó.

## Sesión 2026-12-11 (2) — rendimiento en laptops débiles: presentar con la GPU

- Reporte: en una HP con Pentium 6405U (2 núcleos, 2.4 GHz) + UHD 620, PPSSPP va mejor que Ocean Crab con los mismos ajustes.
- Medido aquí con la Vega integrada (`VK_ICD_FILENAMES=radeon_icd.json`) y `taskset -c 0-3` (2 núcleos/4 hilos), nivel 1 con
  `hasta_nivel9.bin`, 1080p, ventana 1920x1088 (`PSPRECOMP_FRAME_PROFILE`): game 1.2 ms | ge-lists 0.75 | vulkan+readback 1.4 |
  **present 5.7** de 9.0 ms. Con la GTX 1650 y 16 hilos present sigue en 5.0: es CPU. Causa: `SDL_RENDERER_SOFTWARE` escala
  la imagen y dibuja el menú con la CPU (cuesta según el tamaño de la ventana, no la resolución interna).
- Arreglo (`display_window_sdl.cpp`): renderizador acelerado (sale `opengl`), software solo en KDE Wayland (el bug viejo de la
  ventana invisible) o con `PSPRECOMP_SDL_RENDERER=software`. Mismo caso: present 1.7 ms, cuadro 5.1 ms (−43 %).
- Siguió (2026-12-12), todo en la misma escena (1080p, Vega integrada, 2 núcleos), ms por cuadro:
  | Cambio | Cuadro | Nota |
  |---|---|---|
  | Antes (renderer software de SDL) | 9.0 | present 5.7 |
  | Renderer acelerado | 5.1 | present 1.7 |
  | La ventana sube directo del buffer de readback (`frame_view`), sin copiarlo a un vector | 4.1 | vulkan 1.2 → 0.3 |
  | **Presentar con Vulkan** (swapchain, blit + ImGui Vulkan) | **2.9** | gpu 2.0 → 1.3 |
- Presentador (`ge_gpu_backend_vulkan.cpp`, `struct Presenter`): la ventana se crea con `SDL_WINDOW_VULKAN` salvo offscreen,
  `PSPRECOMP_DUMP_FRAME` o `PSPRECOMP_PRESENT=sdl`; el backend crea superficie + swapchain (prefiere la GPU que puede presentar),
  y `ge_gpu_backend_present_window` hace clear + blit del target mostrado (o del cuadro de CPU antes de que el GE dibuje) + el
  menú en un render pass + present. Si algo falla vuelve solo a SDL (probado: sin capas de validación el backend cae a software
  y la ventana sigue con SDL). VSync → FIFO; si no, MAILBOX/IMMEDIATE. Las capturas (`PSPRECOMP_WINDOW_SHOT`) leen el swapchain.
  Las texturas de vista previa del menú van por `menu_texture_create` (sirve a los dos backends de ImGui).
- **Probar la ruta Vulkan sin tocar el escritorio:** `gamescope --backend headless -W 1920 -H 1080 -- env -u WAYLAND_DISPLAY
  SDL_VIDEODRIVER=x11 ...` (offscreen no tiene superficie Vulkan). No hay `vulkan-validation-layers` instalado (requiere sudo).
- Medición de GPU: timestamps por cuadro → `gpu` en `PSPRECOMP_FRAME_PROFILE` y en el overlay. La escena pinta 11.4 M
  fragmentos por cuadro (5.5× la pantalla); quitar el `discard` o usar D16 no cambió nada: es relleno real.
- Hilos de vértices: con ≤ 4 hilos de hardware, 1 ayudante (a 60 fps: 52 % de un núcleo contra 63 % con 3, mismo rendimiento).
  La espera activa (4000 `pause`) no era el costo; lo eran los despertares de 3 hilos.
- **Reloj HPET:** esta laptop usa `hpet` (`/sys/devices/system/clocksource/clocksource0/current_clocksource`): cada
  `steady_clock::now()` cuesta 1.2 µs. `ProfileScope` leía el reloj por dibujo aun con el perfil apagado (arreglado). Ojo: con
  `PSPRECOMP_FRAME_PROFILE` encendido los números de esta máquina incluyen ese costo.
- `execute_ge_list` leía cada comando con `load32` (4 `load8`, cada uno resuelve la dirección); ahora lee del `raw_pointer`.
- `-O1` (lo que usa el launcher) contra `-O2`: el código del juego tarda 12 % más (1.27 vs 1.13 ms). No vale el doble de
  compilación en una laptop lenta.
- Perfil de muestreo sin `perf`: `eu-stack -p <pid> -1 -n 8` en bucle. Hilo principal: ~50 % código traducido, ~35 % GE/host.
- MSAA (antes la opción no hacía nada): cada target tiene color + profundidad multisample y el render pass resuelve al color
  normal al terminar cada pase (`pResolveAttachments`), así texturas, snapshots, readback y presentador leen lo de siempre. El
  único otro escritor del color fuera del pase es `clear_image`, que limpia también el multisample. Se limita a lo que soporte el
  dispositivo (`framebufferColorSampleCounts & framebufferDepthSampleCounts`). Default ahora 1 (era 4 sin efecto). Costo en la
  Vega a 1080p: GPU 1.3 → 2.7 ms (4x) / 3.3 ms (8x).
- Falta: probar la ruta Vulkan en ventanas reales (niri en la HP, KDE, Windows) antes de 0.12.0.

## 2026-12-12 — crash del co-op largo: el jugador 2 se fugaba

- Crash de una partida co-op local de ~65 min (cuadro ~235 000, `sl03`, al pausar): `memcpy` (`0x089FBB04`) a NULL desde
  `CPSPTexture::Load` (`0x0898C600`): `CMHeapMgr` alloc (`0x089C3164` → `CMHeapLocal::vfunc_08`) devolvió 0. El motor no revisa.
- `CMHeapLocal` (vtable `0x08A7CEF8`): `+0x2C` tamaño de cabecera, `+0x38` primer hueco libre, `+0x40` bytes usados, `+0x44`
  pico, `+0x48` bloques. Bloque: `+0` magia (`0xABCDEF01` ocupado / `0xABCDEF02` libre), `+8` tamaño, `+0x10` siguiente libre.
  Heap principal en `0x08B72014`, ~18.8 MB. Diagnóstico nuevo: `PSPRECOMP_ENGINE_HEAP_DIAG[=<n>]`.
- Medido: en el nivel 1 quedan ~4 MB libres; la pausa toma ~290 KB y los devuelve; quedarse en un nivel no fuga. En el hub el
  contador `+0x40` sube ~64 B/cuadro sin que cambien bloques ni libre (contabilidad del motor, no memoria real).
- **Causa**: entidades con conteo de referencias en `+4` (slot 1 = destructor). `LoadEntityInstance(..., &out, 1)` entrega una
  referencia; el juego la suelta tras el post-load (`0x0880D50C`: `+4 -= 1`, si 0 → slot 1) y el nivel conserva la suya.
  `spawn()` del puppet no la soltaba: cada carga de nivel con co-op dejaba vivo un `CSpongeBobEnt` (~230 KB). Al volver al hub:
  6 510 KB libres con co-op contra 6 741 KB sin él; con el arreglo, 6 741 en ambos.
- Al descargarse el nivel el destructor deja la vtable de la clase base (`0x08A7A1D8`) y `+4 = 0`, así que las comprobaciones de
  vtable del host (`puppet_alive`, `puppet_valid`) ya descartan al puppet liberado.
- `kProtocol` 7 (las dos PCs tienen que liberar igual). Pendiente: probarlo en una partida online real; en headless el guion y
  `INPUT_REPLAY` no alimentan el lockstep (el replay en el host desincroniza en el tick 120 por eso, no por el puppet).
- Pantalla ancha: la PSP ya es 16:9 (480×272); en un monitor 16:9 no hay nada que ensanchar. `[Widescreen]` es herencia de VCS
  sin efecto. Para ultrawide habría que ensanchar proyección, targets y el recorte de objetos del juego: pendiente.


## 2026-12-12 (2) — compilación del launcher: units de 16 KB y caché por unit

Pedido: la primera compilación tarda ~90 min en la HP (Pentium 6405U); Dusklight "tarda 5". Dusklight es una
decompilación (C++ escrito a mano, binario precompilado): no compila el juego en la PC del jugador. Nosotros no podemos
repartir nada derivado del EBOOT, así que hay que compilar ahí; lo que sí se puede es compilar menos y mejor.

- **Por qué tardaba:** cada unit es UNA función C++ (`switch` + `goto`, ~70 000 líneas con el corte de 0x20000). Con
  `-ftime-trace` sobre la unit 3 (92 s a `-O1`, 7 s a `-O0`): 69 s en el backend, sobre todo *Control Flow Optimizer*
  (25 s), *Block Placement* (12 s) y *CodeGen Prepare* (11 s), que escalan muy mal con funciones gigantes. Apagar pases con
  `-mllvm` solo daba ~20 % (y `-enable-tail-merge=false` sobre units chicas, 6 %: descartado).
- **El tamaño de unit ya era parámetro de `psp_recomp --auto`** (sin tocar el codegen). CPU total del corpus a `-O1`:
  0x20000 (21 units) 2 439 s; 0x8000 (81) 1 638 s; **0x4000 (160) 1 589 s**; 0x2000 (318) 1 751 s (las cabeceras se
  leen por unit). Pico de memoria de la unit más grande: 891 → 379 MB. PCH: solo −10 % por unit, no vale la pena.
- **El código optimizado corre el doble de rápido:** con `hasta_nivel9.bin`, `game` 6.52 → 3.20 ms/cuadro (launcher `-O1`);
  el optimizador se rendía con las funciones gigantes. El runtime ya tenía camino rápido para 16384 (`>> 14`).
- **Cambia el reparto entre hilos:** los cuadros difieren en ~5 % de píxeles (fase de animaciones: peces, agua), porque el
  yield por spin depende de cuántas veces se vuelve al dispatcher. Jugabilidad igual (Bob en la misma posición, misma
  salida de `PSPRECOMP_CHEAT_TEST`). Por eso **`kProtocol` 8**: 0.12.0 y 0.12.1 no pueden jugar online juntas.
- **Caché por unit** (`launcher/setup.cpp`): los `.o` viven en `build/objects/<sha256(identidad del compilador + flags +
  cabeceras + CPU + nombre + contenido del .cpp)>.o` y sobreviven entre versiones. Antes la clave incluía el hash de
  `psp_recomp`, que cambia en cada build: **toda actualización recompilaba los 90 min** aunque la traducción fuera idéntica
  (entre 0.11 y 0.12 no cambió ninguna cabecera ni el codegen). La traducción es determinista (19 s aquí, salida idéntica
  byte a byte). Una actualización sin cambios en la traducción: traducir + enlazar, 19 s aquí, `.so` idéntica.
- `kMemoryPerCompile` 1200 → 600 MB; se compila primero lo más grande.
- Medido con el launcher real (`OCEANCRAB_DATA` en el scratchpad): primera compilación 124 s en esta PC (16 hilos).
  Simulación con 4 compilaciones a la vez y los tiempos medidos: 10.9 → 6.6 min (61 %), o sea **~55 min en la HP la
  primera vez**; las actualizaciones siguientes, minutos.
- El corpus de desarrollo (`profiles/spongebob/generated`) también pasó a 0x4000 (`generated_units.hpp` cambia).
- Pendiente: medir en la HP de verdad. Siguiente paso posible si hace falta más: bajar `-O1` solo en las units frías.

## 2026-12-12 (3) — 0.12.1 publicada; ideas para la 0.13 (pedido del usuario: tenerlas presentes)

0.12.1 (units de 16 KB + caché por unit) publicada: tag `v0.12.1`, los 5 workflows en verde, release con
`OceanCrab-Setup.exe` y el AppImage. Pendiente del usuario: probarla en Windows y en la HP (tiempo real de la primera
compilación; estimado ~55 min contra ~90 de antes).

**Qué tienen otros ports** (investigado el 2026-12-12):
- *sm64coopdx*: co-op hasta 16 jugadores, mods en Lua (estilo Roblox/Garry's Mod) con recarga en vivo, personajes
  propios (DynOS), mods incluidos (ciclo día/noche), modo headless.
- *Harbour Masters* (Ship of Harkinian, 2Ship2Harkinian): 60+ fps interpolados, cámara libre con stick derecho, ajustes
  de dificultad (multiplicador de daño, curación), randomizer, carpeta `mods/` con paquetes de assets (.otr/.o2r),
  autoguardado, Crowd Control, menú F1 de "Enhancements".
- *Dusklight 2.0* (decompilación de Twilight Princess, binario precompilado): sistema y gestor de mods (texturas,
  assets, jugabilidad), randomizer dentro del juego, menús fluidos a >30 fps, transiciones rápidas, sonido 5.1/7.1,
  letterbox opcional, gestor de partidas.

**Propuesta para la 0.13, "mods y control"** (en este orden):
1. Cámara con el stick derecho (la PSP no tiene; la estructura de la cámara ya está mapeada en `host/game/`).
2. Paquetes de texturas HD en `mods/`: el inspector de texturas ya identifica/vuelca; falta reemplazar por hash al cargar.
3. Remapeo del control + vibración + giroscopio (el teclado ya se remapea).
4. Terminar el co-op: jefes y cámara del invitado.
Extras chicos: opciones de dificultad (sobre los trucos), saltar logos del inicio, cronómetro/estadísticas.
Después: mods en Lua (los niveles ya usan Lua; 39 librerías mapeadas), randomizer (entender coleccionables primero),
3–4 jugadores, ultrawide.

## 2026-12-12 (4) — opinión del usuario sobre la 0.12.1; pendientes para la 0.13

- **Va bien** (probado por el usuario): co-op en línea con códigos de sala, 60 fps estables en HD en la HP, la compilación
  del launcher es muy rápida y el juego va bien con el menú F1 abierto.
- **Bug: con los fps originales (`FrameRate = 30`) el juego va lentísimo** en la laptop y en la HP. Aquí no se reproduce:
  menú y nivel 9 (`hasta_nivel9.bin`) a 38 fps y `speed=1.00x`, tanto con `SDL_VIDEODRIVER=offscreen` como con la ventana
  Vulkan en `gamescope --backend headless`. Falta saber del usuario: ¿lo cambió en vivo desde F1 › Game o al arrancar?,
  ¿en co-op en línea?, ¿cámara lenta o tirones?, ¿Linux o Windows?, ¿monitor de más de 60 Hz? Sospechas: cambio en vivo
  de 60 a 30 (`frame_rate_tick` deja `aged` viejo) o el swapchain FIFO a otra frecuencia.
- **Pedido nuevo: actualizador en línea** (botón "Buscar actualización"): consultar el último release de GitHub, comparar
  con la versión propia y bajar `OceanCrab-Setup.exe` / el AppImage. Solo cuando el usuario lo pide o lo activa.
- **Audio a 30 fps: un tercio perdido → arreglado con preemption por prioridad.** Con `FrameRate = 30` la salida SAS
  (canal 6) tenía un hueco casi en cada cuadro: 4 351 huecos, 39.5 s de silencio en 120 s del nivel 9 (5.2 s a 60 fps).
  Causa: el planificador del perfil era FIFO puro y no guardaba la prioridad. El hilo principal (prioridad 32) giraba
  ~10 ms por cuadro leyendo el reloj (el límite de 26 ms de `CApplication`) y los hilos de audio (14–19) despertaban a
  tiempo pero no corrían hasta que el principal cediera. Ahora `ThreadRecord::priority` sale de `CreateThread` y
  `preempt_for_higher_priority` (en el hook de ticks, cada 256 dispatches) le da la CPU al hilo listo de mejor
  prioridad; el desalojado queda justo detrás. Resultado: 0 huecos a 30 y a 60 fps, velocidad 1.00×, y `hasta_nivel9.bin`
  da la misma trayectoria que antes (823 muestras idénticas a 30; `60@2700` llega al mismo sitio). Co-op `kProtocol` = 9.
  La lentitud de 30 fps que vio el usuario sigue sin reproducirse aquí; puede que fuera sobre todo el audio entrecortado.

## 2026-12-12 (5) — actualizador en línea (pedido del usuario)

- **Launcher**: botón "Check for updates" (y casilla "Check when Ocean Crab starts", apagada por defecto, en
  `<data>/launcher.ini`). Consulta `api.github.com/repos/<OCEANCRAB_UPDATE_REPO>/releases/latest`; el modal "What's new"
  muestra las notas del release. Terminal: `--check-update`, `--update`.
- **Por qué `curl` del sistema**: GitHub exige HTTPS y el código de red propio (`spongebob_rooms.cpp`) solo habla HTTP.
  Linux siempre lo trae y Windows 10 1803+ trae `curl.exe`; sin él, mensaje + enlace a la página. Solo `--proto =https`
  (también en redirecciones) salvo con `OCEANCRAB_UPDATE_URL`. Se ofrece el paquete solo si GitHub publica su `digest`
  SHA-256 y la descarga coincide (tamaño + hash).
- **Rutas con acento en Windows**: `curl.exe` lee sus argumentos en la página ANSI, así que nunca recibe una ruta del
  usuario: escribe a stdout y `start_process` abre el archivo con `CreateFileW`. `check.ps1` lo prueba en Windows real
  (carpeta de datos `oceancrab-ñ`, release local por `file://`: la API limita a 60 consultas por hora e IP).
- **Instalar**: Linux renombra la descarga (`.<nombre>.update`, misma carpeta) sobre `$APPIMAGE` (el proceso en marcha
  conserva el archivo viejo) y "Restart now" arranca el nuevo con `start_detached` (doble fork + `setsid`, fuera del
  `PR_SET_PDEATHSIG`). Windows: baja `OceanCrab-Setup-<v>.exe` a `%TEMP%`, lo abre con `ShellExecute` (fuera del job que
  mata a los hijos) y el launcher se cierra para que el instalador pueda borrar su carpeta. El juego compilado no se
  toca: la clave de `game-<key>` decide si hace falta recompilar.
- **Juego**: el launcher pasa `OCEANCRAB_UPDATE_AVAILABLE=<versión>` y F1 › Ocean Crab lo avisa.
- Probado: GitHub real (0.12.1 = última), release falso 9.9.9 (`file://`): digest malo rechazado sin tocar nada,
  actualización con permisos de ejecución, carpeta de datos con acentos, build sin AppImage → solo página, 404 → mensaje,
  `start_detached` sobrevive al padre. Windows: compila con llvm-mingw; Wine no trae `curl.exe` (sale el mensaje).
  Sin probar: instalar de verdad en Windows y el aviso de F1 en pantalla.

## 2026-12-12 (6) — 🎮 cámara con el stick derecho (0.13)

- **Entrada**: el stick derecho (o el mouse capturado) va en los bytes `rx/ry` de la muestra de `sceCtrl`, que el juego no
  lee. Así viaja como el izquierdo: `PSPRECOMP_INPUT_RECORD/REPLAY` (los 2 bytes libres del registro, `^0x80` para que las
  grabaciones viejas, con 0, sean "en reposo"), el guion (`@lx:ly:rx:ry`) y el `Pad` del co-op en línea (`kProtocol` 10).
  Velocidad (`CameraStickSpeed`, 10–100 %) e inversión se aplican al muestrear: ningún ajuste de una PC toca la memoria.
- **Giro horizontal**: en el hook de `CCameraStory::vfunc_02`, antes de la actualización del juego, se rota el ojo (sus 4
  copias, cada una sobre su objetivo) alrededor del eje vertical; el rumbo no se guarda en otro lado y se queda. A fondo,
  una vuelta por segundo (medido: 9.37° por actualización a 38.5 fps).
- **Elevación**: no sirve rotar el ojo, la actualización la reimpone. Es un ángulo en `camera+0x1C0` (seno/coseno con las
  constantes 3.0 `0x08A5C17C` y 0.9 `0x08A5C188`), el mismo que cambia R + stick; el juego lo regresa a 0 a 0.4 rad/s
  (`0x08A5C180`) y lo deja ≥ −0.8 (`0x08A5C184`). El stick lo mueve a 1.2 rad/s en [−0.8, 0.8] (≈ 10° arriba a 60° abajo);
  al soltar vuelve solo, como en el original. Escribir las constantes de altura no sirve: la altura efectiva sale de su
  producto y además no converge.
- **Co-op en línea**: el giro usa polinomios en vez de `sin`/`cos` de la libm y el archivo compila con `-ffp-contract=off`,
  para dar los mismos bits en Linux y Windows. Probado anfitrión + invitado en esta PC: la cámara del invitado gira igual
  con el stick del anfitrión, 0 `DESYNC`, mismos checksums.
- **Determinismo**: el hook de la cámara se instala la primera vez que el stick se mueve; `hasta_nivel9.bin` da la misma
  trayectoria que antes (829/829). Grabar girando y reproducir: logs de cámara y jugador idénticos.
- Ojo en pruebas: `PSPRECOMP_MEMORY_STICK=off` y una carpeta vacía arrancan distinto (~20 cuadros de diferencia en la carga
  del hub); comparar siempre con la misma opción. El guion de New Game de CLAUDE.md necesita `PSPRECOMP_FRAME_RATE=30`.
- Sin probar: con mando físico en la ventana real, el mouse, vehículos/minijuegos (otra cámara: no se toca) y el panel
  de F1 en pantalla (la captura de `PSPRECOMP_WINDOW_SHOT` sale en blanco arriba).

## 2026-12-12 (7) — Discord Rich Presence (pedido del usuario, 0.13)

- El usuario confirmó que la cámara con stick derecho "funciona muy bien"; se hizo push. Pidió para la siguiente versión
  **Discord Rich Presence** y **modo primera persona**. Creó la aplicación de Discord: id `1581459958707261492` (público;
  CMake `OCEANCRAB_DISCORD_APP_ID`, `off` lo quita).
- `host/spongebob_discord.*`: IPC local de Discord sin SDK (socket `discord-ipc-N` en `XDG_RUNTIME_DIR`/`TMPDIR`/`/tmp`,
  también Flatpak, Snap y Vesktop; pipe `\\.\pipe\discord-ipc-N` en Windows). Handshake (op 0) → `READY` → `SET_ACTIVITY`
  (op 1), PING/PONG, y se borra la actividad al salir o al apagarlo. Hilo propio: el juego nunca espera a Discord; mínimo 4 s
  entre actualizaciones (Discord acepta 5 cada 20 s). Solo **lee** el juego (nombre del nivel de la sesión, `+0x0C`) y el estado
  del co-op: no toca la memoria del juego, así que el lockstep no cambia y `kProtocol` sigue en 10.
- Muestra: detalles = nombre del nivel según el propio juego, estado = "Level N of 12 · Solo/Local co-op/Online co-op"
  (co-op solo si el jugador 2 ya está en el mundo), "In the menus" sin sesión, tiempo de juego, imagen `logo`.
- **Nombres de los niveles**: `strdb_en.pkg` son textos UTF-16 comprimidos con gzip (tabla de 0x34 B por entrada desde 0x30:
  nombre[32], id, tamaño, tamaño comprimido, offset). `NAM_SL01`…`NAM_SBB3` y `NAM_SHUB`; orden de la historia (Act 1–3):
  sl01, sl02, sl03, sbb1, sl04, sl05, sl06, sbb2, sl07, sl08, sl09, sbb3 (coincide con la lista del usuario: sl07 = nivel 9).
  `LEVEL_SL0x` son nombres de zona ("Jelly Fields 1", "Rock Bottom"...).
- `[Discord] RichPresence` (F1 › Ocean Crab, con el estado de la conexión). Apagado en corridas headless (`PSPRECOMP_INPUT_*`,
  `SIMULATE_BUTTON`) salvo `PSPRECOMP_DISCORD=1`; `PSPRECOMP_DISCORD_IPC=<socket>` para probar con un Discord falso,
  `PSPRECOMP_DISCORD_LOG` imprime lo enviado.
- Probado en headless contra un Discord falso (Python, socket en el scratchpad): menús → hub ("Home Sweet Home!") → nivel 1
  ("Fun times jellyfishing with Patrick", "Level 1 of 12 · Solo") y borrado al salir. Compila para Windows (llvm-mingw).
  **Sin probar**: el Discord real, el pipe de Windows y el panel de F1 en pantalla. La imagen grande necesita que el usuario
  suba un asset llamado `logo` en el Developer Portal (Rich Presence › Art Assets).
- Ojo: `hasta_nivel9.bin` hoy carga `sl01` (el nivel 1), no el 9.

## 2026-12-13 — co-op en pantalla dividida, aparatos para el jugador 2, teletransporte y moon jump (pedido del usuario)

El usuario pidió: pantalla dividida como cámara por defecto del co-op (la compartida queda como opción), que el jugador 2
reaccione a trampolines, rayos, etc., un truco para llevar a un jugador al otro y un moon jump de saltos infinitos (como el
de Ship of Harkinian o Lighthouse).

- **Orden de un cuadro** (medido): actualización de cámara (vista v) → tick de VBlank → listas GE (dibujan con la vista que
  v dejó en el `CWCamera`). El juego hace el flip tras esperar el VBlank, así que lo presentado en un tick se dibujó dos ticks
  antes: la etiqueta de la mitad viaja `drawn → drawing → flipping → shown`.
- **`CCameraStory`** (vtable 0x08A741D0, 0x210 B; update = slot 2, 0x0880B1B8, f12 = dt). Palabras que **no** son estado de la
  vista: 0x00, 0x04, 0x3C, 0x80, 0xB8, 0xFC, 0x118 (vtables de nodos), 0xEC (puntero a sí misma), 0x17C (el `CWCamera`), 0x180,
  0x184 (entidad seguida, con refcount), 0x1DC. **+0x188 = modo**: 0 siguiendo al jugador, 4 en una conversación (planos
  propios); en ese modo se dibuja el cuadro entero.
- **Pantalla dividida**: la cámara se actualiza alternando la vista guardada de cada jugador (dt × 2); para la vista del
  jugador 2 se cambia el jugador de la sesión y `+0x184` al puppet. Cada mitad muestra el centro de su cuadro (ancho/2) y la
  compone `compose_split` en Vulkan (imagen propia, `vkCmdCopyImage`), en ventana y en readback.
- **El movimiento es relativo al `CCameraStory`** que hay en el objeto cuando el controlador lee el stick (no al `CWCamera`):
  durante la acción del puppet se carga la vista del jugador 2. Verificado: J2 giró su cámara a 3.8° y caminó a 3.9° (antes
  caminaba con el rumbo de J1, 81.7°).
- **HUD**: no es through-mode; va con una proyección ortográfica (P[0] ≈ 2/480, P[12] = −1, vtype 0x19F, coordenadas en
  píxeles). `split_hud_shift` lo detecta, calcula la x en pantalla y corre ±ancho/4 lo del tercio izquierdo/derecho cambiando
  el centro del viewport (0x45). Lo que ocupa ≥ 90 % del ancho (fundidos) no se mueve.
- **Aparatos**: los slots "lector" (22, 24…) de las clases estáticas se llaman directo, no por vtable; la sonda
  (`PSPRECOMP_VTABLE_PROBE`) mostró que se actualizan por el **slot 7** cada cuadro (CPlatformEnt: 7, 8, 11). Se engancharon
  slot 7 (+ lectores) de CRubberBand, CWaterJet, CVentEnt, CSpinWheel(Buff), CPlatformEnt, CPuckWedge, CButtonBungie,
  CBungieEnt, CBombEnt, CFluidGiveEnt, CLaserEnt y CElecArcEnt: ven al jugador más cercano; láser y arco eléctrico **se turnan**
  si los dos están a < 30 unidades (los dos pueden recibir el golpe). En sl01 las 34 plataformas ya ven al J2. `kProtocol` 11.
  **Sin probar en un nivel con trampolines o láseres** (no hay grabación que llegue).
- **Correa del J2** en pantalla dividida: 60 unidades o > 2.5 s cayendo; 90 ticks de correa corta tras aparecer (aparece junto
  a donde estaba J1 antes de que el nivel lo mueva a su inicio).
- **Moon jump** = saltos infinitos: cada cuadro se borra `kFlagDoubleJumpUsed` (0x04 de `controller+0x64`) de los dos
  jugadores. Verificado: sin el truco la 3.ª pulsación en el aire no hace nada; con él cada pulsación vuelve a saltar (y sube
  de 2.4 a 6.5). J lo prende/apaga; `PSPRECOMP_MOON_JUMP=1` en headless.
- **F8 / F9**: J2 → J1 / J1 → J2 (1 unidad al lado, velocidad a 0); F1 › Cheats › Co-op. Probado con `PSPRECOMP_CHEAT_TEST`.
- Probado: hub y sl01 en headless (dumps de cuadros), la ventana Vulkan real con gamescope (mitades + HUD + panel de Co-op),
  la carga con fundido y el modo compartido (`PSPRECOMP_COOP_CAMERA=shared`). Online sigue con cámara única (lockstep: la
  vista de la cámara cambia el movimiento, tiene que ser la misma en las dos PCs).

## 2026-12-13 (2) — prueba del usuario: trampolines, daño del J2 y reiniciar cámara

Log del usuario (`~/oceancrab-coop.log`, hub → sl01 → sl09 → sl03): el rayo sí funciona; los trampolines no, y el J2 "no
recibe daño". Pidió además un **reiniciar cámara** para cuando un evento del nivel la deja atascada.

- **Daño del J2**: sí recibía los golpes (`hits=304` en sl03), pero el host le reponía la salud a 4 cada tick. Probado en
  headless: con salud 0 el controlador pasa al estado 15 y se queda ahí; **no** toca la salud ni las vidas del J1 ni recarga el
  nivel. Salud 4 + estado 0 (`kMoveState`) + teletransporte lo devuelve: camina y salta normal. Ahora tiene salud real; a 0
  queda tendido `kKnockoutTicks` (120, ~2 s) y vuelve junto al J1 (`knockouts` en el log). Mientras está caído el mundo lo
  ignora (los aparatos y enemigos eligen al J1). Salud infinita (truco) vale para los dos. El HUD sigue mostrando la del J1.
- **Trampolines = triggers**: `lua_Trig::SetJumpHeight` (0x08893C4C) hace `dynamic_cast` a `CTriggerInterface` y escribe la
  altura en `+0x6C`. La interfaz está en `+0x17C` de `CTriggerEnt` (vtable 0x08A74C80; la de la interfaz, 0x08A74D18) y en
  `+0x164` de `CTriggerStatic` (vtable 0x08A74D78; interfaz 0x08A74E10, ctor común 0x088309D8). Verificado con volcados:
  42/42 y 74/74 objetos con la interfaz ahí; altura 0 en todos los del hub y sl01. Su slot 7 (cada cuadro, sonda) lee el
  jugador de la sesión y recorre la lista de contactos buscándolo. Se engancha el slot 7 de las dos clases con
  `Pick::Bouncy`: **solo** los triggers con altura > 0 ven al J2 (si está más cerca); el resto (planos de muerte, guiones,
  zonas) sigue siendo solo del J1, porque un guion corriendo con el J2 de jugador podría matar o mover al J1.
  `[coop] trampoline <addr> (...) jump height h` y `...: player 2's turn` en el log. **Sin probar en un trampolín real.**
  `CRubberBand` no era el trampolín (el comentario estaba mal).
- **Reiniciar cámara** (F10, F1 › Co-op, solo local): en la siguiente actualización de cada vista, modo `+0x188` = 0,
  elevación 0, objetivo = jugador + 1.3 en y, ojo 3.0 detrás (frente del jugador = (sen yaw, 0, cos yaw), verificado contra
  la velocidad) y 0.9 arriba, en las cuatro copias de ojo y objetivo. Probado: la cámara del J2, que lo miraba de frente,
  quedó detrás. Online no: la vista cambia el movimiento y tendría que viajar por el lockstep.
- **Prueba del usuario (2026-12-13, sl03)**: el daño y la vuelta del J2 funcionan (3 × "player 2 is back"), el reinicio de
  cámara también. Los trampolines **no**: el log no tiene ninguna línea `[coop] trampoline`, así que en sl03 ningún trigger
  tiene altura de salto: el trampolín de ese nivel es otra clase. Siguiente paso: una grabación (`PSPRECOMP_INPUT_RECORD`,
  con una copia de la tarjeta de memoria) hasta un trampolín, y buscar con `PSPRECOMP_VTABLE_PROBE` / volcados qué clase lanza
  al J1 (velocidad y ≫ 5.07 sin saltar). Se publica así en la 0.14.0.

## 2026-12-13 (3) — cámara propia en el co-op online (pedido del usuario)

- El usuario se quejó de que la pantalla dividida era solo local. Online es lockstep y la vista de `CCameraStory` decide
  hacia dónde camina cada jugador, así que **las dos PCs corren las dos cámaras** (lo mismo que el split local: dos
  actualizaciones por cuadro, vistas guardadas, el stick derecho de cada uno viaja en su `Pad`) y la memoria del juego sigue
  idéntica; lo único distinto es **qué se muestra**: `coop_own_view()` = 1 en el host, 2 en el invitado, y el backend Vulkan
  (`split_only`) copia a pantalla completa solo los cuadros de esa vista y repite el último sobre los del otro. HUD sin
  correr (cuadro entero). Cada jugador ve su cámara a la mitad de cuadros (como cada mitad del split local).
- El host elige (`[Coop] Camera`, F1 › Co-op antes de hospedar) y viaja en `Welcome::own_cameras`; `kProtocol` 12.
- Probado en headless con host + invitado en 127.0.0.1 (New Game, hub): 59 checksums idénticos, sin `DESYNC`; el host ve a
  J1 y el invitado a J2 desde atrás, y el invitado giró su cámara y caminó sin cambiar la vista del host.
- **Trucos y reiniciar cámara online** (el usuario: "yo pensé que las mejoras eran para los 2"): antes `cheats_tick` no
  corría online. Ahora cada `Pad` lleva los trucos de su jugador (`PlayerCheats`: salud infinita, vidas infinitas, moon jump,
  un golpe, velocidad /5, y un evento por tick: guardar/cargar posición, J2→J1, J1→J2, reiniciar cámara, vidas=N, puntos=N
  en 3 bytes); `Pad` pasa de 6 a 12 B. Las dos PCs aplican los de los dos en el mismo tick: salud, moon jump, velocidad y
  posición guardada a **su propio** Bob Esponja; vidas y enemigos a todo el juego. En local el menú vale para los dos.
  `PSPRECOMP_CHEAT_EVENT` para probar. Probado con host + invitado en 127.0.0.1: los mismos `[cheats]`/`[camera] reset` en
  los dos logs y 48 checksums idénticos. Ojo: teletransportar al J1 junto al J2 en el hub puede abrir un diálogo (el mundo se
  congela hasta cerrarlo, en las dos PCs igual). Turbo, vuelo y teletransporte de Developer siguen solo locales.

## 2026-12-14 — crash de la cámara en sbb1 (co-op online, pantalla dividida)

`game.log` del usuario: `Guest memory access ... at 0x00000054`, `guest_pc=0x08807DE8`, desde `CCameraStory::vfunc_02`, en
sbb1 con el J2 puppet. El objeto es el nodo de objetivo de la cámara (`CCameraStory+0x80`, `CCameraNodeMajor`): en modo 3
(`+0x28` del nodo = cámara `+0xA8`, lo elige `CCameraNodeMajor::vfunc_03` 0x08807F3C) sigue al nodo del ojo a través del
puntero `+0x6C` (= cámara `+0xEC`; 0x08807C4C guarda ahí `cámara+0x04`); 0x08807CE4 lo lee y, al terminar el movimiento
(`+0x2C` ≥ `+0x30`), copia meta → actual y pone a 0 el modo **y** el puntero. La pantalla dividida intercambiaba el modo por
vista pero no el puntero (`kCameraNotState` lo tenía como "puntero a sí misma"): la vista que terminaba primero lo borraba y la
otra seguía en modo 3 con puntero nulo. Arreglo: `+0xEC` pasa a ser estado de la vista (siempre apunta dentro de la misma
cámara, así que intercambiarlo es seguro). Sin grabación hasta sbb1 para reproducirlo en headless.

## 2026-12-14 (2) — post-procesado, selector de niveles, checkpoint, modo foto y launcher nuevo (pedido del usuario, "0.2.0")

- **Post-procesado** (`host/spongebob_post_process.*`, `vulkan/post.{vert,frag}`, `[PostProcess]`, F1 › Settings › Graphics):
  dos pasadas en el presentador Vulkan antes del blit al swapchain. Etapa 0: FXAA + nitidez tipo CAS + motion blur (mezcla con
  el cuadro anterior, ping-pong `accum[2]`); etapa 1: aberración cromática, bloom desde la cadena de mips, brillo/contraste/
  saturación/temperatura/gamma, viñeta, scanlines (272 líneas) y grano. Presets (Vivid, Cinematic, Dreamy, Retro TV, Noir).
  Solo con la ruta Vulkan (`ge_gpu_backend_presents_directly()`); en `PSPRECOMP_PRESENT=sdl` no hay efectos.
- **Estructuras del juego (para cambiar de nivel y volver al checkpoint)**:
  - Gestor de modos `[0x08A825D4]`: lista enlazada desde `+0x10`, siguiente `+0x08`, id `+0x14`; id 7 = `CModeMainGame`
    (vtable 0x08A77BC0). Estado de capa `+0x10` = 128 mientras sale.
  - `CModeMainGame`: `vfunc_04` (0x08865E44) = fundido de salida; `+0x358` = siguiente modo (vale 7 también jugando, **no**
    sirve para saber si está cargando); `+0x344` = secuencia de muerte (0 jugando, 1 esperando con `+0x340`, 2 fundido +
    recarga del checkpoint con 0x0887F75C y `CCheckPointData::Load` 0x08817498(estado+0x34C)). Poner `+0x344 = 2` recarga el
    último checkpoint sin quitar vida (así funciona "volver al checkpoint", F3).
  - Sesión `[0x08A82488]`: `+0x0` dt del cuadro (float), `+0xC` nombre del nivel, `+0x2C` script, `+0x6C` spawn
    (`sb_spawn01`; **vacío = crash** en `CSpongeBobEnt::vfunc_15`), `+0x110` ocupado.
  - `Game.LoadLevel` (0x0889D2B4) = nombre en sesión+0xC, `vfunc_04` del modo y `+0x358 = 7`. `level_load()` hace lo mismo
    desde el host (`host/spongebob_level.*`). Online van como eventos de truco (`CheatEvent::ResetCheckpoint/LoadLevel`).
- **Modo foto** (`host/spongebob_photo.*`, F2, F1 › Game): la cámara libre se aplica **en el renderer** a las matrices de
  vista/proyección del GE al cargarlas (comandos 0x3C/0x3D y 0x3E/0x3F; `photo_adjust_view`), así que la memoria del juego no
  cambia: funciona en pantalla dividida (cada mitad se mueve desde su propia cámara) y online. El HUD se oculta saltando los
  draws through-mode `hud_candidate && !full_width`. **Congelar el mundo**: `CApplication::vfunc_04` (0x08804CCC) pide el dt a
  `app+0x38C` por su `vfunc_02` y se lo pasa a todos los updates; un trampolín en ese slot (0x08B6F400) devuelve 0. Online la
  congelación viaja en las banderas del `Pad` (`kCheatFreeze`, `kProtocol` 15). Fotos PNG (escritor propio, deflate sin
  comprimir) en `<datos>/photos` o `PSPRECOMP_PHOTOS`; `PSPRECOMP_PHOTO_TEST=<cuadro>` lo prueba en headless. Probado: foto
  960×544 sin HUD con la cámara movida en split, posición del jugador idéntica mientras está congelado.
- **Launcher**: PIC1.PNG de fondo (stb_image), animación ICON1.PMF (H.264 144×80 en MPEG-PS) junto al título, SND0.AT3
  (ATRAC3+) en bucle (`Music` en `launcher.ini`) y **Movies**: los `.bik` de `movies`, `movies_de` y `moviescom` con sonido
  (reloj = muestras de audio consumidas). FFmpeg es opcional (`OCEANCRAB_FFMPEG=AUTO|ON|OFF`); los paquetes llevan uno mínimo
  LGPL compartido (`packaging/ffmpeg/build.sh`, 7.1.1, solo h264/atrac3p/bink). Probado en headless con
  `OCEANCRAB_SHOT`, `OCEANCRAB_SHOT_MOVIES=1` y `OCEANCRAB_MOVIE=<bik>`. **Sin probar**: el build del FFmpeg empaquetado
  (AppImage y Windows) y el co-op online del modo foto/checkpoint/niveles.

## 2026-12-15 — Contenido sin usar en el disco

- `pkg/` trae tres niveles que **ningún script carga** (no hay `level_<nombre>.lua` en `scripts.pkg`, y el EBOOT no los
  nombra): `st01` (227 ents, Fondo de Bikini con césped, burbujas, checkpoint), `dkf1` (250 ents, bosque de kelp) y `dbb1`
  (421 ents, ciudad con grietas y alcantarillas). `level1/2/3.pkg` son **otras versiones** de esos mismos tres (mismo
  `*_scene.cms`, md5 distinto, ±3 ents). Pinta a niveles de prueba/prototipo de desarrollo. Pendiente: intentar cargarlos
  (`host/spongebob_level.*` solo carga por índice de `level_list()`; habría que poner el nombre a mano y ver si sin su
  `.lua` el motor arranca).
- `test_tr1..3.pkg` NO son contenido cortado: son las pistas de Cook 'n' Cram (`mg/cnc/test_tr1`, `cnc_trk01.mnf`).
- `dojo.pkg` (48 B) y `phztst.pkg` (124 B, un `.cms` vacío) son paquetes vacíos. `sl07bms.pkg` es una copia vieja de
  `sl07_bms.pkg` (md5 distinto); `plankbos.pkg` (6 KB) vs `plankboss.pkg` (800 KB).
- En el EBOOT: `CLayerDebug`, un prompt `lua_debug> ` (consola Lua de depuración), `=(debug command)` y los comandos
  `entity:debug_rendbb/rendbs/rendhierarchy/rendnormals` (render de cajas, esferas, jerarquía y normales). Sin investigar
  si se pueden activar.
- **Cargar los niveles cortados** (F1 › Game › Level select › "Unused levels"; `host/spongebob_level.cpp`,
  `level_file_stand_in`, enganchado en `sceIoOpen`/`getstat`). `st01` carga y se ve (colinas, coral morado, camino de
  arena) y **se camina**: la colisión vieja se convierte a octree (`host/spongebob_cut_levels.cpp`; formato `.pkg` + inflate
  propio en `host/spongebob_pkg.cpp`). st01: 4506 triángulos → 2911 nodos. Probado en headless (caminar, bajar pendientes,
  saltar): st01, **dkf1** (bosque de kelp con agua y rocas; 7694 triángulos, 56694 refs: cerca del tope u16 del formato)
  y **dbb1** (un Fondo de Bikini viejo: calle con "Coral Cola", taxi, motos; 634 triángulos). Sin probar: level1/2/3,
  ventana real, co-op, y si los enemigos/checkpoint de st01 funcionan. Lo que faltaba y cómo se suple:
  - `pkg/<nivel>_bms.pkg` (no existe; los niveles cortados son anteriores a ese formato): se arma en
    `$TMPDIR/oceancrab-cut-levels/` con todo `<nivel>.pkg` + `<nivel>_scene.bms` renombrado a `<nivel>.bms` + un octree vacío.
  - Formato `.pkg`: `"pkg\0", 0, n, 1, total, total guardado, mayor, mayor guardado, 3, 0,0,0`; entradas de 0x34
    (`name[0x20]`, `índice | 0x10000 si gzip`, tamaño, guardado, offset, 0) **ordenadas por nombre en mayúsculas** (el
    juego busca por bisección: con orden ASCII no encuentra todo). Datos gzip o crudos.
  - `.ocs`/`.ocd` = colisión del mundo en octree (`CSPPhysicsMgr::LoadCollisionScene`). `.ocd`: vértices float3.
    `.ocs`: cabecera 0x44 (0, 0x9A2B5F66, nodos, 0, 0, vértices, 0, referencias, triángulos), nodos de 0x30 en orden DFS
    (u16 primera ref, u8 hoja, u8 octante en el padre (bit0 +x, bit1 +y, bit2 +z), u16 refs, u16 padre, u16 hijos[8],
    bbox min/max; raíz cúbica, refs solo en hojas, máx. 25), triángulos de 8 (`0xFACE`, v0, v1, v2; suelos +y) y la
    lista de refs u16. Verificado contra hub.ocs y sl01.ocs. Los niveles cortados traen la colisión vieja
    (`<nivel>_scene.cms`: registros de 0xD8 con posición, nombre y `.cmh`; `.cmh`: 8, nº índices, nº vértices en 0x1C,
    vértices locales desde 0x68 y luego índices u32) que el juego final ya no lee ("LoadScene ERROR Unknown file type").
  - `.ent`: 2 words, posición, rotación (rad), escala, clase[0x20], nombre[0x20]… Los niveles cortados no tienen
    `sb_spawn01` sino un Bob viejo `sb01_001.ent` (clase `SBGameType`) que confunde a la creación del jugador
    (`[sesión+0x124]` queda nulo → crash en `sub_0880CEBC`); en la copia del nivel se reemplaza por un `SpawnPoint`.
  - `col_plat_4x4_1m.cmh` no está en el disco: suple `sl06/col_plat_mtl_4x4.cmh`.
  - `level_<nivel>.lua`: el Lua del juego conserva el parser, así que basta un script en texto con `Setup()`.
  - `[io]` ahora imprime siempre las aperturas y `getstat` fallidos (así se encontró todo lo anterior).
  - `CLayerDebug` (sin crear en ningún lado que se haya encontrado) usa `Arial_8.fnt` (está en `fonts.pkg`) y `"sl01"`
    por defecto: probablemente un selector de niveles de desarrollo.

## 2026-12-15 (2) — minijuegos en el selector y más contenido sin usar
- **Modos del juego** (fábrica `0x08888260`, tabla de saltos `0x08A50ED4` indexada por el id): 1 `CModeCredits`,
  2 `CModeMainMenu`, 5 `Mini::CModeOptions` (el menú *Mini Games*: Single vs CPU / Host / Join), 7 `CModeMainGame`,
  19 `CModeSummary`, 30 `CLayerMovie`; el resto cae en el caso por defecto. Cada minijuego lo arranca `0x088A48D0`
  (`a0+0x2C`: 0 `CModeCheckPlease`, 1 `CModeCollideConcher`, 2 `CModeWarPieces`; `a0+0x30 == 1` es la rama de red).
- **F1 › Game › Level select › Mini games**: `level_load` con `mode+0x358 = 5` en vez de 7 (no toca la sesión). Probado
  en headless desde el hub: menú, lista de los tres, selección de personaje y un partido de Check Please! con goles.
  Deshabilitado en co-op (el J2 es del juego principal).
- **Incoming!! (`warnp.pkg`) guarda su prototipo**: `test_terrain.mnf` (ningún código lo nombra) = una malla con
  `test.rtf` (terreno gris de 1024×512, CLUT8 swizzled con paleta 565 y magenta `0xF81F` de transparencia, guardado de
  cabeza) y dos jugadores **de hockey** (`hockey_red_001`/`hockey_blue_001`, clase `Animated`, en (∓2, −8)) en lugar de
  los personajes: Incoming!! empezó reciclando los modelos de Check Please!. También `sticker_test.bmp`, `test_l/r.rtf`
  y `warnp_csel.mnf`. Los terrenos de verdad son BMP (`ter_ext_h01.bmp`…, máscaras destructibles, magenta = vacío).
  Formato `.rtf`: u32 tamaño de datos, u16 ancho, alto, u16 ?, u16 0, u8 0, u8 bytes por color de paleta (2/4),
  u16 número de paletas/colores, paleta, índices swizzled (bloques de 16 B × 8 filas).
- **`bmpnts.pkg`**: solo diseños de menú (`bp_chsel/bp_gsum/bp_hud/bp_psum.csa`) de un minijuego "bp" con selección
  de personaje (incluye Gary y Larry), HUD y resumen; sus texturas (`bp_hud.rtf`…) no están en ningún paquete. Nadie lo
  carga: un cuarto minijuego cortado o un nombre viejo de otro. `companim.pkg` es una versión vieja de la UI de
  Check Please! y `plankboss.pkg` una del jefe de Patrick (el juego usa `plankbos.pkg`).
- `strmenus` trae textos de una versión vieja de Collide & Conch-er con medusas (`MG_PINK/BLUE_INFO`, baches, conos,
  concha, invulnerabilidad) que el EBOOT no nombra (sin confirmar: pueden armarse por nombre).

## 2026-12-15 (3) — visor de modelos en el launcher

Botón **Models** del launcher (`launcher/models.{hpp,cpp}`): lee las cabeceras de los 77 `.pkg` del disco (0.4 s, en un
hilo), lista los 13 714 `.msh` y marca en naranja los 3 971 que **ningún** `.ent/.bms/.mnf/.lua/.ahf` ni el EBOOT nombra
(candidatos a sin usar; es una pista, no una prueba). Un modelo con el mismo nombre en varios paquetes puede ser otra
versión (p. ej. `sb01.msh` de `level3.pkg` tiene 2 920 vértices y otra cara que el de `dbb1.pkg`): hay un selector.
Rasterizador por software con z-buffer, textura con alpha test, color de vértice y una luz; los skinned salen en pose de
bind. Formatos (también en la cabecera de `models.hpp`):
- Materiales desde 0x84: shader `name[0x20]`, u32 número de parámetros @+0x20, parámetros desde +0x4C de 0x68 bytes
  (u32 tipo, `name[0x24]`, `value[0x40]`); la textura es el valor de `diffuseMap`.
- Barrido con ASan de todo el disco: 15 337 mallas decodificadas, solo `sp_car.msh` (formato 6 no skinned) falla;
  3 591 texturas, 1 sin decodificar.
Hallazgos que se ven con él: `h_squidwrd` (Bob Esponja azul de Incoming!!), `h_squid` (Calamardo con palo de hockey),
`chkpls_fish_001`–`034` (peces del público de Check Please!), `bg_ext03`–`11`, la casa/corales del menú viejo de `mm.pkg`,
`hub_iob_garybwl_upg1`. Probar: `OCEANCRAB_SHOT_MODEL=<nombre.msh>[,unnamed]` con `OCEANCRAB_SHOT` (cuadro ≥ 150).

## 2026-12-15 (4) — Rock Bottom beta (`sl07bms.pkg`)

- `strmenus_en.str`: `LEVEL_SL07` = "Rock Bottom" (y `HUB_CONCEPT_SL07_*` = "Rock Bottom Concept Art Pack"). El nivel 9
  ("24 hours of Fun at the Krusty Krab with Squidward") pasa por la zona Rock Bottom.
- El juego pide el escenario como `"%s" + "_bms"` (EBOOT: `_bms`, `%s.bms`); **nada** nombra `sl07bms.pkg`. Es otra build de
  `sl07_bms.pkg`: 739 archivos contra 769, 53 mallas solo en el beta (`sl07_004`… `sl07_553`), 83 solo en el final
  (`sl07_615`…, `gam_fightring.msh`, lightmaps `lmap_sl07a/d.rtf`), 634 texturas con el mismo nombre pero distintas, y su propia
  colisión (`sl07.ocd/.ocs`) y escena (`sl07.bms`). Es el "Rock Bottom beta" del video de Koopa Eliminator (lo jugó renombrando
  el archivo). Ninguna textura le falta: el suelo blanco y los colores vivos, sin la luz nocturna azul, son su aspecto real.
- F1 › Game › Level select › *Beta scenery* (`kBetaScenery`, índice 19; minijuegos pasa a 20; `kProtocol` 18):
  `set_beta_scenery("sl07")` en cada `level_load` y `cut_level_file` sirve `sl07bms.pkg` cuando se pide `pkg/sl07_bms.pkg`;
  pedir el escenario de otro nivel lo apaga (la historia vuelve a cargar el final). Probado en headless desde el hub:
  carga, enemigos y combate; al pelear Bob Esponja pierde una vida (2 → 1). Ojo: `PSPRECOMP_CHEAT_EVENT=…:level=19` ahora es
  este nivel; los minijuegos son `level=20`.
- Resto del video (búsqueda por nombre, 2026-12-15): no hay más paquetes huérfanos (los que nada nombra: bmpnts, companim,
  dojo y phztst vacíos, level1-3, los `*_bms` que se arman con `%s_bms`, strdb de/it/nl). `box_tele` (cajas de teletransporte
  estilo BFBB) **sí se usa** (hub, sl05, sl09). **Gary pirata (`gary_pir8`) no se usa**: solo lo nombran sus `.ent`
  (`gary_pir8.ent`, `gary_pirate.ent`); Gary Santa y Gary matón están en `hub.mnf`, `gamesetup.lua` y `level_hub.lua`.
  Botones de BFBB (`btn_basicbase/top`) y discos de hockey (`puck`) aparecen en los niveles cortados (st01/dkf1/dbb1/level1).
  Sin rastro por nombre: el restaurante en el barco de la botella, la escena monocromática en negro, Patbot y los Happiness
  Nuggets viejos (si están, son piezas del escenario de algún nivel, sin nombre propio).

## 2026-12-15 (5) — visor de niveles (maquetas) y repaso de la distancia de dibujo

- Launcher › Models › **Levels** (`ModelLibrary::load_level`): las 28 escenas `.bms` del disco (historia, hub, niveles cortados,
  Rock Bottom beta, pistas de prueba de Collide & Conch-er, pista de Check Please!, menú viejo, mapas de Incoming!!) con las
  entidades de su `.mnf`, sobre una base de madera. Formatos en `models.hpp`: `.bms` = cabecera 0x18 + registros de 0xB4
  (posición @8, malla @0x6C, caja @0x8C; solo traslación: caja de la malla + posición = caja guardada; en dbb1/st01 la caja
  vale 0); `.ent` = posición @8, rotación @0x14, escala @0x20, clase @0x2C, malla @0x84 (`.ahf` → `.msh` del mismo nombre).
  Los domos de cielo se detectan por geometría (altos, redondos y con el centro de ≥ la mitad de las piezas dentro) y van
  ocultos; "Cut" corta lo de arriba (techos). El color de vértice de las mallas formato 5 va **doblado** (el GE dobla: el
  canal se concentra en 2–8 con pico en 15). Carga ~0.1 s y dibujo ~0.04 s por nivel; ASan limpio en los 28.
  `OCEANCRAB_SHOT_LEVEL=<nombre>[@<corte>]`.
- **Distancia de dibujo**: ya estaba hecha (sesión 2026-11-21 (11), `Rendering.DrawDistance` 1–64). Medido otra vez: en juego la
  `CPSPViewport` (`0x08D57B54`; FOV +0x28, aspecto +0x2C, near +0x30, far +0x34) usa FOV 53°, near 0.2, far 85 (en el menú 0.1 /
  100); niebla despejada hasta 34 y total a 72. Los niveles miden 200–600 unidades. Con 64 (el `.ini` de pruebas ya lo tiene) se ve
  el escenario lejano en sl01 y sl07 y los enemigos colocados (`StdEnemyEnt`) por los globales `0x08A7D514/24`.
  Lo que no aparece de lejos: los enemigos de **oleadas**. `CWSpawnPoint` (0xE8 bytes) no guarda ningún rango: los scripts los
  sueltan por eventos (`spawner_001`, `SpawnerAddLink`, `setN_enemy_kill_counter`, triggers). Adelantarlos cambiaría el diseño de
  los encuentros (y la memoria: ~4 MB libres en el nivel 1), no es distancia de dibujo.

## 2026-12-15 (6) — looks de miedo y shaders de ReShade (0.18.0)

- `post.frag` gana tinte (mezcla "overlay" con `TintColor`, conserva la luz), `Warp` (ondas que crecen hacia los bordes + zoom que
  respira) y `Pulse` (viñeta con latido lub-dub, ~70 lpm). Presets de miedo en una fila "Scary:" (botones rojos): Nightmare,
  Haunted VHS, Ashen Fog, Blood Moon, Drowned, Night Vision. Solo render: no tocan la memoria (co-op en línea a salvo).
- **vkBasalt funciona sin cambios**: compilado en el scratchpad (meson en un venv + SPIRV-Headers), cargado con
  `VK_ADD_IMPLICIT_LAYER_PATH` + `ENABLE_VKBASALT=1`; CAS, MagicBloom, FilmicPass y Glitch.fx de `crosire/reshade-shaders`
  (ramas `slim` + `legacy`, juntar las carpetas). Actúa al presentar, así que `PSPRECOMP_WINDOW_SHOT` NO lo ve: capturar con
  `gamescopectl screenshot <png>` desde dentro de `gamescope --backend headless` (script que espera la línea `[window] shot`).
  También afecta al menú F1; no a las fotos del modo foto. ReShade en Windows (Vulkan, `engine\SpongeBobNative.exe`): sin probar.
- Ojo en pruebas: con 6 juegos en paralelo bajo gamescope, `PSPRECOMP_WINDOW_SHOT_AT` cae antes de cargar el nivel; de 2 en 2 va bien.
- La alternativa propia (carpeta `shaders/` con GLSL compilado al vuelo con glslang) queda como idea si vkBasalt/ReShade no bastan.

## 2026-12-15 (7) — shaders propios con recarga en vivo

- `host/spongebob_user_shader.*`: `.frag`/`.glsl` de `<datos>/shaders` (`PSPRECOMP_SHADERS`; si la carpeta no existe se crea con
  crt, comic, possessed, underwater y un README). Se compilan con **glslang 15.1.0** (FetchContent, estático, sin HLSL/optimizador
  ni binarios; en Windows no añade DLLs). Preámbulo fijo: `u_frame`, `u_previous` (salida del cuadro anterior, para estelas),
  `v_uv`, `o_color`, push constants `oc.resolution/time/frame/params` + macros de Shadertoy; `#line 1` para que los errores
  apunten a las líneas del jugador ("line N: ..."). Si hay `mainImage` y no `main`, se añade un `main` que la llama.
- Vulkan: `UserPass` reutiliza el render pass, sampler y layout de descriptores del posprocesado; dos salidas que se alternan
  (la otra es `u_previous`). `create_fullscreen_pipeline` sale de `create_post_pipeline`. Corre aunque el posprocesado propio
  esté apagado. Al recompilar (`generation` nueva) espera los presents y cambia el pipeline.
- `user_shader_poll()` corre en el hilo que presenta: revisa fecha/tamaño del archivo cada 0.5 s. Compilar: 130–220 ms la primera
  vez (inicializa glslang), 1–8 ms después. Un archivo roto deja el último bueno; una elección nueva que falla no muestra nada.
- Los presets conservan el shader elegido. El shader se lee de la config guardada, no del override del modo foto.
- Probado en headless con gamescope (4 ejemplos + recarga: roto → error con línea, arreglado → recompila y se ve).
  Build de Windows con llvm-mingw: OK (1 min 51 s con FFmpeg).
- Ojo pruebas: un error en mi script dejó al juego sin `PSPRECOMP_CONFIG`/`MEMORY_STICK` → usó el `.ini` y la tarjeta reales del
  usuario; el juego reescribe el guardado al arrancar (quedó idéntico a su `.bak`). Revisar siempre que el entorno llegue al juego.

## 2026-12-15 (8) — Oclusión ambiental y rayos de luz

- `[PostProcess] AmbientOcclusion` / `LightRays` (0–100). Se dibujan en `ge_gpu_backend_finish_color_frame`, en el target
  mostrado, cuando llega el primer draw plano (through u ortográfico) después de los de perspectiva: así el HUD no se oscurece.
  Si el cuadro no tiene HUD, al final.
- Distancia: de la matriz del propio draw (`model_to_clip` fila z / `model_to_view_z`) → `dist = p14 / (z_ndc + p10)`;
  `z_ndc = (d − zcenter)/zscale` con el viewport del GE (profundidad invertida: lejos = 0).
- Costo: leer la profundidad MSAA 8x ~50 veces por píxel costaba ~7 ms de GPU (GTX 1650); con una pasada previa que la convierte
  a distancia R32F a media resolución (una lectura por píxel) baja a ~1 ms.
- La cámara del juego mira ~30° hacia abajo: la "superficie" queda muy fuera de pantalla. El punto de la luz se acerca al borde
  (a lo largo de su dirección) y los rayos bajan en diagonal. "Cielo" = más lejos que `min(far·0.97, 160)`.
- Desactivado en pantalla dividida (haría falta una pasada por vista). Hub: sin cielo, solo AO. Rock Bottom: los rayos le dan bruma.

## 2026-12-15 (9) — Minijuegos en red: ad hoc emulado

- **Causa del congelamiento al elegir Host/Join**: `sceUtilityGetSystemParamString` (0x34B78343, apodo) era un stub que no
  escribía el búfer; el juego lo convierte a UTF-16 (`0x0881C2D4`) y gira en un bucle sobre basura (en `CPSPAdhoc`, ra
  `0x08907A38`). Encontrado con gdb leyendo el `AllegrexContext` (registro con gpr[0]=0 y sp en RAM).
- **`host/spongebob_adhoc.cpp`**: sceNet/sceNetAdhoc (solo **PDP**, puerto 0x309)/sceNetAdhocctl (Create/Scan/Join/
  GetScanInfo/GetPeerList/Disconnect, handler `0x08907594` con eventos 1 conectar, 2 desconectar, 3 escaneo: pone bits en
  `CPSPAdhoc+0x44`) + `sceWlanGetSwitchState` = 1 + `sceUtilityMsgDialog` (por ahora responde "sí" solo). UDP a un único
  compañero: `PSPRECOMP_ADHOC=host[:port] | join:<addr>[:port]` (27313). Baliza cada 200 ms con MAC (02:0C:AB:00:00:01/02),
  grupo, conectado, apodo. Los handlers se llaman con `host_call_guest` desde el HLE o desde `wait_vblank`.
- Grupo del juego: `SBTOSOA`. Entradas: ScanInfo 0x1C bytes, PeerInfo 152 bytes.
- **Probado** con dos copias en la misma PC por 127.0.0.1: anfitrión crea, el otro escanea y se une, lista de jugadores,
  menú de los tres minijuegos, selección de personaje sincronizada y un partido de Check Please! con goles en las dos.
  El menú admite hasta 4 jugadores (falta: más de un compañero).

## 2026-12-15 (10) — Exportar a Blender, música elegible, fondo del launcher

- **Plankton volador en sl05** (el usuario lo vio siguiéndolo): es del juego. `lvlcmn/plankton.ent` (clase `CPlanktonFollow`)
  se crea en cada nivel (`CModeMainGame`, "---MEM: post plankton"); los scripts (`scripts.pkg`, Lua 5.1 de 32 bits: convertir a
  64 bits para `luac -l`) hacen `Ent.SetEnabled("planktonfollow", true)` al cargar sl01, sl02, sl04, sl05 y sl08, y
  `awayPlankton()` (de `fx.lua`; `herePlankton()` lo hace aparecer) lo despide. En sl05 sigue al jugador aun tras morir.
  El usuario dijo que lo deje así.
- **Música de los niveles**: `sound/music/*.wav` son VAG mono a 16 kHz que el juego carga enteros en su heap. Darle otro archivo
  más grande (incluso 756 KB en vez de 305 KB) deja al nivel siguiente sin memoria → "There is a problem reading the disc".
  Solución: el juego siempre lee su archivo; `level_music_replacement` reconoce en `sceSasSetVoice` los datos de ese archivo
  (primeros 64 bytes de ADPCM) y la voz decodifica los de la pista elegida (`SasVoiceState::replacement`).
- Launcher: `.glb` con PNG sin compresión (deflate stored) por textura; las tiras se pasan a triángulos alternando el orden y
  quitando las degeneradas; el "stand" del visor nunca se exporta. Verificado leyendo el `.glb` y dibujándolo con sus texturas.

## 2026-12-16 — colisión de los niveles cortados desde el escenario (0.50.0)

- El usuario: en st01 "casi nada tiene colisiones, incluido el piso". Medido (mapa visto desde arriba): la colisión vieja
  (`col_*.cmh` del `.cms`) cubre ~0.5 % del suelo de st01 (un caminito junto al inicio); el resto del escenario no tenía nada.
- `scenery_triangles` (en `host/spongebob_cut_levels.cpp`) decodifica cada pieza del `_scene.bms` con `oceancrab::decode_model`
  (`launcher/models.cpp`, ahora también compilado en el juego) y `merge_collision` la convierte: solo lo que mira arriba/abajo
  (|n.y| > 0.35, orientado hacia arriba como en los `.ocs` reales: `cross(v1-v0, v2-v0).y > 0`), cada pieza en su propia
  rejilla de 48 celdas por lado (mín. 0.3) y, si no cabe, se quitan primero las piezas con menos área de piso (hojas, plantas).
  Piezas pequeñas y muy densas (< 20 de lado, > 1500 triángulos: matas de coral de 5955) se vuelven una caja con paredes.
  Domos de cielo fuera (detectados con la caja de los vértices: la escena de dbb1 trae las cajas en cero).
- El límite real es el octree: **referencias totales ≤ 65535** (u16 de la primera ref por nodo). Con cajas AABB, un triángulo
  inclinado grande entraba en cientos de hojas (800 000 refs con 21 000 triángulos); ahora la prueba es triángulo-caja (SAT)
  y no se subdivide por debajo de 1 unidad. Los niveles reales: ≤ 11 000 triángulos, ~3.7 refs por triángulo, hojas ≤ 25.
- Resultado: st01 16 868 triángulos (4506 viejos), dkf1 14 353, dbb1 16 662 (antes 634), level1-3 parecido; ~0.5 s al cargar.
  Probado en headless en st01: camina por el pasto sin hundirse. `PSPRECOMP_CUT_COLLISION_LOG` traza cada intento.
- Pendiente del pedido del usuario: distancia de dibujo extendida (escenario y objetos por separado, LoD) y truco de los
  carros del minijuego en los niveles.

## 2026-12-16 (2) — distancia de dibujo de verdad: el far del viewport (0.50.0)

- Síntoma: con `DrawDistance=64` el suelo lejano de st01 seguía negro, y desde el aire solo se veía a Bob. El far del GE y la
  niebla sí se extendían, pero el motor recorta las mallas del escenario por su cuenta.
- El recorte usa el far del `CPSPViewport` (`0x08D57B54`, el mismo en el hub y en st01; near `+0x30` = 0.2, far `+0x34` = 85).
  Hay un puntero estable en `0x08BC573C`. Multiplicarlo ×64 (y el GE ×64) muestra el nivel entero. El campo se lee en cada
  cuadro para recortar, pero la proyección que llega al GE solo se reconstruye en `CPSPViewport` slot 18
  (`0x0898A664`, lee near/far en `0x0898AC98`), así que la extensión del GE sigue haciendo falta. Si la proyección llega con
  far ≈ al valor que escribimos, no se extiende otra vez.
- Descartados: `0x0895D134` (prueba de proximidad de 15 unidades, CSBWorld), los candidatos far² de `PSPRECOMP_FIND_FAR`. El
  juego **no usa `BBOX`/`BJUMP`** del GE (0 pruebas en st01), y el ejecutable no tiene LoD propio (ninguna cadena "lod").
- Opciones: `DrawDistance` (escenario), `ObjectDistance` (entidades, 0 = igual), `DistantDetail` (full/balanced/low = 0/4/10 px
  de radio a 272 líneas). El LoD guarda en caché la esfera de cada malla (clave: dirección de vértices/índices + firma), la
  pasa a vista con world·view y salta el draw (avanzando las direcciones del GE) si queda entera más allá del far original y
  mide menos que el umbral. En st01 las piezas de terreno miden decenas de px, así que solo caen los adornos: Low salta ~32 %
  de los draws lejanos, GPU 0.65→0.37 ms y listas GE 2.4→1.85 ms. Balanced casi no cambia nada.
- En línea viajan `draw_distance` y `object_distance` en el `Welcome` (`kProtocol` 19). Distant detail es solo de render.
- Herramientas: `PSPRECOMP_POKE_FLOATS=...:<factor>@<cuadro>` y `PSPRECOMP_FIND_FAR=<cuadro>` (con `PSPRECOMP_PLAYER_LOG`).

## 2026-12-16 (3) — los niveles cortados dejaban memoria ocupada (crash al cargar sl01 después de st01)

- Reporte del usuario: tras jugar st01, al cargar sl01 el juego murió en `CWResource::ctor_or_dtor` con `a0=0` (el heap del
  motor no tenía memoria). Reproducido: sl01 desde el hub usa 15.0 MB (3.9 MB libres); después de st01, 18.25 MB (714 KB).
  No era la distancia de dibujo ni la colisión nueva (con `PSPRECOMP_CUT_COLLISION_OLD=1` igual).
- Pista definitiva en `PSPRECOMP_GAME_LOG`: entre niveles el motor hace `AllAssetClear` e imprime lo que queda
  (`used: 2407556 blocks: 3` siempre). Tras st01: `used: 5000188 blocks: 5`, 2.6 MB que no se liberan nunca.
- Causa: el manifiesto de los niveles cortados (`st01.mnf`) nombra `st01_scene.bms`, así que el paquete del nivel cargaba el
  escenario **otra vez** después de que el motor lo armara desde `<nivel>_bms.pkg` (que además quita ese paquete antes de
  cargar `<nivel>.pkg`). Los manifiestos de los niveles terminados solo nombran `.ent`. Además los dos paquetes generados
  llevaban todos los archivos (en los terminados, `sl01.pkg` y `sl01_bms.pkg` comparten 25 de ~4000).
- Arreglo (`spongebob_cut_levels.cpp`): el `.bms` se comenta en el `.mnf`; `<nivel>_bms.pkg` lleva el `.bms`, sus mallas,
  las texturas y la colisión; `<nivel>.pkg` todo menos el `.bms` y las mallas que solo usa el escenario (ninguna otra cosa
  nombra su nombre). Las texturas van en los dos: las entidades las necesitan cuando el `_bms` ya no está.
- level1–3 nunca cargaban ("problem reading the disc"): el motor busca `<nivel>.mnf` y traen `st01.mnf`/`dkf1.mnf`/`dbb1.mnf`.
  Se renombra.
- Verificado: los cinco niveles cortados cargan, se ven igual, y el `AllAssetClear` siguiente vuelve a 2407556/3; st01→sl01
  deja sl01 en 15.3 MB con 3.98 MB libres.

## 2026-12-16 (4) — sound test y galería de texturas en el launcher (0.50.0)

Puntos 2 y 3 del plan de preservación. Todo en `launcher/archive.*` (+ páginas en `main.cpp`, botones *Sounds* y
*Textures* junto a *History*, solo con el juego ya compilado, como *Models*).

- **Sonidos**: 790 VAG en `USRDIR/sound/<41 carpetas>/*.wav` + 75 `.wav` (también VAG) dentro de `chkpls`, `cnc`, `warnp` y
  `lvlcmn.pkg` = 864 (los 7 de `sl06` que no son `VAGp` son basura y se omiten). Cabecera VAG big-endian: tamaño @0x0C,
  frecuencia @0x10 (16000 voces, 22050 efectos/música), bloques de 16 bytes desde 0x30 (flag 7 = fin, 1 = último).
  Grupos: `music`; `*_en`/`common_sb` = voces en inglés; `*_de` = alemán; el resto, efectos. Se tocan por el canal de
  audio de películas del `Mixer` (la música del launcher baja a 0 mientras la página está abierta). WAV = PCM 16 bits mono a
  la frecuencia original.
- **Texturas**: 1456 nombres únicos (`.rtf` y `.bmp`) en los paquetes, con la lista de paquetes que tienen cada uno (las
  copias pueden diferir). **Las `.rtf` están guardadas de cabeza** (fila 0 = abajo; los quads del juego ponen v=0 abajo),
  así que la galería y el PNG las voltean; el `.glb` del visor de modelos NO (ahí las UV ya cuadran). Magenta (FF00FF) es
  transparente en las calcomanías de Incoming!! (`.bmp` y `.rtf`). `.spx` = hojas de sprites: "spx\0" @8, chunks (u32 tag,
  u32 tamaño) desde 0x30; 0x4001 = sprites (4 floats u0 v0 u1 v1; v = 0 arriba de la imagen ya volteada), 0x4000 = nombre de la
  textura @+4. 150 texturas tienen sprites (fuentes, HUD, menús). `arial_8.rtf` es de tipo 14 sin paleta (relleno a
  cuadros, la fuente real es `arial_8-0.rtf`): no se muestra.
- Escaneo: solo las tablas de los paquetes (y las `.spx`, que son chicas); ~0.1 s con caché caliente.

## 2026-12-16 (5) — navegador de textos y Museo (0.50.0)

- **Textos**: `strdb_{en,de,it,nl}.pkg` → `<archivo>_<idioma>.str`, UTF-16LE con BOM, `@CLAVE<tab>texto` por línea (CRLF),
  `#` comentarios ("autogenerated file - DO NOT EDIT"). 19 archivos, 2478 claves (sl03 y sl09 vacíos). Marcas: `{n}` salto,
  `{i:MNU_NAVHELP_ACCEPT}` botón por nombre, `[[i hoja.spx N]]` sprite **N desde 0** (com_pkup: 0 arcoíris/invencible,
  1 Sandy, 2 Squidward, 3 Patrick, 4 SpongeBuff), `[Laughing]` acotaciones. Las `.spx` cuentan **v desde arriba de la imagen
  derecha** (la `.rtf` volteada), no de su primera fila.
- **Lua**: `scripts.pkg`, 31 chunks Lua 5.1 de 32 bits (int/size_t de 4, número de 8) sin nombres ni líneas; el `luac5.1`
  del sistema (64 bits) los rechaza: desensamblador propio en `launcher/texts.cpp` con pseudocódigo por instrucción y el
  nombre de cada closure sacado del `SETGLOBAL`/`SETTABLE` que la sigue. API del juego visible: `Game.SetSBPath`,
  `Sound.PlayLocalized`, `Dialogue.Set/YesNo`, `Timer.Start`, `Ent.SetPosition`, `Movie`+`AddSubTitle` (subtitles.lua).
- **Voz ↔ texto**: no hay tabla; los scripts hacen `Sound.PlayLocalized("HUB_DD1_PAT_LN1.wav")` y luego
  `Dialogue.Set("hub_HUB_DD1_PAT_LINE1")`. Emparejando así salen 46 líneas con voz; las demás voces (GP_*, HM_*) las toca el
  ejecutable o las entidades. 306 claves aparecen en algún script.
- **Museo**: página de tarjetas (History, Models, Sounds, Textures, Text; luego Unused y Your collection); Models salió de la
  fila principal (se encimaba con el logo a 900 px).

## 2026-12-17 — Museo: Your collection y Unused (0.50.0)

- **Your collection**: `<datos>/collection` (PNG/JPEG/BMP, subcarpetas), orden natural por nombre, miniaturas de 320 px en un
  hilo, visor con zoom/arrastre. `load_png` (stb) ahora lee JPEG/BMP y aplica la orientación EXIF (fotos de celular).
- **Unused**: tokens `[A-Za-z0-9_.-]{3,}` (con y sin extensión) de todo archivo de los paquetes salvo datos puros
  (rtf/bmp/wav/ang/fnt) + el EBOOT; ~3 s. Un nombre es "sin usar" si ningún archivo lo menciona. Resultados: 219 sonidos
  (321 con idiomas: casi todos `HM_*`, frases de pista sin texto ni referencia, y `*_old`), 79 texturas (`sticker_test.bmp`,
  toldos, interiores), los modelos `!named` del visor. **Falsos positivos conocidos**: `level_<código>.lua` (el EBOOT usa
  `level_%s.lua`) y las claves de texto (1914 de 2478 "sin usar", incluso `YES`): por eso los textos no entran. Los
  `GP_*` sí los nombra el EBOOT.
- Cadenas del EBOOT: 6791 (≥5 caracteres); filtros "mensajes" (ERROR!/assert/errno, 353), "fuentes" (3 `.cpp`) y
  "debug/trucos" (40: `entity:debug_rendbb`, `lua_debug>`, `CLayerDebug`, `CLayerCheat`, `FIXME.BIN`). Curiosidad: "ERROR!Bad
  parameters in Command and Concher function" — nombre previo de *Collide & Conch-er*.


## 2026-12-17 (2) — animaciones: `.ahf` y `.ang` (0.50.0)

- **`.ahf`** (esqueleto): `u32 0x01000000`, `u32 huesos`, 0x48 bytes por hueso (posición de reposo en el espacio de la malla
  @+4, padre @+0x12, hijos @+0x18, nombre @+0x38). Sin rotaciones en reposo. La malla format 6: peso `j` (/128) → `bones[j]`
  del lote, índice al `.ahf` (comprobado: la pose sale bien).
- **`.ang`** leído en el motor por `0x08975A74` (animación: flags, huesos, *shift*, keys/s, 30.0) y `0x08976ECC` (pista:
  `u16 canales, u16 keys` y los bloques según bits 0x200/0x40/0x08/0x400/0x80/0x10/0x800/0x100/0x20). El muestreo
  (`0x08977C2C`) confirma rotación `s16/4096` (constante `0x0025B7D8` = 1/4096) con lerp por el lado corto, escala `s16/4096`
  y traslación `s16 / 2^(15-shift)` (shift en `+0x42` de la pista). En el disco solo hay 0x41, 0x145, 0x1C7 y 0xC3. La
  traslación se **suma** al offset de reposo respecto al padre (las piernas se agachan en `idle`, los brazos se estiran en
  `spinner_buff`). Las claves están en orden de canal, no intercaladas. Cada animación termina con 2 o 4 bytes de relleno.
- `sb01` tiene **dos esqueletos**: 89 huesos en los niveles (`dbb1.pkg`..., 47 animaciones `idle01`, `run01`...) y 38 en
  `lobby.pkg` (70 animaciones `idle`, `run`, `hammer`... de otra versión). Se juntan las animaciones del mismo nombre de
  archivo de todos los paquetes con el mismo número de huesos.
- Launcher: `launcher/animation.*`; visor con animación/Play/barra/velocidad (`OCEANCRAB_SHOT_MODEL=sb01.msh,anim=run01@0.15`);
  el `.glb` lleva skin (4 pesos más grandes, renormalizados) y animaciones (LINEAR, cuaterniones del mismo lado). Validado con
  `gltf-validator` (0 errores/avisos). 226 modelos con esqueleto, 223 con animaciones; `--extract --models` sigue en ~2.5 min
  (581 MB).

## 2026-12-17 (3) — accesibilidad, dificultad, speedrun, logros, gamepad, ultrawide y paquetes de texturas (pedido del usuario)

- **Filtros** (`spongebob_accessibility.*`): daltonización (matrices de Machado 2009, lineal) y alto contraste (Sobel a 1.5
  texels para que el grano de las texturas no salga como puntos) en `post.frag`; corren con `[PostProcess] Enabled=false`.
- **Subtítulos** (`spongebob_subtitles.*`): cada voz es `sound/<nivel>_<idioma>/<VOZ>.wav`, abierto justo antes de sonar
  (`cut_level_file`). El disco solo trae texto para 46 de 295 voces (HUB_DD*, que el juego ya muestra): el texto lo escribe el
  usuario en `<datos>/subtitles/<en|de>.txt` (plantilla generada con quién habla). No escribir transcripciones nosotros.
  El menú ImGui no se armaba con F1 cerrado salvo overlays: ahora también con subtítulos, timer o aviso de logro.
- **Ultrawide**: con `[Widescreen]` fijo > 16:9 la resolución interna PSP/escala crece a lo ancho (`resolve_internal_resolution(config)`).
- **Dificultad** (`spongebob_difficulty.*`): tope de salud 2/1, fácil devuelve un golpe de cada dos, enemigos ×2/×3 al verlos a 2,
  vidas que no bajan. Apagada en co-op en línea. `hasta_nivel9.bin` nunca recibe daño: fácil y KeepLives sin probar.
- **Speedrun** (`spongebob_speedrun.*`): split al cambiar `world_level_name()`, final con `gameoutro*` (session+0xCC), cliente de
  LiveSplit Server probado con un servidor falso. "Sin cargas" casi igual al real: la carga del nivel corre con el modo ya activo.
- **Logros** (`spongebob_achievements.*`): 16 propios. Los enemigos de la grabación solo bajan de 2 a 1 (nunca 0): derrota =
  0 o desaparecer tras un golpe en el mismo nivel, sin verificar.
- **Gamepad** (`spongebob_gamepad.*`): remapeo, vibración (lee memoria) y giroscopio; headless ignora los controles, así que
  vibración y giroscopio no se probaron con hardware.
- **Paquetes de texturas** (`spongebob_texture_pack.*`): hash FNV-1a de tamaño + RGBA nivel 0; probado con las 2410 texturas
  del inicio del hub volcadas, teñidas y al doble: todo reemplazado y alineado. El volcado necesitaba PNG con alfa
  (sin él las sombras salían como cuadros negros).

## 2026-12-17 (4) — 0.80.0: nota del desarrollador y código legible

- History: último capítulo *A note from the developer* (texto del usuario, tal cual).
- `docs/CODE_GUIDE.md`: guía en lenguaje llano para programadores nuevos (ideas, mapa de `host/`, vida de un cuadro,
  receta para añadir una función, la regla del lockstep). Mantenerla al día al crear módulos.
- `cheats_tick` (y con él dificultad, speedrun, logros y vibración) salió de `spongebob_profile.cpp` a
  `spongebob_cheats.cpp`; lo que comparten está en `spongebob_profile_internal.hpp`. `PSPRECOMP_CHEAT_TEST` da lo mismo.
- Cada header de `host/` empieza con un comentario de para qué sirve; se borró `ge_present_shader.hpp` (HLSL de DX12 sin uso).
- Publicada la 0.80.0 (tag `v0.80.0`; CI, AppImage y Windows en verde).

## 2026-12-17 (4) — 0.80.1: turbo, ajustes en vivo, ultrawide, reiniciar y dispositivos (pedido del usuario)

- **Turbo (Tab)**: medía ~1.09× porque cada cuadro se dibujaba (15 ms: juego 5, GE 4, presentar 5.5). Ahora con Tab solo se
  dibuja un cuadro cada 16 ms de reloj real: en los demás, `kGeCommandPrimitive` solo avanza los punteros de vértices/índices
  (`ge_draw_advance`) y `present_display_frame` cierra el cuadro sin presentar. ~3× con la máquina cargada. Determinismo
  verificado (hasta_nivel9 con y sin `PSPRECOMP_TURBO=3000-6000`: mismas posiciones).
- **Ajustes en vivo**: `ge_gpu_backend_apply_live_settings()` (tras cada presentación) compara resolución/forma/MSAA con lo que
  corre el backend; si cambió: `vkDeviceWaitIdle`, borra targets, split, efectos de profundidad, recrea el readback y, con MSAA,
  render pass + pipelines (`choose_samples`, `create_target_pass` extraídos de `create_backend`). Probado con
  `PSPRECOMP_SETTING_AT` (1920x1088 8x → 480x272 → 960x544 4x → 21:9 → 16:9) sin fallos.
- **Ultrawide**: la 0.80.0 estiraba el 3D y el HUD (la captura de un monitor 32:9 simulado con gamescope lo mostró).
  `widen_for_ultrawide` divide la columna x de la proyección por el estiramiento (perspectiva) y deja el HUD en el 16:9 del
  centro (ortográfico que no ocupa toda la pantalla). El juego recorta el escenario con su propio frustum: a 32:9 quedaban
  franjas grises a los lados (a 21:9 no). Probé enganchar `CWViewport::SetPerspective` (vtable `0x08A7B610` slot 9 =
  `0x0899A498`, guarda fov/near/far y aspecto = ancho/alto de los píxeles en `+0x2C`, OR 0x20 en `+0x44`) multiplicando el
  aspecto: el juego lo usó (proyecciones a 3.53) pero empezó a recortar arriba y abajo; sus planos de recorte salen de FOV y
  aspecto de otra forma. Descartado: el menú ya no ofrece 32:9. No hay `jal` directos a `0x0899A498`.
- **Reiniciar**: `game_control().restart` → `rt.stop("starting over")` en el VBlank → `main.cpp` reejecuta (como el co-op).
- **Dispositivos**: `[Controls] Player1Device/Player2Device`; `g_pads` pasó de 2 a 4. Teclado al jugador 2 = el bloque del
  teclado escribe en `g_keyboard_player2` y `display_window_input_player2` lo devuelve. Sin probar con controles reales.

## 2026-12-17 (5) — 🔬 estudio del VFPU: fidelidad instrucción por instrucción (pedido del usuario)

- **Inventario** (`.text` completo, `dump_function` + desensamblador VFPU propio en el scratchpad): solo **744** instrucciones
  VFPU de 14 tipos: `lv.q` 224, `sv.q` 129, `vmov` 83, `vscl`/`vi2s`/`vf2iz` 64 c/u, `mfv` 41, `mtv` 39, `vflush` 10,
  `lv.s` 10, `vtfm` 8, `vmmov` 6, `vpfxs` 1, `vmmul` 1. Por zonas:
  - `CPSPGraphics3D::vfunc_19` (`0x089A30C0`): `vmmul.q` (producto de matrices), ~3.3 M llamadas hasta el hub.
  - `CPSPPolyChopper::vfunc_01`: 8 `vtfm.q` (transformar vértices al recortar polígonos).
  - `0x089D5DA4–0x089D7xxx`: `vscl.q` → `vf2iz.q` → `vi2s.q` (float → PCM de 16 bits; audio de Bink).
  - `0x08A0A95C…`: `memcpy` con VFPU (`lv.q`/`sv.q` + `vmmov.t`/`vmov.t` para realinear), `memset` (`0x08A0B0C4`:
    `vpfxs` xxxx + `vmov.q` para repetir el byte, 7 778 llamadas) y rutinas que guardan/restauran/reinician todo el estado
    del VFPU (`0x08A0ABD4`, `0x08A0AE00`, `0x08A0AEF4`, `0x08A0AFE8`, `0x08A0B034`, `0x08A0B07C`).
- **Comparado con PPSSPP** (`Core/MIPS/InterpreterVFPU.cpp`, `MIPSVFPUUtils.cpp`): `ReadVector/WriteVector/ReadMatrix/
  WriteMatrix` (incluida la matriz transpuesta con desplazamiento), `vmmov`, `vscl`, `vf2iz` (NaN → 0x7FFFFFFF, saturación),
  `vi2s`, `vmov` con prefijos, `vpfx`, `vflush`, `lv.q/sv.q/lv.s` coinciden.
- **Diferencias**:
  1. **`mfvc`/`mtvc` mal traducidos** (bug genérico del codegen): `codegen_main.cpp` emite `d.word & 0x7F` para `Mfv`/`Mtv`, y
     se pierde el bit 7 que elige un registro de control: `mtv $r8, ctrl11` escribe en el registro de datos 0x0B. Solo lo
     usan las rutinas de guardar/restaurar estado, que **no corren nunca** (0 llamadas hasta el hub, medido con
     `PSPRECOMP_COUNT_PC` + `PSPRECOMP_NO_CHAIN`); `mfv $zero, ctrl127` (sincronía) no hace nada en ningún caso.
  2. `vmmul`/`vtfm`: PPSSPP usa un producto punto con el redondeo del hardware (`vfpu_dot`), pone los NaN en `0x7F800001` y
     los denormales a cero con signo; nosotros sumamos en orden con floats IEEE. Diferencias en el último bit, deterministas
     (todo compila con `-ffp-contract=off`).
- `PSPRECOMP_COUNT_PC` no imprimía nada: nadie llamaba a `report_counted_pcs()` (ahora `main.cpp` al terminar) y con
  encadenado (`invoke_chained_direct`) no cuenta: usar `PSPRECOMP_NO_CHAIN=1`.
- **Arreglado (con visto bueno del usuario)**: el codegen emite `d.word & 0xFF` para `Mfv`/`Mtv` (bit 7 = registro de
  control); `mfv $zero` y los registros > `$143` no generan nada (como PPSSPP). El camino optimizado (`vfpu_scalar_bits_ct`)
  ya generaba `<8u>` donde debía ser `<136u>`: ahora sale bien. `AllegrexContext::vfpu_ctrl` arranca con los valores de
  reset del hardware (prefijos `0xE4`, CC `0x3F`, REV `0x7772CEAB`, RCX `0x3F80000x`): antes eran 0, y un prefijo S/T 0
  significa "todas las lanes leen x". `mtvc` respeta qué bits se pueden escribir (`vfpu_ctrl_write`, REV y reservados de
  solo lectura). Test `test_vfpu_control_registers`. Corpus regenerado: solo cambian las 85 líneas de `mfv/mtv` (7 unidades).
  Cuadro 3000 del hub idéntico byte a byte a antes; `hasta_nivel9.bin` corre completo.

