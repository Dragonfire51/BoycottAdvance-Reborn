# BoycottAdvance-Reborn â€” notas de depuraciĂłn

ReimplementaciĂłn limpia del emulador GBA BoycottAdvance 0.2.8 (C).
El usuario se comunica en espaĂ±ol. Repo privado `Dragonfire51/BoycottAdvance-Reborn`.
`Pokemon Esmeralda.gba` (16 MB, gamecode BPES) vive en la raĂ­z del repo.

## Documentación de referencia (OBLIGATORIA)

**Usar SIEMPRE GBATEK como referencia** para corregir bugs y añadir implementaciones:
<https://problemkaputt.de/gbatek.htm> (texto plano: <https://problemkaputt.de/gbatek.txt>).
Es el documento técnico de referencia de no$gba (Martin Korth): mapas de memoria/IO,
registros LCD/sonido/DMA/timers/interrupciones, opcodes ARM/THUMB, funciones BIOS.
Antes de tocar el núcleo, comprobar el comportamiento contra GBATEK y citar la sección.

Nota de acceso: el sitio devuelve **403** a `curl`/`wget` directos (bloqueo de
user-agent). Descargarlo con la herramienta de extracción web (Tavily) o desde un
navegador; no usar `curl` para leerlo.

## Bootstrap del entorno (antes de tocar codigo)

Claude Code arranca sin memoria de sesiones anteriores: el unico contexto
persistente es este archivo. Leerlo entero al empezar.

**Referencia mGBA (OBLIGATORIA)**: ademas de GBATEK, el codigo fuente de mGBA es
la referencia de comportamiento para bugs de emulacion. Clonarlo una vez:

```bash
git clone --depth 1 https://github.com/mgba-emu/mgba /workspace/mgba
```

Metodo de depuracion probado: compilar el core de mGBA y el nuestro con el mismo
ROM e instrumentar ambos para comparar estado **frame a frame** (DISPCNT, VRAM,
paleta, OAM, framebuffer, histograma de SWI). Asi se localizo la causa real de la
pantalla negra de Esmeralda (SWI de descompresion del BIOS sin implementar). No
basta con leer mGBA: hay que differ el estado observable.

**Dependencias** (una sola vez por entorno):

```bash
# Nucleo + build Linux (SDL2)
sudo apt-get update && sudo apt-get install -y build-essential pkg-config libsdl2-dev

# Cross-compile Windows nativo (GDI/D3D9/WinMM, sin SDL2)
sudo apt-get install -y gcc-mingw-w64-i686 gcc-mingw-w64-x86-64
```

**Compilar los tres targets** (todos deben pasar sin errores antes de commitear):

```bash
make                              # Linux (usa SDL2)
make -f Makefile.win32            # Windows x86_64 (PE32+, sin SDL2)
make -f Makefile.win32 ARCH=i686  # Windows x86   (PE32,  sin SDL2)
```

Verificar que el binario Windows sea nativo (sin SDL2) y de subsistema GUI:

```bash
x86_64-w64-mingw32-objdump -p boycottadvance-reborn-x86_64.exe | grep -i "DLL Name"
# esperado: KERNEL32, USER32, GDI32, SHELL32, d3d9, winmm, comdlg32, msvcrt
```

**Trampa de edicion**: las recetas de `Makefile` y `Makefile.win32` usan
tabuladores reales. Si un editor los convierte a espacios, `make` falla con
`missing separator`. No reformatear esos archivos.

**Verificacion sin pantalla**: en este entorno no hay display ni hardware, asi que
los bugs de video/sonido se verifican por instrumentacion (comparar registros y
memoria contra mGBA / la referencia), no "a ojo". Aportar numeros antes/despues.

**Regla de la rama Win32**: no introducir SDL2. La GUI es nativa (ventana GDI /
Direct3D 9, audio WinMM/DirectSound, menus Win32 completos).

**REGLA DE REFERENCIA (obligatoria)**: para la correccion de registros, timings y
renderizado, la referencia es **GBATEK** (`https://problemkaputt.de/gbatek.txt`),
NO el codigo de mGBA. mGBA se usa solo como comparador de salida (framebuffer),
nunca como especificacion: copiar sus trucos/desvios ha introducido regresiones
(ver v1.4.13 -> v1.4.14). Antes de cambiar un offset o una tabla, citar la linea
de GBATEK y anotar el numero de registro exacto.

**Verificacion de offsets**: contrastar SIEMPRE contra la tabla del "GBA I/O Map"
de GBATEK. Mapa de ventanas correcto: WIN0H `0x040`, WIN1H `0x042`, WIN0V
`0x044`, WIN1V `0x046`, WININ `0x048`, WINOUT `0x04A`, MOSAIC `0x04C`,
BLDCNT `0x050`, BLDALPHA `0x052`, BLDY `0x054`. (El commit 8653e81 de v1.4.13
los desplazo +4 bytes y rompio todas las capas con ventana.)

## FIX 2026-11-01: logo "GAME FREAK" ausente en la intro de Esmeralda (affine-set)

- **Sintoma**: la intro de Pokemon Esmeralda no dibujaba el cartel "GAME FREAK".
  Nuestros frames f440-780 tenian 0-2 px de logo; VBA-M dibuja 583 px en f600/f700.
  (Verificado headless: los PPM de mGBA estan en orden **BGR**, hay que permutar
  canales al comparar; VBA-M y nuestro `shot` ya salen en RGB.)
- **Cadena de la causa**: las matrices afines de OBJ 12-20 de OAM valian **0x7FFF**
  (saturacion int16) en vez del valor real. Traza de la escritura (OAMWATCH en
  `mem.c`): `CPUSET32 f459 pc=082EE812 src=0300247C dst=07000184 v=7FFF0C00`.
  `pc=082EE812` es el retorno tras `svc #0xb` (CpuSet): el juego copia un
  template de OAM desde IWRAM a `0x07000000` cada frame. El `0x7FFF` ya estaba en
  IWRAM, generado por la SWI **0x0F ObjAffineSet** (tambien 0x0E BgAffineSet).
- **Causa raiz** (`src/bios.c`, `swi_obj_affine_set` y `swi_affine_set`): el
  producto `sx` (escala 8.8) x coseno (**1.15**, tabla `AFF_SCALE=32768`) se
  desplazaba `>> 7`, dando un resultado 16.16 saturado a 0x7FFF. El
  desplazamiento correcto es **`>> 15`** (8.8 * 1.15 -> 8.8). Medido: con
  `sx=512` (escala 2.0) y `theta=0` (`c=32768`), `>>7` daba 131072 (saturado a
  32767) y `>>15` da 512, que es lo que mGBA/VBA-M escriben.
  Ademas `rx/ry` de BgAffineSet tenian un `>>8` de mas que compensaba el error
  anterior; ahora `rx = ox - A*cx - B*cy` (sin desplazamiento, como mGBA).
- **Referencia**: GBATEK "BIOS Functions - BgAffineSet/ObjAffineSet"; mGBA
  `src/gba/bios.c` `_ObjAffineSet` (`a*256` desde float, equivalente a `>>15`);
  VBA-M `src/core/gba/internal/gbaBios.cpp` `BIOS_ObjAffineSet` (`>>14` con su
  tabla seno en 1.14). Los tres coinciden en producir un elemento 8.8.
- **Verificacion headless** (mismo codigo que el .exe, `boycottadvance-reborn
  -video <dir> 720 <rom>`; PNG por frame + WAV, todo desde el core):
  logo px ANTES->DESPUES = f500 2->537, f600 2->583, f700 2->583
  (VBA-M f600/f700 = 583); region del logo (y64..85,x45..199) f700 diff = 0 px.
  El residuo de f600 fuera del logo es desfase de fase (mejor match en f610).
- **Sin regresion**: Fire Emblem (usa BgAffineSet) f300/f500 **0 px** de
  diferencia antes/despues; suite `gba-tests` **76 PASSED** (identico baseline).
  Los 3 targets compilan sin warnings; win32/win64 sin SDL2 (solo
  KERNEL32/USER32/GDI32/SHELL32/d3d9/winmm/comdlg32/msvcrt).
- **P1-P6 / A1-A6 / V1-V2 del checklist del revisor**: revisados contra GBATEK,
  mGBA y VBA-M. P1 (affine BG en modos bitmap) y P2 (mosaic con pb/pd) ya
  estaban en `render_bitmap`/`render_affine_bg`; P3 (recarga de BGxX/Y con
  `sext28` en cada escritura) ya en `mem.c` casos 0x28-0x3E; P4 (ventana con
  wrap `x1>x2`, identico a VBA-M `CPUUpdateWindow0`) ya en `ppu.c`; P5 (OBJ 2D
  con wrap de columna `&0x1F`, GBATEK "Two Dimensional Character Mapping" /
  mGBA `maskLo=0x3FE`) ya en `render_objs`; P6 (render de linea antes de HBlank
  DMA/IRQ, y HBlank DMA solo en lineas <160) ya en `gba.c`. A1 (pacing:
  `apu_available()>2048` -> sleep en `win32.c`/`main.c`), A2 (`apu_fifo_tick`
  con fase 32.32 al ritmo del timer), A3 (`io_raw` como shadow crudo en
  escrituras de 8 bit), A4 (sin reinicio de longitud en 0x070), A5 (reset de
  FIFO limpia `fifo_prev/frac/interp`), A6 (`lsum*(vol+1)*pv/2` y ganancia final
  x48) ya implementados. V1 (Reset de D3D9 en resize + DEVICELOST/NOTRESET) y
  V2 (`fit_rect` 3:2 con letterbox + filtros POINT explicitos) ya en `video.c`.
  No se reescribio ninguno de estos: solo el fix del affine-set.

## RELEASE v1.4.33 (publicado 2026-11-03)

- **Queja del usuario**: "cada `.sav` debe corresponder a cada juego y cada
  savestate tambien; son por separado y NO intercambiables". Dos bugs reales,
  ambos con raiz en el formato del savestate.
- **Bug 1 (`.sav` deja de guardar / desincronia de tamano)**: `gba_save_state`
  guardaba `save_type` **y** `rom_size`, pero `gba_load_state` restauraba solo
  `save_type` (nunca `save_size`). Cargar un state de un juego flash (Emerald,
  `SAVE_FLASH128`, 128 KB) sobre uno SRAM (Fire Emblem, 32 KB) dejaba
  `save_type=3` con `save_size=32768`: el siguiente `gba_save_battery` escribia
  el tamano equivocado y el `.sav` dejaba de funcionar (y el state ajeno podia
  crashear). **Arreglo**: `save_type`/`save_size` describen el **cartucho**, no
  el estado, asi que ya **no** se toman del fichero; tras cargar se recalculan
  del ROM con `gba_recompute_cart(g)` (nuevo, `src/gba.c`) + `flash_init`.
  `save_size_for(type)` unifica el mapeo tipo->tamano (antes duplicado en 3
  sitios) para que `save_type` y `save_size` no puedan desincronizarse.
- **Bug 2 (savestates intercambiables entre juegos)**: el state **no** llevaba
  identidad, asi que `gba_load_state` aceptaba el de otro juego (`rv=0`).
  **Arreglo**: formato **v8** con cabecera `BARS` + version + **game code**
  (`rom[0xAC..0xAF]`) + `rom_size`; se rechaza (`-1`) si no coincide con el ROM
  cargado. Ademas el nombre del state pasa de `state<N>.sav` (compartido por
  TODOS los juegos) a `<rom>.ss<slot>` (`src/win32.c`, `src/main.c`; Android ya
  usaba `<rom>.ss<slot>` en `acore.c`). La extension `.ssN` no colisiona con el
  `.sav` de bateria.
- **Extra**: al cambiar de ROM los frontends ahora **vuelcan la bateria del
  juego anterior** (`load_rom` en win32.c/main.c, `acore_load_rom` en Android)
  antes de perder su estado; antes ese `.sav` se perdia.
- **Verificacion** (harnesses en `/tmp`, no versionados): `gamecycle` (A=Emerald,
  B=FireEmblem: B rechaza el state de A `rv=-1`, carga el suyo `rv=0`, y su
  `save_type/save_size` quedan intactos 1/32768), `linktest` (save_type 1->3
  cruzado corregido), `flashtest3` (ciclo flash erase+program+banco persiste),
  `crashtest`. Suite `gba_test_suite.py`: **76 PASSED / 48 FAILED / 9 UNKNOWN**
  (baseline). 3 targets limpios (`make`, `make -f Makefile.win32` x86_64 + i686,
  sin SDL2, subsistema GUI=2).
