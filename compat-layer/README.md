# Compatibility layer — curated reference snapshot

Own source subset of the TLOU-OneS compatibility layer, captured at build .388 (29 December 2026). It explains and accompanies [`docs/architecture.md`](../docs/architecture.md).

This is a **reference snapshot, not a standalone buildable tree**. It includes only files written for this project; the rest of the host, the guest bridge implementation, build scripts, vendored libraries, binaries, configuration, logs, the shader catalog and all game data are intentionally excluded.

## Contents

| Path | Role |
| --- | --- |
| `host/d3d12_trace.h` | PSO workers (16 MiB stack), timeouts, SEH containment, abort-to-catalog, diagnostics |
| `host/ones_dxil_native.h` | Native DXIL bring-up: `D3D12Core.dll` P1/P2 capability patch, `scdxil.dll` load/self-map, `SC_DLL` import patch, native blacklist and gate |
| `host/ones_dxil.h` | DXIL container parsing and shader-model helpers |
| `host/ones_native_wave.h` | Wave/poison classification used by the native blacklist |
| `host/ones_pipelines.h` | PSO creation, VS/PS pairing, stubs, native-vs-catalog routing |
| `host/ones_objects.h` | D3D12 object wrappers and descriptor bookkeeping |
| `host/ones_heap.h` | Heap/upload accounting, `defer_place`, placement and retention fixes |
| `host/ones_psocache.h` | PSO blob cache path (disabled on the console: `psocache=0`) |
| `host/ones_catalog.cpp`, `host/ones_catalog.h` | Memory-mapped `catalog.bin` lookup (catalog file not included) |
| `host/ones_stub.h` | SM 5.1 no-op stubs with paired VS/PS signatures |
| `host/ones_compute.h`, `host/ones_staging.h`, `host/ones_transfer.h`, `host/ones_index.h`, `host/ones_minimum.h` | Compute/staging helpers, tag index and minimal fallbacks |
| `trt/bridge_d3d12.h` | Boundary header between the guest D3D12 bridge and the `ones_*` layer |
| `guest/d3d12.def` | Guest-side D3D12 export definition file |
| `scripts/psarc_oodle.py` | Own PSARC reader (lists/extracts entries using the local copy's Oodle runtime via Wine; no game data or Oodle binary included) |

## What is excluded and why

- **Game files and assets** (TLOU executables, paks, textures, audio, PSARC contents) — copyrighted; not redistributable. The PSARC script contains no keys or data.
- **Extracted or translated shaders** (`*.dxil`, `*.dxbc`) and the shader catalog (`catalog.bin`, `cohort.inc`, generated `catalog.h`) — derived from or keyed to game shaders; not redistributable.
- **Driver binaries** (`D3D12Core.bin`, `umd12ddi.bin`, `scdxil.dll`, `newbe.dll`, `oo2core_9_win64.dll`) — proprietary binaries.
- **Console package and deploy tooling** (`*.msix`, `deploy*` scripts, `run*.py`, `pack*.sh`, `localbackup/sm51.cfg`) — contains console IP addresses, credentials/config and operator paths; excluded.
- **Logs, captures and bundles** (`*.log`, `*.png` outside `docs/`, `*.zip`, `*.jsonl`) — may contain private paths, tags or console data; excluded.
- **Vendored third-party code** (miniz, stb_image, dr_mp3, stb_vorbis, qrcodegen, FSR shaders, Wine/vkd3d, D3DCompiler, dxil-spirv, SPIRV-Cross, DesktopMode_uwp-derived files) — retains its own licence; see [CREDITS.md](../CREDITS.md).
- **Rest of the host** (`main.cpp`, swapchain, launcher, dashboard, Steam shims, full `src/trt` tree) — not part of the TLOU-specific compatibility subset; the snapshot only illustrates the layer described in the architecture docs.

## State at .388

Verified: source scan with no private IPs, credentials, e-mails or `/home/` paths; audio confirmed working; assets complete/compressed (PSARC parser fix); 24 old-pool compute shaders restored; 38 menu pixel shaders injected; catalog at 11,904 entries; native DXIL pendant at about 52 fps with real texture; SEH containment of a `newbe` fault.

Pending in .389: catalog-first default, `native_parallel=2`, hard blacklist of the .388 SEH pair (`f20df5fc`, `0e6cc934`), immediate abort return, and the `abandoned>=16` fix.

## Licence

Own code here is covered by the repository [LICENSE](../LICENSE). Third-party components keep their own licences; see [CREDITS.md](../CREDITS.md).
