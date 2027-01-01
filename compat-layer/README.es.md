# Capa de compatibilidad — instantánea de referencia curada

Subconjunto de código propio de la capa de compatibilidad de TLOU-OneS, capturado en la build .581 (1 de enero de 2027). Acompaña y explica [`docs/architecture.es.md`](../docs/architecture.es.md).

Esta es una **instantánea de referencia, no un árbol compilable por sí solo**. Incluye solo archivos escritos para este proyecto; el resto del host, la implementación del puente del invitado, los scripts de build, bibliotecas embebidas, binarios, configuración, logs, el catálogo de shaders y todos los datos del juego quedan excluidos a propósito. El paquete de consola y los archivos de configuración que necesita se publican en el GitHub Release [v0.2.54.581](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.581) (véase [INSTALL.es.md](../INSTALL.es.md)), no en este árbol.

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
| `host/ones_zswap.h` | Pagefile en espacio de usuario H7 para las arenas CPU del invitado (`.571`–`.581`): armado `PAGE_READONLY` + VEH hot/restore, `MEM_DECOMMIT` de páginas en cero, compresión miniz en una tabla fija de blobs + pool `VirtualAllocFromApp`, restauración bajo demanda, hook de rango para buffers que van al kernel; `zswap_tick()` corrido desde el watchdog del host |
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
- **Paquete de consola y herramientas de deploy** (`*.msix`, scripts `deploy*`, `run*.py`, `pack*.sh`, `localbackup/*.cfg`, `settings.ini`) — no se confirman en este árbol porque contienen rutas del operador y material específico de la consola; el `.msix`, el certificado y los archivos de configuración de la build .581 se publican como assets del GitHub Release [v0.2.54.581](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.581), con pasos de instalación en [INSTALL.es.md](../INSTALL.es.md).
- **Logs, capturas y paquetes** (`*.log`, `*.png` fuera de `docs/`, `*.zip`, `*.jsonl`) — pueden contener rutas privadas, tags o datos de consola; excluidos.
- **Código de terceros embebido** (miniz, stb_image, dr_mp3, stb_vorbis, qrcodegen, shaders FSR, Wine/vkd3d, D3DCompiler, dxil-spirv, SPIRV-Cross, archivos derivados de DesktopMode_uwp) — conserva su propia licencia; véase [CREDITS.es.md](../CREDITS.es.md).
- **Resto del host** (`main.cpp`, swapchain, launcher, dashboard, shims de Steam, árbol completo de `src/trt`) — no forma parte del subconjunto específico de TLOU; la instantánea solo ilustra la capa descrita en los documentos de arquitectura.

## Estado en .581

Verificado: escaneo del código sin IPs privadas, credenciales, e-mails ni rutas `/home/`; `ones_zswap.h` es la única cabecera propia nueva desde .570 (el resto del subconjunto es idéntico byte a byte a la instantánea .570). H7 zswap (`.571`–`.573`): el censo dio ~92–95 % de las páginas muestreadas de las arenas del invitado frías, ~19 % en cero, las no nulas comprimen a ~30–40 % → ~45 % de las arenas materializadas recuperable (~600–680 MiB). El activo `c573b` (`zswap=2`, `defer_place=3`, `pool8`, `rs0125low`) liberó **638 MiB netos** en el sweep 1 (155 MiB en cero + 719→232 MiB comprimidos), `guest_commit` 1.930 → 646 MiB, `priv` pico 4.859 (frente a 5.070 + OOM en .570), la carga pasó la ola y siguió viva hasta t=400 s con `faults=0` y 1.731 restauraciones (0 pérdidas). No llegó a escena: `pso_live` clavado en 6.655 tras t≈154 y presents congelado hacia t≈240–400 sin fault; el sweep tardó 586 s (2,6 ms/página) y el pool de 256 MiB se llenó. Las builds .574–.581 optimizan el sweep con bloques de 64 KiB, un hilo dedicado y un pool mayor (en curso; sin reporte aún; la evidencia muestra ~40–50 s para 1.199 MiB, un flake conocido intermitente `Single Frame Upload` y un assert de corrupción en `.579` en investigación). Mediciones: [`docs/why-no-prologue.es.md`](../docs/why-no-prologue.es.md).

Pendiente: los resultados del sweep rápido (`.574`–`.581`), alcanzar la escena jugable (el stall de presents tras el sweep), arreglar el assert de corrupción de `.579` y la ruta de dispositivo perdido (`0x887a0001` invalid-call visto con auto-drop agresivo), y confirmar que la caché tibia conserva las entradas nuevas del prólogo.

## Licencia

El código propio aquí está cubierto por la [LICENSE](../LICENSE) del repositorio. Los componentes de terceros conservan sus propias licencias; véase [CREDITS.es.md](../CREDITS.es.md).
