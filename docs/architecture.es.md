# Arquitectura de la capa de compatibilidad (hasta la build .555)

Este documento describe la capa de compatibilidad propia que permite ejecutar la build de PC de The Last of Us Part I bajo el host Tiramisu UWP en una Xbox One S en modo desarrollador. Se corresponde con la instantánea de referencia curada en [`compat-layer/`](../compat-layer/README.es.md). La instantánea no es un árbol compilable por sí solo: omite el resto del host, código de terceros embebido, binarios, configuración, logs, el catálogo de shaders y todo archivo del juego.

## Mapa de componentes

```text
tlou-i-l.exe (invitado PE64)
    │  llamadas Win32 / D3D12 / WASAPI / Steam
    ▼
src/trt  ── puente del invitado y thunks de API (kernel32, ws2, winhttp, crypt32, shims de Steam, VFS)
    │  puente D3D12 (bridge_d3d12.*)
    ▼
host/src/host/ones_*  ── capa de compatibilidad D3D12 (compat-layer/ de este repo)
    ├── ones_objects.h        vidas de objetos y contabilidad de descriptores
    ├── ones_pipelines.h      creación de PSO, emparejamiento VS/PS, stubs, ruteo nativo vs catálogo
    ├── ones_heap.h           contabilidad de heaps/upload, colocación LOW, defer_place
    ├── ones_memmap.h         cubetas de VirtualQuery y top de regiones para el reporte de memoria
    ├── ones_drop.h           liberación de registros huérfanos tras POST /api/one-s-drop-menu
    ├── ones_stub.h           stubs SM 5.1 no-op de VS/PS/CS con firmas compatibles
    ├── ones_catalog.*        búsqueda en catálogo de shaders mapeado en memoria (no distribuido)
    ├── ones_dxil*.h          parseo de contenedores DXIL y arranque del back end nativo
    ├── ones_scache.h         shim de la caché de compilación del driver (scache.dll, almacén de 1 GiB en D:)
    ├── d3d12_trace.h         workers de PSO, liberación tras 45 s inactivos, watchdog, contención SEH, volcados de hilos, diagnósticos
    └── ones_compute.h, ones_staging.h, ones_psocache.h, ones_transfer.h, sondas
        trt/ones_gpu.h        accesores del presupuesto GPU del invitado (superficie de parches ram2 / ring128)
    │
    ├── D3D12Core.dll  ── default SM 5.1 parcheado a SM 6.6 (P1/P2)
    │      └── scdxil.dll / newbe  ── back end DXIL nativo (SM ≤ 6.5)
    └── catálogo SM 5.1 ── pares DXBC pre-traducidos (catalog.bin, no distribuido)
```

## Host y puente del invitado

