# Capa de compatibilidad — instantánea de referencia curada

Subconjunto de código propio de la capa de compatibilidad de TLOU-OneS, capturado en la build .555 (31 de diciembre de 2026). Acompaña y explica [`docs/architecture.es.md`](../docs/architecture.es.md).

Esta es una **instantánea de referencia, no un árbol compilable por sí solo**. Incluye solo archivos escritos para este proyecto; el resto del host, la implementación del puente del invitado, los scripts de build, bibliotecas embebidas, binarios, configuración, logs, el catálogo de shaders y todos los datos del juego quedan excluidos a propósito. El paquete de consola y los archivos de configuración que necesita se publican en el GitHub Release [v0.2.54.555](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.555) (véase [INSTALL.es.md](../INSTALL.es.md)), no en este árbol.

## Contenido

| Ruta | Rol |
| --- | --- |
| `host/d3d12_trace.h` | Workers de PSO (pila de 16 MiB) con liberación tras 45 s inactivos (`.555`), timeouts, contención SEH, abort al catálogo, ganchos de lazy bind, volcados de hilos y diagnósticos |
| `host/ones_dxil_native.h` | Arranque DXIL nativo: parche de capacidades P1/P2 de `D3D12Core.dll`, carga/auto-mapeo de `scdxil.dll`, parche de importaciones de `SC_DLL`, blacklist y gate nativos |
| `host/ones_dxil.h` | Parseo de contenedores DXIL y helpers de shader model |
| `host/ones_native_wave.h` | Clasificación de wave/poison usada por la blacklist nativa |
| `host/ones_pipelines.h` | Creación de PSO, PSOs de reemplazo perezosos y registros `LazyPso` compactos (`.542`–`.543`), emparejamiento VS/PS, stubs, ruteo nativo vs catálogo |
| `host/ones_objects.h` | Envoltorios de objetos D3D12 y contabilidad de descriptores |
| `host/ones_heap.h` | Contabilidad de heaps/upload, `defer_place`, arreglos de colocación y retención |
| `host/ones_scache.h` | Shim de la caché de compilación del driver (`scache.dll`): almacén de 1 GiB en `D:`, serialización de volcados con `std::shared_mutex g_sc_rw` (`.553`) |
| `host/ones_memmap.h` | Cubetas de VirtualQuery y top-48 regiones para `GET /api/one-s-mem` |
| `host/ones_drop.h` | Liberación de registros huérfanos para `POST /api/one-s-drop-menu` (`.554`–`.555`) |
| `host/ones_psocache.h` | Ruta de caché de blobs PSO (apagada en la consola: `psocache=0`) |
| `host/ones_catalog.cpp`, `host/ones_catalog.h` | Búsqueda en `catalog.bin` mapeado en memoria (archivo de catálogo no incluido) |
| `host/ones_stub.h` | Stubs SM 5.1 no-op con firmas VS/PS emparejadas |
| `host/ones_compute.h`, `host/ones_staging.h`, `host/ones_transfer.h`, `host/ones_index.h`, `host/ones_minimum.h` | Helpers de cómputo/staging, índice de tags y fallbacks mínimos |
| `trt/ones_gpu.h` | Accesores del presupuesto GPU del invitado (superficie de parches `ram2`/`ring128`) |
| `trt/bridge_d3d12.h` | Cabecera de frontera entre el puente D3D12 del invitado y la capa `ones_*` |
| `guest/d3d12.def` | Archivo de definición de exports D3D12 del lado del invitado |
| `scripts/psarc_oodle.py` | Lector PSARC propio (lista/extrae entradas usando el runtime Oodle de la copia local vía Wine; no incluye datos del juego ni binario de Oodle) |

## Qué queda excluido y por qué

- **Archivos y assets del juego** (ejecutables, paks, texturas, audio, contenido PSARC) — con derechos de autor; no redistribuibles. El script PSARC no contiene claves ni datos.
- **Shaders extraídos o traducidos** (`*.dxil`, `*.dxbc`) y el catálogo de shaders (`catalog.bin`, `cohort.inc`, `catalog.h` generado) — derivados de shaders del juego o indexados a ellos; no redistribuibles.
- **Binarios del driver** (`D3D12Core.bin`, `umd12ddi.bin`, `scdxil.dll`, `newbe.dll`, `oo2core_9_win64.dll`) — binarios propietarios.
- **Paquete de consola y herramientas de deploy** (`*.msix`, scripts `deploy*`, `run*.py`, `pack*.sh`, `localbackup/*.cfg`, `settings.ini`) — no se confirman en este árbol porque contienen rutas del operador y material específico de la consola; el `.msix`, el certificado y los archivos de configuración de la build .555 se publican como assets del GitHub Release [v0.2.54.555](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.555), con pasos de instalación en [INSTALL.es.md](../INSTALL.es.md).
- **Logs, capturas y paquetes** (`*.log`, `*.png` fuera de `docs/`, `*.zip`, `*.jsonl`) — pueden contener rutas privadas, tags o datos de consola; excluidos.
- **Código de terceros embebido** (miniz, stb_image, dr_mp3, stb_vorbis, qrcodegen, shaders FSR, Wine/vkd3d, D3DCompiler, dxil-spirv, SPIRV-Cross, archivos derivados de DesktopMode_uwp) — conserva su propia licencia; véase [CREDITS.es.md](../CREDITS.es.md).
- **Resto del host** (`main.cpp`, swapchain, launcher, dashboard, shims de Steam, árbol completo de `src/trt`) — no forma parte del subconjunto específico de TLOU; la instantánea solo ilustra la capa descrita en los documentos de arquitectura.

## Estado en .555

Verificado: escaneo del código sin IPs privadas, credenciales, e-mails ni rutas `/home/`; los PSOs nativos perezosos hacen que "Building Shaders" termine en ~6,5 min en lugar de ~19 h; los registros `LazyPso` compactos guardan 1.607 entradas en ~1 MB; `ram2` + `ring128` bajan el ledger `gpu` 1.720 → 618 MiB; el scache de 1 GiB con volcados serializados conserva 14.080/14.081 aciertos tibios; `TrtBigStackRunner` libera pilas inactivas tras 45 s (17 → 8–10). El menú se dibuja con el fondo nativo; el prólogo carga ~13 min a ~43–45 fps y luego se detiene en el techo UWP de 5.120 MiB (`priv` 5.101–5.105). Mediciones: [`docs/why-no-prologue.es.md`](../docs/why-no-prologue.es.md).

Pendiente: alcanzar la escena jugable (hacen falta ~540–800 MiB de margen o una descarga del frontend/paquetes precargados del lado del motor), arreglar el `0xc00000fd` del host en la ruta de dispositivo perdido, el cuelgue `0x887a0006` del pool viejo/indirecto, y confirmar que la caché tibia conserva las entradas nuevas del prólogo.

## Licencia

El código propio aquí está cubierto por la [LICENSE](../LICENSE) del repositorio. Los componentes de terceros conservan sus propias licencias; véase [CREDITS.es.md](../CREDITS.es.md).
