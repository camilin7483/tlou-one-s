# Por qué el prólogo no arranca (builds .530 → .555)

La build .555 alcanza el menú principal con el fondo nativo renderizado e inicia la carga del prólogo durante ~13 minutos, y después muere en el techo de commit de 5.120 MiB de la UWP. El personaje nunca aparece en pantalla. Esta página reúne las mediciones detrás de esa conclusión: dónde se va la memoria, qué hace el motor al pulsar CONTINUE y cada palanca que se probó.

## Respuesta corta

- El host UWP en una Xbox One S en modo desarrollador tiene un límite duro de commit de **5.120 MiB** (`AppMemoryUsageLimit`; `GlobalMemoryStatusEx` informa `totalPageFile = 5120 MB`, y las vistas de archivo escribibles también cuentan contra ese límite).
- Al entrar en Story → CONTINUE el motor asigna render targets, pools de texturas y PSOs hasta chocar con el límite. Al fallar, `priv` está en 5.101–5.105 MiB.
- En ese momento el motor todavía tiene **540–796 MiB lógicos en pools diferidos sin materializar**, y lo que falta medido son **~540–800 MiB más** de los que caben. Liberar unos cientos de MiB sólo retrasa el OOM.
- Los dos bloques grandes del invitado (arenas del invitado ~1,55 GiB, heaps GPU + recursos placed ~1,9 GiB) y el bloque fijo del host/PE/heap (~0,74 GiB) son datos vivos, no caché. El frontend (`Menu2::RootGame` y `preload-list-main-menu`) nunca lo descarga el motor, y la precarga del prólogo se dispara desde el propio menú principal.

## Dónde se va la memoria al OOM

Medido con `GET /api/one-s-mem` + `one-diag` en .553–.555 (valores en MiB; `commit_private` 5.060–5.032, `one-diag priv` 5.104–5.105).

| bloque | menú .553 | carga, cerca del OOM | notas |
|---|---:|---:|---|
| arenas del invitado (suma de 7) | 1.349 | 1.497–1.573 | APP_CPU_LP 671–740, CPU_MEM 524–525, LOADING_HEAP 300–305, APP_FLEX 2, PSO_PRE_LOADING 222→0 |
| chunks del invitado dentro del cage, fuera de arenas | 28 | 382–405 | 46 regiones de 4–18 MiB (stacks de hilos / chunks de jobs); el reporte los cuenta en `host_other` |
| heaps GPU materializados (ledger `gpu`) | 618 | 618 | tras ram2 + ring128 (eran 1.720 en .541) |
| recursos placed (`prot404` − 618) | 556 | 1.146–1.428 | texturas/render targets creados con `CreateCommittedResource2` |
| `prot4` fijo del host (imagen PE, stacks, DLLs/heaps) | 682 | 682 | incluye 17 stacks de 16 MiB de `TrtBigStackRunner` antes de .555; 8–10 después |
| `prot20` del host (RX) | 56 | 56 | constante desde stage 5 |
| resto chico (host+cage <4 MiB, no listado) | ~342 | ~650 | residuo tras los bloques anteriores |
| **total `commit_private`** | **~3.631** | **5.032–5.060** | límite 5.120 |
| pools diferidos aún lógicos (sin materializar) | 1.342 | 796 | 540 con RenderScale 0.125 + ajustes bajos; cada pool de 256 MiB se materializa cuando el motor empieza a llenarlo |

`mapped` (vistas de archivo: `catalog.bin` ~386 MiB + vistas del invitado) está en 441 MiB y queda fuera de `commit_private`.

Al fallar, las últimas asignaciones son lotes de recursos placed / PSOs: `CreatePlacedResource`, `CreateCommittedResource2` o `CreateComputePipelineState` devuelven `0x8007000e`, el dispositivo se pierde con `887a0020` y el host suele caer con `0xc00000fd` en un worker o el invitado con `0xc0000005`. El síntoma exacto varía según la corrida (`.553` `HALT CreatePlacedResource`, `.554` igual, `.555` fault de página en `LOADING_HEAP`, P1 `HALT Device removed` tras `pso create slow` de ~13 s); el techo es siempre el mismo.

