# Capa de compatibilidad — instantánea de referencia curada

Subconjunto de código propio de la capa de compatibilidad de TLOU-OneS, capturado en la build .584 (1 de enero de 2027). Acompaña y explica [`docs/architecture.es.md`](../docs/architecture.es.md).

Esta es una **instantánea de referencia, no un árbol compilable por sí solo**. Incluye solo archivos escritos para este proyecto; el resto del host, la implementación del puente del invitado, los scripts de build, bibliotecas embebidas, binarios, configuración, logs, el catálogo de shaders y todos los datos del juego quedan excluidos a propósito. El paquete de consola y los archivos de configuración que necesita se publican en el GitHub Release [v0.2.54.584](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.584) (véase [INSTALL.es.md](../INSTALL.es.md)), no en este árbol.

## Contenido

| Ruta | Rol |
| --- | --- |
| `host/d3d12_trace.h` | Workers de PSO (pila de 16 MiB) con liberación tras 45 s inactivos (`.555`), timeouts, contención SEH, abort al catálogo, ganchos de lazy bind, volcados de hilos y diagnósticos; `CommWrapHook` / `g_comm_wrap_hook` (`.560`–`.570`) envuelve recursos comprometidos en `CommResource` y los desenvuelve en vistas y barreras |
| `host/ones_dxil_native.h` | Arranque DXIL nativo: parche de capacidades P1/P2 de `D3D12Core.dll`, carga/auto-mapeo de `scdxil.dll`, parche de importaciones de `SC_DLL`, blacklist y gate nativos |
| `host/ones_dxil.h` | Parseo de contenedores DXIL y helpers de shader model |
| `host/ones_native_wave.h` | Clasificación de wave/poison usada por la blacklist nativa |
| `host/ones_pipelines.h` | Creación de PSO, PSOs de reemplazo perezosos y registros `LazyPso` compactos (`.542`–`.543`), emparejamiento VS/PS, stubs, ruteo nativo vs catálogo |
| `host/ones_objects.h` | Envoltorios de objetos D3D12 y contabilidad de descriptores; envoltorio `CommResource` (`ID3D12Resource2`) con seguimiento por recurso, `comm_swap_dummy`, `comm_touch`, `res_unwrap`, marca y conteo de binds en `LazyPso`, `pso_census`, `pso_free_cold` (`.560`–`.570`) |
| `host/ones_heap.h` | Contabilidad de heaps/upload, `defer_place`, arreglos de colocación y retención; slabs `CommSlab`/`CommHist` (4 MiB) y alineación de 4 KiB para recursos comprometidos pequeños en `defer_place=3` (`.564`–`.570`) |
| `host/ones_scache.h` | Shim de la caché de compilación del driver (`scache.dll`): almacén de 1 GiB en `D:`, serialización de volcados con `std::shared_mutex g_sc_rw` (`.553`) |
| `host/ones_zswap.h` | Pagefile en espacio de usuario H7 para las arenas CPU del invitado (`.571`–`.584`): bloques de 64 KiB, worker dedicado, miniz a nivel extremo o LZ4 inline (`zswap_codec`), armado `PAGE_READONLY` + VEH hot/restore, `MEM_DECOMMIT` de bloques en cero, compresión en una tabla fija de blobs + pool `VirtualAllocFromApp`, restauración bajo demanda, hook de rango para buffers que van al kernel; `.582` agrega CRC por slot (`corrupt=`), `zswap_skip_base` y `zswap_cool_sweeps`; `.584` agrega `zswap_suspend` (suspensión por hilo vía `ntdll!NtGetNextThread` + `SuspendThread`/`ResumeThread` alrededor de commit+copia); `zswap_tick()` corrido desde el watchdog del host |
| `host/ones_memmap.h` | Cubetas de VirtualQuery y top-48 regiones para `GET /api/one-s-mem`; desglose `Small` (`<4 MiB`) por clase × tipo × protect con `cage_kb` |
| `host/ones_drop.h` | Liberación de registros huérfanos para `POST /api/one-s-drop-menu` (`.554`–`.555`); superficie del endpoint `audit_drop_gpu` (`.566`–`.569`), watchdog `audit_drop_gpu_auto`, helpers JSON de auditoría PSO/comm |
| `host/ones_psocache.h` | Ruta de caché de blobs PSO (apagada en la consola: `psocache=0`) |
| `host/ones_catalog.cpp`, `host/ones_catalog.h` | Búsqueda en `catalog.bin` mapeado en memoria (archivo de catálogo no incluido) |
| `host/ones_stub.h` | Stubs SM 5.1 no-op con firmas VS/PS emparejadas |
| `host/ones_compute.h`, `host/ones_staging.h`, `host/ones_transfer.h`, `host/ones_index.h`, `host/ones_minimum.h` | Helpers de cómputo/staging, índice de tags y fallbacks mínimos |
| `trt/ones_gpu.h` | Accesores del presupuesto GPU del invitado (superficie de parches `ram2`/`ring128`); `GpuStats` esquema 7 con campos `audit_*` aditivos (`pso_live`, `comm_live`, …) |
| `trt/bridge_d3d12.h` | Cabecera de frontera entre el puente D3D12 del invitado y la capa `ones_*` |
| `guest/d3d12.def` | Archivo de definición de exports D3D12 del lado del invitado |
| `scripts/psarc_oodle.py` | Lector PSARC propio (lista/extrae entradas usando el runtime Oodle de la copia local vía Wine; no incluye datos del juego ni binario de Oodle) |

## Qué queda excluido y por qué

