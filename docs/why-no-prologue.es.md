# Por qué el prólogo no arranca (builds .530 → .581)

La build .555 alcanzó el menú principal con el fondo nativo renderizado y cargó el prólogo durante ~13 minutos antes de morir en el techo de commit de 5.120 MiB de la UWP. Las builds .556–.570 auditaron dónde se iba esa memoria y recortaron la brecha hasta que la carga corrió 30+ minutos en el spinner y murió en la siguiente ola de recursos, ~50–100 MiB corta. **La build .573 (H7 zswap) rompió ese muro**: un pagefile en espacio de usuario sobre las arenas CPU del invitado liberó 638 MiB netos en un sweep, bajó `guest_commit` de 1.930 a 646 MiB, mantuvo `priv` en un pico de 4.859 MiB y llevó la carga más allá de la ola donde .570 moría a t≈96 s, viva a t=400 s con cero faults. El personaje todavía no aparece en pantalla: el sweep tardó 586 s y las presents se congelaron más tarde sin fault. Las builds .574–.581 optimizan el sweep (bloques de 64 KiB, hilo dedicado, pool más grande) y siguen en curso. Esta página reúne las mediciones: dónde se va la memoria, qué hace el motor al pulsar CONTINUE y cada palanca que se probó.

## Respuesta corta

- El host UWP en una Xbox One S en modo desarrollador tiene un límite duro de commit de **5.120 MiB** (`AppMemoryUsageLimit`; `GlobalMemoryStatusEx` informa `totalPageFile = 5120 MB`, y las vistas de archivo escribibles también cuentan contra ese límite).
- En .555 lo que faltaba medido eran **~540–800 MiB más** de los que caben, y liberar unos cientos de MiB sólo retrasaba el OOM.
- La auditoría de .563 mostró que el bloque grande recuperable no eran texturas ni PSOs: la colocación de recursos committed del host redondeaba cada recurso chico al heap grande (**385 MiB desperdiciados al final de la carga**, 71% de las asignaciones en el rango 64–256 KiB). El assert del pool `Buffer` del invitado (un parche ASTRA del host que limita `ALLOCATION_RENDER_BUFFER` a 192 MiB) era el siguiente muro.
- H3 de `.564` (`defer_place=3`: alineación de 4 KiB para recursos committed chicos + slabs `CommSlab` de 4 MiB) bajó el desperdicio de redondeo 385 → 68 MiB, liberando 412 MiB de `priv` en el menú y 275 MiB al final de la carga. `pool8` (`patch 2c495b8 0000002000000000`, 512 MiB / 8 chunks) elimina el assert de `Buffer`.
- Con el combo (`defer_place=3` + `pool8` + `rs0125low` + drops rodantes de GPU) la carga sobrevive ~30 min (hasta t≈1.813 s) en el spinner. Muere en la ola de recursos posterior a la fase de PSOs: 2× 8192² BC4 fmt 80 (42 MiB cada una) más ~300–400 recursos suben `dcm` 724→1.071 y `priv` 4.974→5.110 en 5–6 s (`HALT CreatePlacedResource 0x8007000e`). El motor es codicioso: cada MiB liberado se consume y vuelve al mismo techo.
- Los drops de GPU liberan contabilidad (1.326–1.497 recursos / 658–694 MiB por corrida) pero en la ventana de la ola no bajan `priv`: el espacio de slabs no vuelve hasta que el slab queda vacío y los grandes committed los retiene/reutiliza el driver. El auto-drop del watchdog de `.569` nunca alcanzó su objetivo, y una edad agresiva de 500 ms causó device removed `0x887a0001` al dropear recursos todavía en uso. Faltan ~50–100 MiB en el instante de la ola y ~100–300 MiB para terminarla.
- **H7 zswap (`.571`–`.573`) es la palanca que rompió el techo de 5.120 MiB**: un pagefile dentro del proceso para las arenas CPU del invitado (páginas READONLY + VEH; las páginas en cero se decommitean y las frías se comprimen con miniz en un pool y se decommitean; restauración bajo demanda). Censo: ~92–95 % frías, ~19 % en cero, ratio ~35 % → ~45 % de las arenas materializadas recuperable (~600–680 MiB). El sweep 1 de `c573b` activo liberó **638 MiB netos** (155 en cero + 719→232 comprimidos), `guest_commit` 1.930 → 646 MiB, `priv` pico **4.859**; la carga pasa la ola donde .570 moría a t≈96 s y sigue viva a t=400 s con `faults=0` y 1.731 restauraciones.
- **Lo que falta ahora**: hacer rápido el sweep (tardó 586 s, ~2,6 ms/página, y el pool de 256 MiB se llenó con 35k páginas `nopool`) y ver si la carga llega a la escena — tras t≈154 `pso_live` queda en 6.655 y las presents se congelan hacia t≈240–400 sin fault. Las builds .574–.581 están optimizando el sweep (bloques de 64 KiB, hilo dedicado, pool 1024) y siguen en curso; la escena todavía no se alcanza.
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