## Qué hace el motor al pulsar CONTINUE

Instrumentado con hooks log-only en una cave en .555 (`TaskManagerMainMenu::EndTask` RVA `0x12dc248`, `LoadRegistry::RemoveWantLoad` `0x2307d10`, `LevelMgr::UnloadLevel` `0x22d24e0`, `TaskManager::SpawnPlayerAtContinue` `0x1cbfc58`):

- En el mismo fotograma en que se pulsa SELECT sobre CONTINUE: `EndTask` ×1 → `RemoveWantLoad` ×2 (`menu`, `menu-scene`) → `UnloadLevel` ×26 → `ReleaseLoadedVramPages`. El motor **ya desmonta los title levels del menú**; forzarlo otra vez es redundante.
- `SpawnPlayerAtContinue` se llamó **0 veces** antes del OOM (corre cuando aparece el actor del jugador sobre un nivel ya cargado).
- La memoria no baja en la transición: `priv` 3.140 (STORY) → 3.223 → 3.391 (spinner) → 3.533 (t=5 s). Con el parche P1 de precarga, `PSO_PRE_LOADING` ya está en 0 en el menú, así que no queda nada grande que soltar.
- Lo que sigue vivo durante toda la carga es el proceso de UI del frontend `Menu2::RootGame` y los paquetes precargados por `PreloadPackageList("preload-list-main-menu")` (~480–556 MiB de placed + UI según el desglose forense). El único paso de UI de `EndTask` sobre `Menu2::RootGame` es un `ret`; `PackageMgr::ClearPackage` es de páginas de login. No hay cierre/destructor expuesto para llamar a mitad de carga, y el spinner de carga lo dibuja ese frontend.

## Palancas probadas

| palanca | efecto | veredicto |
|---|---|---|
| presupuesto GPU del invitado `ram2` (upload ring 990→256, texture staging 256→64, readback 64→16 MiB) | −974 MiB en ledger `gpu`, −1.044 MiB de `commit_private` en el menú; la carga igual llega al techo | sirve, se mantiene |
| `ring128` (upload ring 256→128) | −128 MiB (`gpu` 746→618); único recorte GPU seguro extra | sirve, se mantiene |
| `staging` 64→32/48, `deformer` 162→48, `ring64`, `readback8`, `defer_place=2` | el boot se cuelga o aserta (`Single Frame Upload`, `DeformerBufferAllocatorWin::Initialize`) | descartados |
| lazy native PSO (`.542`) | "Building Shaders" (~100k PSOs; ~19 h serializadas en nativo) se completa en ~6,5 min como placeholders compilados en el primer bind; ~16 PSOs cuyo blob ya estaba liberado caen a stub (bandas horizontales en el fondo del menú) | sirve, se mantiene |
| reap de `TrtBigStackRunner` (`.555`) | 17→8 stacks de 16 MiB: −224 MiB de ociosos liberados; la carga pasa de ~3 min a ~13 min | sirve, se mantiene |
| `POST /api/one-s-drop-menu` (`.554`–`.555`) | libera ~0,2 MiB de registros huérfanos de PSO, recibos, refs de dedupe y tags; más un reap de stacks | sólo higiene |
| P1 `preload-nop`: NOP a las dos llamadas `PreloadPackageList("preload-list-prologue")` (RVA `0x12dc8f0`, `0x12dcb8b`) | menú −415 MiB (`priv` 3.535→3.120; `PSO_PRE_LOADING` 274→0; 99.249→64.819 PSOs), la carga arranca −285 MiB más abajo, pero el motor vuelve a llenar hasta el mismo techo; sobrevive 27,3 min en vez de 13 min, mismo OOM | no alcanza |
| sonda P2: forzar `EndTask` desde `SpawnPlayerAtContinue` | la función nunca se llama antes del OOM; el motor ya llama `EndTask` | inerte |
| presupuesto `TEXTURE` 3.580→800 MiB (también 3.068 / 1.200) | boot/menú OK con las sumas coherentes, pero el motor no usa la fila como tope de colocaciones: misma rampa, mismo techo, `def` 796 al OOM | descartado |
| `PSO_CACHE` 384→64 MiB | assert de boot a los ~34 s (`PSO Cache`) | descartado |
| `deferred_vmem_threshold_mb=1` | assert de boot en `Single Frame Upload`; mantener 16 | descartado |
| `file_arena` (placeholder + `MapViewOfFile3FromApp`) | falla `err=1455 ERROR_COMMITMENT_LIMIT`; las vistas escribibles cuentan contra el commit en esta consola | descartado |
| `scache` 1 GiB (`scache_x=64`, warm conservado, 14.080 aciertos / 0 fallos) | quita el tope de 512 MiB del almacén para que persistan las compilaciones nuevas del prólogo; no cambia el techo de memoria | sirve, se mantiene |
| A/B de `screeninfo.cfg` — `TextureStreaming=1` | menú +247 MiB, muere antes a t≈155 s | peor |
| A/B de `screeninfo.cfg` — `RenderScale=0.25` | menú −172 MiB de `priv`, −154 MiB de placed; muere a t≈485 s | no alcanza |
| A/B de `screeninfo.cfg` — `RenderScale=0.125` + sombras/refracción/LOD 0 | menú `priv` 2.985, placed 385; materializa una ola de pools más (`def` 796→540), sobrevive ~813 s (3,6×), muere en el mismo techo con `def=540` aún sin materializar | no alcanza |

