# Por qué el prólogo todavía no arranca (builds .530 → .584)

En la build .584 el prólogo por fin dibuja un fotograma en la consola, pero la corrida todavía no llega a ser jugable. H7 zswap con el sweep rápido (bloques de 64 KiB, LZ4, pool de 1.024 MiB) más la suspensión por hilo durante el restore (`zswap_suspend=1`) llevaron la carga a través de la fase de PSOs (`pso_live` ~9.547) y de la ola de recursos (`dcm` 1.346, `cmb` 1.041, `def` 284, `priv` 5.106 MiB) con cero corrupción y cero páginas perdidas. La corrida `c584h_2` (`sm51.aggr3.cfg`) **dibujó el fotograma del prólogo** a t≈195 s tras CONTINUE (captura abajo) y murió unos dos segundos después en la aserción intermitente `Single Frame Upload` (`dynamic-buffer.cpp:50`, 5.505.280 B), un flake visto también en `.570` sin zswap. La escena no avanzó más allá de ese fotograma; los reintentos seguían en curso al publicar. Corridas posteriores (`c584h_3`, `c584j`) también expusieron un tope lógico del invitado en `LoadingHeap::Alloc()` una vez que la ola de recursos avanza. Esta página reúne las mediciones: dónde se va la memoria, qué hace el motor al pulsar CONTINUE y cada palanca que se probó.

![Primer fotograma renderizado del prólogo en la build .584](shot-584-prologue.png)

Primer fotograma renderizado del prólogo, build .584 (1 de enero de 2027): Sarah en la cama en el dormitorio oscuro, con artefactos fuertes de malla/dither. Capturado a t≈195 s tras CONTINUE en `c584h_2`; el proceso murió a t≈197 s en la aserción `Single Frame Upload`.

## Respuesta corta