Valores de la auditoría de `.563` antes de H3 (menú → final de carga): desperdicio de redondeo de recursos committed 130 → 385 MiB (50% de las asignaciones); el bloque de recursos chicos `<4 MiB` 429 → 661–673 MiB (~99% `MEM_PRIVATE prot=4`, no GPU); censo de PSOs 1.750 → 7.206 vivos (catálogo/estáticos ~6.557, lazy ~650 registros/≈110 reales, así que la expulsión de lazy no es palanca). Un drop de GPU en el menú (2.195–2.238 recursos) devolvió −284/−289 MiB de `priv` de inmediato (−388 a los 20 s, `host_other`), pero dropear mientras el menú dibuja saca el dispositivo.

`mapped` (vistas de archivo: `catalog.bin` ~386 MiB + vistas del invitado) está en 441 MiB todo el tiempo y queda fuera de `commit_private`; la auditoría de .561 confirmó que `scache` retiene ~0 MiB de RAM (I/O de archivo, sin mapeos).

Al fallar, las últimas asignaciones son los recursos placed de la ola. El síntoma exacto varía según la corrida: `.555` fault de página de commit del invitado en `LOADING_HEAP` (`0xc0000005`), `c567d` assert de `Buffer` (`[F:56576 T:402653184]`), `c568b` `HALT CreatePlacedResource 0x8007000e` → fault del invitado `+0x1ee183c`, corridas tibias assert de `Single Frame Upload` (5.505.280 B, `dynamic-buffer.cpp:50`); `c569a` device removed `0x887a0001` invalid-call por el auto-drop agresivo. El techo es siempre el mismo.

## Qué hace el motor al pulsar CONTINUE

Instrumentado con hooks log-only en una cave en .555 (`TaskManagerMainMenu::EndTask` RVA `0x12dc248`, `LoadRegistry::RemoveWantLoad` `0x2307d10`, `LevelMgr::UnloadLevel` `0x22d24e0`, `TaskManager::SpawnPlayerAtContinue` `0x1cbfc58`):

- En el mismo fotograma en que se pulsa SELECT sobre CONTINUE: `EndTask` ×1 → `RemoveWantLoad` ×2 (`menu`, `menu-scene`) → `UnloadLevel` ×26 → `ReleaseLoadedVramPages`. El motor **ya desmonta los title levels del menú**; forzarlo otra vez es redundante.
- `SpawnPlayerAtContinue` se llamó **0 veces** antes del fallo (corre cuando aparece el actor del jugador sobre un nivel ya cargado); sigue sin observarse hasta .569.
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
| H7 `zswap`, pagefile en espacio de usuario (`.571`–`.573`, `zswap=2`) | censo ~92–95 % frío, ~19 % en cero → ~45 % de las arenas recuperable (~600–680 MiB); el sweep 1 activo de `c573b` libera 638 MiB netos (155 cero + 719→232 comprimidos), `guest_commit` 1.930→646 MiB, `priv` pico 4.859; la carga pasa la ola de .570 y vive hasta t=400 s, `faults=0`, 1.731 restauraciones; el sweep tarda 586 s y el pool de 256 MiB se llena (`nopool` 35k) | sirve, se mantiene (optimizar sweep) |
| `drop_gpu_auto_*` del watchdog (`.569`, 4800/4400/500/500) | 35 pasadas / 782 recursos / 390 MiB nunca llegaron al objetivo 4400; la edad agresiva de 500 ms causó device removed `0x887a0001` (dropeó recursos aún en uso); dropear recursos committed grandes no baja `priv` en la ventana de la ola | no alcanza |