## Qué haría falta para cargar el prólogo

La brecha es un **tope duro o un unload**, no afinación:

1. Liberar o capar **~540–800 MiB** dentro del invitado/motor antes de llegar a 5.120 MiB: un límite duro real al streaming de texturas/render targets, descargar el frontend `Menu2::RootGame` y los paquetes de `preload-list-main-menu` al pulsar CONTINUE (requiere trabajo del lado del motor; no existe una API segura), o las filas restantes de presupuesto host/invitado (`DEFORMER_BUFFER` 162→128 es −34 MiB, `GPU_READBACK_RING` 16→8 es −8 MiB — ambas menores).
2. Las arenas del invitado `LOADING_HEAP`/`APP_CPU_LP`/`CPU_MEM` (~1,55 GiB al OOM) y los 382–405 MiB de chunks del invitado fuera de arenas son working set vivo; sólo `LOADING_HEAP` creció 86→305 MiB y `APP_CPU_LP` 523→740 MiB a lo largo de la carga.
3. Nada en la ruta de shaders bloquea la carga: el catálogo SM 5.1 cubre 0 de los 25.981 shaders de cómputo únicos del nivel, pero eso ya no importa porque la ruta nativa compila los shaders del prólogo bajo demanda (lazy PSO + scache).

## Estado de la consola en .555

- Paquete `Cam.TiramisuSaveTest_0.2.54.555_x64__zr4gwe8bkbg0y`, cfg estable `sm51.cfg` (`md5 209fd23de28c5ef805d16af196aa7e1e`: ram2 + ring128 + `lazy_pso=1` + `scache_x=64` + DXIL nativo, sin P1).
- `screeninfo.cfg` restaurado al original (`RenderScale=0.5`, todas las calidades 0; md5 `52c8dc9d31495b4f01d6a86c379d022c`).
- `settings.ini` con `deferred_vmem_threshold_mb=16`.
- `D:\DevelopmentFiles\scache2` contiene el almacén con capacidad de 1 GiB (~550 MB usados, entradas warm del menú conservadas).
- Las builds .556–.558 fueron experimentos sólo de cfg (P1, sonda P2, presupuesto de texturas, A/B de screeninfo); no se construyó un paquete más nuevo.

## Véase también

- [Guía de instalación](../INSTALL.es.md) · [Arquitectura](architecture.es.md) · [README principal](../README.es.md) · [English](why-no-prologue.md)