- El host UWP en una Xbox One S en modo desarrollador tiene un límite duro de commit de **5.120 MiB** (`AppMemoryUsageLimit`; `GlobalMemoryStatusEx` informa `totalPageFile = 5120 MB`, y las vistas de archivo escribibles también cuentan contra ese límite).
- En .555 lo que faltaba medido eran **~540–800 MiB más** de los que caben, y liberar unos cientos de MiB sólo retrasaba el OOM.
- La auditoría de .563 mostró que el bloque grande recuperable no eran texturas ni PSOs: la colocación de recursos committed del host redondeaba cada recurso chico al heap grande (**385 MiB desperdiciados al final de la carga**, 71% de las asignaciones en el rango 64–256 KiB). El assert del pool `Buffer` del invitado (un parche ASTRA del host que limita `ALLOCATION_RENDER_BUFFER` a 192 MiB) era el siguiente muro.
- H3 de `.564` (`defer_place=3`: alineación de 4 KiB para recursos committed chicos + slabs `CommSlab` de 4 MiB) bajó el desperdicio de redondeo 385 → 68 MiB, liberando 412 MiB de `priv` en el menú y 275 MiB al final de la carga. `pool8` (`patch 2c495b8 0000002000000000`, 512 MiB / 8 chunks) elimina el assert de `Buffer`.
- Con el combo (`defer_place=3` + `pool8` + `rs0125low` + drops rodantes de GPU) la carga sobrevive ~30 min (hasta t≈1.813 s) en el spinner. Muere en la ola de recursos posterior a la fase de PSOs: 2× 8192² BC4 fmt 80 (42 MiB cada una) más ~300–400 recursos suben `dcm` 724→1.071 y `priv` 4.974→5.110 en 5–6 s (`HALT CreatePlacedResource 0x8007000e`). El motor es codicioso: cada MiB liberado se consume y vuelve al mismo techo.
- Los drops de GPU liberan contabilidad (1.326–1.497 recursos / 658–694 MiB por corrida) pero en la ventana de la ola no bajan `priv`: el espacio de slabs no vuelve hasta que el slab queda vacío y los grandes committed los retiene/reutiliza el driver. El auto-drop del watchdog de `.569` nunca alcanzó su objetivo, y una edad agresiva de 500 ms causó device removed `0x887a0001` al dropear recursos todavía en uso. Faltan ~50–100 MiB en el instante de la ola y ~100–300 MiB para terminarla.
- **H7 zswap (`.571`–`.573`) rompió el techo de 5.120 MiB**: un pagefile dentro del proceso para las arenas CPU del invitado (páginas READONLY + VEH; bloques en cero se decommitean y los fríos se comprimen a un pool y se decommitean; restauración bajo demanda). Censo: ~92–95 % frías, ~19 % en cero, ratio ~35 % → ~45 % de las arenas materializadas recuperable (~600–680 MiB). El sweep 1 de `c573b` activo liberó **638 MiB netos** (155 en cero + 719→232 comprimidos), `guest_commit` 1.930 → 646 MiB, `priv` pico 4.859; llevó la carga más allá de la ola donde .570 moría a t≈96 s.
- **Sweep rápido `.574`–`.581`**: reemplazó páginas de 4 KiB por bloques de 64 KiB, un hilo dedicado, LZ4 (`zswap_codec=2`) y un pool de 1.024 MiB: 947–1.127 MiB fríos procesados en **29–43 s** (ratio LZ4 0,37–0,41, pool 333–442 MiB, **735–888 MiB netos por sweep**, `guest_commit` 199–459 MiB frente a la base 1.930).
- **`.582`** agregó un CRC por slot (`corrupt=`), `zswap_skip_base` y `zswap_cool_sweeps`: `c582a` mantuvo `corrupt=0` hasta seq8 (`rst_comp=6872`, `lost=0`, `fail=0`), demostrando que el códec y la tabla son byte-exactos y apuntando a una **carrera de memoria en el restore** (otro hilo lee ceros o pierde una escritura mientras el bloque se commitea y copia). `cool=255` redujo las restauraciones pero no eliminó el fallo. **`.583`** `NtSuspendProcess` colgó el proceso y se descartó.
- **Suspensión por hilo en `.584`** (`zswap_suspend=1`: `ntdll!NtGetNextThread` + `SuspendThread`/`ResumeThread` alrededor de commit+copia del restore) eliminó la corrupción: `corrupt=0`, `lost=0`, `fail=0`, `susp_fail=0`, **0 poison en >12 corridas**. El invitado completa la fase de PSOs (`pso_live` ~9.532–9.548) y llega a la ola de recursos (`cmb` ~1.041, `dcm` 1.346–1.435, `def` 284, `priv` 4,6–5,1k). Los drops de GPU con `mark=1` o rodantes se descartaron: terminan en device removed `0x887a0005`/`0x887a0001` (t≈147–156 s).
- **`c584h_2` dibujó el fotograma del prólogo** (`docs/shot-584-prologue.png`; seq1 `comp_in=998M comp_out=362M` en 34,7 s más 126M en cero; seq16 `susp_ok=17006 susp_fail=0 corrupt=0 lost=0 fail=0`; a t=195 `priv` 5.106, `used` 4.873, `pso_live` 9.547, `dcm` 1.346, `cmb` 1.041, `def` 284, `Buffer` 489/512). Murió a t≈197 (drive `t_end`=202) en `*** ASSERTION: pData / Allocation failed: 5505280 bytes 256 aligned in ndlib/render/ngen/dynamic-buffer.cpp:50. Single Frame Upload` → `FATAL VEH: unhandled exception 0x80000003 in tid=2088 at 000001E2771B4189` (`tlou-i-l.exe+0x3b4189`). El flake aparece en aproximadamente la mitad de las corridas y también en `.570` sin zswap. **La escena no avanza más allá de este fotograma; los reintentos seguían en curso.**
- Corridas posteriores de `.584` (`c584h_3`, `c584j`) chocaron con un **tope lógico del invitado**: `LoadingHeap::Alloc() - Out of main level heap memory!` en `+0x1ee2f4c`. La tabla de presupuestos del exe (`RVA 0x2c47f90`, filas `{id,kind,size,align,name}`) tiene fila 19 (`id 0x55`, kind 6) `LOADING_HEAP = 2.032 MiB` en RVA `0x2c481f8`; el motor aserta cuando su arena lógica se llena aunque sólo haya ~620–920 MiB materializados. Parchear la fila sólo por cfg exige subir `APP_CPU_LP` (fila 1, `0x2c47fb8`) y la constante de plataforma (`0x3b23ad`) en el mismo delta. Con **+1.024 MiB** (`sm51.lh3g2.cfg`) la carga llega a t=229 s (pso 8.654, `priv` 4.247) antes del mismo assert; +1.536/+2.048 MiB se quedaron clavados en el logo Firefly mientras la GPU estaba sucia por device removals anteriores — tras un reinicio real, la corrida `c584q` con `sm51.lh4g.cfg` (+2.048) seguía en curso al publicar.
- El frontend (`Menu2::RootGame` y `preload-list-main-menu`) sigue sin descargarlo el motor, y `SpawnPlayerAtContinue` nunca se ha observado.