- **Publicacion**: tag `v1.4.33` = commit `8b96d3d` (main); tag rodante `Latest`
  movido al mismo commit. El workflow `build-binaries` ahora tiene un **job
  `android`** que compila el APK (`./gradlew assembleDebug`) y lo publica como
  asset `boycottadvance-reborn-android.apk` junto a los binarios de escritorio
  (peticion del usuario: "publicar el ultimo Build de Android a LATEST junto con
  los otros binarios"). Release `v1.4.33` con 8 assets; `Latest` renombrado a
  "Latest (v1.4.33)" y assets reemplazados (`gh release upload --clobber`).
  Marcadas `prerelease=true` las 3 anteriores: `v1.4.32`, `v1.4.31`, `v1.4.30`.
- **Nota**: la divergencia de framebuffer contra mGBA en la intro (f60/f300)
  sigue siendo el desfase de arranque HLE vs BIOS ya documentado; el fix de
  esta version es de persistencia, no de render.

## RELEASE v1.4.20 (publicado 2026-10-28)

- **Causa raiz de los glitches de la intro de Pokemon Esmeralda** (faltaba el
  cartel "GAME FREAK presenta", no aparecian Groudon/Kyogre y el fondo salia
  distorsionado). NO era la PPU (exonerada: registros identicos en f2420) ni OAM
  ni DMA: era el **coste de los SWI de descompresion del BIOS**.
  - **Sintoma medido**: el reloj de la CPU saltaba **+306848 ciclos (~1.09
    frames) en un solo frame** (f454, `pc=082EE81A`, THUMB, SWI `0x12`
    LZ77UnCompVram). El clamp de resincronizacion de `run_frame_core` lo
    delataba (`RESYNC f454 ... delta=306848`). Presente tambien en fastboot.
  - **Causa**: `swi_lz77`/`swi_rluncomp`/`swi_huffuncomp`/`swi_bitunpack`/
    `swi_diffunfilter` llamaban a `gba_add_cycles()` con el coste **entero**
    (`20 + 14*(len/8+1) + 10*len` = 385058 ciclos para una descompresion de
    ~38 KB). La CPU quedaba 1.37 frames por delante de un plumazo: se saltaba
    cientos de scanlines **sin despachar las IRQ de HBlank/VBlank**, asi que el
    juego perdia las interrupciones de linea y la animacion de la intro se
    desincronizaba.
  - **Prueba**: poniendo a 0 los ciclos de esos SWI el salto desaparecia
    (delta=0 en f454/f500/f1000).
  - **Arreglo** (total de ciclos **identico** al de mGBA, solo cambia el
    reparto): nuevo `gba_swi_stall(g, n)` (`src/arm.c`) que **acumula** el coste
    en `cst.swi_stall` (`src/gba.h`) y `arm_execute` lo **drena a trozos** dentro
    del presupuesto de cada segmento, despues de servir la IRQ de linea. Es el
    equivalente al `biosStall` de mGBA (`src/gba/bios.c`, `GBA_SWI_LZ77_UNCOMP_*`),
    que re-lanza el SWI cada 18 ciclos. La PPU vuelve a marcar el ritmo y las IRQ
    caen en su scanline.
  - **Resultado**: deriva de ciclos **+306848 -> 0-2** (f454..f3000). Framebuffer
    alineado contra mGBA (modo BIOS): f400 identico (0 px), f1000 identico (0 px);
    f2420 pasa de fondo uniforme sin criatura a coincidir con mGBA (Groudon
    presente, solo paleta/atributos OBJ pendientes).
  - **Savestate**: la version del formato sube a **3** (`BARS` + `buf[n++]=3`)
    porque `CpuState` crece 4 bytes; los estados v2 se rechazan.
  - Archivos: `src/arm.c`, `src/arm.h`, `src/bios.c`, `src/gba.c`, `src/gba.h`,
    `src/main.c`, `src/win32.c`, `README.md`, `AGENTS.md`. 3 targets sin warnings
    (`make`, `make -f Makefile.win32`, `ARCH=i686`); win32/win64 sin SDL2
    (solo KERNEL32/GDI32/D3D9/WINMM/USER32/COMDLG32/SHELL32/msvcrt).
  - **Tag** `v1.4.20` = commit `5c16b79` (main); tag rodante `Latest` movido al
    mismo commit. GitHub Actions `build-binaries` (run 40763777508, success)
    publico el release `v1.4.20` (id 427159697, 5 assets). Release rodante
    `Latest` (id 413237927) renombrado a "Latest (v1.4.20)" y assets reemplazados
    via API. `v1.4.19` marcado `prerelease=true`.

## RELEASE v1.4.14 (publicado 2026-10-23)

- **Tag** `v1.4.14` = commit `43e704e` (main); tag rodante `Latest` movido al mismo commit. Publicado con 5 assets (release id 422393808 + Latest id 413237927).
- **TAGS Y RELEASES ANTIGUOS BORRADOS** por peticion del usuario (sus compilaciones no funcionan bien): quedan solo las tags `v1.4.14` y `Latest`, y solo los releases `v1.4.14` y `Latest`. Los releases v1.2.0..v1.4.13 y sus tags se eliminaron via API.
- Contenido (todo verificado contra GBATEK):
  - **`src/mem.c` (REGLA DE LA REGRESION)**: restaurados los offsets de ventana. El bloque vuelve a WIN0H/WIN1H/WIN0V/WIN1V = 0x40/42/44/46 y WININ/WINOUT = 0x48/4A. El commit 8653e81 de v1.4.13 lo habia desplazado +4 bytes, corrompiendo cajas de dialogo, menus y fundidos en Pokemon Esmeralda, Medabots AX y Fire Emblem. `mem.c` queda funcionalmente identico a v1.4.12.
  - **`src/apu.c`**: tabla de duty PSG segun GBATEK (`{0x80,0xC0,0xF0,0xFC}`, pulso HIGH en el primer paso). La tabla de Pan Docs (`{01,81,87,7E}`) tenia el pulso desfasado 4 pasos => timbre erroneo en los blips de menu.
  - **`src/ppu.c`**: en modos bitmap 3-5 el tile de OBJ indexa el area de 16K en `0x06014000` con mascara de 9 bits (slot 0-511), sin underflow; modos 0-2 usan 10 bits sobre `0x06010000`.
  - **`src/gba.c`**: el flag VBlank de DISPSTAT se pone en lineas 160..226 (no en la 227).
- **No es bug**: el destello blanco al final de la intro del BIOS es autentico (el BIOS real hace fade a blanco antes del handoff al cartucho). Confirmado: ocurre igual en v1.4.12.
- Binarios: los 3 targets compilan sin warnings (`make`, `make -f Makefile.win32`, `ARCH=i686`). Windows nativo sin SDL2.

## RELEASE v1.4.13 (publicado 2026-10-23)

- **Tag** `v1.4.13` = commit `f11007a` (main); tag rodante `Latest` movido al mismo commit (`git tag -f Latest && git push -f origin Latest`).
- **Publicacion manual de assets**: el workflow `build-binaries.yml` (run 40032122931, disparado por el push del tag) se quedo **atascado >35 min** en el paso "Install mingw and zip" de los dos jobs de Windows (`apt-get` del runner, problema de infraestructura, no del codigo). Los jobs `linux` y `macos` si completaron. Como el release quedaba sin publicar, se publicaron los 5 assets **a mano via API** con los binarios compilados y verificados en local (linux/macos ademas desde los artefactos de CI):
  - `POST /releases` con `tag_name=v1.4.13` -> release id 422374127; 5 assets subidos a `uploads.github.com`.
  - Release rodante `Latest` (id 413237927) renombrado a "Latest (v1.4.13)", borrados los 5 assets viejos (DELETE) y subidos los nuevos.
  - `v1.4.12` y `v1.4.11` marcados `prerelease=true` (queda como estable solo `v1.4.13` + `Latest`).
  - Run atascado cancelado (`POST /actions/runs/{id}/cancel`).
  - **Leccion**: si el runner de GitHub vuelve a colgarse en `apt-get`, no esperar; publicar con los binarios locales (`make`, `make -f Makefile.win32` x86_64 + i686) porque reproducen exactamente los assets del CI (mismo Makefile).
- Contenido:
  - **`src/ppu.c`**: `render_objs` usa `obj_base = (mode >= 3) ? 0x14000 : 0x10000`. En modos bitmap (3/4/5) la VRAM de OBJ empieza en `0x06014000` (GBATEK), asi que los tiles 512-1023 se leen del slot correcto en vez de envolver a `0x06010000`. El commit anterior (67b714d) tenia `0x10000` fijo, incorrecto para bitmap.
  - **`src/mem.c`**: registros de ventana en las direcciones GBATEK (`WININ=0x040`, `WIN0H=0x044`, `WIN0V=0x048`).
  - **`tools/`**: nuevos harnesses de comparacion de framebuffer `synt_our.c` / `synt_ref.c` y `gen_blend_test.py` (genera ROMs sinteticos modo 3/4 con blend/BLDY).
- Verificado: los tres targets compilan **sin warnings** (`make`, `make -f Makefile.win32` y `ARCH=i686`); los PE son subsistema GUI=2 con solo DLLs nativas (KERNEL32/USER32/GDI32/SHELL32/d3d9/winmm/comdlg32/msvcrt, **sin SDL2**).

## RELEASE v1.4.12 (publicado 2026-10-23)

- **Tag** `v1.4.12` = commit `37e2443` (main); tag rodante `Latest` movido al mismo commit (`git tag -f Latest && git push -f origin Latest`). GitHub Actions (`build-binaries.yml`, disparado por el push del tag `v1.4.12`) publico el release `v1.4.12` con sus 5 assets (run 39897449744, success).
- Contenido: **OBJ mosaic implementado en `render_objs` (src/ppu.c)** segun GBATEK ("Mosaic Function", seccion OBJ) y contrastado contra el renderer software de mGBA (`software-obj.c` + `video-software.c`):
  - Activacion por OBJ: `attr0` bit 12 (`Mosaic`).
  - Tamano por OBJ: registro `MOSAIC` bits **8-11** = OBJ H-Size (−1), bits **12-15** = OBJ V-Size (−1); deshabilitado si el OBJ no tiene el bit.
  - **Cuadricula alineada a pantalla** (como mGBA): el bloque se engancha en `outX % mosaicH == 0` y `mosaicY = y - (y % mosaicV)`.
  - Cada pixel es colorizado por el **pixel superior-izquierdo** del bloque que lo cubre (GBATEK).
  - El bloque vertical se engancha por **scanline** y se sujeta a las filas visibles del sprite (`if (mos_y < ypos) mos_y = ypos; if (mos_y >= ypos+bh) mos_y = ypos+bh-1`), igual que el clamp de mGBA (`video-software.c:1043-1049`).
  - Affine OBJ: el transform se muestrea en el **origen del bloque** (screen-aligned).
  - Los mosaics de OBJ no-rotados mantienen h/v-flip correcto.
  - `tools/test_obj_mosaic.c`: test sintetico (OBJ 16x16 con mosaic en X=40,Y=20) que togglea el bit 12 de attr0 y verifica que cambian los pixeles renderizados (CRC mosaic `BA8F8CB0` vs normal `F1ED8DD1`).
  - Sin regresion en los 3 test ROMs: Emerald, Medabots AX, Fire Emblem mantienen registros DISPCNT/BLDCNT/BLDY identicos antes/despues.
- Ademas: fix de `-Wformat-truncation` en `path_abspath` (`src/main.c`: `snprintf("%.*s", outsz-1, ...)`).
- Verificado: `make` limpiо (sin warnings); `make -f Makefile.win32` y `ARCH=i686` compilan **sin warnings** y producen PE32/PE32+ de subsistema GUI=2 con solo DLLs nativas (KERNEL32/USER32/GDI32/SHELL32/d3d9/winmm/comdlg32/msvcrt, **sin SDL2**).

## RELEASE v1.4.11 (publicado 2026-10-22)

- **Tag** `v1.4.11` = commit `134ecab` (main); tag rodante `Latest` movido al mismo commit (`git tag -f Latest && git push -f origin Latest`). GitHub Actions (`build-binaries.yml`, disparado por el push del tag `v1.4.11`) publico el release `v1.4.11` (id 421109179) con sus 5 assets.
- **Assets de `Latest` reemplazados via API** (release id 413237927, renombrada de "Latest (v1.4.10)" a "Latest (v1.4.11)"): borrar los 5 viejos (DELETE por `asset.url`) y subir los de v1.4.11 descargandolos del release nuevo (GET con `Accept: application/octet-stream`). **OJO**: la subida de assets NO va a `api.github.com` sino a `uploads.github.com` (`POST /repos/{owner}/{repo}/releases/{id}/assets?name=...`); a `api.github.com` da 404.
- **Todas las versiones antiguas marcadas como pre-release** via API (`PATCH /releases/{id}` con `{"prerelease": true}`): v1.2.0..v1.4.10 (16 releases). Quedan como normales solo `v1.4.11` y `Latest`.
- **OJO credenciales git**: el remote `origin` llevaba un token antiguo incrustado (`https://ghu_...@github.com/...`) que provoco prompt de password y push rechazado. Fix: `git remote set-url origin "https://${GITHUB_TOKEN}@github.com/Dragonfire51/BoycottAdvance-Reborn.git"`. Si vuelve a pedir password al hacer push, re-aplicar eso. Tambien: si el remote `main` avanzo (commit ajeno, p.ej. "TEST ROMs"), `git fetch origin && git rebase origin/main` antes de push.
- Contenido de la version: cobro de ciclos de CPU para las SWI de BIOS (`CpuSet`, `Div`, LZ77/RL/Huff, `DiffUnFilter`) via `gba_add_cycles()`, cobro de ciclos por transferencia DMA (`mem.c`, GBATEK "DMA Transfers"), y `wait_mask` selectivo para `IntrWait`/`VBlankIntrWait` (solo la IRQ esperada despierta). Verificacion: Medabots AX entra al gameplay en f973 vs f979 de mGBA (antes f18), frames 100-899 100% identicos; Emerald 576/600 frames DISPCNT identicos.

## RELEASE v1.4.10 (publicado 2026-10-22)

- **Tag** `v1.4.10` = `758207e` (main), tag rodante `Latest` movido al mismo commit.
- **Releases**: `v1.4.10` (id 420224236) y `Latest` (id 413237927, renombrado a "Latest (v1.4.10)"), ambos con los 5 assets.
- GitHub ya marca `v1.4.10` como *latest* del repo (el problema de v1.4.1 con el release viejo marcado como latest queda resuelto).
- Contenido: fix de descompresion a VRAM (barras verticales de Esmeralda) + los fixes de CPU ya en el arbol (FIQ bancado r8-r12, `user_reg()` para LDM/STM con bit S, MUL{S}/MULS solo N/Z, retorno por SPSR, MSR SPSR bloqueado en USR) + escalado con aspecto 3:2.
- **OJO al versionar**: v1.4.9 ya estaba publicado (keypad + clamp de ventanas), asi que este release es v1.4.10. Antes de hacer bump, comprobar `git tag` y `/releases`: si el tag existe, NO reescribirlo.
## FIX velocidad Medabots + sleep selectivo (SESION 2026-10-22) — "Medabots demasiado rapido"

**Sintoma reportado por el usuario**: Medabots AX Rokusho entraba al gameplay en ~f18
(decenas de veces mas rapido que mGBA, que llega a f979).

**Causa raiz**: el nucleo **no cobraba ciclos de CPU por las SWI de BIOS ni por las DMA**.
Las SWI de descompresion ("SWI 0x12" de Medabots, que copia ~50KB a VRAM/EWRAM) terminaban en
casi 0 ciclos y las **DMA** (ROM->EWRAM de las cabeceras, fills de VRAM) escribian al instante
sin avanzar `g->cycle`. Con todo el arranque "gratis", el juego pasaba 18 frames emulados y
entraba al gameplay.

**Arreglos** (GBATEK como referencia):
- `src/bios.c`: costes de ciclos por SWI — `CpuSet` (30+12*n), `Div` (4+13*loops+7), LZ77/RL/Huff
  (20+6*total), `DiffUnFilter` (16+8*total). Nueva llamada `gba_add_cycles()` (src/arm.c) para
  cargar ciclos desde el HLE del BIOS sin acoplarse a `arm_execute`.
- `src/mem.c` `dma_run()`: cobra `count` ciclos (unidad 32-bit) o `count*2` (16-bit), GBATEK
  "DMA Transfers".
- `src/gba.h`/`src/arm.c`/`src/gba.c`/`src/mem.c`/`src/bios.c`: reemplazo de `bool intr_wait`
  por `uint16_t cst.wait_mask`. **Solo la SWI que se espera despierta a la CPU**: `swi_intr_wait`
  (0x04) pone `wait_mask=r1&0x3FFF`; `swi_vblank_intr_wait` (0x05) `wait_mask=IF_VBLANK`;
  `Halt`/`Stop`/HALTCNT directo ponen `wait_mask=0` (cualquier IRQ despierta, GBATEK). En
  `arm_execute()`, una CPU halteada con `wait_mask!=0` solo despierta cuando el flag esperado
  llega; si no, duerme el resto del frame. Antes, cualquier IRQ (p.ej. timer/serial) hacia
  reintentar el bucle del BIOS una vez por scanline y el reloj percibido se destemplaba.
- `tools/headharness.c`/`tools/mgbaharness.c`: comparacion frame a frame de DISPCNT, dumps de
  VRAM/paleta/OAM y render por capas (OBJ-only/BG-only) contra mGBA.

**Verificacion (differ contra mGBA, mismos ROMs)**:
- Medabots: transiciones DISPCNT `mgba [(0,0000),(18,0140),(596,3140),(976,3040),(979,3F40)]`
  vs `nuestro [(0,0000),(15,0140),(591,3140),(971,3040),(973,3F40)]` — el arranque ya entra al
  gameplay en f973 (antes f18), frames 100-899 **100% identicos**, 0-99 al 97% y 900-999 al 92%.
  El "demasiado rapido" queda resuelto.
- Emerald: `mgba [0080@0,0140@12,1F40@207]` vs `nuestro [0080@0,0140@11,1F40@186]`; frames
  300-599 **100% identicos** (576/600 globales).
- gbatests (`/workspace/gbatests`, fleroviux): arm/bios/thumb/nes/unsafe/save al 99.6% y
  memory/ppu al 100% de VRAM identica a mGBA — sin regresiones de CPU/SWI/DMA.
- Los tres targets compilan limpios (Linux `make`, win64/win32 `Makefile.win32`, subsistema GUI,
  sin SDL2). OJO: `make -f Makefile.win32 clean` borra ambos .exe y los `src/*.o` estan
  compartidos con make de Linux — alternar builds sin `clean` produce objetos contaminados
  (errores de link con SDL en win32); siempre `clean` entre targets. Nota de entorno: este
  sandbox pierde /tmp, los mingw-w64 y pkg-config/libsdl2-dev entre sesiones; reinstalar con
  apt si `make`/`Makefile.win32` fallan por toolchain ausente, y para el harness mGBA enlazar
  `-L/usr/lib/chromium -lGLESv2 -lEGL` con symlinks versionados `libGLESv2.so.2`/`libEGL.so.1`
  (libmgba.so referencia GLES2 aunque solo usemos el core) + `--unresolved-symbols=ignore-in-shared-libs`.
- La causa percibida "Medabots graficos corruptos" (BG regs leyendo 0000) era un falso positivo
  del harness (leia `g->io[0x008]` en vez de `g->ppu.bgcnt[]`); los registros BG/scroll/rot
  coinciden ya con mGBA y el renderer por capas pinta contenido de ambos tipos.

## FIX decompresion a VRAM (SESION 2026-10-22) — barras verticales en Esmeralda

**Sintoma**: bandas verticales blancas/verdes encima del escenario de Pokemon Esmeralda.

**Causa raiz**: las SWI de descompresion del BIOS (`src/bios.c`) escribian **un halfword por byte**
en las variantes VRAM y avanzaban el destino **2 bytes por byte**. Resultado: el flujo quedaba
esparcido al doble de rango y el byte impar de cada halfword sin escribir (patron `0x0011`
repetido en VRAM, que es literalmente una rejilla de 1 pixel, o sea las barras).

**Arreglo**: helper `Dst`/`dst_put()` que empaqueta dos bytes por halfword (GBATEK
"LZ77UnCompVram": un byte de salida por byte de destino). Aplicado a `swi_lz77` (0x11/0x12),
`swi_rluncomp` (0x14/0x15, con el padding de halfword posterior) y `swi_diffunfilter`
(0x16 = 8bit->WRAM, 0x17 = 8bit->VRAM, 0x18 = 16bit->16bit; el dispatch previo pasaba los flags
equivocados). Fuente alineada a 4 en los filtros.

**Verificacion (differ contra mGBA, mismo ROM)**: VRAM en el frame 900 pasó de **30905 bytes
distintos a 0**; paleta y OAM ya coincidian (`0` y `40` bytes). El primer frame divergente era
f10, justo cuando corre `SWI 0x12` (`src=0x08DC3E1C -> dst=0x06000000`, len 1248). El PPU ya era
correcto: renderizando *sus* datos de referencia pintaba la escena bien.

**Los zip `files.zip` / `Claude_Fixes.zip` del repo son copias ANTIGUAS**: no contienen ningun
arreglo que falte aqui. `flash.c` es identico; `apu.c` del zip es el diseno viejo (campos
`ch1_on`/`nr12`, sin ring buffer) y sus 11 fixes A1-A11 ya estan reimplementados en el `apu.c`
actual (FIFO con signo, L/R por bit, volumen maestro, square 16*P, wave 8*P, LFSR, envolventes,
ciclos fraccionarios). `mem.c` del zip NO tiene el clamp de ventanas y `arm.c` del zip NO tiene
FIQ banked / `user_reg()` / MULS N-Z / retorno por SPSR. Los `.zip` se pueden borrar del repo.

**Metodo util**: `mCoreInitConfig()` es obligatorio antes de `mCoreLoadFile()` en mGBA; luego
`core->getPixels()` + `busRead8()` para volcar VRAM/paleta/OAM de referencia y diferenciar
contra `g->vram`.

## Estado (v1.4.8; cambios de fidelidad GBATEK sobre el zip de Claude)

**FIXES DE FIDELIDAD GBATEK (v1.4.8, aplicados sobre el commit "Files fixed by Claude"):**
- `src/bios.c` — `swi_intr_wait` (SWI 0x04) implementa la semantica real de GBATEK "IntrWait/IntrHalt": `r0 bit0 = clear` descarta los flags pendientes antes de esperar; con clear=0 y una IRQ del mask ya pendiente **no** haltea (retorno inmediato). Antes solo hacia `halt=true` incondicional. `swi_div32` (SWI 0x06) maneja los dos casos de UB del C: `0x80000000 / -1` -> cociente `0x80000000` con resto 0 (ARM7TDMI, GBATEK "Div/DivArm" no dispara excepcion), y `x / 0` -> devuelve el dividendo con resto 0 sin evaluar la division. Antes era UB.
- `src/arm.c` — flags de multiplicacion: `MUL{S}/MLA{S}` (ARM) y `MULS` (Thumb formato 4, subop 0xD) solo actualizan **N y Z**; C y V quedan intactos (GBATEK "ARM MUL/MLA", "Thumb ALU ops"). Antes `flags_logic(...,C)` sobreescribia C con el carry entrante. `MSR SPSR` en modo **USR/SYS** no escribe nada (GBATEK: el modo USR no tiene SPSR). Antes escribia al banco USER sin bloquear.
- `src/flash.c`/`src/apu.c` — ya traian las correcciones del zip: flash program escribe al destino real y bank switch se aplica en la escritura inmediata; APU con frecuencias reales (`*16` square, `*8` wave, LFSR `64r/32 << s`), mezcla estereo por bit (0x100/0x200/0x1000/0x2000) y volumen maestro SOUNDCNT_L. Verificado: no es el "mezclador simplificado" que se habia visto antes.

**Verificacion sintetica tras los fixes:** boot fastboot f700 `pc=080008C8 DISPCNT=1F40`; boot BIOS real completa replica la secuencia documentada de v1.4.7 (`0080->1002->9802->handoff f266->0000->0140->1F40 f453`) sin cuelgues; memoria f1200 `VRAM nz=16552 PAL nz=1024/1024 OAM nz=582`; test sintetico `/tmp/gbatek_test.c` (11 checks de div/IntrWait) 11/11 OK. Nota: `swi_intr_wait` y `swi_div32` estan expuestos (no-static) para permitir los tests sinteticos.

**Build v1.4.8 (los tres targets compilan limpios):**
- Linux: `make` -> `boycottadvance-reborn`
- Win64: `make -f Makefile.win32 ARCH=x86_64` -> `boycottadvance-reborn-x86_64.exe` (subsistema GUI=2, DLLs nativas sin SDL2)
- Win32: `make -f Makefile.win32 ARCH=i686` -> `boycottadvance-reborn-i686.exe` (subsistema GUI=2, DLLs nativas sin SDL2)
- OJO: `make -f Makefile.win32 clean` borra AMBOS .exe. Para dejar los dos finales: compilar win32, copiar el .exe a un respaldo, `clean`, compilar win64, restaurar el respaldo.

## FIX keypad (SESION 2026-10-21/22)

**Bug (reportado por el usuario): "un direccional presionado constantemente"** (Eragon subia/bajaba solo). Causa raiz: doble inversion del keypad. `key_state()` (win32.c/main.c) construye la mascara **activa en bajo** igual que KEYINPUT real de GBATEK (`0x03FF` = nada, bit 0 = pulsado), pero `gba_update_keypad()` en `src/gba.c` hacia `g->key_input = ~keys`, invirtiendo DOS veces: con nada pulsado el juego leia `0x0000` (las 10 teclas pulsadas). En reposo el D-pad quedaba "pegado". Fix: `g->key_input = keys & 0x3FF` (guardar tal cual, activo en bajo). Verificado: test sintetico 6/6 PASS + regression "UP/DOWN libres en reposo" PASS; `KEYINPUT` devuelve lo mismo que entra. El bug anterior hacia que TODOS los botones estuvieran "pulsados" siempre; el sintoma visible de Eragon era solo el mas evidente.

**Clamp de ventanas (GBATEK "LCD I/O Window Feature")**: `io_write16` en `src/mem.c` ahora clampa `WIN0H/WIN1H` (`X2>240` o `X1>X2` => `X2=240`) y `WIN0V/WIN1V` (`Y2>160` o `Y1>Y2` => `Y2=160`), como hace el hardware. Antes se guardaba el valor crudo. Importante: `case 0x040: case 0x042:` comparten bloque y usan `reg` para elegir ventana — no escribir `p->winh[0]` fijo en ambos.

**Sobre la lista de Deepseek (evaluada contra el codigo real, NO todo aplicable):** eeprom.c (start bit + opcode + addr) y flash.c PROGRAM/SWITCH_BANK ya eran correctos (mGBA savedata.c usa el MISMO protocolo: `0xB0` se latchea y el cambio de banco ocurre en la 4a escritura a `0x0000`; aplicar el cambio en el ciclo `0xB0` lo romperia). arm.c `write_reg` ya alinea r15 (`v &= ~1u`). ppu.c y bios.c ya tenian los fixes. Lo unico que faltaba de esa lista era el clamp de ventanas (incluido arriba).

## Estado (v1.4.7; tags `Latest` = `v1.4.7`; version en src/gba.h)

- **RELEASE v1.4.7 (publicado)**: fix del **pantalla negra tras el logo** (bug 1) — la causa real. En v1.4.6 se creyo resuelto por el fix de HALTCNT, pero al medir la referencia (`/workspace/h/refcore`, mGBA) contra nuestro core, el BIOS **si** entregaba el control pero el juego se quedaba con `DISPCNT=0000` para siempre: **faltaban las SWI de descompresion del BIOS**. Pokemon Emerald descomprime todos sus graficos con `SWI 0x12` (LZ77UnCompVram) en el frame siguiente al handoff; sin handler la transferencia no escribia nada, VRAM quedaba vacia y la pantalla negra. Implementadas en `src/bios.c`: `swi_bitunpack` (0x10), `swi_lz77` (0x11/0x12, variante VRAM con writes de 16 bits y step=2), `swi_huffuncomp` (0x13), `swi_rluncomp` (0x14/0x15), `swi_diffunfilter` (0x16/0x17/0x18) + `swi_read_len` (longitud de 3 bytes LE) y retorno de la longitud descomprimida en `r0`. Verificado con `ourstats` contra `refdisp`: antes del fix `DISPCNT=0000` fijo a f4000+; despues el intro corre y la secuencia DISPCNT (`0000 -> 0080 -> 1002 -> 9802 -> 0140 -> 1F40`) y el framebuffer acompanan a la referencia (f1900 nz=251, f2000+ nz=4800, f3000 nz=38400). Incluye ademas el chip de **flash paralelo** (`src/flash.c`, JEDEC autoselect/program/sector-erase/bank-switch) que Emerald sondea al iniciar el guardado, y su enganche en `mem.c`/`gba.c`/`Makefile`/`Makefile.win32`. Proceso de publicacion: bump `GBA_VERSION` + README + dialogos de historial -> commit -> push `main` -> `git tag -a v1.4.7` + push (dispara `.github/workflows/build-binaries.yml`) -> `git tag -f Latest` + push -f y reemplazar los assets del release `Latest` via API.

- **RELEASE v1.4.6 (publicado)**: fix del **pantalla negra tras el logo** (bug 1). Causa raiz: en `gba_write8` la deteccion de HALTCNT usaba `(addr & 0x0FFFFFFF) == 0x00000301`, pero `0x04000301 & 0x0FFFFFFF = 0x4000301`, asi que **nunca** coincidia; la escritura del BIOS al HALTCNT se trataba como un byte normal (POSTFLG), la CPU no dormia y el BIOS giraba para siempre en su bucle de halt (`0x344`-`0x374`) en vez de saltar al cartucho. Arreglo: mascara `0x00FFFFFF` (`src/mem.c:481`). Verificado contra el emulador de referencia: la secuencia DISPCNT ahora es identica (`0080, 1002 x108, 9802 x101`), es decir la pantalla se enciende. Incluye ademas: `arm.c` (CPU en halt despierta con IRQ habilitada pendiente), `gba.c` (DISPSTAT con bits vivos VBlank/HBlank/VCount + DMA por linea), `mem.c/h` (recarga de direcciones en DMA repetido + `dma_trigger()`), `win32.c` (cierre de audio sin dejar el proceso colgado; History solo de la version actual). Proceso de publicacion: bump `GBA_VERSION` + README + dialogos de historial -> commit -> push `main` -> `git tag -a v1.4.6` + push (dispara `.github/workflows/build-binaries.yml`) -> `git tag -f Latest` + push -f y reemplazar los assets del release `Latest` via API.

- **RELEASE v1.4.4 (publicado)**: bump `GBA_VERSION` a `v1.4.4` + README + dialogos de historial (main.c/win32.c). Incluye el fix del barrel shifter (`fa80359`, ya en main). Binarios verificados localmente: Linux (make, SDL2), win64 PE32+ y win32 PE32, ambos subsistema GUI=2 y **sin** SDL2 (solo KERNEL32/GDI32/D3D9/WINMM). Proceso de publicacion identico a v1.4.3: commit -> push `main` -> `git tag -a v1.4.4` + push (dispara `.github/workflows/build-binaries.yml`) -> `git tag -f Latest` + push -f y reemplazar los assets del release `Latest` via API.

- **FIX (persistencia del ini, sin versionar aun)**: dos quejas del usuario ("el `boycottadvance-reborn.ini` no se escribe" y "Skip BIOS Boot no se guarda al desmarcarlo"). Causa raiz: `cfg_save()` usaba una ruta **relativa** (`"boycottadvance-reborn.ini"`), asi que el archivo caia en el CWD del proceso (p.ej. el directorio de un acceso directo), no junto al exe, y ademas solo se escribia en una salida **limpia**. **Arreglos** (`src/win32.c`, y `src/main.c` por paridad del formato): (1) `ini_path()` resuelve la ruta junto al ejecutable con `GetModuleFileNameA`, con reserva al CWD (`cfg_load_best`/`save_cfg`); (2) `cfg_save()` escribe de forma **atomica** (`.tmp` + `MoveFileExA(REPLACE_EXISTING|WRITE_THROUGH)`) y devuelve exito; (3) `save_cfg()` se llama tras **cada** cambio (`gui_cb_action`, `gui_cb_keyset/joyset`, `on_key_assign`/`on_joy_assign`, `gui_cb_setbios`) y al salir, asi el ajuste nunca se pierde aunque se cierre a la fuerza; (4) se persisten campos que se conmutaban pero nunca se guardaban: `SmoothEmulation`, `ScaleMode`, `ReverseStereo`. Verificado: builds win32 x86_64/i686 limpios; prueba funcional del formato/round-trip y de la escritura atomica (sin `.tmp` residual).
- **CAUSA PERCIBIDA del 2do bug (RESUELTO en v1.4.6)**: al desmarcar `Skip BIOS Boot` con un dump de BIOS real, `gba_reset()` arranca el BIOS en `0x00000000` y este **no termina**: giraba en la rutina de descompresion del BIOS (`0x1060`-`0x10E8`) al menos 40000 frames emulados (verificado con `/tmp/biosdiag.c`). La causa era el mismo bug de HALTCNT de v1.4.6: el bucle de `Halt`/`IntrWait` del BIOS (`0x344`-`0x374`) escribia HALTCNT pero la mascara de deteccion era incorrecta, asi que la CPU nunca dormia y el BIOS giraba indefinidamente. Con la mascara `0x00FFFFFF` el BIOS entrega el control al cartucho (secuencia DISPCNT identica a la referencia).

- **RELEASE v1.4.3 (publicado)**: `main` = `eacce91`; tag `v1.4.3` y tag `Latest` apuntan a ese commit; releases `v1.4.3` y `Latest` (id 415506383 / 413237927) con los 5 assets (linux-x86_64, macos, win32.zip, win64.zip, src.tar.gz). Proceso de publicacion: bump de `GBA_VERSION` + README + dialogos de historial -> commit -> push a `main` -> `git tag -a v1.4.3` + push (dispara `.github/workflows/build-binaries.yml`, que compila y crea el release) -> `git tag -f Latest` + push -f y reemplazar los assets del release `Latest` via API. Los binarios Windows se verificaron localmente con mingw-w64 (x86_64 e i686, subsistema GUI=2, sin SDL2).

- **HECHO (v1.4.2)**: `File > Choose State Slot` es ahora un submenú con 10 slots (Slot 0..9), radio-check del activo, `Load/Save State` usan el slot elegido y se persiste como `StateSlot` en `boycottadvance-reborn.ini` (cargado en cfg_load con validación de rango). Mismo comportamiento en gui.c (nativo) y main.c (SDL). IDs `M_SLOT0..M_SLOT_LAST` en uiactions.h.

- **CAUSA RAĂŤZ DE DOS QUEJAS DEL USUARIO (v1.4.1)**: existĂ­an DOS releases. GitHub marca como "latest" el release **`v1.4.0`** (id 414357160, tag `v1.4.0` = commit `8b48db5`), NO el release con tag `Latest`. Ese binario v1.4.0 es antiguo: subsistema **CONSOLE (3)** â†’ abre ventana de consola, y escribe **`BoycottAdvance.ini`**. El release "Latest" (id 413237927) sĂ­ tiene el binario bueno (GUI subsystem 2, `boycottadvance-reborn.ini`). Por eso el usuario veĂ­a consola + ini viejo + controles viejos: descargaba el "Latest" de GitHub = v1.4.0. **Fix**: subir versiĂłn, reconstruir y publicar el release `Latest` como la versiĂłn mĂˇs nueva, y mover el tag a ese commit.
- **FIX COMMITEADO (controles/ini, v1.4.1)**: los binarios Windows de v1.4.0 se construyeron desde `8b48db5`, ANTES de `ccec1d1` (que introdujo el menĂş Controls/joystick) y de `885e9ee` (que cambiĂł el ini a reborn y el subsistema GUI). Por eso esos binarios no tienen el diĂˇlogo nuevo. **LecciĂłn**: al publicar, compilar SIEMPRE desde el commit del tag de release, no reutilizar exes antiguos.
- **HECHO (v1.4.1)**: `Options > Controls > Input Configuration...` abre un diĂˇlogo modal nativo (`gui_native_input_config` en gui.c) con pĂˇginas Keyboard/Joystick, una fila por botĂłn GBA (Button A/B/L/R, SELECT, START, UP, DOWN, LEFT, RIGHT), OK/Cancel y captura de tecla/botĂłn. Sustituye los items "Map X" del submenĂş. Callbacks nuevos en `GuiCallbacks`: `key_get/key_set/joy_get/joy_set`.
- **HECHO (v1.4.1)**: Helpâ†’History muestra los cambios de v1.4.1 y v1.4.0 (siempre los de la Ăşltima versiĂłn).
- **HECHO**: GUI nativa Win32 (v1.3.2), renderers GDI/D3D9/Vulkan en Optionâ†’Frame Buffer, builds win32/win64, GUI Unicode (v1.3.3).
- **FIX COMMITEADO**: Thumb format 9/10 (LDR/STR/LDRB/STRH inmediate) usaban bits[8:6] como base; debe ser bits[5:3] (Rn). Sin esto, PokĂ©mon Esmeralda se quedaba en el busy-wait VCOUNT de `0x082E7DD0` (`ldrb r0,[r1]` con r1=0x04000006 leĂ­a de r0, nunca veĂ­a 0x9F) â†’ pantalla negra infinita. Ahora pasa la inicializaciĂłn.
- **FIX COMMITEADO (controles)**: `ini_get()` comparaba por prefijo, asĂ­ que `Key_R`/`Key_L` colisionaban con `Key_Right`/`Key_Left` y los remaps R/L se perdĂ­an al cargar. Ahora exige delimitador tras el nombre. SubmenĂş nativo Joystick con remap/reset y D-pad (POV). `M_RESETJOY` solapaba con `M_JOY0` (id duplicado).
- **FIX COMMITEADO (nĂşcleo)**: `dma_run` decodificaba mal los bits de control de direcciĂłn (0=incremento, 1=decremento, 2=fijo). SRAM/Flash de cartucho en `0x0E000000` se leĂ­a/escribĂ­a sobre el array de ROM (las escrituras se descartaban) â†’ las partidas no se guardaban. `CpuSet` enmascaraba el contador a 20 bits (son 21). Los buffers de save/load state eran locales de 1 MB â†’ desbordaban la pila del hilo y crasheaban; ahora son `static`.
- **FIX COMMITEADO (ajustes BIOS)**: los toggles BIOS/SkipIntro solo cambiaban el flag; ahora re-ejecutan `gba_reset()` si hay ROM cargada, y `skip_intros` se copia de la config al nĂşcleo en el arranque (antes nunca se leĂ­a).
- **FIX COMMITEADO (nucleo, rama `core-irq-dma-fixes`)**: tres bugs reales, verificados con harness propio:
  1. Los 4 canales DMA ocupan **12 bytes** cada uno (`0x0B0/0x0BC/0x0C8/0x0D4`), no 16. Con el stride de 16 todo acceso por encima de DMA0 caia en el canal equivocado. Ademas el bloque DMA estaba **dentro** del `switch` de `io_read16`/`io_write16` tras `return`s inalcanzables (codigo muerto). Movido **antes** del `switch` con el layout real de 12 bytes.
  2. `arm_execute()` **borraba IF** al tomar la IRQ. El hardware real lo deja puesto: el handler lee `IE&IF` para identificar la fuente y lo limpia escribiendo 1 en IF. Pre-limpiarlo hacia que el dispatcher viera 0 y ejecutara un stub vacio, asi que el flag de espera de VBlank nunca se ponia.
  3. Thumb formato 5: ADD/MOV con Rd=PC es un branch; el PC escrito por la instruccion no debe sobrescribirse con el valor de fall-through.
- **PENDIENTE (pantalla blanca Pokemon Esmeralda) - causa raiz localizada**: el juego **si** escribe DISPSTAT, pero por su mecanismo de escrituras diferidas: el helper `0x080010B4` guarda el valor en una cola (tabla en `0x03000818`, con `0x03000878` como lista de pendientes) salvo que `DISPCNT & 0x80` (forced blank) este puesto o `VCOUNT` este en la ventana de VBlank (comprueba `0x04000006` contra el rango 0xA1..0xE0, i.e. 161..224). La cola la vacia el handler de VBlank del juego (`0x08000788`, que llama a `0x0800103C`). En fastboot en frio `VCOUNT`=0 y `DISPCNT`=0, asi que la escritura queda **encolada y nunca se aplica**, y como el bit 3 de DISPSTAT (habilitacion de VBlank) nunca llega al registro, el handler que la vaciaria nunca corre: deadlock circular. Verificado: forzando `DISPSTAT|=8` el juego aplica `DISPSTAT=0x9628` (pc `0x0800104E`/`0x08001058`) y el flag de espera `[0x030022DC]` pasa a 1.
- **RESUELTO (bucle BIOS `0x120`)**: el `MSR` a CPSR cambiaba el modo pero **no conmutaba los registros bancados** (`r13`/`r14`), asi que el `bx r0` del BIOS heredaba `lr`=0 del banco SYS. Fix en `src/arm.c` (`arm_exec_at`): el caso MSR-to-CPSR pasa ahora por `change_mode()` cuando cambia el modo, igual que un retorno de excepcion. Verificado con BIOS real: el BIOS cruza `0x120`, hace su init y avanza por la descompresion (`0x1074`-`0x10E4`, `r0` avanzando).
- **RESUELTO (deadlock DISPSTAT, opcion c)**: `gba_reset()` (fastboot) replica ahora el estado que deja el BIOS real tras el POST: `DISPCNT|=0x80` (forced blank), `DISPSTAT|=0x0008` (VBlank IRQ), `IE|=0x0001`, `IME=true`, `POSTFLG=1` y el vector IRQ por defecto del BIOS (`0x03FFFFFC`=0x300, solo si hay dump de BIOS mapeado). La pieza **critica** es `DISPCNT=0x80`: el helper de cola del juego (`0x080010B4`) solo aplica las escrituras de display si hay forced blank o esta en VBlank, y el BIOS real deja forced blank puesto. Con ese estado el juego aplica `DISPSTAT=0x9628`, arma sus propias IRQ (`IE=5`, `IME=1`) y ejecuta su bucle principal (`0x0808xxxx`, `0x080Bxxxx`) en vez de reiniciar al BIOS. Verificado por aislamiento: quitar solo `DISPCNT` reintroduce el bucle del BIOS.
- **RESUELTO (arranque del BIOS real)**: con un dump de BIOS real cargado (BIOS habilitado, sin fastboot) el BIOS **ya arranca la ROM** (frame 267). Dos bugs del core lo impedian:
  1. **Thumb formato 8 (offset de registro, opcode 0101) mal decodificado** en `thumb_exec_at` (`src/arm.c`): `STRH` escribia 32 bits (corrompia el byte de complemento del header en IWRAM y desplazaba el resto), y las cargas con signo (`LDRSB`/`LDRSH`) leian 8/16 bits sin extender el signo. El memcpy del BIOS (rutina en `0xB4C`) usa `STRH` con offset de registro para copiar el header del cartucho a `0x03000088`, asi que la verificacion del logo fallaba siempre (153/156 bytes distintos) y el BIOS nunca cedia el control. Ahora se decodifica `b`/signo correctamente: `STRH` escribe 16 bits, `LDRSB`/`LDRSH` extienden el signo.
  2. **HALTCNT** (`src/mem.c`, escritura a `0x04000301`): el bucle `IntrWait` del BIOS escribe HALTCNT para suspenderse hasta la IRQ; sin manejarlo el CPU nunca entra en Halt y el BIOS se quedaba en su spin. La condicion previa (`addr & 0xFFFFFF`) no podia coincidir nunca porque enmascaraba justo el nibble del registro.
  - Aislamiento: con solo el fix de HALTCNT el BIOS avanza hasta `0x10D4` pero no arranca; el fix de Thumb formato 8 es el que completa el arranque. Ambos son necesarios.
  - Verificado: BIOS real -> `BOOTED to ROM at frame 267, pc=0x082E7DCE`; fastboot -> frame 1. La IRQ de VBlank se entrega al handler del juego (`0x03002750`) y su bucle de espera `0x080008C6` entra y sale una vez por frame.
- **FIX COMMITEADO (nucleo, barrel shifter ARM)**: `barrel_shift()` aplicaba la semantica del desplazamiento **inmediato** a los desplazamientos **por registro**: trataba un conteo 0 como "32" (LSR/ASR #32) o RRX (ROR #0). En ARM, un desplazamiento por registro con conteo 0 **no desplaza** y deja el carry intacto. Consecuencia observable: la rutina de descompresion del BIOS (`0x0FB4`-`0x1000`, `LSR ip, fp, r4` con `r4=0`) corrompia el primer par de bits de cada palabra al escribir VRAM (p.ej. `0x060000A4`: `0x01010200` en vez de `0x01010203`), asi que el descompresor producia datos erroneos y la init del juego divergia. Detectado comparando **todas** las escrituras de I/O (direccion+valor) contra la implementacion de referencia (`amyanger/gba-emulator`): la primera divergencia estaba en la escritura #99742, en el frame 1, y era puramente de computo de CPU (99741 escrituras previas identicas). Fix: parametro `bool reg` en `barrel_shift()`; si `reg && amt==0`, devuelve el valor sin desplazar. Los tres call sites: `get_operand` (registro -> `true`, inmediato -> `false`) y single-data-transfer (`false`, es inmediato de 5 bits). El path Thumb ya lo hacia bien (format 1 y format 4 comprueban `sh==0`). Verificado: `-Wall -Wextra` limpio y el primer diff de I/O se elimina.
- **PENDIENTE (pantalla blanca, resto)**: con lo anterior el juego ya no se cuelga ni reinicia, pero **aun no enciende el display** (`DISPCNT` termina en 0 y no hay escrituras a VRAM/paleta/OAM). Es un problema independiente: el juego sale de su spin de VBlank una vez por frame (`0x080008C8`) y corre su bucle principal, pero no llega a poner `DISPCNT` con capas activas. Trazas PC de ROM desde el frame 268: la referencia entra al `main()` de la ROM (`0x08000000`, `0x08000204`, `0x08000238`, `0x080003A4`) y sigue por `0x082EE834`, mientras la nuestra sigue en el bucle de espera VBlank. Siguiente paso: comparar el estado de IWRAM/EWRAM al frame 268 (en nuestra ejecucion hay ~7852 bytes distintos, incluidas tablas de dispatch y colas de escritura sin inicializar) para localizar el siguiente bloqueo.

- **Nota de reproduccion**: en este entorno `/tmp` se limpia entre comandos largos; recompilar el harness antes de usarlo. `capstone` puede desaparecer del `python3` por defecto y hay que reinstalarlo (`pip install capstone`).


## Harness de depuraciĂłn

Compilar: `gcc -std=c99 -O2 -Isrc tools/trace_iwram.c src/gba.c src/mem.c src/arm.c src/ppu.c src/apu.c src/bios.c -lm -o /tmp/pk12`
Ejecutar: `/tmp/pk12 g x "Pokemon Esmeralda.gba"` (o `/tmp/pk12 600 /tmp/pokemon.gba`).
Atrapa la primera exec en IWRAM e imprime ring buffer + registros.
## Verificacion de fidelidad de render con test ROMs (cinema de mGBA) - 2026-10

- Metodo: `tools/headharness.c` (concluye `dump <dir>`) vuelca `screen.bin` (RGB555), `vram.bin`, `pal.bin`, `oam.bin`. Comparar con PPM de mGBA (`tools/refharness2` pinta PPM) o con los `baseline_*.png` de `/workspace/mgba/cinema/` (decodificar PNG RGB con zlib+struct, sin PIL).
- Medabots AX y Pokemon Esmeralda a frame 10: **0.00% diffs** (38400/38400) — el render del PPU es fiel.
- **RESUELTO (OBJ tile base en modos bitmap)**: `render_objs` usaba `obj_base=0x14000` (`mode>=3`); GBATEK fija OBJ VRAM en `0x06010000` (0x10000) siempre, y en modos bitmap el tile 512+ mapea a `(tno-512)*32`. Fix: `obj_base=0x10000` + `if (mode>=3) slot-=512`. No rompe Medabots/Emerald (0.00%).
- **Divergencias menores observadas aunque sin impacto en juegos comerciales** (casos limite de la suite cinema de mGBA, solo `test.gba` existentes: `obj/2d-wrap`, `blend/disabled-bg-semitrans-blend`, `irq/keyirq`):
  - `2d-wrap`: 128 px (0.33%) de delta de color en un sprite envuelto (rojo vs verde del baseline). No es bug claro: el baseline no esta alineado al frame (el test anima VRAM/paleta), el sprite se renderiza en posicion y forma correctas.
  - `blend/disabled-bg-semitrans-blend`: fondo modo4+fade coincide (diferencias de +-1 canal = artefacto de tone-map 555<->888), pero ~800 px de OBJ colorido (verde/rojo) que mGBA dibuja y nosotros no, con VRAM OBJ supuestamente vacia: sospechoso de pagina del bitmap o prioridad OBJ/BG en modo 4. PENDIENTE de resolver.
- Recordatorio: convertir RGB555 a RGB888 con `(c&31)<<3|(c&31)>>2` para comparar con baselines PNG; un delta de 1 en 8-bit NO es divergencia real de render.

## FIX 2026-10: direcciones de los registros de ventana (WINx) en mem.c

- **Direcciones correctas** (verificadas contra GBATEK y contra mGBA,
  `include/mgba/internal/gba/io.h:51-56`): WIN0H=0x040, WIN1H=0x042,
  WIN0V=0x044, WIN1V=0x046, WININ=0x048, WINOUT=0x04A. Esto es lo que
  implementa `src/mem.c` hoy (reads y writes).
- **OJO - esta seccion antes afirmaba lo contrario.** Documentaba como
  "GBATEK" el mapeo WININ=0x040, WINOUT=0x042, WIN0H=0x044, WIN1H=0x046,
  WIN0V=0x048, WIN1V=0x04A. Ese mapeo es **incorrecto** y es exactamente la
  regresion que introdujo el commit 8653e81 (v1.4.13) y que se revirtio en
  v1.4.14 (ver la seccion RELEASE v1.4.14). No re-aplicar ese cambio.
- Impacto de la regresion: con los offsets desplazados, la ventana salia
  deformada (x/y intercambiados) y podia aplicar blend/BG wrong dentro de
  WIN0, corrompiendo cajas de dialogo, menus y fundidos en Pokemon Esmeralda,
  Medabots AX y Fire Emblem.
- Estado actual: Medabots AX 0.00%, Pokemon Esmeralda 0.00%, FE identico a
  previo (screen 0% diff). Test 2d-wrap sin regresion (sigue alineado al frame).

## 2026-10: la comparacion por frame absoluto con mGBA exagera las divergencias

- **Hallazgo clave**: el harness de mGBA (`tools/mgbaharness.c`) va *sistematicamente*
  por detras del nuestro durante las transiciones de carga. Medido:
  - Pokemon Esmeralda: nuestra f900 == mGBA f920 (6150 px); nuestra f900 vs mGBA f900 = 27283 px.
  - Medabots AX: nuestra f600 == mGBA f606.
  - En Esmeralda, mGBA congela la pantalla de f744 a f760 y luego se recupera;
    nosotros arrancamos el cambio en f749. No es un bug nuestro: es la misma
    transicion de carga reproducida a distinta velocidad (DMA/BIOS).
- **Ambos reconvergen**: Medabots AX da 0.00% exacto en f300-f410 y en f460-f570;
  Esmeralda 0.00% en f680-f748. Por tanto un diff grande en un frame concreto NO
  implica un bug de render: hay que buscar el frame equivalente del otro emulador.
- **Regla practica**: antes de perseguir un diff, comparar nuestra fN contra mGBA
  f(N-k) para k en un rango (p.ej. 0..30) y quedarse con el minimo. Si el minimo es
  ~0, es desfase de fase, no divergencia funcional.
- **Correccion de un diagnostico previo**: el supuesto "byte-swap de OAM bytes 6/7"
  (nosotros `00 66` vs mGBA `66 00`) era un artefacto de comparar contra un frame
  de mGBA congelado/obsoleto. La ruta de escritura de OAM en `src/mem.c` es
  little-endian correcta (`wr16_al`/`wr32_al`, 8-bit ignorado en case 0x07).

## 2026-10: build nativo Win32 sin SDL (x64 + x86)

- `make -f Makefile.win32` (x86_64) y `make -f Makefile.win32 ARCH=i686` (i686).
- Los objetos van a `build/$(ARCH)/`: antes ambas arquitecturas compartian `src/*.o`
  y el link de i686 fallaba con "file format not recognized" al enlazar objetos x86_64.
- Verificado con MinGW: los .exe importan solo comdlg32, d3d9, GDI32, KERNEL32,
  msvcrt, SHELL32, USER32 y WINMM. Cero simbolos SDL. `-Wall -Wextra` sin warnings.

## 2026-10: audio nativo Win32 - waveOutWrite fuera del callback

- `wave_proc` (WOM_DONE) llamaba `waveOutWrite` dentro del propio callback. MSDN
  prohibe invocar cualquier funcion waveOut desde un callback; varios drivers
  corrompen el stream -> el tipico crujido/distorsion del audio nativo.
- Arreglo: el callback solo hace `SetEvent(done)` (evento auto-reset); un hilo
  dedicado mezcla el siguiente fragmento y lo reencola. `audio_close` para el hilo
  antes de `waveOutReset` para que el drain no compita con el reencolado.

## 2026-10: Esmeralda - el diff de la transicion es desfase, no render

- Con VRAM/paleta/registros identicos, el diff de f190+ es fase: contenido identico
  al alinear con delta +1..+2, y va creciendo hasta ~15 frames (mGBA congela la
  pantalla de carga mientras nosotros avanzamos). Confirma la regla de fase anterior.

## 2026-10: suite de regresion gba-tests (baseline 73/133)

- `tools/gba_test_suite.py` ejecuta alyosha-tas/gba-tests contra el harness headless
  y decodifica el veredicto en pantalla. El ROM expande cada bit de glifo a un byte
  0/1 en VRAM (modo 4 BG2); el decoder debe replicar eso, no comparar el bitmask.
- Baseline actual: PASSED 73 / FAILED 51. Los fallos NO son de render: son precision
  de ciclos/pipeline (IRQ, DMA, timer, LDM/STM con S, POP vacio). Mismo estado que
  antes; el suite solo aporta visibilidad, no una regresion nueva.
- `ppu/hello` decodifica "Hello world!" -> el decoder es correcto.

## 2026-10: Medabots AX (intro f300) - sin bug de render

- A f300 OAM y EWRAM son identicos a mGBA (diff 0.00%); VRAM/pal/IWRAM difieren
  1-3%, coherente con desfase de fase de carga, no con corrupcion de tiles.
- La pantalla de intro se renderiza correctamente (texto + logos).

## 2026-10: GBATEK fix flash data# polling (suite 73 -> 75)

- GBATEK ("GBA Cart Backup Flash ROM") especifica que tras *Write Single Data
  Byte* la lectura de `[E00xxxxh]` devuelve el byte escrito (wait until
  `[E00xxxxh]=dat`), y tras *Erase* devuelve FFh. El codigo anterior devolvia el
  byte con el **bit 7 invertido durante 64 lecturas** tras cada program/erase
  (`f->settle`), lo que corrompia el valor que el ROM lee de vuelta.
- Eliminado `settle` de `flash.c`/`gba.h`. `save/flash64` y `save/flash128`
  pasan. Baseline del suite: **75 PASSED**.

## 2026-10: ARM7TDMI SPSR y bit 4 del campo modo (psr 001 -> 008)

- GBATEK (CPSR/SPSR): *"Only the SPSR of the current mode can be accessed; In
  User and System modes no SPSR exists."* `MRS SPSR` en User/System devuelve el
  CPSR; `MSR SPSR` se ignora (`has_spsr()` en `arm.c`).
- El bit 4 del campo modo se lee siempre como 1 para las codificaciones
  invalidas `0xxnnb`: `MSR cpsr_c, 0x03` cae en Supervisor (psr test 004). Un
  valor de modo 0 se deja intacto (es el modo de arranque y debe seguir siendo
  privilegiado, arm `psr_transfer` test 252). `change_mode()` fuerza `|= 0x10`
  solo si el modo != 0.
- `psr/psr` pasa de fallar en 001 a 008 (lo restante es timing de ciclos).
  Baseline del suite se mantiene en 75.

## 2026-10: comparador mGBA vs BoycottAdvance (verdad de base)

- `tools/mgbaharness.c` -> binario `/tmp/mgh` (enlazar con
  `-DENABLE_VFS -DENABLE_DIRECTORIES -I/workspace/mgba/include
  -L/workspace/mgba/build-nogl -lmgba`, ejecutar con
  `LD_LIBRARY_PATH=/workspace/mgba/build-nogl DUMPDIR=<dir>`; vuelca
  `<dir>/vram.bin`, que hay que copiar a `<dir>.vram.bin` para el parser).
- Script de comparacion: ejecuta cada ROM en ambos emuladores y clasifica
  REAL BUG (mGBA pasa, nosotros fallamos) / REGRESION (nosotros pasamos) /
  PARIDAD (ambos fallan).
- **Hallazgo**: los 8 fallos `LDM/*` (`LDM_ALU` 002, `LDM_ALU_IMM` 002,
  `LDM_ALU_Store` 006, `LDM_Bx` 001, `LDM_LD` 002, `LDM_MUL_UL_32` 002,
  `LDM_MUL_UL_SL` 002, `LDM_Swap` 002) son **paridad con mGBA**: el emulador de
  referencia falla exactamente los mismos subtests. No son bugs nuestros; el
  suite (alyosha-tas) prueba un quirk de hardware que ninguno de los dos
  implementa. No malgastar esfuerzo ahi.

## 2026-10: coste real de bus del DMA (GBATEK 2N+2(n-1)S+xI)

- `dma_run()` cobraba `1 ciclo/32-bit` y `2/16-bit` (constante) al bus y no
  tocaba los timers. GBATEK (GBA DMA Transfers, "Transfer Rate/Timing") define
  `2N + 2(n-1)S + xI`: el `2` es por unidad (no por acceso), `N/S` son los
  waitstates non-sequential/sequential de la region, y el `I` es el ciclo
  interno del bus de 16 bit que obliga a partir un acceso de 32 bit en dos.
- Implementado en `src/mem.c`: `dma_region()` clasifica por direccion
  (BIOS/IWRAM/IO/PAL/VRAM/OAM sin waitstates, EWRAM=2 en reset, ROM segun WS0
  de WAITCNT), `dma_access_cycles()` y `dma_total_cycles()` suman el coste
  first/rest. El DMA ahora tambien alimenta a los timers con esos ciclos
  (`io_update_timers(g, dma_cyc)`), que es lo que GBATEK documenta: los timers
  siguen contando mientras el DMA tiene el bus.
- Efecto: `timing/dma_long` pasa de FAIL 001 a **PASS**. Los dos `DMA/DMA_ROM_*`
  cambian de codigo de fallo (009 -> 172/108) porque ahora el coste de ROM
  (WS0=4) se modela; siguen fallando por el resto del timing de pausa.
- `prefetcher/prefetcher_dma` deja de dar PASS **espurio**: leia TM0CNT_L y
  obtenia 0 porque los timers solo se actualizaban por scanline, no por
  instruccion. Con el DMA cobrando a los timers el valor ya es distinto de 0 y
  el test revela el fallo real. Baseline neto: **75 PASSED** (dma_long arreglado,
  prefetcher_dma expuesto).
- Los tres juegos objetivo (Pokemon Esmeralda, Fire Emblem, Medabots AX) siguen
  siendo **bit-identicos** frame a frame tras 900 frames (screen/vram/pal/oam),
  es decir, el cambio no altera el render.
- **Causa raiz pendiente**: los timers solo avanzan en bloques de scanline
  (`gba.c` pre-carga `visible_cycles`/`hblank_cycles` antes de ejecutar la CPU),
  asi que un timer habilitado a mitad de scanline no ve los ciclos de CPU que
  consumen las instrucciones.
- **Experimento 2 (2026-10-15, descartado)**: se probo un *watermark* por timer
  (`last_cycle` por timer + `io_sync_timers(g)` que avanza desde esa marca hasta
  `g->cycle`) con sync en `arm_execute` y en la lectura de `TMxCNT_L`. Modelo
  correcto segun GBATEK, pero la suite cae de **75 a 45 PASSED** con 31
  regresiones y **0 mejoras** (`prefetcher/prefetcher_boundary_*`,
  `prefetcher_branch_thumb*`, `fifo_dma/fifo_2..5`, `DMA/DMA_Mode_Change`,
  `arm/Coprocessor_14`, `ppu/start_up_vbl`, `irq/BL_IRQ_R14`, ...). Los juegos
  (Esmeralda, Fire Emblem) siguen bit-identicos, asi que no hay ganancia visual.
  Motivo: el resto del modelo de ciclos es aproximado (1 ciclo por instruccion,
  sin waitstates de ROM ni pipeline), asi que adelantar la visibilidad de los
  timers desajusta el orden relativo IRQ/instruccion en decenas de tests.
  Conclusion: **no se puede granular los timers sin antes modelar los ciclos de
  bus** (`add_cycles` ARM/Thumb con waitstates de ROM, prefetch buffer y el
  ciclo interno de 32 bit). Ese es el prerrequisito, no un cambio aislado.
- **Verificado**: los "PASS" de `dma_from_bios`, `cpy_data_bios` y
  `prefetch_enable` en el baseline son **espurios** igual que `prefetcher_dma`:
  el handler de fallo hace `mov r12, r0` y, como el timer lee 0 (nunca avanzo),
  `r12 == 0` se interpreta como "All tests passed". El baseline real es 71
  legitimamente + 4 espurios.
- **Hito SDL2 (Win32) y D-pad POV**: ambos ya estan en `main`
  (`22cb833` no-SDL + `a8c709f`/`862882c` D-pad). `Makefile.win32` no enlaza
  SDL2; `video.c` solo usa SDL en el path no-Windows y GDI/D3D9 en Win32.

## 2026-10-15 (sesion de verificacion): estado real de Fire Emblem y correccion

- **Correccion de un dato erroneo previo**: la afirmacion "los tres juegos
  objetivo son bit-identicos frame a frame tras 900 frames" es **falsa**. Con el
  comparador real (`/tmp/hhm`, mGBA + BIOS oficial) Fire Emblem difiere:
  - fastboot (por defecto): f300 19.86%, f500 95.06%, f900 95.21%.
  - BIOS real (`FASTBOOT=0 BIOS=gba_bios.bin`): match **1.08%** hasta f353,
    salto a **99.99%** en f354.
- **El hito SDL2/Win32 ya esta completo y publicado**: `Makefile.win32` compila
  x86_64 e i686 **sin SDL2** y el PE importa solo
  `comdlg32/d3d9/GDI32/KERNEL32/msvcrt/SHELL32/USER32/WINMM`. No hay nada
  pendiente de commit+push de esa parte (commits `22cb833` no-SDL, `a8c709f`
  D-pad, `862882c` merge; todos en `main` y en `origin`).
- **Sintoma de FE**: en f354 mGBA hace un fade de transicion (pantalla a negro y
  luego a blanco); nosotros nos quedamos en el texto del menu y solo empezamos a
  cambiar ~f420, con la transicion degradada.
- **BLDCNT/BLDALPHA**: mGBA `4000050=3F68`, `4000052` sube 0010->0110->0210;
  nosotros `bldcnt=2020 blda=0000` clavado. El juego si escribe 3F68/0310.. (pc
  0x0800122C/0x08001234), pero el valor final que queda en el registro es 2020.
- **Estado IRQ/registros**: mGBA `dispstat=0019 if=0001 ie=2003 ime=0`;
  nosotros `dispstat=0018 if=0002 ie=2003 ime=1`. Diferimos ya en f340 (no solo
  en f354): la divergencia de registros es gradual, la de pantalla es un evento
  agudo en f354.
- **Descartado en esta sesion** (sin efecto sobre la divergencia):
  `HDRAW=1008/HBLANK=224` (mGBA) en vez de 960/272; VBlank IRQ en linea 160 en
  vez de 159; `BA_NO_PREARM=1`. Los tres dejan f354 en 99.99%.
- **Ciclos**: ~281139 por frame vs 280896 de hardware (+243, ~0.09%). El modelo
  de ciclos (1 ciclo/instruccion, sin waitstates de ROM ni pipeline) sigue siendo
  el **prerrequisito real** documentado abajo; sin el, ni el sync fino de timers
  ni la paridad frame a frame con BIOS real son alcanzables.

## 2026-10-15 (analisis de glitches): el glitch NO es del PPU (demostrado)

Objetivo: glitches visuales en Groudon, Kyogre, post-Rayquaza y el Profesor de
Pokemon Esmeralda; analisis cuadro a cuadro e investigacion de ppu/apu/dma/thumb/ARM.

**Conclusion verificada: la logica del PPU es correcta; la causa es el modelo de
ciclos del CPU (sin waitstates de ROM ni pipeline), el prerrequisito ya
documentado.** Evidencia reproducible:

1. ROM sintetica de modo 4 (`python3 tools/gen_blend_test.py` ->
   `tmp_t2_noblend.gba`): rellena las filas 0-79 con el indice de paleta 3 (rojo)
   y las 80-159 con el 4 (verde), sin blend. Comparada en fastboot en ambos
   emuladores: frame 3 diff 19200 px (50%), medias identicas (85.0), la mitad
   inferior discrepa (nosotros verde, mGBA rojo).
2. Volcados en el mismo frame: **VRAM, PAL y OAM byte-identicos** (0 bytes de
   diferencia). Con el estado de mGBA inyectado en nuestro PPU (`renderstate`,
   `dispcnt=1404`, su VRAM/PAL/OAM) nuestra salida es exactamente la que dice el
   VRAM (rojo arriba, verde abajo) y coincide con nuestro propio frame: **nuestro
   PPU renderiza correctamente el VRAM de mGBA**.
3. El frame que mGBA *muestra* (rojo tambien abajo) contradice su propio VRAM:
   lo dibujo a mitad del relleno. Es una diferencia de **fase dentro del frame**,
   no de logica de render.

Consecuencia: nuestro core completa los bucles de relleno antes que mGBA (1
ciclo/instruccion, sin waitstates de ROM), asi que en un limite de frame el PPU
puede quedar a mitad de una actualizacion y mostrar la mitad vieja/nueva. Lo
mismo explica Groudon/Kyogre/Profesor: con BIOS real y alineacion por frame la
divergencia sigue siendo ~90% y no baja con ningun offset porque el estado ya
diverge antes de las escenas.

Descartado en esta sesion (sin efecto sobre el glitch): `renderstate` como
comparador directo contra el frame de mGBA (Emerald escribe registros a mitad de
frame, un re-render estatico difiere legitimamente); PA/PD que el trace lee como
0x7FFF vs 0x0100 de mGBA (artefacto: BGxPA/BGxX son de solo escritura en mGBA y
el trace los lee por `io_read16`).

## 2026-10-26: verificacion del hito no-SDL (Win32) y del modelo de ciclos

### Hito SDL2/Win32: verificado, sin cambios de codigo pendientes
Reinstalado mingw-w64 (`gcc-mingw-w64-x86-64` / `gcc-mingw-w64-i686` v14) y
compilado el build nativo en ambas arquitecturas:
- `make -f Makefile.win32` -> `boycottadvance-reborn-x86_64.exe`
- `make -f Makefile.win32 ARCH=i686` -> `boycottadvance-reborn-i686.exe`

`objdump -p` del PE confirma los imports: comdlg32, d3d9, GDI32, KERNEL32,
msvcrt, SHELL32, USER32, WINMM — ningun SDL. `video.c` usa GDI/D3D9 bajo
`_WIN32` y SDL solo en el path no-Windows; `gui.c` construye la barra nativa
completa (File/Window/Options/Help) con las opciones del original y sin Debug.
El hito no-SDL ya esta en `main` (`22cb833`) y el D-pad POV tambien
(`a8c709f`): no hay trabajo pendiente de commit+push en esa parte.

### Modelo de ciclos de bus: experimento parcial descartado (75 -> 42)
Se probo `charge_fetch()` (cobra el fetch de opcode de 32 bit con waitstates de
ROM) + tick de timers por instruccion (`io_tick_timers`, marca de agua
`timer_ticked`) quitando el tick por scanline. Resultado: 42 PASSED con 35
regresiones (`prefetcher/*`, `timing/*`, `fifo_dma/*`, `DMA_Mode_Change`,
`arm/Coprocessor_14`, `thumb/Push_no_regs`, ...). No es un defecto de la marca
de agua: los tests de prefetch/timing miden el buffer de prefetch de 8
entradas de 16 bit (GBATEK "GamePak Prefetch"), que `charge_fetch` no modela
(solo exime 1 ciclo cuando WAITCNT.14 y la busqueda es secuencial). El modelo
completo (fetch de 32 bit + buffer de prefetch + ciclo interno de 32 bit) es el
prerrequisito; este intento parcial no debe publicarse. Revertido; baseline
restaurado a 75 PASSED.


## FIX 2026-10-27: mapeo OBJ 2D (test cinema `obj/2d-wrap`)

- **Sintoma**: en el test cinema de mGBA `cinema/gba/obj/2d-wrap` (un OBJ 16x8,
  tile 31, mapeo 2D), la mitad derecha del sprite salia con el tile equivocado:
  el nuestro daba rojo (tile 32, color 3) donde mGBA daba verde (tile 31, color 2).
  64 px de diff (0.33%) con VRAM/PAL/OAM **identicos** entre ambos cores.
- **Causa**: con **mapeo de caracteres OBJ 2D** (`DISPCNT` bit 6 = 0) la columna
  de tile debe **envolver dentro del bloque de 32 tiles** que contiene el tile
  base del sprite; el nuestro dejaba que la columna **acarreara** al bloque
  siguiente (`tno + (tx>>3)*tstep`), leyendo el tile 32 en vez del 31.
  mGBA lo hace con `maskLo = 0x3FE` (no 1D) y `maskHi = charBase & 0x7C00`
  (`src/gba/renderers/software-obj.c`, `GBAVideoSoftwareRendererPreprocessSprite`):
  `(yBase + ((xBase + charBase) & maskLo)) & 0x7FFE`.
- **Fix** (`src/ppu.c`, `render_objs`): solo en 2D (`!one_d`),
  `slot = (base & ~0x1F) + ((base + col*tstep) & 0x1F) + row*32`, con
  `base = tno & ~(pal256?1:0)`. El camino 1D (que usa Esmeralda: `DISPCNT=1F40`,
  bit 6 = 1) queda **intacto**. Formula verificada contra una simulacion del
  direccionamiento de mGBA: 0 discrepancias en 400k combinaciones aleatorias.
- **Verificacion**: `obj/2d-wrap` pasa de 128 px de diff a **0 px** (pixel-perfect).
  Suite `gba-tests` sin regresion (74 PASSED / 50 FAILED / 9 UNKNOWN, identico
  antes y despues). `blend/disabled-bg-semitrans-blend` sigue con 8854 px de diff
  (pre-existente, identico antes y despues; es el bug de blend/target2, no este).
  Builds Linux y Win32 (x64 + i686, sin SDL2) limpios.
- **Nota**: el diff de 1814 px (4.72%) de Esmeralda a frame 400 **no** es este
  bug (Esmeralda usa 1D). Ahi, ademas de OAM (64 bytes) y PAL (6 bytes), divergen
  IWRAM (~3350 bytes) y EWRAM (~137 bytes), y la OAM nuestra tiene 20 palabras
  `0x7FFF` en la zona de parametros affine donde mGBA tiene `0x0100`. Es
  divergencia del **modelo de CPU** (el juego ejecuta codigo distinto), no del
  PPU: por eso la pista del 2D-wrap (que si era PPU puro) se cierra aqui.
- **Herramienta nueva**: `tools/cinema_check.py <testdir>` ejecuta un test cinema
  (necesita `test.gba` + `baseline_*.png`) contra el harness headless y reporta
  el diff por frame en RGB555->888 con replicacion de bits.

## VERIFICACION 2026-10-27: el diff de Esmeralda a f400 NO es del PPU (probado)

Verificacion a fondo de la afirmacion "divergencia del modelo de CPU, no del PPU".
**Conclusion: confirmada, y ahora con prueba dura.** Metodo: inyeccion de estado.

- **Prueba de exoneracion (definitiva)**: `tools/headharness.c` acepta
  `renderstate <prefijo>`, que carga `vram.bin`/`pal.bin`/`oam.bin` + `*.regs`
  (texto `dispcnt=.. bgcnt0=.. bldcnt=..` etc.) y renderiza un frame con
  `ppu_render_frame`. Alimentando nuestro renderer con el estado **exacto de
  mGBA** a f400 (Esmeralda), el resultado es **0 px de diferencia (0.00%)** contra
  el frame de mGBA. Nuestro PPU es **bit-exacto**: no hay bug de render.
  Repetido con las dos rutas de arranque (fastboot HLE y BIOS real): 0 px en ambas.
- **Que difiere realmente** (f400, fastboot): VRAM **0 bytes**, PAL 6 bytes,
  OAM 64 bytes, IWRAM 3360 bytes, EWRAM 140 bytes. Con **BIOS real en ambos**:
  VRAM/PAL/OAM **0 bytes**, IWRAM 117 bytes, EWRAM 1 byte. La diferencia es el
  **estado que el juego ha escrito**, no como lo pinta el PPU.
- **El fastboot HLE amplifica la divergencia**: mismo juego, misma ruta en ambos
  emuladores -> fastboot 3360 bytes de IWRAM vs BIOS real 117 bytes. Nuestro
  arranque HLE no replica exactamente lo que deja el BIOS de verdad (esperado).
- **La divergencia es transitoria, no un bug estatico**: Esmeralda con BIOS real
  da 1334 px (3.47%) de f350 a f436 y **0.00% sostenido de f440 a f452**.
  Es decir, reconverge a pixel-perfect. Un bug de render no se "arregla" solo.
- **Patron espacial del transitorio**: 4 bandas de **exactamente 8 filas**
  (y=48-55, 64-71, 80-87, 96-103, separadas 16 px) en la zona central
  (x=56..183), con el mismo color de fondo alrededor -> escritura de OAM/PAL a
  **mitad de frame** (la CPU escribe en la scanline que no toca). Estable frente a
  desplazamiento de fase (k=0..8 dan el mismo 1334 px), asi que NO es desfase de
  frame: es timing de escritura intra-frame.
- **Medabots AX** (BIOS real) reproduce el mismo patron: f400 con VRAM/PAL/OAM
  **identicos** y 1078 px de diferencia (banda y=65..77). Inyectando el estado de
  mGBA, nuestro renderer reproduce **exactamente** nuestra propia pantalla (0 px),
  lo que confirma que la pantalla es funcion de (vram,pal,oam,regs) y que lo que
  cambia es el **valor/timing** de esos datos, no el renderer.
- **Regla practica reforzada**: antes de atribuir un diff de pantalla al PPU,
  ejecutar la exoneracion por inyeccion de estado. Si da 0 px, el PPU es inocente
  y el diff es de estado/timing de la CPU. `cmp` de VRAM/PAL/OAM no basta: los
  registros (BLDCNT/BLDALPHA/BLDY/mosaic/scroll) y el instante de escritura
  dentro del frame no estan en esos dumps.

## RELEASE v1.4.19 (verificacion PPU + correccion de nota WINx)

- **Version**: `GBA_VERSION` = `v1.4.19` (`src/gba.h`); README + dialogos de
  historial (`src/win32.c`/`src/main.c`) actualizados. **Release de
  verificacion: NO hay cambios de emulacion.** Solo docs + bump de version.
- **Contenido**: (a) la verificacion de la sesion 2026-10-27 que prueba que el
  diff de Esmeralda f400 es de estado/timing de CPU y no del PPU (ver seccion
  "VERIFICACION 2026-10-27"); (b) correccion de la seccion "FIX 2026-10:
  direcciones de los registros de ventana (WINx)" de este mismo archivo, que
  afirmaba como GBATEK el mapeo desplazado (WININ=0x040, WINOUT=0x042,
  WIN0H=0x044, WIN1H=0x046, WIN0V=0x048, WIN1V=0x04A). Ese mapeo es el de la
  **regresion de v1.4.13**, corregida en v1.4.14; la nota podia hacer
  re-introducir el bug. Mapeo correcto (GBATEK + mGBA
  `include/mgba/internal/gba/io.h:51-56`): WIN0H=0x040, WIN1H=0x042,
  WIN0V=0x044, WIN1V=0x046, WININ=0x048, WINOUT=0x04A.
- **Nota**: el build Windows nativo sin SDL2 **ya se publico en v1.4.0**
  (`22cb833`/`b1b0ddc` estan dentro del tag `v1.4.0`), y el fix de WINx ya salio
  en v1.4.14. Este release no los reintroduce ni los "arregla"; los re-confirma.
- **Verificado en local**: `make` (Linux), `make -f Makefile.win32` (x86_64) y
  `ARCH=i686` compilan **sin warnings** con `v1.4.19` embebida; los PE siguen
  siendo subsistema GUI=2 con solo DLLs nativas (sin SDL2). Regresion 2d-wrap
  sin cambios (8 px = artefacto de baseline).
- **Tag** `v1.4.19` = commit `d5cc055` (main); tag rodante `Latest` movido al
  mismo commit (`git tag -f Latest && git push -f origin Latest`).
- **CI** (run `40564019853`): **los 4 jobs + `release` completaron en <1 min**;
  `apt-get` no se colgo. Release `v1.4.19` (id `425860352`) publicado por CI con
  sus 5 assets.
- **Release rodante `Latest`** (id `413237927`) renombrado a "Latest (v1.4.19)",
  borrados los 5 assets viejos (DELETE, 204 sin cuerpo) y subidos los nuevos
  descargandolos de `v1.4.19` con `gh release download --pattern` y
  `gh release upload Latest ... --clobber`. Verificado: el `win64.zip` de
  `Latest` contiene `README.md`, `boycottadvance-reborn.exe`, `gba_bios.bin` y el
  `.exe` lleva `v1.4.19`.
- **Regla del usuario (3 anteriores a pre-release)**: al publicar, marcar como
  `prerelease=true` las **3 versiones anteriores**. En este release:
  `v1.4.18` (id `425033828`), `v1.4.17` (`424985617`) y `v1.4.16` (`424909653`).
  Quedan estables solo `v1.4.19` y `Latest`. Aplicar esto en cada release nuevo.


## RELEASE v1.4.18 (publicado 2026-10-27)

- **Version**: `GBA_VERSION` = `v1.4.18` (`src/gba.h`); README + dialogos de
  historial (`src/win32.c`/`src/main.c`) actualizados. Contenido: el fix del
  mapeo OBJ 2D (commit `f8fc092`, ver la seccion "FIX 2026-10-27: mapeo OBJ 2D").
- **Tag** `v1.4.18` = commit `8011e79` (main); tag rodante `Latest` movido al
  mismo commit (`git tag -f Latest && git push -f origin Latest`).
- **CI** (run `40449632601`, disparado por el push del tag): **los 4 jobs
  (`linux`, `windows (win32)`, `windows (win64)`, `macos`) y el job `release`
  completaron en <1 min**; esta vez `apt-get` **no** se colgo. Release `v1.4.18`
  publicado por CI con sus 5 assets.
- **Release rodante `Latest`** (id `413237927`) renombrado a "Latest (v1.4.18)",
  borrados los 5 assets de v1.4.17 y subidos los de v1.4.18 (mismo nombre de
  fichero, `gh release upload --clobber`). `v1.4.17` marcado `prerelease=true`;
  GitHub ya marca `v1.4.18` como *latest* del repo.

## RELEASE v1.4.17 (publicado 2026-10-27)

- **Version**: `GBA_VERSION` = `v1.4.17` (`src/gba.h`); README + dialogos de
  historial (`src/win32.c`/`src/main.c`) actualizados. Contenido (commit
  `1c973a6`): mezcla del PSG al nivel de mGBA (ver la seccion de diagnostico
  mas arriba, "el PSG sonaba a la mitad"). El "plim!" de seleccion de menu en
  Pokemon sonaba flojo porque (a) el volumen maestro PSG (`SOUNDCNT_H` bits
  0-1) usaba `2^vol/4` en vez de `2^(vol-1)` y (b) la ganancia final era x64
  en vez de x48. Ratio ours/mgba del test PSG sintetico: 0.65 -> 0.98-0.99.
- **Tag** `v1.4.17` = commit `1c973a6` (main); tag rodante `Latest` movido al
  mismo commit (`git tag -f Latest && git push -f origin Latest`).
- **CI** (run `40438698478`, disparado por el push del tag): `linux`,
  `windows (win32)` y `macos` completaron; `windows (win64)` **se colgo en
  `apt-get`** (>23 min, el mismo fallo de infraestructura de v1.4.13/v1.4.15).
  Se aplico la leccion ya documentada: **no esperar**, publicar a mano.
- **Publicacion manual**: se creo `v1.4.17` con `gh release create` y se
  subieron los 5 assets con `gh release upload`. Los binarios Linux
  (`make`), win32/win64 (`make -f Makefile.win32 [ARCH=i686]`) se compilaron en
  local; el de macOS se descargo del artefacto de CI (`gh run download ...
  -n macos`) porque no se puede cruzar-compilar aqui. El job colgado se
  cancelo (`gh run cancel`). Release rodante `Latest` (id `413237927`)
  renombrado a "Latest (v1.4.17)", borrados los 5 assets viejos y subidos los
  nuevos via `uploads.github.com`.
- **`v1.4.16` marcado `prerelease=true`** para que GitHub marque `v1.4.17`
  como *latest* del repo.

## RELEASE v1.4.16 (publicado 2026-10-27)

- **Version**: `GBA_VERSION` = `v1.4.16` (`src/gba.h`); README + dialogos de
  historial (`src/win32.c`/`src/main.c`) actualizados. Contenido (commits
  `93220d1`, `56aa782`, `c96ce9d`, `2ed3c6a`, `bc5c669`): decodificacion de los
  campos de WAITCNT por GBATEK, reloj del FIFO de Direct Sound por timer a
  nivel de muestra, deadlines absolutos por linea en el bucle de frame, arranque
  por BIOS real por defecto (HLE opt-in) con SIOCNT en el fast boot, y sobre
  todo el **resampleo con interpolacion lineal del Direct Sound** (bc5c669) que
  elimina el audio "rayado" (0 saltos >8000 en 5 min vs 3568 antes; mGBA 973).
- **Tag** `v1.4.16` = commit `5571157` (main); tag rodante `Latest` movido al
  mismo commit (`git tag -f Latest && git push -f origin Latest`).
- **CI** (run `40426259110`, disparado por el push del tag): los 4 jobs
  (`macos`, `linux`, `windows (win32)`, `windows (win64)`) y el `release`
  completaron en <2 min — **sin** el cuelgue de `apt-get` de v1.4.13/v1.4.15.
  El job `release` publico `v1.4.16` (id `424909653`) con los 5 assets
  (`linux-x86_64`, `macos`, `win32.zip`, `win64.zip`, `-src.tar.gz`).
- **Release rodante `Latest`** (id `413237927`) renombrado a "Latest (v1.4.16)":
  borrados los 5 assets viejos (DELETE, 204 sin cuerpo) y subidos los nuevos
  descargandolos de `v1.4.16` (GET `Accept: application/octet-stream`) y
  subiendolos a `Latest` (`gh release upload ... --clobber`, va a
  `uploads.github.com`). Verificado: el `win64.zip` descargado de `Latest`
  contiene `README.md`, `boycottadvance-reborn.exe`, `gba_bios.bin` y el `.exe`
  lleva `BoycottAdvance Reborn v1.4.16`.
- `v1.4.15` marcado `prerelease=true`; quedan estables solo `v1.4.16` y
  `Latest`.
- **Binarios locales** (reproducen los del CI, mismo Makefile): `make`,
  `make -f Makefile.win32` y `ARCH=i686`, los tres **sin warnings** (`-Wall
  -Wextra`) y con `v1.4.16` embebida.
- **OJO credenciales git**: el remote `origin` llevaba el token viejo otra vez;
  fix aplicado:
  `git remote set-url origin "https://x-access-token:${GITHUB_TOKEN}@github.com/Dragonfire51/BoycottAdvance-Reborn.git"`.

## RELEASE v1.4.15 (publicado 2026-10-26)

- **Version**: `GBA_VERSION` = `v1.4.15` (`src/gba.h`); README + dialogos de
  historial (`src/win32.c`/`src/main.c`) actualizados. Contenido (commits
  `8bb7802`, `b301fb0`, `64b4919`, `3f7136a`, `257f87c`, `6035c18`): reglas de
  SPSR (GBATEK), latch de prefetch de BIOS al salir de la region + quirk de
  Thumb `POP{}`, coste real de bus de DMA (`2N+2(n-1)S+xI`) cobrado a los
  timers, retirada de la inversion de polling `data#` del flash, primera capa
  del modelo de ciclos de bus (WAITCNT + buffer de prefetch, neutra), y en
  Win32 el refill de waveOut desde un hilo en vez del callback `WOM_DONE`.
- **Tag** `v1.4.15` = commit `58ce8e2` (main); tag rodante `Latest` movido al
  mismo commit (`git tag -f Latest && git push -f origin Latest`).
- **CI colgado**: el run `40374383530` (disparado por el push del tag) se
  quedo **atascado >10 min** en el paso "Install mingw and zip" del job
  `windows (win64)` — el mismo fallo de infraestructura del runner
  (`apt-get`) que en v1.4.13. Los jobs `linux`, `macos` y `windows (win32)`
  si completaron. Run cancelado (`POST /actions/runs/{id}/cancel`).
- **Publicacion manual via API** (leccion de v1.4.13 aplicada: no esperar al
  runner):
  - Release `v1.4.15` creado con `POST /releases` (`tag_name=v1.4.15`) ->
    id `424603696`; 5 assets subidos a `uploads.github.com`.
  - Release rodante `Latest` (id `413237927`) renombrado a "Latest (v1.4.15)",
    borrados los assets viejos (DELETE, 204 sin cuerpo -> no parsear JSON) y
    subidos los 5 nuevos.
  - `v1.4.14` marcado `prerelease=true`; quedan estables solo `v1.4.15` y
    `Latest`.
  - Assets: `linux-x86_64`, `macos` (descargado del artefacto de CI), `win32.zip`,
    `win64.zip`, `-v1.4.15-src.tar.gz`. Verificado: descarga del `win64.zip` y
    `strings` del `.exe` confirma `BoycottAdvance Reborn v1.4.15`.
- **Binarios locales** (reproducen los del CI, mismo Makefile): `make`,
  `make -f Makefile.win32` y `ARCH=i686`, los tres **sin warnings**
  (`-Wall -Wextra`) y con `v1.4.15` embebida.
- **OJO credenciales git**: el remote `origin` volvio a llevar el token viejo
  (`ghu_...`) y el push fallo con "could not read Password". Fix:
  `git remote set-url origin "https://x-access-token:${GITHUB_TOKEN}@github.com/Dragonfire51/BoycottAdvance-Reborn.git"`.


## 2026-10-26 (2): modelo de bus por capas y confirmacion del prerrequisito

### Capa 1 (fetch + prefetch) implementada y neutral: 75 PASSED preservado
Se separo el modelo de ciclos en una capa de bus en `mem.c`/`mem.h` en vez del
`charge_fetch` plano que fallo antes:
- `bus_update_waitstates(g)`: deriva `bus_ns16/s16/ns32/s32[16]` de WAITCNT
  (tablas de GBATEK "Memory Map": SRAM/WS0/WS1/WS2 no-secuencial y secuencial,
  `ns32 = ns16 + 1 interno + s16`, `s32 = 2*s16 + 1`). Se llama al reset y en
  cada escritura de WAITCNT (`io_write16` caso 0x204).
- `bus_fetch_cycles(g, pc)`: coste del fetch. **Clave**: con el prefetch
  desactivado (WAITCNT.14 = 0, el caso de toda la suite salvo `prefetch_enable`)
  cada fetch es 1 ciclo, igual que el baseline; con el prefetch activo, un
  fetch secuencial (PC == `prefetch_pc`) se sirve del buffer (1 ciclo) y una
  rama paga el coste no-secuencial. `arm_exec`/`thumb_exec` cobran
  `bus_fetch_cycles - 1` (el ciclo base ya esta en el total por opcode), y las
  ramas ARM (B/BL/BX) llaman a `bus_prefetch_branch` para invalidar el buffer.
- `bus_data_cycles` queda bajo `#if 0` (documentado): un acceso a datos y el
  fetch de la siguiente instruccion se solapan en hardware, asi que no tiene
  sentido cobrarlo por separado sin el pipeline completo.
- Resultado: suite **75 PASSED / 49 FAILED / 9 UNKNOWN**, identico al baseline
  (0 regresiones, 0 mejoras) y sin warnings nuevos. Efecto medible en juego
  real: Esmeralda pasa de 113735189 a 114041282 ciclos en 400 frames (+0.27%),
  acercandose a hardware (280896/frame), sin cambiar el render.

### Por que el fetch plano no basta (remedido esta sesion)
- Cobrar el fetch **no-secuencial en cada instruccion** cuando el prefetch esta
  off baja la suite a 67 (8 regresiones `DMA_pause_timing_*`,
  `Internal_Cycle_DMA_*`): sin prefetch, los fetches en linea recta siguen
  siendo **secuenciales (S)**, no no-secuenciales (N). Corregido: sin prefetch
  todo fetch cuesta 1 ciclo.
- La visibilidad de timers por instruccion (marca de agua `io_catchup_timers`)
  baja a 46 PASSED. Confirma lo ya documentado: hace falta el modelo completo
  (fetch de 32 bit + buffer de 8x16 + ciclo interno de 32 bit) **y** sustituir
  los cobros por opcode de `arm.c` por el modelo de acceso a datos, no solo
  anadir el fetch. Revertido; el baseline de 75 queda intacto.

### Prerrequisito exacto (mGBA, `/workspace/mgba`)
El modelo mGBA no cobra un "fetch" aparte: `LOAD_32` del opcode y el acceso a
datos comparten los mismos contadores `activeNonseqCycles`/`activeSeqCycles` y
`GBAMemoryStall(cpu, wait)` (distancia `lastPrefetchedPc` vs PC). El buffer de
prefetch son `cpu->prefetch[0..1]` recargados por `ARMWritePC`/`ThumbWritePC`
con `activeNonseqCycles32 + activeSeqCycles32`. Portar esto fielmente es el
siguiente paso; esta capa de bus (tablas + invalidacion) es su cimiento.



## 2026-10-26 (sesion de audio/graficos): fixes de WAITCNT y del reloj del FIFO

Revision linea por linea contra GBATEK (`/tmp/gbatek.txt`) de `apu.c`, `mem.c`,
`ppu.c` y `arm.c`. Dos bugs reales encontrados y corregidos, verificados con la
suite y con mGBA de referencia (`tools/mgbaharness.c` sobre `build-nogl`):

### Bus / WAITCNT (mem.c): el decodificado estaba desplazado un campo
`bus_update_waitstates` leia WS0 de los bits 0-1 (que son **SRAM**), WS1 de los
2-3 y WS2 de los 5-6; el mismo error estaba en `dma_region_ws` (ROM desde los
bits 0-1 de SRAM). GBATEK "4000204h - WAITCNT": SRAM 0-1, **WS0 first 2-3**,
WS0 second 4, **WS1 first 5-6**, WS1 second 7 (4/1), **WS2 first 8-9**, WS2
second 10 (8/1). Corregido en ambos sitios, con los valores second reales
(WS1 = 4/1 y WS2 = 8/1, no la tabla duplicada de WS0). Efecto: los waitstates
de ROM ya no se toman de SRAM; el prefetch y el coste de fetch por region son
los que dicta el registro.

`bus_fetch_cycles` ademas ahora cobra el segundo ciclo de un fetch de 32 bit en
los buses de 16 bit (VRAM/OAM/Palette), que antes devolvian 1 ciclo.

### Audio "rayado" (apu.c): el FIFO se consumia en rafagas por scanline
`apu_timer_overflow` hacia los pops **dentro** del overflow del timer, que el
nucleo agrupa por scanline (`io_update_timers(g, 960)` una vez por linea). El
Direct Sound salia como sample-and-hold a ~13.6 kHz con escalones del tamano de
la rafaga, y el DMA de FIFO se pedia a saltos: de ahi el "rayado".

Ahora el reloj del FIFO lo lleva `apu_fifo_tick()`, llamado por muestra de audio
desde `gen_sample()` con `STEP_FP` (16.16): saca **una** muestra por periodo del
timer (`(0x10000-reload)*prescaler`) y pide DMA si quedan <= 16 bytes. El
`Apu` guarda `fifo_next[2]` (ciclos hasta el proximo pop, 16.16); el overflow
del timer ya no hace nada.

Verificacion (Esmeralda, 400 frames, `PCMDUMP`):
- rachas de muestras identicas > 40 en la zona activa: 5 -> 1 (la que queda es
  el silencio de arranque, 3.16 s);
- sin clipping (peak 8128, antes 8192 tocando el techo);
- espectro vs mGBA (44100 y 65536 Hz remuestreados): high/low (>10k / <4k)
  ours 0.0195 vs mGBA 0.0163, es decir sin el exceso de agudos que delataba el
  sample-and-hold.

### PPU: revisado, correcto
`ppu.c` (BG 0-5, OBJ normal+afin, windows, efectos de color, mosaic) coincide
con GBATEK y con las formulas de mGBA (`software-obj.c`: `stride = width>>!256`,
`xBase`/`yBase`); el direccionamiento de tiles OBJ en modo bitmap (base
0x14000, `slot-512`) tambien. **No se toco.**

### Estado de los glitches y de la suite
Los glitches de video NO son del PPU (ya documentado) sino del modelo de ciclos;
Fire Emblem sigue en **19.86% de divergencia en el frame 300**, exactamente el
baseline de `AGENTS.md`, tanto antes como despues de estos fixes (los fixes de
WAITCNT no cambian la fase porque el fetch secuencial ya costaba 1 ciclo).
Suite: **75 PASSED / 49 FAILED / 9 UNKNOWN / 133 TOTAL**, igual que el baseline.

Los 49 fallos siguen dominados por **irq (11), LDM (8), Interactions (5), DMA
(5), Bus (5)**, que dependen del modelo completo de bus (fetch de 32 bit +
prefetch 8x16 + ciclo interno de 32 bit y su interaccion con la visibilidad de
timers), el prerrequisito ya documentado. Ese es el siguiente trabajo, no un bug
puntual. Los fixes de esta sesion son su cimiento correcto (tablas de waitstate
por region y coste de fetch por region).

## 2026-10-26 (2): reloj de frame absoluto y el falso "modelo de ciclos"

El muro de los glitches de video **no era el modelo de ciclos de bus**: era el
reloj del frame. `run_frame_core` corria la CPU con presupuestos **relativos**
(`arm_execute(g, 960)` / `arm_execute(g, 272)`); cada llamada puede pasarse al
ejecutar la ultima instruccion, y ese exceso se sumaba 456 veces por frame. El
frame medido salia en **285776 ciclos** cuando el hardware son **228*1232 =
280896** (+1.7%), asi que el juego derivaba de fase frame a frame.

Corregido: los limites de linea son **absolutos** respecto a la base del frame
(`base + line*1232 + 960` y `base + (line+1)*1232`), de modo que cada linea
recupera el exceso de la anterior. Frames sin DMA salen **exactos**; con DMA
queda un residuo pequeno y variable (unos 1000/frame) que es tiempo de DMA real
que se sale del frame.

Efecto medido: Fire Emblem a 900 frames sigue en 95.2% de divergencia (95.21 ->
95.18). Es decir, **los glitches NO son deriva de reloj ni del PPU**: ppu.c
coincide con GBATEK y con mGBA, y el reloj de frame ya es exacto. Quedan la
deriva de fase por el modelo de ciclos fino (prefetch 8x16, stall por acceso) y,
sobre todo, el **arranque HLE**: nuestro harness usa `bios_fastboot = true` y
compara contra mGBA con `FASTBOOT=1` (que solo escribe DISPCNT/DISPSTAT/IE/IME
por encima), no son arranques equivalentes; a partir del frame 300 el juego esta
en pantallas distintas. La comparacion fiable exige un **BIOS real** en ambos
(`BIOS=<dump> gba_load_bios` en el nuestro, `BIOS=<dump>` en mGBA) y el mismo
punto de partida.

Suite con el reloj absoluto: **74 PASSED / 50 FAILED / 9 UNKNOWN / 133** (baja
`ppu/start_up_vbl`; `DMA_ROM_Fixed`, `DMA_pause_timing_ROM_to_IWRAM`,
`IRQ_sub_slow` y `Sprite_Last_VRAM_Access` acercan su veredicto). El reloj
correcto es el cimiento; el test que se pierde mide el prefetcher, que aun no
esta portado.

## 2026-10-26 (3): el muro de divergencia es el arranque HLE, no el PPU

Con **BIOS real en ambos lados** (`BIOS=gba_bios.bin NOFASTBOOT=1` en el
harness, `BIOS=<dump>` en mGBA) Fire Emblem pasa de **19.86% a 1.08%** de
divergencia a frame 300. Y a frame 500, con el estado del juego ya casi
identico a mGBA (VRAM 0.7%, EWRAM 0.1%, IWRAM 3.3% de bytes distintos),
seguimos renderizando 22% distinto **solo por estar unos frames por delante**:
la animacion de intro gira, asi que un desfase de fase produce un diff enorme
sin ningun bug de render. mGBA reporta `frameCycles=280896` en cada frame, que
confirma el objetivo del reloj.

Los 4 bytes de IO que difieren a frame 30 entre nuestro fastboot y el BIOS real
lo prueban: `WAITCNT` (0x204) ya lo escribio el juego en nuestro run pero no en
el de BIOS (vamos por delante) y `SIOCNT` (0x128) = 0x6003 lo deja el BIOS y
nuestro HLE no lo ponia. **Corregido**: el fastboot replica `SIOCNT=0x6003`.

Conclusion: ppu.c no tiene un bug evidente; el ruido de la comparacion es el
**arranque HLE vs BIOS real** y la fase. Para diagnosticar glitches de render
hay que comparar **ambos con BIOS real y en la misma fase**, o renderizar el
mismo estado de video. El modo `renderstate` del harness no sirve para esto
porque aplica los registros de fin de frame a todas las lineas y no reproduce
el HDMA por scanline.

Cambios de esta sesion: reloj de frame con base propia (`frame_base`) para que
el exceso de DMA no desplace el reloj del PPU, guarda de resincronizacion tras
cargar savestate, `SIOCNT` en el fastboot, y volcado de `io.bin` en el harness.

**Default de arranque cambiado a BIOS real** (`BIOSFastBoot` default 0). La app
ya trae `gba_bios.bin` y lo carga; con el dump presente arranca por BIOS real y
coincide con mGBA. Si el dump no esta, `gba_load_bios` deja `bios_loaded=false`
y el reset cae al HLE fastboot, asi que sin el fichero nada se rompe. El menu de
Options sigue permitiendo alternarlo.





## 2026-10-26 (5): el "rayado" era el resampleo del Direct Sound (resuelto)

**Causa raiz.** El Direct Sound (DAC de 8 bit relojado por un timer, p.ej.
Timer0 a 13379 Hz en Pokemon Esmeralda) se estaba reproduciendo en **escalones**:
cada byte del FIFO se repetia tal cual durante N muestras de salida de 44100 Hz
(`fifo_held` directo al mezclador). Reproducir un flujo de 13.4 kHz por
repeticion de muestra es un **sample-and-hold sin filtro**: mete energia de alta
frecuencia en cada transicion (los "clics"/rayado). Medido: 3568 saltos de
amplitud >8000 en 5 min (mGBA: 973), con picos espectrales de ruido HF
(centroide ~4298 Hz frente a ~119 Hz de mGBA).

**No era** inanicion de FIFO (8 underruns en 4.0M pops), ni el PSG (con
`APUMUTE=2`, FIFO muteado, 0 saltos), ni el DMA (los 4.0M pops de A y B
coinciden bit a bit con mGBA), ni el ring buffer (0 descartes con el consumidor
drenando).

**Arreglo** (`src/apu.c`, `apu_fifo_tick`): resampleo con **interpolacion
lineal** al estilo del resampler de mGBA. Por cada muestra de salida la fase
avanza `STEP_FP/period` (16.16) y se interpola entre las dos ultimas muestras
sacadas del FIFO (`fifo_prev`/`fifo_held`), guardando el resultado en
`fifo_interp` (Q8) que consume el mezclador. El pop del FIFO y la peticion DMA
ocurren cuando la fase cruza 1.0, o sea a la frecuencia exacta del timer.
Se elimino el `fifo_next` (reloj en ciclos de CPU) que solo servia para decidir
*cuando* hacer pop; ahora lo decide la fase de resampleo, que es equivalente y
mas simple.

**Resultado** (misma partida de 5 min vs mGBA): **0 saltos >8000** (antes 3568;
mGBA 973), RMS 3133 (mGBA 2954), y por ventana de 1 s 0 saltos en las 15
ventanas (mGBA tiene 973 en total). El audio nativo (waveOut, 44100 Hz) ya no
raya.

**ROM sintetica de prueba**: `tools/gen_sound_test.py` genera un GBA de 220
bytes que arma DMA1 (timing 3, 32 bit, repeat) hacia FIFO A con una rampa en
EWRAM y Timer0 como reloj. Trampas resueltas al generarla: (1) los offsets de
`ldr`/`str` son en **bytes** (no palabras); (2) al repetir, **ni mGBA ni
nosotros** recargamos la direccion origen del DMA (solo el destino con
`DEST_RELOAD`), asi que el DMA corre mas alla de la tabla: para comparar streams
largos hay que usar `DEST_RELOAD` o un solo bloque. Sirvio para confirmar que el
flujo de bytes del FIFO que consumimos es identico al de mGBA.

Instrumentacion nueva (bajo `APUDBG`, sin coste en release): `FIFODUMP=<path>`
vuelca cada muestra del FIFO que se consume (para el diff byte a byte contra
mGBA) y `apudbg`/`apudbg2` imprimen contadores de pops/underrun/maxlen y el
estado de los timers. En mGBA se anadio el mismo `FIFODUMP` en
`src/gba/audio.c` (parche local, no versionado).

## 2026-10-27: el PSG sonaba a la mitad (nivel de mezcla y ganancia final)

**Reporte del usuario**: el "plim!" de seleccion de menu en Pokemon no suena
como en el original (y en general los efectos PSG suenan flojos frente a la
musica del Direct Sound).

**Diagnostico.** El PPU y el generador de tono PSG eran correctos: comparado
con mGBA, la **frecuencia** y el **duty** de cada canal coinciden (duty 0-3:
fraccion HIGH 0.124/0.248/0.498/0.751 vs 0.122/0.253/0.504/0.748 de mGBA, y el
espectro de armonicos tambien: el 50% anula los pares, el 25% el 4o). Lo que
estaba mal era el **nivel**:

1. **Volumen maestro PSG** (`SOUNDCNT_H` bits 0-1): usabamos la tabla
   `PSGVOL[4] = {1,2,4,4}` dividida por 4, o sea ganancia `2^vol/4`. mGBA
   (`GBAudioSamplePSG` + `GBAAudioSample`: `sample << 3` y luego
   `>> (4 - volumen)`) da `2^(vol-1)`: 25% => x0.5, 50% => x1, 100% => x2,
   200% => x4. La nuestra era **la mitad** en 25/50/100% y un cuarto en 200%.
2. **Ganancia final**: escalabamos x64 al final del filtro paso alto; mGBA usa
   `sample * masterVolume(0x100) * 3 >> 4` = **x48**. Con x64 la salida quedaba
   un 33% por encima de la referencia.

**Medicion** (test PSG sintetico, `gen_psg_duty.py`, AC RMS quitando DC):
antes ratio ours/mgba = 0.65 en los 4 duties (la mitad + algo de offset DC);
tras el arreglo **0.98-0.99** (dentro del 2%). En la captura real de Pokemon
Esmeralda el RMS global pasa de 2446 (x64) a 1898, frente a 2032 de mGBA.

**Arreglo** (`src/apu.c`, `gen_sample`): `int pv = 1 << (a->cnt_h & 3);` con
`l = lsum * vol_l * pv / 2` (equivalente a `2^(vol-1)` sobre la suma), y la
ganancia final del filtro pasa a `hp_y/256 * 48`.

**Verificacion**: `tools/gba_test_suite.py` sin regresion (74 PASSED, identico
al baseline) y los binarios Windows nativos (x86_64 e i686, sin SDL2)
recompilados limpios.

**Nota sobre el test Direct Sound**: la ROM de `tools/gen_sound_test.py` con
`DMA1CNT_H=0xB660` (destino increment/reload) NO recarga la fuente al repetir
ni nosotros ni mGBA, asi que el DMA lee mas alla de la tabla de 32 bytes y la
prueba deja de ser comparable (nuestra salida muere cuando el FIFO se agota;
mGBA sigue porque su `GBAAudioWriteSOUNDCNT_HI` fija `destOffset=0`). No es un
bug del emulador: en Pokemon Esmeralda el FIFO A se rellena correctamente
(underA=3 en 335595 pops). La afirmacion "DMA FIFO muere tras un pase" de la
nota anterior era un artefacto de la ROM de prueba, no del core.

## APU: la salida NO debe llevar filtro paso alto (2026-10-15)

El "clic" del menu sonaba apagado y con cola. Causa: `gen_sample` pasaba la
mezcla por un filtro paso alto digital de polo 255/256. Ese filtro **no**
filtraba el nivel continuo (con `|y| < 256` el termino `y -= y>>8` vale cero y
degenera en acumulador), pero **si** diferenciaba la senal, con ganancia ~1000
a la frecuencia de la onda cuadrada (~1 kHz): el ataque de cada nota se hundia
y decaia durante la nota.

**Como medirlo**: `python3 tools/gen_sound_test.py psg /tmp/psg.gba 0xF1 0x7C0`
genera un ROM que solo dispara el canal 2 con envolvente decreciente (lo que
usa el juego para el menu). Comparando el PCM con mGBA, la amplitud pico a
pico de la referencia es **5760 constante** durante 16 ms y luego 5376; con el
filtro daba 11520 -> 5856 -> 6192 -> ... (decaia dentro de la nota).

**Arreglo**: replicar `_applyBias` de mGBA. Sumar la polarizacion de SOUNDBIAS
(`bias & 0x3FF`), recortar a la resolucion del ADC (`>= 0x400 -> 0x3FF`,
`< 0 -> 0`) y restar la polarizacion, todo con la ganancia final x48. La salida
queda centrada en 0 sin ningun filtro. El RMS de la intro de Esmeralda pasa de
1.246x la referencia a **0.954x**.

**Regla**: no reintroducir filtros en la ruta de audio. Cualquier filtro que no
sea el de mGBA se manifiesta como distorsion del ataque, no como cambio de
nivel, asi que comparar solo el RMS no lo detecta: hay que comparar la
**envolvente** (amplitud pico a pico por bloque de ~1 ms) contra mGBA.

## Video: el blending NO es la causa de la divergencia de la intro (2026-10-15)

Comparando Pokemon Esmeralda con mGBA (BIOS real, `NOFASTBOOT=1`) la pantalla
diverge a partir del frame **53** (~1.1% de pixeles). Se comprobo que **no** es
un problema de efectos especiales ni de mezcla:

- `winh`, `winv`, `winin`, `winout`, `mosaic`, `bldcnt` y `bldalpha` son
  **identicos** a mGBA en los frames 1-60 (comparados con `REGLOG=1` en los dos
  emuladores). No hay ningun frame con diferencia.
- El OBJ 1D/2D (DISPCNT bit 6) esta implementado en `render_obj` y no explica
  la diferencia.

**Metodo de comparacion** (util para futuras divergencias):
1. `BIOS=<bios> NOFASTBOOT=1 /tmp/hh <rom> <n> shot /tmp/o.ppm` (el harness usa
   fastboot por defecto; hay que desactivarlo para que coincida con el default
   real del app).
2. `BIOS=<bios> /tmp/mgbah <rom> <n> /dev/null /tmp/r.ppm` y comparar.
3. Para estado: `DUMPDIR=<dir> ... dump` en el nuestro y `DUMPDIR` en mGBA,
   luego comparar vram/pal/oam byte a byte. En el frame 54 la **VRAM es
   identica**, y difieren 30 bytes de OAM y 33 de paleta.
4. Para descartar desfase de fase: comparar nuestro frame N contra los frames
   N-3..N+3 de mGBA. Si el minimo no baja, no es un desfase.

**Ojo con los falsos positivos**: un "match exacto" de OAM contra un frame
concreto de mGBA puede ser coincidencia de ciclo de animacion (se encontro uno
en f53 vs f56 que no se sostiene al mirar la pantalla). Hay que confirmar
siempre con el diff de la pantalla completa, no solo con OAM/paleta.

**Conclusion**: la divergencia restante nace en el estado/timing de la CPU
(la VRAM de tiles coincide, pero la OAM y la paleta ya estan mal), no en el
pipeline de render. Siguiente paso: localizar la primera escritura divergente a
OAM/paleta (watchpoint sobre 0x07000000 y 0x05000000) comparando con mGBA,
prioritariamente contra VBA-M como pide el proyecto.

## Video: el "glitch" de la intro es un desfase de arranque de 3 frames (2026-10-15)

**Correccion de la conclusion anterior**: el watchpoint sobre OAM/paleta no
hace falta, porque **no hay ninguna escritura divergente**. Volcando la memoria
completa en cada frame (`DUMPDIR` en los dos harnesses) y comparando nuestro
frame N contra los frames N-8..N+8 de mGBA:

- `our f8 == ref f11`, `our f30 == ref f33`, `our f54 == ref f57`,
  `our f100 == ref f103`, `our f250 == ref f253` — **offset +3 constante**, con
  **diff de 1 byte en 32 KB** de IWRAM y OAM/paleta/VRAM/EWRAM **a cero**.
- El offset arranca en +2 (frames 1-4), pasa a +3 en f5 y se mantiene hasta f42;
  en f43-45 colapsa a 0 (el juego entra en una fase estatica y las lineas de
  estado se reescriben). El desfase es un **escalon de arranque**, no una
  deriva: nuestro `g->cycle` es exactamente `(f+1)*280896` en todos los
  limites de frame (deriva 0.0000%).
- Con el PC por frame (`PCMON=1`): mGBA alcanza el bucle del BIOS (pc=034C) en
  f7 y nosotros en f4 — **arrancamos 3 frames antes**, que es el mismo offset
  visto desde el otro lado. Es un desajuste de la duracion del arranque
  (BIOS real vs HLE), ya conocido para Medabots en la nota de arriba.

**La pantalla no alinea con ese offset** (el diff minimo en ventana movil es el
mismo indice o menor, nunca N+3): la intro de Esmeralda es en gran parte estatica
durante esos frames, asi que el diff de pantalla esta dominado por un problema
**independiente** de mezcla/prioridad, no por el desfase. Un desfase no produce
"pixeles con color equivocado en el mismo sitio" (eso seria un desplazamiento
espacial); produce contenido de otro instante.

**Herramienta**: `PCMON=<file>` en `tools/headharness.c` y
`tools/mgbaharness.c` vuelca `fN pc=XXXXXXXX` por frame. Util para localizar en
que frame entra cada emulador a una fase.

## HBlank: el flag/IRQ se dispara en el ciclo 1008, no en 960 (2026-10-15)

GBATEK "LCD VBlank" dice que la linea dura 1232 ciclos, pero el flag de HBlank
(DISPSTAT bit 1), la IRQ de HBlank y el DMA de HBlank **no** se disparan al
acabar los 960 ciclos de pixeles visibles: el PPU tiene una cola de fetch de 48
ciclos. mGBA (`VIDEO_HDRAW_LENGTH = 1008`, `VIDEO_HBLANK_LENGTH = 224`) y VBA-M
(`lcdHDrawLen() = 1008`, con comentario "hardware sets the HBlank flag at cycle
1006; the legacy grid used 1008") coinciden en **1008 + 224**. Nosotros
usabamos **960 + 272**, adelantando 48 ciclos por scanline todo el pipeline de
HBlank (IRQ, DMA, latch de BGxHOFS/WINx/BLDx para HDMA). Corregido en
`run_frame_core`.

**Verificacion**: `gba_test_suite.py` 74 PASSED / 50 FAILED / 9 UNKNOWN,
identico al baseline; deriva de ciclos 0.0000%; los tres targets compilan
limpios. El cambio **no** altera el diff de pantalla de la intro, lo que
confirma que el desfase de 3 frames es el factor dominante alli.

## Auditoria DMA/VBlank contra mGBA y VBA-M (2026-10-15)

Comparado el modelo de ciclos del DMA, que era la otra mitad del encargo:

- **Arranque del DMA**: mGBA `currentDma->when = mTimingCurrentTime() + 3` y
  `GBADMARunHblank(gba, cycles)` aplica `when = now + 3 + cycles`; VBA-M usa
  `cpuDmaTicksToUpdate`/`cpuDmaRunning` con el mismo criterio (la concesion del
  bus espera a que termine la instruccion en vuelo). Nosotros llamamos a
  `dma_trigger(g, 1/2)` en el punto de la linea donde el hardware pone el flag,
  lo que es equivalente para el juego (no modelamos el desfase de 3 ciclos de la
  concesion del bus, pero ese detalle solo es observable con tests de ciclo
  exacto tipo prefetcher, que ya fallaban en el baseline).
- **Coste por palabra**: GBATEK "DMA Transfers" da `2N+2(n-1)S+xI`; nuestro
  `dma_total_cycles` calcula `first + (count-1)*rest` con
  `first = 2 + acc_src + acc_dst` y `rest = 2 + seq_src + seq_dst`, y mGBA hace
  lo mismo (`cycles = 2 + waitstatesNonseq[src] + waitstatesNonseq[dst]`, luego
  `info->cycles = waitstatesSeq[src] + waitstatesSeq[dst]` por palabra
  siguiente). **Coincide**.
- **Timing 3 (FIFO de sonido)**: forzamos 4 palabras de 32 bit con destino fijo
  e ignoramos `DMAxCNT_L`, igual que GBATEK y mGBA.
- **VBlank/HBlank**: la IRQ de VBlank se dispara en la linea 159 (un scanline
  antes de que VCOUNT entre en 160-227), que es lo que hacen mGBA (`case
  GBA_VIDEO_VERTICAL_PIXELS` dentro de `_startHdraw`) y VBA-M. El DMA de VBlank
  se dispara en el mismo punto. La IRQ de HBlank se ha movido al ciclo 1008
  (ver nota anterior).

Conclusion: el modelo de DMA ya era correcto; la unica discrepancia real de
timing encontrada es el limite de HBlank 960 -> 1008.


## 2026-11-01: grabacion headless con entrada (-keys)

Se anadio soporte de guion de teclas al modo headless para poder grabar
gameplay (no solo intros estaticas):

- `src/export.c`/`export.h`: `export_video()` acepta ahora un `keys` opcional.
  Sintaxis `NAME@FRAME[:HOLD]` separada por comas (A B SELECT START RIGHT LEFT
  UP DOWN R L; FRAME 1-based, HOLD por defecto 8). El parser construye una
  mascara por frame y llama a `gba_update_keypad()` antes de cada
  `gba_run_frame()` (KEYINPUT activo en bajo).
- `src/main.c`: nuevo flag `-keys "<guion>"` para `-video`.
- `tools/mgbaharness.c`: variable de entorno `KEYS` con la misma sintaxis,
  aplicada via `core->setKeys()` (GBA_KEY_A=0..GBA_KEY_L=9), para comparar los
  dos emuladores con la MISMA entrada.

Uso:
```
./boycottadvance-reborn -video <dir> 5400 -keys "START@950:5" "<rom>"
ffmpeg -y -framerate 60 -i <dir>/frame_%06d.png -i <dir>/audio.wav \
  -vf scale=960:640:flags=neighbor -c:v libx264 -crf 18 -pix_fmt yuv420p \
  -c:a aac -b:a 128k -shortest -movflags +faststart out.mp4
```

Medabots AX Rokusho: `START@950:5` entra al menu y al gameplay; la transicion de
DISPCNT nuestra (`1002@10, 9802@120, 0000@270, 0140@290, 3140@860, 3F40@1250/2590`)
coincide con mGBA con los mismos inputs. Con BIOS real la demo del attract llega
al gameplay en f1250 sin input.

Videos publicados en el repo `Dragonfire51/boycottadvance-reborn-session-export`
(releases `video-esmeralda-90s` y `video-medabots-90s`).

## RELEASE v1.4.62 (publicado 2026-11-27) — diagnostico del camino de audio

- El usuario confirma que v1.4.61 **no** arregla el "kjj": la teoria del DC
  sostenido queda descartada como causa unica.
- En vez de seguir adivinando, `src/apu.c` lleva contadores atomicos
  (`apu_stats()`): underruns (el callback pidio y el ring estaba vacio), drops
  (ring lleno, muestras tiradas), held (muestras sostenidas) y mixed.  `win32.c`
  los vuelca cada 0,5 s a `audio_diag.log` junto al `.ini` con fps y nivel del
  ring.  Sin cambio de comportamiento.
- Tests: `tools/apu_mix_test.c` 12 PASS (3 nuevos de contadores).
- Siguiente paso pendiente: pedir al usuario el `audio_diag.log` + una grabacion
  de NUESTRO emulador (la del video era de mGBA) en la escena del "kjj".

## RELEASE v1.4.61 (publicado 2026-11-26) — el mixer de v1.4.59, solo el mixer

- Se reaplica **solo** la mitad de mezcla de v1.4.59: `HOLD_GAP` 96 (~2.2 ms) de
  sample-and-hold y luego fundido en `DECLICK_LEN` 192 (~4.4 ms), con subida al
  volver los datos.  Sin el pacing (que era la regresion) ni el
  `dma_fifo_request` del reset de FIFO.
- Razon: el usuario probo v1.4.59, pero esa version corria **sin freno** (2x), y
  con el audio troceado no se podia juzgar el cambio del mixer.  Este va solo.
- Verificado: `tools/apu_mix_test.c` 9 PASS (con el codigo viejo fallan 2);
  `apu_drain` (camino headless) intacto -> el PCM emulado no cambia.
- Referencia mGBA (video del usuario, ROM EU, misma escena): su grabacion no
  satura ni una muestra; la nuestra satura 1,46 s de 30 (PSG solo llega a 511 en
  los mismos momentos).  La cadena de mezcla coincide con mGBA
  (`sum<<3`, `*(1+volL)`, `>> (4-volH)`, `_applyBias` con clamp), asi que la
  saturacion puede ser fiel; siguiente sospechoso si el "kjj" sigue.

## RELEASE v1.4.60 (publicado 2026-11-26) — revertido v1.4.59 (era una regresion)

- **v1.4.59 se retira**.  Sintomas reportados por el usuario: el audio igual (el
  "kjj" sigue), **la pista de Digimon Racing otra vez glitcheada**, Eragon con
  glitches.
- **Causa 1 (la grave)**: el pacing nuevo saltaba `frame_wait` siempre que
  `apu_available() < 1024`.  El nivel del ring oscila alrededor de la cota (el
  hilo de DirectSound consume segmentos de 1024), asi que la condicion era
  cierta casi siempre -> el emulador corria **sin freno** (2x, frameskip,
  tearing y pistas rotas en juegos sensibles al tiempo).  Leccion: un "catch-up"
  sin histeresis ni limite de frecuencia no es un catch-up, es quitar el
  throttle.
- **Causa 2**: el fundido a silencio a los 2.2 ms convertia un underrun cronico
  en cortes audibles (antes se sostenia la muestra).
- **Causa 3**: `dma_fifo_request` dentro de `apu_write_reg(0x082)` puede anidar
  un `dma_run` si un DMA escribe SOUNDCNT_H, y suma ciclos dentro de una
  escritura de CPU (riesgo de timing).
- Hecho: `git revert a6ad3bf` -> `apu.c`/`win32.c` vuelven a v1.4.58 (mismo
  PCM).  El "kjj" sigue **abierto**: hace falta el ROM EU (AK9P) para reproducir
  con el savestate del usuario (`...0527...ss0`), que solo carga en su ROM (el
  estado guarda game code + tamano).

## RELEASE v1.4.58 (publicado 2026-11-26) — caption solo con el titulo en ingles

- Peticion del usuario: "EL TITULO DEBE ESTAR SOLO EN INGLES"; si sigue
  convirtiendose a CJK, quitar el titulo del ROM.  Hecho:
  `update_title()` pone `GBA_TITLE` y nada mas (ni nombre de fichero ni game
  code), asi que el caption no cambia nunca tras arrancar.
- **Fuente**: se vuelve a `CreateFontW(L"Segoe UI", FW_SEMIBOLD)` con reservas
  `Tahoma`/`Arial`.  Dato clave: en v1.4.54 (sin ROM) el caption se leia bien con
  esa fuente, y con `lfMenuFont` (v1.4.57) volvio a salir en CJK -> en esos
  equipos **`lfMenuFont` tambien esta roto**; la barra de menu la dibuja el tema,
  no `lfMenuFont`.
- `show_about()` vuelve a ser informativo (se quito el volcado de diagnostico).

## RELEASE v1.4.57 (publicado 2026-11-26) — volumen por teclado se guarda

- `vol_set()` no llamaba a `save_cfg()`: las entradas de menu si (via
  `gui_cb_action`), pero `-`/`=` por teclado solo cambiaban `cfg.vol_pct` en
  memoria.  Ahora persiste al cambiar.

## RELEASE v1.4.56 (publicado 2026-11-26) — vuelta al timing de v1.4.49

- El usuario reporto **regresiones de emulacion**: Medabots AX "corre
  rapidisimo" y Digimon Racing "pantalla blanca".  Ninguna version de la serie
  del caption toco el nucleo, asi que la causa son los dos commits de timing que
  entraron en v1.4.50 y que **el propio mensaje de commit admitia** ("adelanta el
  reloj de juego"):
  - `d8e8e3c` (IntrWait ya no aparca la CPU) -> revertido.
  - `959127a` (SWI 02h-05h entran en el vector real del BIOS) -> revertido.
- Se conservan: `add1aa1` (afines 256 colores + angulo 1.15), `31a196c` (OSD),
  `e98fcb1` (ritmo de frame) y todo el trabajo del caption.
- Caption: fuente = `lfMenuFont` del sistema (la barra de menu se ve bien en el
  equipo del usuario; "Segoe UI" por nombre le sale rota), franja = hasta
  `GetMenuBarInfo(OBJID_MENU).rcBar.top`, y `RedrawWindow(RDW_FRAME)` al cerrar
  un menu (`WM_UNINITMENUPOPUP`/`WM_EXITMENULOOP`) para que las etiquetas no
  queden en blanco.

## RELEASE v1.4.55 (publicado 2026-11-26) — franja del caption sin comerse el menu

- El caption de v1.4.54 se pintaba bien (el usuario ya lo ve:
  "BoycottAdvance Reborn v1.4.54"), pero la franja se calculaba como "todo lo que
  hay por encima del area cliente", y **la barra de menu tambien es area no
  cliente** -> el relleno tapaba el menu (franja azul, items solo al pasar el
  cursor, y otra vez tapados tras cada WM_NCPAINT).
- Fix: `GetMenuBarInfo(h, OBJID_MENU, 0, &mbi)` (fallback `SM_CYMENU`) y
  `cap = client_top - window_top - menuh`.
- `Help > About...` ahora imprime tambien la longitud y el texto que Windows
  guardo (`%ls`), no solo el hex.

## RELEASE v1.4.54 (publicado 2026-11-26) — caption dibujado por el emulador

- El usuario reporto que el caption seguia "en chino" **tambien con la barra de
  tareas**, con el texto ya en ASCII puro (v1.4.53).  Se verifico el binario
  publicado (objdump: `mov %ax,(%rcx,%rdx,2)` + `SetWindowTextW`) -> la cadena
  que se envia es ASCII, asi que el fallo esta en el pintado del marco.
- **Fix**: `caption_paint()` en `src/win32.c` pinta la franja del titulo en
  `WM_NCPAINT`/`WM_NCACTIVATE` (icono + texto con `CreateFontW("Segoe UI")`,
  colores `COLOR_ACTIVECAPTION/CAPTIONTEXT`).  El ancho de los botones se deduce
  con `WM_NCHITTEST` (`HTCLOSE`/`HTMINBUTTON`/`HTMAXBUTTON`), no a ojo, para no
  taparlos.  Se salta en fullscreen (sin `WS_CAPTION`).  Opt-out: `OwnCaption 0`.
- **Sin fps en el caption**: cambiaba decenas de veces por segundo y repintaba
  el marco; el OSD ya lo muestra.
- **Diagnostico**: `Help > About...` (F12) imprime la cadena del caption y los
  code units que Windows guardo (`GetWindowTextW`, hex) -> distingue "cadena
  nuestra mal" de "pintado del sistema".

## RELEASE v1.4.53 (publicado 2026-11-26) — titulo de ventana ASCII

- **Decision**: el caption no lleva nada que no sea ASCII. `fb_ascii_fold()`
  (`src/fb.c`, testeado en `tools/fb_text_test.c`) pliega acentos
  (`Pokemon` con acento -> `Pokemon`) y convierte el resto a `?`. En el frontend
  Win32 `widen_ascii()` pasa el resultado a UTF-16 **byte a byte**, sin
  `MultiByteToWideChar` ni pagina de codigos de por medio; en el de SDL el titulo
  se pinta ya en ASCII.
- **Por que**: el nombre del ROM llega al caption y cualquier byte >= 0x80 acaba
  decodificado con la pagina del sistema (CP1252 -> `PokÃ©mon`, CP936 ->
  `Pok茅mon`, CP932 -> `Pokﾃｩmon`). Con ASCII no hay conversion que pueda fallar.
- **Nota**: `fb_text()` del OSD ya pliega igual desde v1.4.51.

## RELEASE v1.4.52 (publicado y RETIRADO 2026-11-26) — titulo de ventana en Win32

> Retirada: el usuario seguia viendo el titulo mal. Se paso a titulo ASCII.


- **Sintoma**: "el texto del titulo del emulador sale en chino"; el resto del UI
  bien. Solo el titulo de la ventana, solo en el build nativo de Windows.
- **Causa**: `update_title()` (`src/win32.c`) pasaba el titulo por
  `SetWindowTextA`, es decir, Windows decodificaba los bytes con la **pagina ANSI
  (CP_ACP)**. Pero en ese frontend `cfg.rompath` es **UTF-8**: `main()` usa
  `GetCommandLineW()` + `CommandLineToArgvW()` y convierte con
  `WideCharToMultiByte(CP_UTF8)`, y el dialogo de ficheros devuelve UTF-8 via
  `wide_to_utf8()`. Resultado: `Pokemon` con acento -> `PokÃ©mon` en CP1252 y
  **`Pok茅mon`** (ideograma incluido) en CP936/CP932, que es el "chino" que se ve.
  Verificado con `'…'.encode('utf-8').decode(cp)` en Python.
- **Fix**: `set_title()` usa `SetWindowTextW` con **CP_UTF8** y solo cae a
  `CP_ACP` si la cadena no es UTF-8 valido (ini antiguo). La ventana ya era
  Unicode (`RegisterClassExW`/`CreateWindowExW`).
- **Leccion**: en el frontend Win32 **todo el texto interno es UTF-8**; las APIs
  `...A` de Windows no valen para nada que pueda llevar acentos. La version
  anterior del fix (v1.4.51) cambio a `SetWindowTextW` pero con `CP_ACP`, que es
  justo la conversion equivocada.

## RELEASE v1.4.51 (publicado y RETIRADO 2026-11-26) — texto "en chino" en el OSD

> Retirada: el bug del titulo de ventana seguia (era otro sitio). Su contenido va
> en **v1.4.52**. Se conserva por el diagnostico del OSD.


- **Sintoma reportado**: "el texto de titulo del emulador sale en chino y se
  glitchea".
- **Causa**: `fb_text()` (`src/fb.c`) indexaba `font8x8_basic`
  (`src/font8x8.h:23`, solo `[128][8]`) con el byte crudo de la cadena.
  Cualquier byte >= 0x80 (nombre de ROM en UTF-8 con acentos, titulo Shift-JIS
  de una ROM japonesa, y `g->rom_title` crudo en el dialogo ROM Info) leia
  **fuera** de la tabla y dibujaba como glifo lo que hubiera en el siguiente
  global: glifos aleatorios que parecen CJK. ASan **no** lo detecta porque el
  salto (1560 B) cae dentro de otro global valido; se ve renderizando a PPM.
- **Fix**: `next_cp()` decodifica UTF-8 (o un byte Latin-1 suelto, o secuencia
  truncada) y `fold_ascii()` pliega las letras acentuadas a ASCII
  (`Pokemon` con acento -> `Pokemon`); lo que no tiene equivalente sale como
  `?`. Ademas `g->rom_title` se sanea a ASCII imprimible al cargar la ROM, y en
  Win32 el titulo va por `SetWindowTextW` + `CP_ACP` (la ventana es Unicode:
  `RegisterClassExW`/`CreateWindowExW`, asi que `SetWindowTextA` re-decodificaba
  los bytes con la pagina ANSI).
- **Test**: `tools/fb_text_test.c` (compara buffers de pixeles; el comando de
  compilacion esta en su cabecera). Suite `run_gba_tests.py` sigue en PASS.

## RELEASE v1.4.50 (publicado y RETIRADO 2026-11-25/26)

> Retirada: su build traia el bug del OSD de abajo (glifos aleatorios con texto
> no ASCII). Se borro el tag y el release, y su contenido va publicado en
> **v1.4.51**. Se conserva esta seccion por las mediciones y los commits.


- **Tag** `v1.4.50`; tag rodante `Latest` movido al mismo commit. Contenido:
  **Digimon Racing ya dibuja la pista** (tiles afines de 256 colores + angulo
  1.15 en los SWI 0Eh/0Fh), **reloj de juego correcto** (SWI 02h-05h al vector
  real del BIOS), **HLE de IntrWait** sin aparcar la CPU, **ritmo de frame** con
  espera activa y la **suite de tests** `tools/run_gba_tests.py`.
- **Render (commit `add1aa1`)**: `render_affine_bg` ignoraba el bit 7 de
  `BGxCNT` (tiles de 256 colores: 64 B, un byte por pixel, vs 32 B con nibble
  segun la paridad de X). En `src/bios.c`, `aff_angle()` indexaba la tabla de
  senos con `angle & 0xFF` y `swi_affine_set`/`swi_obj_affine_set` leian el
  angulo como `(int8_t)read8 << 8`: ahora el angulo es halfword y el indice
  `(angle >> 8) & 0xFF` con el seno negado (`cos(x+90) = -sin(x)`).
- **Timing (commits `d8e8e3c` y `959127a`)**: el bloque que dormia la CPU
  mientras `wait_mask` estaba armado impedia que un handler de VCount/HBlank
  corriera durante un `VBlankIntrWait` (Digimon Racing rearma ahi su DMA por
  scanline). Ahora la espera HLE solo usa `halt`. Ademas, con dump del BIOS
  cargado los SWI 02h-05h **entran en el vector 0x08** (`arm_enter_exception`,
  exportada en `src/arm.h`) porque son bucles del BIOS que duermen en HALTCNT,
  re-comprueban IF y vuelven a dormir: al despertar por una IRQ ajena el BIOS
  **no** reanuda el codigo tras el SWI. Sin dump se mantiene el HLE.
  Medido: cronometro de carrera de Digimon Racing en f=4600 pasa de 01:40 a
  **01:36, igual que mGBA**, y los frames 2200-2350 siguen identicos pixel a
  pixel. Eragon/Pokemon/Medabots no cambian en sus baselines.
- **Ritmo (commit `e98fcb1`)**: `frame_wait()` duerme el presupuesto del frame y
  gira el ultimo milisegundo (SDL_Delay/Sleep tienen granularidad de 1 ms y
  volvian antes, frames ~4 % rapidos). El titulo muestra el game code (0xAC).
- **Suite (commit `b93ce1e`)**: `tools/run_gba_tests.py` con tres grupos:
  veredictos de **jsmolka/gba-tests** (13 ROMs: 9 PASS, 0 FAIL, `nes.gba`
  fallo conocido, 3 ROMs visuales de ppu aparte), **goldens de framebuffer**
  (SHA-256 de nuestros frames; `--update` los regenera; `tools/golden/`) y
  `--mgba` (informe de pixeles distintos contra mGBA, no pass/fail). El checkout
  vive en `/workspace/work/gba-tests` (`--fetch` lo clona).
- **Limitaciones conocidas (medidas, no arregladas)**: el core **no tiene cola
  de prefetch de instrucciones**, asi que (a) `nes/nes.gba` falla el test de
  pipeline de dos etapas (escribe 0 sobre la instruccion siguiente y nosotros la
  re-leemos de memoria) y (b) el reloj interno de los juegos deriva ~2-4 %
  respecto a mGBA (Eragon: +2 frames al arrancar, +18 en f456, +22 en f622; los
  fades van 2 frames por paso en ambos, es pura fase). `bus_data_cycles()`
  (`src/mem.c`) sigue en `#if 0`: los accesos a datos de ROM no cobran
  waitstates. Arreglarlo de verdad = modelo de pipeline completo.
- **Publicacion**: tag `v1.4.50` dispara CI `build-binaries`; despues mover el
  tag `Latest`, renombrar su release a "Latest (v1.4.50)" con los assets nuevos
  y dejar `v1.4.49` en `prerelease=true`. Ojo: `PATCH /releases/tags/Latest` da
  404 tras mover el tag; parchear por **id**.

## RELEASE v1.4.49 (publicado 2026-11-25)

- **Tag** `v1.4.49` = commit `957d0ce`; tag rodante `Latest` movido al mismo
  commit. Contenido: **fast-forward con TAB mantenido** y **volumen de salida
  (0..200 %)**. No se elimino ninguna funcion de v1.4.48: el diff solo anade
  codigo a `apu.c`/`gba.h`/`uiactions.h`/`gui.c`/`main.c`/`win32.c`.
- **Fast-forward**: `g_ff_hold` (SDL: `SDLK_TAB` en KEYDOWN/KEYUP) y
  `ff_hold()` (Win32 nativo: `GetAsyncKeyState(VK_TAB)`) se suman a
  `cfg.autothrottle` en los tres puntos de ritmo (feed de audio, espera por el
  ring y `Sleep`/`Delay`). Medido bajo Xvfb con el binario del release: 226
  fps con TAB, 59 sin el.
- **Volumen**: `apu_set_volume(pct)` (`src/apu.c`) aplica una ganancia Q8
  atomica (`vol_q8`, 256 = 100 %) al sacar las muestras, en `apu_mix`,
  `apu_drain` y `apu_drain_latest`, con saturacion a 16 bits (por encima del
  100 % puede recortar). `VolumePercent` en el INI; items `M_VOL*`
  (0/25/50/75/100/150/200 %) y `-`/`=` en pasos del 10 %. En el menu nativo de
  `gui.c` cuelgan de *Sound Engine* (`sync_menu()` ya recursa en submenus, asi
  que las marcas de check funcionan); en el menu propio de SDL son items
  planos dentro de *Options* porque ese menu no tiene submenus.
- **Verificacion**: `tools/volume_test.c` (reset limpio por volumen, 1200
  frames de espera + 240 capturados, comparacion muestra a muestra: 0 %
  silencio, 50 % = `s>>1`, 25 % = `s>>2`, 200 % = doble recortado, 8358
  muestras recortadas => el camino de saturacion se ejercita). Los frames de
  `-export` y `audio.wav` al 100 % son **byte-identicos** a v1.4.48. Ojo al
  comparar builds: `resolve_asset("gba_bios.bin")` busca el asset **junto al
  ejecutable**, asi que hay que igualar ese asset en los dos directorios o no
  tenerlo en ninguno.
- **Publicacion**: CI `build-binaries` (run 45670280200) fallo en el job
  `android` en "Set up Android SDK" (flake de red, no del codigo);
  `rerun-failed-jobs` paso los 6 jobs y `release` publico los 8 assets.
  `Latest` renombrado a "Latest (v1.4.49)" con los assets reemplazados y
  `v1.4.48` queda `prerelease=true`. **Ojo**: `PATCH /releases/tags/Latest`
  devuelve 404 despues de mover el tag `Latest`; hay que parchear por **id**
  del release.

## RELEASE v1.4.48 (publicado 2026-11-25)

- **Tag** `v1.4.48`; tag rodante `Latest` movido al mismo commit. Contenido:
  el cuadro deja de quedarse al zoom fijo y **escala con la ventana**.
- **Bug**: los dos frontends usaban `cfg.zoom` salvo con "Stretch Fit To
  Screen" activo, asi que al redimensionar o maximizar la ventana el juego
  seguia a 720x480 (zoom 3 por defecto) centrado en un cliente mayor.
- **Fix**: `fb_fit_scale(aw, ah, snap)` en `src/fb.c` (antes habia dos copias
  del mismo calculo, una en `main.c` y otra en `win32.c`): encaja siempre el
  cuadro 240x160 en el area cliente conservando el 3:2, redondeando hacia
  abajo a multiplos enteros desde 1x (pixeles cuadrados con nearest
  neighbour) y dejando la fraccion por debajo de 1x. `snap = cfg.scalemode !=
  1`: "Stretch Fit To Screen" rellena el area exacta, sin redondeo.
- **Verificacion**: `tools/scale_test.c` (10 casos). En el build SDL bajo
  Xvfb, ventana 1000x700 -> cuadro 960x640 en (20,39) (4x) y 1000x666 con
  stretch; antes se quedaba en 720x480. Los tres binarios de escritorio
  llevan "v1.4.48"; Android `versionCode 14` / `versionName "1.4.48"`.
- **Publicacion**: CI `build-binaries` (run 45663247391) publico los 8 assets
  en v1.4.48; el release rodante se renombro a "Latest (v1.4.48)" con los
  assets reemplazados y `v1.4.47` quedo `prerelease=true` (estables: v1.4.48
  y Latest).

## RELEASE v1.4.47 (publicado 2026-11-25)

- **Tag** `v1.4.47` = commit `1686509`; tag rodante `Latest` movido al mismo
  commit. Contenido: fix de las etiquetas del submenu "Save State To Slot"
  (`Shift+F1..F9`) y la auditoria del "kjjjt" (seccion del 2026-11-25).
- **Verificacion**: los tres binarios de escritorio llevan "v1.4.47"; Android
  `versionCode 13` / `versionName "1.4.47"`; CI `build-binaries` (run
  45528569667) publico los 8 assets; el release rodante se renombro a
  "Latest (v1.4.47)" con los assets reemplazados y `v1.4.46` quedo
  `prerelease=true` (estables: v1.4.47 y Latest).

## RELEASE v1.4.46 (publicado 2026-11-25)

- **Tag** `v1.4.46` = commit `25c49cf` (main); tag rodante `Latest` movido al
  mismo commit. Incluye los commits de v1.4.45 (`9cbe6b0`, que nunca se habia
  publicado) y de v1.4.46 (`7865854`, `66407cb`, `25c49cf`).
- **Contenido**:
  - v1.4.45: HLE de `Div` (SWI 06h) corregido (`r1`/`r3`, division por cero) y
    auditoria de video/audio contra GBATEK y VBA-M sin divergencias.
  - v1.4.46: save states por ranura en ambos frontends de escritorio
    (`<rom>.ssN`, 10 slots, submenus con fecha/hora, `F1..F9` carga y
    `Shift+F1..F9` guarda; `F10` captura, `F12` About). El nucleo queda
    intacto (`gba.c`/`mem.c`/`arm.c`/`ppu.c`/`apu.c`/`bios.c` byte-identicos
    a v1.4.45). Se elimino el submenu muerto "State Slot".
  - Version reflejada en el emulador: `src/gba.h` = v1.4.46 y Android
    `versionCode 12` / `versionName "1.4.46"` + texto de About actualizado.
- **Verificacion local**: Linux, win64 e i686 compilan limpios; los tres
  binarios llevan "BoycottAdvance Reborn v1.4.46"; el `.exe` de Windows solo
  importa DLLs nativas (sin SDL2); `packaging/build-packages.sh` genera
  `.deb`/`.rpm` 1.4.46.
- **Publicacion**: CI `build-binaries` (run 45523820168) publico el release
  `v1.4.46` con 8 assets. Release rodante `Latest` renombrado a
  "Latest (v1.4.46)" y assets reemplazados (`gh release upload --clobber`).
  `v1.4.44` marcado `prerelease=true` (quedan estables solo v1.4.46 y Latest).

## RELEASE v1.4.40 (publicado 2026-11-06)

- **Tag** `v1.4.40` = commit `64eeeab` (main); tag rodante `Latest` movido al
  mismo commit. Contenido: fix del HLE de SWI 04h/05h (ver el fix de mas abajo).
- **Causa raiz**: el HLE de `IntrWait`/`VBlankIntrWait` (`src/arm.c`, sleep
  selectivo de `arm_execute`) trataba `wait_mask` como **filtro hardware**: con
  un VBlankIntrWait pendiente solo el flag de VBlank liberaba la CPU, asi que un
  handler de VCount-match no se servia hasta VBlank. En el BIOS real el mask es
  un **bucle software** (HALT -> cualquier IRQ habilitada despierta y corre su
  handler -> re-HALT hasta el flag esperado). Al suprimir la IRQ de VCount, las
  escrituras de `BG0HOFS` del handler caian todas en la linea 160 en vez de
  77/93/109/125. **Arreglo**: despertar con cualquier `IE&IF`, mantener
  `wait_mask` armado hasta la fuente esperada; dormir el segmento solo si no hay
  nada pendiente y la CPU estaba halted.
- **Verificado** (Digimon Racing, BIOS real, mismos inputs con `KEYS`):
  escrituras BG0HOFS identicas a mGBA (vcount+PC+valor); framebuffer f2100
  20.01%->0.00%, f2250 17.99%->0.00%, f2198 26.39%->1.41%, f2200 16.56%->1.41%;
  gba-tests 76 PASSED (0 regresiones); 3 targets limpios sin SDL2.
- **CI**: el run `build-binaries` (42319898833) se quedo atascado en el paso
  "Install mingw and zip" del job `windows (win32)` (>20 min, el `apt-get`
  colgado ya conocido). Los jobs linux/macos/win64/android si completaron.
  Aplicada la leccion: cancelar y **publicar a mano** con los binarios locales.
- **Publicacion manual**: `gh release create v1.4.40` con los 8 assets
  (linux/macos/win32.zip/win64.zip/src.tar.gz/android.apk/.deb/.rpm); el win32,
  el src.tar.gz y el zip se construyeron en local (`make -f Makefile.win32
  ARCH=i686`, `git archive`), el resto descargado de los artefactos de CI.
  Release rodante `Latest` (id 413237927) renombrado a "Latest (v1.4.40)":
  borrados los 8 assets viejos y subidos los 8 nuevos. `v1.4.39`/`v1.4.38`/
  `v1.4.37` marcados `prerelease=true` (regla del usuario: 3 anteriores).
- Verificado: `win32.zip` descargado de `Latest` contiene
  `boycottadvance-reborn.exe` con `BoycottAdvance Reborn v1.4.40`.

## RELEASE v1.4.41 (publicado 2026-11-14)

- **Android: FPS demasiado rapido (Medabots AX Rokusho y en general)**.
  **Causa raiz**: el bucle de `EmulatorThread` solo se paced por el dispositivo
  de audio (`AudioTrack.write()` bloquea cuando su buffer esta lleno). Con el
  **sonido apagado** (o si `AudioTrack` no abre: `minBuf<=0`, `STATE_INITIALIZED`
  falla), el bucle de drain no escribia a audio y **nada** limitaba la
  velocidad: `emu.runFrame()` corria a velocidad de CPU (varias veces tiempo
  real). El bucle de escritorio (`main.c`/`win32.c`) **si** tiene el fallback
  `SDL_Delay(16.7427 - el)` cuando no hay audio; el de Android no lo tenia.
  **Arreglo** (`android/.../EmulatorThread.java`): presupuesto de reloj de
  pared por frame `FRAME_NS = 16742700` (59.7275 Hz) aplicado **siempre** que
  no sea fast-forward. Cuando el audio ya marca el ritmo el sleep no consume
  nada extra (el write ya bloqueo el frame completo); cuando no hay audio es lo
  que fija la velocidad real. Sleep del grueso + spin del ultimo sub-ms.
- **Android: HUD superior plegable** (`MainActivity.java`). La barra
  (ROM/menu/estado) se mete en una columna vertical con un `Button`-flecha
  tactil debajo: **▼** con la barra visible (pulsa para ocultarla) y **▲** con
  la barra oculta (pulsa para mostrarla). Se persiste en `prefs("hud_visible")`.
- **Android: contador de FPS** en la barra de estado (respetando `SET_SHOWFPS`),
  refrescado con un `Handler` cada segundo (antes `fps()` nunca se mostraba).
- Version Android: `versionCode 8`, `versionName "1.4.41"`; bump del core a
  `v1.4.41` (`src/gba.h`) + README + History (win32.c/main.c/MainActivity).
- **Verificado en local**: APK compila (`./gradlew --no-daemon assembleDebug`,
  JDK 21 + SDK 34 + NDK 26.1.10909125 + cmake 3.22.1), `aapt dump badging` =
  versionCode 8 / versionName 1.4.41. Los 3 targets de escritorio compilan sin
  warnings; win32 PE subsistema GUI con solo DLLs nativas (sin SDL2).
  **No verificable en ejecucion**: no hay dispositivo Android ni display en
  este entorno; el fix de pacing es una garantia de reloj, no una observacion
  directa del framerate.
- **Nota entorno**: el JDK no esta preinstalado; `openjdk-21-jdk-headless`
  (no hay 17 en apt). `sdk.dir=/workspace/android-sdk` ya en
  `android/local.properties`.

## 2026-11-25: submenu "Save State To Slot" y auditoria del "kjjjt" (Medabots)

- **Fix UI**: el submenu "Save State To Slot" mostraba el atajo del *load*
  ("(F1)") porque `build_menu()` reutilizaba la misma etiqueta para los dos
  submenus. `GuiCallbacks.slot_text` pasa a `(int slot, int for_save)` y
  `win32.c` devuelve "  (Shift+F%d)" cuando `for_save`; `sync_menu()` distingue
  load/save por el rango de IDs. `slot_text` usa **dos** buffers estaticos:
  `build_menu()` pide las dos etiquetas seguidas y con uno solo la segunda
  pisaba a la primera (los dos submenus acababan mostrando Shift+F). El
  fallback de `gui.c` tambien usa dos buffers.
- **"kjjjt" antes de la voz del juez (Medabots AX)**: investigado con captura
  PCM frame a frame de los dos emuladores (mismos inputs `KEYS="START@950:5"`,
  BIOS real, 1800 frames):
  - `tools/headharness.c` (`PCMDUMP=`) escribe 44100 Hz estereo; el harness de
    mGBA escribe a `core->audioSampleRate()` = **32768 Hz**, pero produce
    **629 muestras/frame** (548.6 serian las correctas): su buffer lleva
    ~4.4 s de contenido **duplicado** al principio (corr(mGBA 0-4.5 s, mGBA
    4.5-9 s) = 0.735). No alinear por tiempo absoluto: usar el offset medido
    (aprox. 4.55 s) o correlacion de envolventes.
  - Con ese offset, el ataque de la musica (nuestro 14.43 s <-> mGBA 18.98 s)
    y los 120 ms siguientes coinciden en forma de onda, espectro (200/150/250
    Hz) y RMS (10657 vs 10739 en 15.20 s; ratio global 0.98 en 15-22 s). **No
    hay ninguna ventana donde tengamos mas energia HF que mGBA**: el core no
    mete ruido extra.
  - `APUDUMP=1` (parche en /tmp sobre `headharness.c`) muestra que entre los
    frames 269-559 (4.5-9.3 s) el juego esta **legitimamente en silencio**:
    `SOUNDCNT_H=400E` (FIFO A/B no ruteados a L/R), `r1h/r2l=0800` (volumen 0),
    `r3h=0000` (wave 0%), `r4l=0000` (noise 0). La pantalla esta en negro en
    los dos emuladores. Lo que mGBA "suena" ahi es su prefijo duplicado.
  - Conclusion: el artefacto no esta en el core con esta secuencia de entrada.
    Candidatos restantes: (a) el camino de salida en tiempo real del `.exe`
    (DirectSound: si un segmento no se rellena a tiempo, `DSBPLAY_LOOPING`
    repite el segmento anterior -> "kjjjt"/stutter; `ds_thread` ya va a
    `THREAD_PRIORITY_TIME_CRITICAL`), (b) un evento de juego al que no se llega
    con solo START (hay que seleccionar un robattle en el menu). Siguiente paso
    barato: pedir al usuario un WAV/MP4 del momento o un savestate justo antes,
    y contar `apu_dbg_ringdrop`/underruns en la app durante ese instante.

## Audio: reference and the DAC ceiling (v1.4.63)

- **mGBA headless is the reference.** `pip install cmake`, then configure
  `/tmp/mgba` with all optional deps OFF and `-DBUILD_QT=OFF -DBUILD_SDL=OFF`;
  `cmake --build` takes seconds and produces `libmgba.so`. A harness must be
  compiled with **the same `-D` flags as the library** (`C_DEFINES` in
  `build/CMakeFiles/mgba.dir/flags.make`) or `struct mCore` layout mismatches
  and `core->init` segfaults through a garbage pointer. The GBA core already
  runs at 32768 Hz, so compare **band energies and per-second RMS**, not
  waveforms: the two emulators are never sample-synchronous.
- Head to head from boot with the same scripted keys, the outputs match to
  ~1 % RMS and the same peak. Do not trust a comparison unless both runs are in
  the same part of the game: an unaligned window of "the same song" shows
  spectral differences of 10x that are pure content mismatch.
- The mixing chain in `src/apu.c` reproduces mGBA exactly: PSG
  `((ch1+ch2+ch3)<<3 + ch4<<3) * (1+volL) >> (4-volH)`, DS
  `(fifo<<2) >> !vol`, then `+bias` clamped to 10 bits and
  `(x-bias)*vol*3>>4`. **The PSG channels are unsigned**, so duty != 50 % and
  the wave channel put a large DC on the sum (measured: +10086 on the Medabots
  battle scene). That DC eats half the DAC headroom, and with all four
  channels loud the sum reaches ~1237 against a 511 ceiling, i.e. the hardware
  clips and 4.86 % of samples end up pinned. That is faithful, not a bug.
- `MixerHeadroom` in the `.ini` (25..100, default 100) scales the sum just
  before the clamp: 70 -> 0.38 % of samples clipped, 60 -> 0.06 %, 50 -> none.
  It is a fidelity/comfort trade-off, not a fix for a defect.
- `VolumePercent` does **not** help with clipping: it is applied when draining
  the ring, after the clamp.
- **`RecordAudio 1` in the `.ini` writes `audio_dump.wav`** next to the EXE:
  the stream after `apu_mix` (declick + user volume), before the driver. It is
  the way to tell a core/mixing defect from an output-path one without asking
  the user to record with a phone. Ask for that WAV, never for a phone capture:
  the phone one is mono, has DC, is AAC and band-limited, and cannot be used to
  measure clipping or artefacts.
- **A zeroed WAV header means the app died before `audio_close()`.** The tap now
  patches the RIFF/data sizes every two seconds for that reason; do not assume a
  capture is invalid just because `wave.open` refuses it - fix the header with
  the real file length and the audio is all there.
- **Check the peak of a capture before drawing conclusions from it.** peak
  24528 = 511*48 is the 10-bit DAC ceiling, so a capture with that peak was made
  with headroom 100 and volume 100; one at ~12264 was made at volume 50. The
  first user capture had 19 samples at the ceiling in 158 s, so clipping was not
  what he heard even though the battle scene in the test savestate clips 4.86 %
  of the time.
- **The user's crunch survives headroom 25 % (verified in `audio_diag.log`)**,
  so it is not the DAC clamp, and it survives three engines (SDL, OpenAL,
  DirectSound), so it is not one API. What is left is the refill timing: the
  ring dipped to 482 samples (11 ms) while the device asks for 1024 (23 ms), and
  each of those is a held sample = a click. `AudioBufferMs` (default 70) is the
  knob. The tap in `audio_render` proves the *stream* is clean, so if a bigger
  buffer does not help, stop looking at the mixer: ask for the WAV to be played
  in a normal player, which removes the emulator from the chain.

## RELEASE v1.4.77 (publicado 2026-11-25)

- **Eragon: pantalla blanca fija y atasco en el BIOS (PC=0x28)**.
  **Causa raiz**: el estado de *fast boot* (`src/gba.c`) **pre-armaba** la IRQ
  de VBlank: `dispcnt |= 0x0080` (forced blank), `dispstat |= 0x0008`,
  `ie |= 0x0001`, `ime = true`. Se anadio para titulos que drenan una cola de
  escrituras de display desde su handler de VBlank, pero **no es lo que hace el
  hardware**: la BIOS real entrega el control con `IME=0` y el ROM arma sus
  propias interrupciones. Con la IRQ ya armada, el primer VBlank llegaba
  **antes** de que el ROM instalase su handler; el handler del BIOS saltaba al
  puntero y el juego acababa en `BX r0` con `r0 = [r12] = 0` -> PC=0 -> arranque
  de la BIOS en modo SYSTEM -> colgado con `IE=0` (nada lo despierta).
  Traza: `EXC vec=18 from pc=080396AA`, luego `00000018 -> 00000128 -> 08000188
  -> 08000284 -> 00000000 -> 0000001C`.
  **Arreglo**: el pre-armado pasa a **opt-in** (`BA_PREARM=1`); por defecto off.
- **`src/arm.c` (despacho IRQ)**: el puntero del handler del usuario se leia de
  `0x03FFFFFC` (direccion inexistente; IWRAM acaba en `0x03007FFF`) -> ahora
  **`0x03007FFC`** (GBATEK). El guard de "handler sin instalar" se aplica
  **siempre** (antes solo con `!g->bios_loaded`), asi que tambien protege con
  BIOS real.
- **Verificado**: Eragon antes `dispcnt=0080`, `ie=0`, PC clavado en 0x28 y
  pantalla de 1 color; ahora `dispcnt=1740`, `ie=0015`, menu de idioma, **48.6 %**
  de pixeles identicos a mGBA (antes 2.2 %), 101 vs 127 colores. Digimon Racing
  **sin regresion** (`dispcnt=1F41`, `ie=0015`), tambien con `BA_PREARM=1`.
- **Entorno**: este sandbox **no** tiene mingw, SDL2, zip, rpmbuild ni SDK de
  Android, asi que los binarios se construyen en CI (`build-binaries.yml`).

## Higiene del repo y de los binarios (2026-11-25)

- **Fuera del control de versiones** (siguen en disco, solo `git rm --cached`):
  `gba_bios.bin` (BIOS de Nintendo), la ROM de prueba `0491 - Medabots AX ...
  .zip`, `Screenshots.zip`, `Claude_Fixes.zip`, `files.zip`, los dos `.mp4` y las
  capturas `.png`/`.jpg` de la raiz. Patrones anadidos a `.gitignore` (solo
  raiz: `assets/` sigue versionado).
- **`.gitattributes`** con `export-ignore` para esos mismos patrones: cualquier
  `git archive` (el `src.tar.gz` del CI) sale limpio.
- **CI** (`build-binaries.yml`): el `win32.zip`/`win64.zip` ya **no** incluye
  `gba_bios.bin` (estaba en el `cp` y en el `zip`). El README dice que no se
  distribuyen BIOS con copyright; ahora es cierto.
- **Pendiente/limitacion**: el BIOS y la ROM siguen en el **historial** de git y
  en los assets ya publicados de releases anteriores; purgarlos requiere
  reescribir historia + force push (no hecho).

## RELEASE v1.4.80 (publicado 2026-12-01)

Dos correcciones de hardware. **Ninguna toca el fallo de los karts de Digimon
Racing**, que sigue abierto (ver RELEASE v1.4.79 y el aviso corregido abajo).

- **Espejo del Game Pak** (`f01258b`): el area de 32 MB repite la imagen del
  cartucho (GBATEK). `g->rom_mask` se calculaba pero el camino de lectura no lo
  usaba, asi que pasado el final del fichero se devolvia open bus derivado de la
  direccion. La mascara ahora sale del tamano real y se aplica en `rom_read16`.
- **`LDRH` desalineado** (`d870806`): `rotr()` trabaja en 32 bits, asi que una
  lectura en direccion impar devolvia el byte en la mitad alta (`0x0201` ->
  `0x01000002` en vez de `0x0102`). El hardware rota el valor de 16 bits 8
  posiciones. Corregido en `ldrh16()`.
- **Verificacion**: dumps de RAM (EWRAM+IWRAM) y de pantalla identicos antes y
  despues en el tramo probado -> los dos arreglos son correctos y ninguno cambia
  la salida del juego. Por eso no se anuncian como solucion de ningun sintoma.
- **Documentacion corregida** (`cd494aa`): se retira de `README.md` y de
  `src/bios.c` la afirmacion de que el arreglo de `ArcTan2` (v1.4.79) resolvia el
  fallo de los karts. No lo resuelve. Dato medido: el steering de los NPC se
  queda congelado en el valor del spawn (`0x0C00` = giro a tope, verificado
  pulsando LEFT en el kart del jugador), porque la IA que deberia recalcularlo
  cada frame no se ejecuta.
- **Instrumentacion**: `PCWATCH`/`WLOG`/`RDWATCH`/`DUMPEACH`/`MATLOG=all` se
  quedan fuera de esta release (solo en el harness de `.work`).

## RELEASE v1.4.79 (publicado 2026-11-25)

- **`ArcTan2` (SWI 0Ah) leia las entradas con signo; la BIOS las usa SIN
  signo.** Medido con BIOS real: `ArcTan2(-1,-1)=2000h`, `ArcTan2(8000h,0)=0000h`,
  `ArcTan2(1,-1)=4000h`, `ArcTan2(0,8000h)=4000h` -> es `atan2(y,x)` sobre los
  valores u16 y el resultado queda siempre en `0000h`-`4000h` (0-90 grados).
  Nuestra version devolvia 225/180/315 grados en esos casos. Digimon Racing
  llama a esta SWI ~2,7 veces por frame para el rumbo de los karts rivales.
- **Arreglo**: `src/bios.c:swi_arctan2`, `(int16_t)` -> `(uint16_t)` (`17fe01f`).
- **Verificacion**: ROM ARM sintetica sin ramas ni flags
  (`tools/gen_arctan_test.py`, `16e3947`). Ojo: **en ARM el numero de SWI va en
  los bits 16-23** (`SWI 0Ah` = `0xEF0A0000`); con `0xEF00000A` se decodifica
  como SWI 0 (SoftReset) y salta a `0x08000000`. Resultado: 8/8 exactos en el
  set discriminante, max 1 unidad de redondeo en el resto.
- **`ArcTan` (09h)**: coincide con el BIOS para tan <= 1.0 (`0000/2000/12E4/09FB`
  exactos); por encima de 1.0 el BIOS devuelve valores extranos con signo
  extendido a 32 bits (`0xFFFFC360` para `0xC000`). Se deja el `atan`
  matematico y se documenta; este juego no la usa (0 llamadas).
- **Sin confirmar**: si esto cura el bug de los NPCs cayendose al barro. El
  arreglo esta verificado contra el BIOS, pero la confirmacion en juego es del
  usuario. Descartado en el camino: el aviso de "sentido contrario" **no era un
  bug** (el usuario giraba el kart a proposito), y las "matrices OAM fuera de
  rango" eran un artefacto de lectura (el area de parametros afines solapa con
  los atributos de sprite).

## RELEASE v1.4.78 (publicado 2026-11-25)

- **Digimon Racing: la pista afin (BG2, modo 1) se dibujaba mal**. El juego
  conmuta a modo 1 desde una **tarea por scanline** que espera el flag de
  **HBlank de la linea 55** y entonces aplica el modo afin, de forma que la
  pista empieza en la **linea 56**. Arma una **IRQ de VCount** en esa linea y
  espera que su handler corra mientras duerme en `VBlankIntrWait`.
- **Causa raiz**: la BIOS real **atiende interrupciones dentro de esa espera**
  aunque el llamador tenga `CPSR.I=1` (su bucle de IntrWait corre con IRQ
  habilitadas y restaura `I` por SPSR al volver). Nuestro HLE despertaba la CPU
  en la linea 55, veia la IRQ **no despachable** por `I=1`, y dejaba al juego
  **reanudar el bucle principal con la espera aun armada**. El montaje de la
  pista acababa ejecutandose desde el handler de VBlank en la **linea 160**, asi
  que en frames alternos la banda afin se dibujaba como capa de texto.
  Traza: lineas 0..54 `halt=1 wmask=0001`; linea 55 `halt=0 wmask=0001
  if=0004 I=1`; primera lectura divergente (#85) `vc=160` (HLE) vs `vc=55`
  (BIOS); `RDLOG`/`IOLOG`/`HALTLOG`/`SWI5LOG` (gated por env).
- **Arreglo** (`src/arm.c`, bloque de espera de `arm_execute`), tres piezas:
  1. atender el IRQ **dentro** de la espera (`enter_exception` ahi mismo) cuando
     hay una despachable, como hace la BIOS;
  2. **volver a dormir** al retornar el handler, con el marcador estatico
     `s_wait_resume_pc` (se pone a `g->cpu.r[15]`; el handler vuelve con
     `SUBS PC,LR,#4` a la instruccion pendiente) -> mantiene el SWI atomico;
  3. la linea generica de despertar **no actua** con espera armada
     (`!g->cst.wait_mask && ...`).
- **Ojo**: el marcador es una **estatica de fichero**, NO un campo de
  `CpuState`. Anadirlo cambia el **formato del savestate** y `gba_load_state`
  devuelve -1 (sintoma enganoso: "juego colgado, 0/40").
- **Verificado**: conmutaciones a modo 1 **22 -> 40 de 40** (igual que con BIOS
  real); lineas dormidas del area visible **56 -> 160** (BIOS: 159); frame
  renderizado HLE vs BIOS real **99,63 %** identico (bandas 0-40 y 120-160 al
  100 %); 200 frames sin cuelgue; `load_state = 0`.
- **Entorno**: la suite (`tools/gba_test_suite.py`) y los generadores
  (`gen_hblank_test.py`, ...) necesitan assets externos ausentes en el sandbox
  (`/tmp/gba-tests/lib/glyphs.asm`, `/workspace/mgba/cinema/...`); SDL2 y mingw
  tampoco estan, asi que los binarios los construye CI (`build-binaries.yml`,
  que publica la release con todos los artefactos al empujar un tag `v*`).
