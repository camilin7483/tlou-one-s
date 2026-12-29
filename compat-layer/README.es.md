# Capa de compatibilidad — instantánea de referencia curada

Subconjunto de código propio de la capa de compatibilidad de TLOU-OneS, capturado en la build .388 (29 de diciembre de 2026). Acompaña y explica [`docs/architecture.es.md`](../docs/architecture.es.md).

Esta es una **instantánea de referencia, no un árbol compilable por sí solo**. Incluye solo archivos escritos para este proyecto; el resto del host, la implementación del puente del invitado, los scripts de build, bibliotecas embebidas, binarios, configuración, logs, el catálogo de shaders y todos los datos del juego quedan excluidos a propósito.

## Contenido

| Ruta | Rol |
| --- | --- |
| `host/d3d12_trace.h` | Workers de PSO (pila de 16 MiB), timeouts, contención SEH, abort al catálogo, diagnósticos |
| `host/ones_dxil_native.h` | Arranque DXIL nativo: parche de capacidades P1/P2 de `D3D12Core.dll`, carga/auto-mapeo de `scdxil.dll`, parche de importaciones de `SC_DLL`, blacklist y gate nativos |
| `host/ones_dxil.h` | Parseo de contenedores DXIL y helpers de shader model |
| `host/ones_native_wave.h` | Clasificación de wave/poison usada por la blacklist nativa |
| `host/ones_pipelines.h` | Creación de PSO, emparejamiento VS/PS, stubs, ruteo nativo vs catálogo |
| `host/ones_objects.h` | Envoltorios de objetos D3D12 y contabilidad de descriptores |
| `host/ones_heap.h` | Contabilidad de heaps/upload, `defer_place`, arreglos de colocación y retención |
| `host/ones_psocache.h` | Ruta de caché de blobs PSO (apagada en la consola: `psocache=0`) |
| `host/ones_catalog.cpp`, `host/ones_catalog.h` | Búsqueda en `catalog.bin` mapeado en memoria (archivo de catálogo no incluido) |
| `host/ones_stub.h` | Stubs SM 5.1 no-op con firmas VS/PS emparejadas |
| `host/ones_compute.h`, `host/ones_staging.h`, `host/ones_transfer.h`, `host/ones_index.h`, `host/ones_minimum.h` | Helpers de cómputo/staging, índice de tags y fallbacks mínimos |
| `trt/bridge_d3d12.h` | Cabecera de frontera entre el puente D3D12 del invitado y la capa `ones_*` |
| `guest/d3d12.def` | Archivo de definición de exports D3D12 del lado del invitado |
| `scripts/psarc_oodle.py` | Lector PSARC propio (lista/extrae entradas usando el runtime Oodle de la copia local vía Wine; no incluye datos del juego ni binario de Oodle) |

## Qué queda excluido y por qué

- **Archivos y assets del juego** (ejecutables, paks, texturas, audio, contenido PSARC) — con derechos de autor; no redistribuibles. El script PSARC no contiene claves ni datos.
- **Shaders extraídos o traducidos** (`*.dxil`, `*.dxbc`) y el catálogo de shaders (`catalog.bin`, `cohort.inc`, `catalog.h` generado) — derivados de shaders del juego o indexados a ellos; no redistribuibles.
- **Binarios del driver** (`D3D12Core.bin`, `umd12ddi.bin`, `scdxil.dll`, `newbe.dll`, `oo2core_9_win64.dll`) — binarios propietarios.
- **Paquete de consola y herramientas de deploy** (`*.msix`, scripts `deploy*`, `run*.py`, `pack*.sh`, `localbackup/sm51.cfg`) — contienen IPs de la consola, credenciales/config y rutas del operador; excluidos.
- **Logs, capturas y paquetes** (`*.log`, `*.png` fuera de `docs/`, `*.zip`, `*.jsonl`) — pueden contener rutas privadas, tags o datos de consola; excluidos.
- **Código de terceros embebido** (miniz, stb_image, dr_mp3, stb_vorbis, qrcodegen, shaders FSR, Wine/vkd3d, D3DCompiler, dxil-spirv, SPIRV-Cross, archivos derivados de DesktopMode_uwp) — conserva su propia licencia; véase [CREDITS.es.md](../CREDITS.es.md).
- **Resto del host** (`main.cpp`, swapchain, launcher, dashboard, shims de Steam, árbol completo de `src/trt`) — no forma parte del subconjunto específico de TLOU; la instantánea solo ilustra la capa descrita en los documentos de arquitectura.

## Estado en .388

Verificado: escaneo del código sin IPs privadas, credenciales, e-mails ni rutas `/home/`; audio confirmado funcionando; assets completos/comprimidos (arreglo del parser PSARC); 24 compute shaders del pool viejo restaurados; 38 shaders de píxel del menú inyectados; catálogo con 11.904 entradas; colgante DXIL nativo a unos 52 fps con textura real; contención SEH de un fallo de `newbe`.

Pendiente en .389: catálogo primero por defecto, `native_parallel=2`, blacklist dura del par SEH de .388 (`f20df5fc`, `0e6cc934`), retorno inmediato en abort y arreglo del chequeo `abandoned>=16`.

## Licencia

El código propio aquí está cubierto por la [LICENSE](../LICENSE) del repositorio. Los componentes de terceros conservan sus propias licencias; véase [CREDITS.es.md](../CREDITS.es.md).