## Dónde se va la memoria

En el fallo de `.568b` (corrida larga con pool8 + `defer_place=3` + `rs025` + drops rodantes, 33 min, t=1.813 s tras CONTINUE):

| valor | al fallar | notas |
|---|---:|---|
| `priv` (commit_private) | 5.108 MiB | límite 5.120; `used` 4.944 |
| `dcm` (committed diferido) | 1.336 MiB | subió 724→1.071 durante la ola final de 5–6 s |
| `def` (pools diferidos lógicos sin materializar) | 284 MiB | aún sin materializar al fallar |
| `pso_live` | 9.533 | ~6.557 son catálogo/estáticos; los registros lazy son sólo ~650 (~110 reales) según el censo de .563 |
| `comm_mib` / `comm_live` | 547 MiB / 12.844 | recursos committed chicos en slabs de 4 MiB |
| pool `Buffer` del invitado | 489 / 512 MiB usados | 22 MiB libres; 512 MiB desde `pool8` (antes 192 MiB / 3 chunks) |
| ledger `gpu` | 758 MiB | eran 618 antes de `pool8` |
| drops | 1.497 recursos / 694 MiB | drops rodantes `mark_ms=0` sobre la corrida |

En el fotograma dibujado de `.584h_2` (t=195 s, 2 s antes de morir): `priv` 5.106 MiB, `used` 4.873, `pso_live` 9.547, `dcm` 1.346, `cmb` 1.041, `def` 284, `Buffer` 489/512 usados. El sweep rápido de zswap movió mucho más que el sweep único de `.573`: seq1 comprimió 998 MiB de entrada a 362 MiB en 34,7 s y liberó 126 MiB de bloques en cero; el `guest_commit` en las corridas de sweep rápido está en 199–459 MiB frente a la base 1.930, con el pool en 333–442 MiB y 735–888 MiB netos liberados por sweep. El techo de memoria ya no es lo que frena la carga en el fotograma; lo son la aserción `Single Frame Upload` y el tope lógico de `LoadingHeap`.

Valores de la auditoría de `.563` antes de H3 (menú → final de carga): desperdicio de redondeo de recursos committed 130 → 385 MiB (50% de las asignaciones); el bloque de recursos chicos `<4 MiB` 429 → 661–673 MiB (~99% `MEM_PRIVATE prot=4`, no GPU); censo de PSOs 1.750 → 7.206 vivos (catálogo/estáticos ~6.557, lazy ~650 registros/≈110 reales, así que la expulsión de lazy no es palanca). Un drop de GPU en el menú (2.195–2.238 recursos) devolvió −284/−289 MiB de `priv` de inmediato (−388 a los 20 s, `host_other`), pero dropear mientras el menú dibuja saca el dispositivo.