- **Host UWP (`Cam.TiramisuSaveTest`)** — shell UWP derivado de Tiramisu. Carga la imagen invitada de Windows, ejecuta el sistema de archivos virtual offline para la instalación local del juego, aplica parches y perillas de `LocalState\sm51.cfg`, expone ajustes, entrada remota de teclado y telemetría, y mantiene el anillo de logs. Origen: [Tiramisu](https://github.com/xanstomper/Tiramisu).
- **Puente del invitado (`src/trt`)** — thunks Win32/NT y puente D3D12 dentro del proceso invitado. Traduce llamadas del invitado a servicios del host y reenvía la creación de objetos D3D12 a la capa `ones_*`. `bridge_d3d12.h` se incluye en la instantánea como frontera del puente.
- **Shims de Steam/usuario** — vtables pequeñas del host (por ejemplo `ISteamUserStats`) para que inicialice la integración Steam del juego. Un slot faltante en el índice 0 de la vtable de user-stats causaba una violación de acceso en `GetStatInt32` (corregido en .377).

## Capa de compatibilidad `ones_*`

- **Objetos y descriptores (`ones_objects.h`)** — conteo de referencias, envoltorios de objetos y contabilidad de descriptores/heaps entre las llamadas D3D12 del invitado y el host.
- **Pipelines (`ones_pipelines.h`)** — rutea cada shader a una de tres fuentes:
  1. **Catálogo** — un par DXBC SM 5.1 pre-traducido, indexado por tag/referencia. Catálogo primero es el valor por defecto desde .389.
  2. **DXIL nativo** — el DXIL SM 6 original compilado por el back end `scdxil`/`newbe` del driver de la consola cuando el dispositivo anuncia SM 6.6.
  3. **Stub** — shader no-op de firma compatible usado cuando falta un shader o se omite. Las etapas gráficas se emparejan: si falta VS o PS, ambas se reemplazan por stubs compatibles y se limpia el input layout, porque un stub solo emparejado con una etapa real falla el linkage con `0x80070057`. `mixed_models()` (.540–.541) rehace por completo en catálogo los pares mixtos catálogo+DXIL.
  - Un dedupe exacto en memoria de 64 entradas `OneSPsoDedupe` (.392) absorbe creates repetidos (~75k aciertos durante el run de "Building Shaders" de .400).
  - **PSOs nativos perezosos (`.542`–`.543`).** Un create de PSO de gráficos o cómputo devuelve de inmediato un PSO stub SM 5.1 de reemplazo; el PSO nativo real se compila en el primer bind (`SetPipelineState`/`Reset`/`ClearState`/`CreateCommandList`). "Building Shaders" (~100.000 PSOs, ~19 h serializadas en nativo) ahora termina en ~6,5 min. ~16 PSOs cuyo blob ya se había liberado quedan en el stub (`lazy bind skip (blob gone)`), visibles como bandas horizontales. `.543` reemplaza el registro pendiente de ~830 B por un `LazyPso` compacto (~64 B: render state internado, pool compartido de InputLayout): 1.607 registros, ~1 MB. Perillas `lazy_pso=1`, `lazy_pso_mb=256`.
  - `List::ResourceBarrier` (.399) filtra las barreras ALIASING que nombran recursos committed (`RB-ALIAS-DROP`, tope 8): los recursos placed conservan la barrera, pero `defer_place=1` respalda recursos placed con committed (`virtual_committed()`), y el validador de aliasing de D3D12Core rechaza barreras ALIASING sobre recursos committed con `0x80070057`, lo que se manifestaba como `LIST-CLOSE FAIL` y pérdida de dispositivo `887a0020` en el primer cuadro.
- **Stubs (`ones_stub.h`)** — stubs SM 5.1 con firmas de salida VS/PS emparejadas y un tag fijo de stub de cómputo.
- **Heap y memoria (`ones_heap.h`)** — contabiliza heaps committed, diferidos y de upload contra el límite UWP de 5.120 MiB. El ciclo .382–.385 agregó `defer_place` (modos 0/1/2): cuando un pool diferido recibe su primer placement chico, la capa crea un recurso committed del tamaño exacto del recurso y virtualiza el resto del pool en vez de materializar el heap completo. Hallazgos previos: un upload heap primario de 992 MiB quedaba retenido, la ruta de residencia diferida estaba inerte y el trim >4800 MiB era contraproducente; el OOM del invitado se manifiesta como device removal `0x887a0020`. `.544`–`.551` agregan las líneas `patch` del presupuesto GPU del invitado (`ram2`: ring de upload 990→256, staging de texturas 256→64, readback 64→16 MiB; `ring128`: ring de upload 256→128), que bajan el ledger `gpu` 1.720 → 746 → 618 MiB y −1.044 MiB de `commit_private` en el menú; los valores parcheados viven en el `sm51.cfg` del release y sus accesores en `trt/ones_gpu.h`. Descartados tras probar: staging 64→32/48 y deformer 162→48 (cuelgue/aserción al arrancar), `ring64`, `readback8`, `defer_place=2`, `TEXTURE` 800/3068/1200, `PSO_CACHE` 384→64, `deferred_vmem_threshold_mb=1`, `file_arena` (`err=1455`).
- **Catálogo (`ones_catalog.cpp`, `ones_index.h`)** — mapea en memoria `catalog.bin` (cabecera `TMCAT001`, versión 1), que guarda pares tag→DXBC. El catálogo **no** se distribuye en este repositorio. En .388 tiene 11.904 pares / 11.145 tags únicos (unos 405 MB): los 24 compute shaders restaurados del pool viejo, 38 shaders de píxel del menú, 1.951 salidas DXBC validadas en lote y un lote listo de 309 validadas. `3270aab2` sigue bloqueado (bucles anidados y wave ops), y tres compute shaders con resource arrays sin límite (`83bc6505`, `c6e19bb5`, `c0d241fa`) más el geometry shader `37ff0df8` no tienen soporte.
- **Caché de compilación del driver (`ones_scache.h`)** — hace shim de las importaciones de token/SID para `scache.dll` (las 9 exportaciones `ShaderCache_*` usadas por `umd12ddi.dll`), separa `SCacheTmp`/`SCacheS`, agranda el almacén (`scache_x=32` → 512 MiB; desde `.553` `scache_x=64` → 1 GiB: geometría 1→64 MiB/8.192 entradas, 64 KiB→4 MiB/1.024, 16 MiB→1 GiB), lo redirige a `D:\DevelopmentFiles\scache2` (sobrevive a reinstalaciones del paquete) y vuelca cada 8 `AddLocalValue`. Los aciertos tibios llegaron a 99,5% (96,9% frente a 8% en frío) y llevaron un arranque nativo al menú en 3,2–3,7 min en lugar de 67,2 min; el almacén de .541 se topaba en 512 MiB con `idx` atascado en 576 KB. `.553` agrega `std::shared_mutex g_sc_rw` para que las llamadas del proveedor no se crucen con el auto-flush cada 8 `AddLocal`, que había corrompido `SCacheS`; la corrida tibia de .553 conservó 14.080/14.081 aciertos sobre el almacén existente. Reemplaza a `psocache` como caché persistente.
- **Mapa de memoria (`ones_memmap.h`)** — cubetas de VirtualQuery y las top-48 regiones, servidas por `GET /api/one-s-mem`.
- **Endpoints del host y liberación de pilas (`.554`–`.555`)** — `GET /api/one-s-host` informa estadísticas del host y `POST /api/one-s-drop-menu` (`ones_drop.h`, swapchain) descarta registros huérfanos de PSO, recibos, refs de dedupe y tags (libera sólo ~0,2–0,3 MiB: 23–30 registros, 4 refs, 64 refs de dedupe, 7.817–9.252 tags). `TrtBigStackRunner` libera workers de PSO inactivos tras 45 s (`g_big_stack_reap_seq`), 17 → 8–10 pilas de 16 MiB (−224 MiB).
- **Trazado y sondas (`d3d12_trace.h`, `ones_compute.h`, `ones_staging.h`, `ones_transfer.h`)** — ciclo de vida de workers de PSO, trazado de shaders/modelo, diagnósticos del anillo de staging, `trt_thread_dump` (instantánea de todos los hilos vía `NtGetNextThread`, etiquetas de `SetThreadName`), disparadores de watchdog `main-cpu-stall`/`presents-stall`, `GET /api/one-s-dump`, `GET /api/one-s-mem`, `GET /api/one-s-host` y contadores de sondas.

## Watchdog de PSO, SEH y política de abort

La compilación DXIL nativa puede tardar de segundos a decenas de segundos y un shader malo puede crashear el compilador LLVM del driver (`newbe`). Por eso el host ejecuta cada create de PSO en un worker dedicado (`TrtBigStackRunner`, hilo reutilizado de 16 MiB de pila por hilo invitado llamante; `.555` libera workers inactivos tras 45 s, 17 → 8–10 pilas) con timeout:

- timeout corto para stubs, 120 s tras el arreglo de .387 (antes 20 s, que mataba creates de stub válidos durante la contención);
- 300 s para creates nativos/de catálogo, modificable con `TRT_PSO_TIMEOUT_MS`; `.392` agrega además un timeout legacy de 180 s solo para shaders >64 KiB;
- SEH captura `ACCESS_VIOLATION`, `ILLEGAL_INSTRUCTION`, `DATATYPE_MISALIGNMENT` e `IN_PAGE_ERROR` en el worker y devuelve `E_FAIL` en vez de terminar el proceso;
- un timeout o fallo marca `native_abort`: el PSO que lo disparó cae al catálogo, el resto del arranque rutea todos los shaders al catálogo y el tag fallido se persiste en `LocalState\native_blacklist.txt`. Desde .540–.541 `timeout` ya no se persiste como duro y las entradas `timeout` viejas se ignoran.

`native_parallel` (4 por defecto desde .392; 2 en .389) limita cuántas compilaciones SM > 5.1 pueden entrar a `newbe` a la vez; no ayuda con el rendimiento nativo porque el lock del driver serializa `newbe`. Los creates de catálogo SM 5.1 y de stubs no toman el gate.

**Arreglado en .389–.392.** `on_big_stack` tenía una condición `abandoned>=16` que rechazaba todo create posterior —incluidos catálogo y stubs— con `DXGI_ERROR_UNSUPPORTED` (`0x887a0004`) en 0 ms. Tras el SEH en `f20df5fc`/`0e6cc934`, ocho creates nativos en vuelo vencieron dos veces (300 s cada tanda) hasta `abandoned=16`; el run registró entonces 1.465 pares `gfx begin`/`gfx done` fallidos y 1.658 HALTs absorbidos hasta que el invitado bindeó un PSO nulo y `D3D12Core.dll+0x238f54` crasheó leyendo `0xCC`. Se corrigió el chequeo de abandonados, el abort devuelve de inmediato, el par del SEH está en blacklist dura y las entradas guardadas `fail`/`timeout` son preferencias suaves. El trabajo .389–.392 solo de diagnóstico (guard de consultas `query_allowed`/`ts_mask=0`, `check_raw_error` `RAW-LIST-ERR`) mostró que los primeros fallos con catálogo primero eran errores comunes de llamadas D3D12, no un desbalance de consultas.

## Ruta DXIL nativa / SM 6

El runtime D3D12 de la consola informa SM 5.1 por defecto pero incluye `scdxil.dll` (compilador DXIL que acepta hasta SM 6.5) y el componente `newbe` del driver. La ruta nativa (`ones_dxil_native.h`, `ones_native_wave.h`, `ones_dxil.h`):

1. Parchea capacidades de `D3D12Core.dll`:
   - **P1** sube el shader model por defecto `0x51 → 0x66`;
   - **P2** acota el techo reportado `0x60085 → 0x60065`.
   Solo P2 sube el shader model reportado del dispositivo (`[device+0x224]`); P1 solo deja SM 5.1 y los creates SM 6 nativos fallan de inmediato (`CS create ms=0 hr=80004005`).
2. Levanta `scdxil.dll` temprano con `LoadLibrary` o auto-mapeo y parchea la tabla de importaciones de `SC_DLL` (`LoadLibraryW` / `GetProcAddress`) para que el runtime resuelva el nuevo back end.
3. Aplica el parche del escáner inverso de `DXBC` del UMD (`scan-step=1`): los contenedores DXBC del juego tienen offsets de chunk impares y el escáner original de 4 bytes se pasaba del puntero al chunk DXIL (`umd12ddi.dll` `0xC0000005`).
4. Rutea DXIL a `scdxil` hasta `native_max_sm=65` (el dispositivo `SM 6.6` de la consola igual rechaza DXIL SM > 6.5) y usa una blacklist fija para shaders con wave ops (`fdcbb54d`, `cddfc901`), casos veneno y tags de crash (`3963995e`; el par SEH de .388 `f20df5fc`, `0e6cc934`).

Perillas (`LocalState\sm51.cfg`): `dxil_native=0/1/2` (apagado / fallback / nativo primero), `dxil_cap`, `dxil_p1`, `dxil_p2`, `dxil_bed`, `dxil_scdll`, `native_max_sm`, `native_parallel`, `native_wave_blacklist`, `native_fallback`, `native_blacklist`, `native_blacklist_persist`, `defer_place`, `stub_missing`, `skip_cs_refs`, `skip_gfx_refs`, `psocache`, `psocache_mb`.

Límites conocidos:

- `psocache=1` sigue causando pérdida de dispositivo en `GetCachedBlob` para PSO nativos SM 6 (`0x887a0005` y luego `0x887a0020`) y permanece desactivado en `ones_psocache.h`; `ones_scache.h` es la caché de compilación del driver que funciona.
- Nativo primero es lento: en .388 los 64 `native gfx pso ok` registrados sumaron ≈630 s (mediana 1,47 s, máx. 55,1 s) y los logs del host muestran 4,5–4,7 núcleos ocupados mientras corren cuatro compilaciones `newbe`. Catálogo primero (.393–.398) midió 1,24 PSO/s (≈86 min para ~6.370 PSOs) nativo primero frente a ≥10,4 PSO/s en catálogo (etapa 5 en ~10–13 min), unas 8–10× más rápido.
- La ruta nativa de START choca con el techo de UWP: `CreatePlacedResource`/`CreateComputePipelineState 0x8007000e` en `priv` 5.085–5.097 de 5.120 MiB (.530), `887a0020` a los 6.759 s / `priv` 5.089 MiB (.541), y en `.555` el fallo de página del invitado en `LOADING_HEAP` (`0xc0000005` en `0x932fe00000`, `tlou-i-l.exe+0x257b184`) en `priv` 5.101–5.105 MiB tras ~13 min de carga. La tabla de presupuesto del exe invitado lleva un parche de 6 bytes (`id 0xd5` Static PSARC 9,25 → 32 MiB, `id 3` CPU Mem 1.092 → 1.792 MiB, constante kind=2 `0x31a200000` → `0x345e00000`) que eliminó la aserción del allocator `Static PSARC`; el desbordamiento de pila del host (`0xc00000fd`) en la ruta de dispositivo perdido sigue abierto. Tabla completa en [`why-no-prologue.es.md`](why-no-prologue.es.md): al OOM, arenas del invitado 1.497–1.573 MiB, chunks del invitado fuera de arenas 382–405, heaps GPU 618, recursos placed 1.146–1.428, `prot4` del host 682 y `prot20` 56, con 540–796 MiB de pools diferidos lógicos sin materializar — un déficit de ~540–800 MiB que el ajuste no cierra.

## Logs, telemetría y rendimiento

- `one-diag` emite JSON con uptime, etapa, MiB `used`/`peak`, `presents`, `fps100`, `faults`, estado de workers y contadores de I/O, más `main_done` y campos de CPU (.392); `one_diag_s` controla el período.
- Las líneas `one-local` trazan el ruteo de PSO (`native pick`, `native -> catalog ... reason=...`), eventos del worker (`pso worker SEH fault`, `native compile abort`) y resultados gráficos (`native gfx pso ok`, `gfx done hr=...`).
- `harvest=1` escribe blobs DXIL sin traducir en `LocalState\miss\<ref>.dxil`; `submit_trace=1` traza el trabajo GPU por envío; `shader_log`, `log_hot` y `quiet` ajustan la verbosidad.
- Instrumentación agregada en .389–.555: `trt_thread_dump` (instantánea de todos los hilos vía `NtGetNextThread`, etiquetas de `SetThreadName`), disparadores de watchdog `main-cpu-stall`/`presents-stall`, `GET /api/one-s-dump`, `GET /api/one-s-mem` y `GET /api/one-s-host`; `POST /api/one-s-drop-menu` libera registros huérfanos.
- En .388 el renderer mantuvo 46–58 fps durante la etapa 5 mientras compilaba shaders; en .555 el prólogo cargó a ~43–45 fps. El cuello de botella es la memoria, no la tasa de presentación; los PSOs perezosos quitaron la creación de pipelines como cuello del arranque.

## Estado de pruebas hasta .555

Verificado en la consola:

- configuración inicial LANGUAGE/GAME DATA/BRIGHTNESS/ADJUSTMENTS y la ruta al menú principal de .381;
- salida de audio confirmada funcionando (reemplaza la observación temprana de silencio digital);
- los 35 diccionarios de texturas y las 58.202 texturas parsean; no faltan assets en la instalación local (los fallos previos eran un bug del parser del manifiesto PSARC que descartaba el último nombre);
- la pantalla de carga del colgante de .388 se dibuja con su textura real a unos 52 fps bajo la ruta DXIL nativa;
- contención SEH de un fallo de `newbe` sin matar el proceso, y fallback al catálogo para el shader que lo disparó;
- catálogo primero de .399 llega al menú con 0 `LIST-CLOSE FAIL` y 0 `Device removed` en 1.472 s tras el arreglo de barreras ALIASING;
- "Building Shaders" de catálogo primero de .400 completa (99.485 PSOs: 73.492 gráficos + 25.993 cómputos; 25.991 `translated CS`, ~75k aciertos de dedupe; 12%/36% → desaparece) y luego llega a Story → New Game → Challenge → Moderate → START;
- arranque nativo de .520 con `ones_scache.h` llega al menú con el fondo nativo renderizado (`docs/shot-520-menu.png`): 67,2 min frío-ish frente a 3,2–3,7 min tibio (99,5% de aciertos);
- parche de 6 bytes al presupuesto del exe invitado de .530 elimina la aserción del allocator `Static PSARC` (5/5 antes del parche);
- `mixed_models()` de .540–.541 reduce los fallos `80070057` a 11 (frente a 73) sin SEH, timeouts, aborts ni HALT, cargando 110 min hasta ~4.950 PSOs / `priv` 5.089 MiB;
- los PSOs nativos perezosos de .542–.543 hacen que "Building Shaders" termine en ~6,5 min en lugar de ~19 h serializadas; `LazyPso` guarda 1.607 registros en ~1 MB;
- `ram2` + `ring128` de .544–.553 bajan el ledger `gpu` a 618 MiB (−1.044 MiB de `commit_private` en el menú); el scache de 1 GiB con serialización `g_sc_rw` conservó 14.080/14.081 aciertos tibios;
- `.554`–`.555`: `GET /api/one-s-host`, `POST /api/one-s-drop-menu` (~0,2–0,3 MiB liberados, sólo higiene) y la liberación de pilas tras 45 s (17 → 8–10 pilas, −224 MiB). `.555` llega al menú con el fondo renderizado (`docs/shot-555-menu.png`, `docs/shot-555-story.png`; esas capturas usan la cfg de prueba P1 preload-nop) y carga el prólogo ~13 min a ~43–45 fps antes del techo.

Pendiente de verificar:

- la escena jugable: `.555` se detiene en el mismo techo tras ~13 min de carga (fallo de página en `LOADING_HEAP`; con P1 preload-nop llega a ~27,3 min); el personaje no se ha visto ni movido en pantalla;
- cerrar el déficit de ~540–800 MiB bajo el techo UWP de 5.120 MiB (véase [`why-no-prologue.es.md`](why-no-prologue.es.md)) y arreglar el `0xc00000fd` del host en la ruta de dispositivo perdido;
- confirmar que el scache de 1 GiB conserva las entradas nuevas del prólogo entre arranques;
- el cuelgue `0x887a0006` del pool viejo/indirecto (START en .400, bucle del menú en .470);
- audio del menú, entrada con mando físico y guardado/carga; "Building Shaders" tampoco completa en modo nativo (1–4% / 7–17%), lo que ahora es no bloqueante por los PSOs perezosos.

## Véase también

- [Architecture in English](architecture.md)
- [Instantánea de la capa de compatibilidad](../compat-layer/README.es.md)
- [Créditos](../CREDITS.es.md)
- [README principal](../README.es.md)