- **Archivos y assets del juego** (ejecutables, paks, texturas, audio, contenido PSARC) — con derechos de autor; no redistribuibles. El script PSARC no contiene claves ni datos.
- **Shaders extraídos o traducidos** (`*.dxil`, `*.dxbc`) y el catálogo de shaders (`catalog.bin`, `cohort.inc`, `catalog.h` generado) — derivados de shaders del juego o indexados a ellos; no redistribuibles.
- **Binarios del driver** (`D3D12Core.bin`, `umd12ddi.bin`, `scdxil.dll`, `newbe.dll`, `oo2core_9_win64.dll`) — binarios propietarios.
- **Paquete de consola y herramientas de deploy** (`*.msix`, scripts `deploy*`, `run*.py`, `pack*.sh`, `localbackup/*.cfg`, `settings.ini`) — no se confirman en este árbol porque contienen rutas del operador y material específico de la consola; el `.msix`, el certificado y los archivos de configuración de la build .584 se publican como assets del GitHub Release [v0.2.54.584](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.584), con pasos de instalación en [INSTALL.es.md](../INSTALL.es.md).
- **Logs, capturas y paquetes** (`*.log`, `*.png` fuera de `docs/`, `*.zip`, `*.jsonl`) — pueden contener rutas privadas, tags o datos de consola; excluidos.
- **Código de terceros embebido** (miniz, stb_image, dr_mp3, stb_vorbis, qrcodegen, shaders FSR, Wine/vkd3d, D3DCompiler, dxil-spirv, SPIRV-Cross, archivos derivados de DesktopMode_uwp) — conserva su propia licencia; véase [CREDITS.es.md](../CREDITS.es.md).
- **Resto del host** (`main.cpp`, swapchain, launcher, dashboard, shims de Steam, árbol completo de `src/trt`) — no forma parte del subconjunto específico de TLOU; la instantánea solo ilustra la capa descrita en los documentos de arquitectura.

## Estado en .584

Verificado: escaneo del código sin IPs privadas, credenciales, e-mails ni rutas `/home/`; `ones_zswap.h` es la única cabecera propia que cambió desde la instantánea .581 (el resto del subconjunto es idéntico byte a byte; la instantánea .581 ya sólo difería de .570 en `ones_zswap.h`). H7 zswap (`.571`–`.573`): el censo dio ~92–95 % de las páginas muestreadas de las arenas del invitado frías, ~19 % en cero, las no nulas comprimen a ~30–40 % → ~45 % de las arenas materializadas recuperable (~600–680 MiB). Sweep rápido `.574`–`.581`: bloques de 64 KiB, hilo dedicado, códec LZ4 (`zswap_codec=2`), pool 1024; 947–1.127 MiB fríos en 29–43 s (ratio LZ4 0,37–0,41, pool 333–442 MiB, 735–888 MiB netos por sweep, `guest_commit` 199–459 MiB frente a la base 1.930). `.582` agrega CRC por slot (`corrupt=`) y `zswap_skip_base`/`zswap_cool_sweeps`: `c582a` mantuvo `corrupt=0` hasta seq8 (`rst_comp=6872`, `lost=0`, `fail=0`), demostrando que el códec/tabla son byte-exactos y apuntando a una carrera de memoria en el restore; `cool=255` no la eliminó. `.583` con `NtSuspendProcess` colgó el proceso y se descartó. `.584` con suspensión por hilo (`zswap_suspend=1`: `ntdll!NtGetNextThread` + `SuspendThread`/`ResumeThread` alrededor de commit+copia del restore) dio `corrupt=0`, `lost=0`, `fail=0`, `susp_fail=0` y 0 corridas con poison en >12 corridas; completa la fase de PSOs (`pso_live` ~9.532–9.548) y llega a la ola de recursos (`cmb` ~1.041, `dcm` 1.346–1.435, `def` 284, `priv` 4,6–5,1k). `c584h_2` con `sm51.aggr3.cfg` **dibujó el fotograma del prólogo** (`docs/shot-584-prologue.png`: seq1 `comp_in=998M comp_out=362M` en 34,7 s, cero 126M; seq16 `susp_ok=17006 susp_fail=0 corrupt=0 lost=0 fail=0`; a t=195 `priv` 5.106, `used` 4.873, `pso_live` 9.547, `dcm` 1.346, `cmb` 1.041, `def` 284, `Buffer` 489/512) y murió ~2 s después (t≈197) en la aserción conocida e intermitente `Single Frame Upload` (`dynamic-buffer.cpp:50`, `Allocation failed: 5505280 bytes 256 aligned`, `FATAL VEH 0x80000003` en `tlou-i-l.exe+0x3b4189`). Los reintentos seguían en curso al publicar; el juego no es jugable. Corridas posteriores `.584h_3`/`.584j` chocaron con el tope lógico del invitado `LoadingHeap::Alloc() - Out of main level heap memory!` (fila 19 del presupuesto `LOADING_HEAP` 2.032 MiB en RVA `0x2c481f8`; +1.024 MiB extiende la carga a t=229 s). Mediciones: [`docs/why-no-prologue.es.md`](../docs/why-no-prologue.es.md).

Pendiente: pasar de forma fiable la aserción `Single Frame Upload` y confirmar que la carga avanza más allá del primer fotograma; el tope lógico de `LoadingHeap` (fila 19 + `APP_CPU_LP` `0x2c47fb8` + constante de plataforma `0x3b23ad`); una escena jugable estable con entrada y guardado; y confirmar que la caché tibia conserva las entradas nuevas del prólogo.

## Licencia

El código propio aquí está cubierto por la [LICENSE](../LICENSE) del repositorio. Los componentes de terceros conservan sus propias licencias; véase [CREDITS.es.md](../CREDITS.es.md).