`mapped` (vistas de archivo: `catalog.bin` ~386 MiB + vistas del invitado) está en 441 MiB todo el tiempo y queda fuera de `commit_private`; la auditoría de .561 confirmó que `scache` retiene ~0 MiB de RAM (I/O de archivo, sin mapeos).

En los OOM anteriores, las últimas asignaciones eran los recursos placed de la ola. El síntoma exacto varía según la corrida: `.555` fault de página de commit del invitado en `LOADING_HEAP` (`0xc0000005`), `c567d` assert de `Buffer` (`[F:56576 T:402653184]`), `c568b` `HALT CreatePlacedResource 0x8007000e` → fault del invitado `+0x1ee183c`, corridas tibias assert de `Single Frame Upload` (5.505.280 B, `dynamic-buffer.cpp:50`); `c569a` device removed `0x887a0001` invalid-call por el auto-drop agresivo. En `.584` el techo de commit ya no está: la corrida que dibuja el fotograma muere en `Single Frame Upload` (`0x80000003` en `tlou-i-l.exe+0x3b4189`), y las corridas que siguen la ola chocan con `LoadingHeap::Alloc() - Out of main level heap memory!`.

## Qué hace el motor al pulsar CONTINUE

Instrumentado con hooks log-only en una cave en .555 (`TaskManagerMainMenu::EndTask` RVA `0x12dc248`, `LoadRegistry::RemoveWantLoad` `0x2307d10`, `LevelMgr::UnloadLevel` `0x22d24e0`, `TaskManager::SpawnPlayerAtContinue` `0x1cbfc58`):

- En el mismo fotograma en que se pulsa SELECT sobre CONTINUE: `EndTask` ×1 → `RemoveWantLoad` ×2 (`menu`, `menu-scene`) → `UnloadLevel` ×26 → `ReleaseLoadedVramPages`. El motor **ya desmonta los title levels del menú**; forzarlo otra vez es redundante.
- `SpawnPlayerAtContinue` se llamó **0 veces** antes del fallo (corre cuando aparece el actor del jugador sobre un nivel ya cargado); sigue sin observarse hasta .584.
- La memoria no baja en la transición: `priv` 3.140 (STORY) → 3.223 → 3.391 (spinner) → 3.533 (t=5 s). Con el parche P1 de precarga, `PSO_PRE_LOADING` ya está en 0 en el menú, así que no queda nada grande que soltar.
- Lo que sigue vivo durante toda la carga es el proceso de UI del frontend `Menu2::RootGame` y los paquetes precargados por `PreloadPackageList("preload-list-main-menu")`. El único paso de UI de `EndTask` sobre `Menu2::RootGame` es un `ret`; `PackageMgr::ClearPackage` es de páginas de login. No hay cierre/destructor expuesto para llamar a mitad de carga, y el spinner de carga lo dibuja ese frontend.

## Palancas probadas