## Qué haría falta para cargar el prólogo

El muro de commit ya no es el bloqueo en la marca de 5.120 MiB — H7 zswap libera 638 MiB netos y mantiene el proceso vivo con `priv` ≤ 4.859 MiB. Queda:

1. **Hacer rápido el sweep y terminarlo.** El sweep de `.573` tardó 586 s (miniz sobre páginas de 4 KiB, ~2,6 ms/página) y sólo completó 1 de los 24 sweeps programados; el pool de 256 MiB se llenó tras 719 MiB de entrada. Las builds .574–.581 pasan a bloques de 64 KiB, un hilo dedicado y un pool de 1.024 MiB (en evidencia, el sweep rápido midió ~40–50 s para 1.199 MiB). Esperar un reporte antes de dar resultados por buenos.
2. **Llegar a la escena.** Aun con memoria sana, `.573` nunca pasó del spinner: `pso_live` quedó en 6.655 tras t≈154 y las presents se congelaron hacia t≈240–400 sin ningún fault del invitado. Si es el flake conocido de presents o una interacción con zswap sigue abierto.
3. Más allá: un límite duro real al streaming de texturas/render targets o descargar el frontend `Menu2::RootGame` y los paquetes `preload-list-main-menu` al pulsar CONTINUE (requiere trabajo del lado del motor; no existe una API segura) ya no está en el camino crítico.

## Estado de la consola en .570

- Paquete `Cam.TiramisuSaveTest_0.2.54.581_x64__zr4gwe8bkbg0y` construido el 1 de enero de 2027 (instantánea MSIX sha256 `3743361c2235cd3fe573893312266fe326e9a370a22d5634fbc108d3c540ac45`, 156.274.817 B); deploy581 seguía en ejecución al tomar la instantánea.
- `sm51.cfg` del release (combo zswap recomendado): `defer_place=3`, `patch 2c495b8 0000002000000000` (`pool8`, 512 MiB / 8 chunks), ram2 + ring128, `lazy_pso=1`, `scache_x=64`, DXIL nativo, `zswap=2` códec rápido (`zswap_level=1`, `zswap_codec=2`, `zswap_pool_mb=1024`, `zswap_high_mb=3900`, `zswap_sweep_s=12`, `zswap_window_ms=4000`).
- `screeninfo.cfg` `rs0125low`: `RenderScale=0.125` con sombras/refracción/LOD 0.
- `D:\DevelopmentFiles\scache2` contiene el almacén con capacidad de 1 GiB.
- Los resultados medidos de zswap son de `.573` (`c573b`, `plan-zswap.md`): 638 MiB netos liberados, `priv` pico 4.859, viva a t=400 s, sin escena. La evidencia de `.574`–`.581` muestra el sweep rápido en ~40–50 s para 1.199 MiB e intermitentes `Single Frame Upload` / un assert de corrupción en `.579`; están en curso y no se atribuyen.
- Incidente de consola: reinstalar la misma versión de paquete vía WDP desinstala y borra LocalState (perfil + save); el perfil se reconstruyó con Partida Nueva y volvió `CONTINUE/Prólogo`. Usar siempre una versión nueva de build.

## Véase también

- [Guía de instalación](../INSTALL.es.md) · [Arquitectura](architecture.es.md) · [README principal](../README.es.md) · [English](why-no-prologue.md)