| palanca | efecto | veredicto |
|---|---|---|
| presupuesto GPU del invitado `ram2` (upload ring 990→256, texture staging 256→64, readback 64→16 MiB) | −974 MiB en ledger `gpu`, −1.044 MiB de `commit_private` en el menú; la carga igual llega al techo | sirve, se mantiene |
| `ring128` (upload ring 256→128) | −128 MiB (`gpu` 746→618); único recorte GPU seguro extra | sirve, se mantiene |
| `staging` 64→32/48, `deformer` 162→48, `ring64`, `readback8`, `defer_place=2` | el boot se cuelga o aserta (`Single Frame Upload`, `DeformerBufferAllocatorWin::Initialize`) | descartados |
| lazy native PSO (`.542`) | "Building Shaders" (~100k PSOs; ~19 h serializadas en nativo) se completa en ~6,5 min como placeholders compilados en el primer bind; ~16 PSOs cuyo blob ya estaba liberado caen a stub | sirve, se mantiene |
| reap de `TrtBigStackRunner` (`.555`) | 17→8 stacks de 16 MiB: −224 MiB de ociosos liberados; la carga pasa de ~3 min a ~13 min | sirve, se mantiene |
| `POST /api/one-s-drop-menu` (`.554`–`.555`) | libera ~0,2 MiB de registros huérfanos de PSO, recibos, refs de dedupe y tags; más un reap de stacks | sólo higiene |
| P1 `preload-nop`: NOP a las dos llamadas `PreloadPackageList("preload-list-prologue")` (RVA `0x12dc8f0`, `0x12dcb8b`) | menú −415 MiB (`PSO_PRE_LOADING` 274→0; 99.249→64.819 PSOs), la carga arranca −285 MiB más abajo, el motor vuelve al mismo techo; sobrevive 27,3 min | no alcanza |
| sonda P2: forzar `EndTask` desde `SpawnPlayerAtContinue` | la función nunca se llama antes del OOM; el motor ya llama `EndTask` | inerte |
| presupuesto `TEXTURE` 3.580→800 MiB (también 3.068 / 1.200) | el motor no usa la fila como tope de colocaciones: misma rampa, mismo techo | descartado |
| `PSO_CACHE` 384→64 MiB | assert de boot a los ~34 s (`PSO Cache`) | descartado |
| `deferred_vmem_threshold_mb=1` | assert de boot en `Single Frame Upload`; mantener 16 | descartado |
| `file_arena` (placeholder + `MapViewOfFile3FromApp`) | falla `err=1455 ERROR_COMMITMENT_LIMIT` | descartado |
| `scache` 1 GiB (`scache_x=64`) | quita el tope de 512 MiB del almacén; la fase de PSOs que en frío tomaba ~27 min (~423 PSOs nativos, 13,6/min) termina en ~13 s en tibio (`AddLocal` 293, `val` 589→597 MB, los mismos 440 PSOs) | sirve, se mantiene |
| H6a `CPU_MEM` 1.792→1.092 (`.559`–`.560`) | el boot aserta en `Static PSARC` con Static PSARC 32 MiB; arranca con Static 11 MiB pero con ~0 MiB de ganancia | no es palanca |
| H6b `DEFORMER` 128 | aserta en `DeformerBufferAllocatorWin::Initialize` | descartado |
| H4 RAM de `scache` | ~0 MiB retenidos (I/O de archivo, sin mapeos); `mapped_mb=441` constante | no es palanca |
| H3 `defer_place=3` + `CommSlab` + alineación 4 KiB chica (`.563`–`.564`) | desperdicio de redondeo 385→68 MiB (12%), colocaciones 762→545, `priv` menú −412 MiB (3.155→2.743), final de carga −275 MiB (4.521→4.246); driver concede 7.851 / niega 1.316 | sirve, se mantiene |
| `pool8`: `patch 2c495b8 0000002000000000` (512 MiB / 8 chunks) | elimina el assert de `Buffer` del invitado (`vertex-stream.cpp:106`); la carga sobrevive de t≈78→490 s y luego muere en el techo de commit; otros valores de la fila (±) rompen el boot | sirve, se mantiene |
| drop de GPU en CONTINUE (H2, `.565`–`.568`) | seguro, ahorra ~180–185 MiB de `host_other`; en el menú saca el dispositivo; con H3 sólo hay ~430–770 MiB candidatos y los slabs no lo son; los drops rodantes `mark_ms=0` liberan 1.326–1.497 recursos / 658–694 MiB por corrida pero `priv` no baja en la ventana de la ola | no alcanza |
| H7 `zswap`, pagefile en espacio de usuario (`.571`–`.573`, `zswap=2`) | censo ~92–95 % frío, ~19 % en cero → ~45 % de las arenas recuperable (~600–680 MiB); el sweep 1 activo de `c573b` libera 638 MiB netos (155 cero + 719→232 comprimidos), `guest_commit` 1.930→646 MiB, `priv` pico 4.859; la carga pasa la ola de .570 y vive hasta t=400 s, `faults=0`, 1.731 restauraciones; el sweep tarda 586 s y el pool de 256 MiB se llena (`nopool` 35k) | sirve, se mantiene |
| sweep rápido de zswap `.574`–`.581` (bloques de 64 KiB, hilo worker, LZ4, pool 1024) | 947–1.127 MiB fríos en 29–43 s; ratio LZ4 0,37–0,41, pool 333–442 MiB, 735–888 MiB netos/sweep, `guest_commit` 199–459 MiB frente a 1.930; arreglos en el camino: `.574` tamaño de `lz_ht`, `.576` hooks `VirtualAlloc`/`VirtualFree`, `.577` bits armados/READONLY, `.578` `forget_range` parcial, `.579` `prepare_data_range` + VEH sólo para READONLY, `.580` descomprimir a `Z.io` antes de commit+copia, `.581` cooldown (`cool[]`) | sirve, se mantiene |
| `.582` CRC + skip/cool (`ZsSlot.crc`, `corrupt=`, `zswap_skip_base`, `zswap_cool_sweeps`) | `c582a` mantuvo `corrupt=0` hasta seq8 (`rst_comp=6872`, `lost=0`, `fail=0`): el códec/tabla son byte-exactos, el poison es una carrera de memoria en el restore; `cool=255` reduce restauraciones pero no el fallo | diagnóstico, se mantiene |
| `.583` `NtSuspendProcess` alrededor del restore | colgó el proceso en el primer restore (API del host muerta, invitado congelado) | descartado |
| `.584` suspensión por hilo (`zswap_suspend=1`: `ntdll!NtGetNextThread` + `SuspendThread`/`ResumeThread`, opt-in) | `corrupt=0`, `lost=0`, `fail=0`, `susp_fail=0`, 0 poison en >12 corridas; completa la fase de PSOs (`pso_live` ~9.532–9.548) y llega a la ola de recursos (`cmb` ~1.041, `dcm` 1.346–1.435, `def` 284); `c584h_2` dibuja el fotograma del prólogo y luego muere en el flake `Single Frame Upload` | sirve, se mantiene |
| drops de GPU con `mark=1` / rodantes en `.584` | `c584d`/`c584e`/`c584f` dropean 2.725 recursos / 116–124 MiB pero terminan en device removed `0x887a0005`/`0x887a0001` a t≈147–156 (el motor usa recursos dropeados en command lists persistentes) | descartado |
| fila 19 `LOADING_HEAP` +1.024 MiB (`sm51.lh3g2.cfg`, más `APP_CPU_LP` `0x2c47fb8` y constante de plataforma `0x3b23ad`) | arranca y extiende la carga de t=114 a t=229 s (pso 8.654, `priv` 4.247) antes del mismo assert `LoadingHeap::Alloc()`; +1.536/+2.048 MiB se clavaron en el logo Firefly antes del reinicio, `sm51.lh4g.cfg` (+2.048) en curso tras un reinicio real | parcial, en prueba |
| `drop_gpu_auto_*` del watchdog (`.569`, 4800/4400/500/500) | 35 pasadas / 782 recursos / 390 MiB nunca llegaron al objetivo 4400; la edad agresiva de 500 ms causó device removed `0x887a0001` (dropeó recursos aún en uso); dropear recursos committed grandes no baja `priv` en la ventana de la ola | no alcanza |

## Qué haría falta para cargar el prólogo

El muro de commit de 5.120 MiB ya no es el bloqueo: el sweep rápido de zswap libera 735–888 MiB netos por sweep y la suspensión por hilo deja fuera la carrera del restore. Queda:

1. **Pasar la aserción intermitente `Single Frame Upload` y confirmar que la carga avanza más allá del primer fotograma.** `c584h_2` dibujó el fotograma del prólogo a t≈195 s y murió a t≈197 s en `*** ASSERTION: pData / Allocation failed: 5505280 bytes 256 aligned in ndlib/render/ngen/dynamic-buffer.cpp:50. Single Frame Upload` (`FATAL VEH 0x80000003` en `tlou-i-l.exe+0x3b4189`). El mismo flake aparece en aproximadamente la mitad de las corridas y en `.570` sin zswap; los reintentos en curso intentaban atrapar una corrida que lo sobreviva.
2. **Salvar el tope lógico del invitado en `LoadingHeap::Alloc()`.** Cuando la ola de recursos avanza, corridas posteriores de `.584` (`c584h_3`, `c584j`) asertan `LoadingHeap::Alloc() - Out of main level heap memory!` en `+0x1ee2f4c`: fila 19 del presupuesto `LOADING_HEAP` 2.032 MiB en RVA `0x2c481f8`, con `APP_CPU_LP` (`0x2c47fb8`) y la constante de plataforma (`0x3b23ad`) subidas en el mismo delta. +1.024 MiB extiende la carga a t=229 s; deltas mayores están en prueba.
3. **Alcanzar una escena estable.** Confirmar que el prólogo avanza, acepta entrada y guarda; el frontend sigue sin descargarse y `SpawnPlayerAtContinue` no se ha observado.

## Estado de la consola en .584

- Paquete `Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y` construido el 1 de enero de 2027 (instantánea MSIX sha256 `e88a173d1dd5f0356512e0bbb57eefe820c51f5ffc91cbca7c44d51703052f57`, 156.277.859 B); `deploy584` corría reintentos (`c584i`/`c584o`/`c584p`/`c584q`, el más reciente con `sm51.lh4g.cfg` tras un reinicio real) al tomar la instantánea.
- `sm51.cfg` del release (`sm51.aggr3.cfg`, md5 `5031ca7cc23b221fad95f3740a135ffc`, 1.441 B): `defer_place=3`, `patch 2c495b8 0000002000000000` (`pool8`, 512 MiB / 8 chunks), ram2 + ring128, `lazy_pso=1`, `scache_x=64`, DXIL nativo, `zswap=2` códec rápido (`zswap_level=1`, `zswap_codec=2`, `zswap_pool_mb=1024`, `zswap_high_mb=3900`, `zswap_sweep_s=8`, `zswap_window_ms=1000`, `zswap_suspend=1`, `zswap_cool_sweeps=3`).
- `screeninfo.cfg` `rs0125low` (`screeninfo.rs0125low.cfg`, md5 `50065ee544b76f446cd397379395ff97`, 1.835 B): `RenderScale=0.125` con sombras/refracción/LOD 0.
- `D:\DevelopmentFiles\scache2` contiene el almacén con capacidad de 1 GiB.
- Los resultados medidos en `.584` son de `c584h_2` (`deploy584/evidence`): fotograma del prólogo dibujado a t≈195 s (`docs/shot-584-prologue.png`); murió a t≈197 s en la aserción `Single Frame Upload`. Corridas posteriores chocaron con `LoadingHeap::Alloc()` como siguiente muro. Reintentos en curso; ninguna corrida conocida avanza más allá del primer fotograma.
- Incidente de consola: reinstalar la misma versión de paquete vía WDP desinstala y borra LocalState (perfil + save); el perfil se reconstruyó con Partida Nueva y volvió `CONTINUE/Prólogo`. Usar siempre una versión nueva de build.

## Véase también

- [Guía de instalación](../INSTALL.es.md) · [Arquitectura](architecture.es.md) · [README principal](../README.es.md) · [English](why-no-prologue.md)
