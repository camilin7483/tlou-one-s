# Compatibility layer — curated reference snapshot

Own source subset of the TLOU-OneS compatibility layer, captured at build .570 (31 December 2026). It explains and accompanies [`docs/architecture.md`](../docs/architecture.md).

This is a **reference snapshot, not a standalone buildable tree**. It includes only files written for this project; the rest of the host, the guest bridge implementation, build scripts, vendored libraries, binaries, configuration, logs, the shader catalog and all game data are intentionally excluded. The console package and the configuration files it needs are published in GitHub Release [v0.2.54.570](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.570) (see [INSTALL.md](../INSTALL.md)), not in this tree.

## Contents

| Path | Role |
| --- | --- |
| `host/d3d12_trace.h` | PSO workers (16 MiB stack) with 45 s idle reap (`.555`), timeouts, SEH containment, abort-to-catalog, lazy-bind hooks, thread dumps and diagnostics; `CommWrapHook` / `g_comm_wrap_hook` (`.560`–`.570`) wraps committed resources in `CommResource` and unwraps them in views and barriers |
| `host/ones_dxil_native.h` | Native DXIL bring-up: `D3D12Core.dll` P1/P2 capability patch, `scdxil.dll` load/self-map, `SC_DLL` import patch, native blacklist and gate |
| `host/ones_dxil.h` | DXIL container parsing and shader-model helpers |
| `host/ones_native_wave.h` | Wave/poison classification used by the native blacklist |
| `host/ones_pipelines.h` | PSO creation, lazy placeholder PSOs and compact `LazyPso` records (`.542`–`.543`), VS/PS pairing, stubs, native-vs-catalog routing |
| `host/ones_objects.h` | D3D12 object wrappers and descriptor bookkeeping; `CommResource` wrapper (`ID3D12Resource2`) with per-resource tracking, `comm_swap_dummy`, `comm_touch`, `res_unwrap`, `LazyPso` bind timestamp/bind count, `pso_census`, `pso_free_cold` (`.560`–`.570`) |
| `host/ones_heap.h` | Heap/upload accounting, `defer_place`, placement and retention fixes; H3 `CommSlab`/`CommHist` slabs (4 MiB) and 4 KiB alignment for small committed resources at `defer_place=3` (`.564`–`.570`) |
| `host/ones_scache.h` | Driver compile-cache shim (`scache.dll`): 1 GiB store on `D:`, `std::shared_mutex g_sc_rw` flush serialization (`.553`) |
| `host/ones_memmap.h` | VirtualQuery buckets and top-48 regions for `GET /api/one-s-mem`; `Small` breakdown (`<4 MiB`) by class × type × protect with `cage_kb` |
| `host/ones_drop.h` | Orphan-record drop for `POST /api/one-s-drop-menu` (`.554`–`.555`); `audit_drop_gpu` endpoint surface (`.566`–`.569`), `audit_drop_gpu_auto` watchdog, PSO/comm audit JSON helpers |
| `host/ones_psocache.h` | PSO blob cache path (disabled on the console: `psocache=0`) |
| `host/ones_catalog.cpp`, `host/ones_catalog.h` | Memory-mapped `catalog.bin` lookup (catalog file not included) |
| `host/ones_stub.h` | SM 5.1 no-op stubs with paired VS/PS signatures |
| `host/ones_compute.h`, `host/ones_staging.h`, `host/ones_transfer.h`, `host/ones_index.h`, `host/ones_minimum.h` | Compute/staging helpers, tag index and minimal fallbacks |
| `trt/ones_gpu.h` | Guest GPU budget accessors (`ram2`/`ring128` patch surface); `GpuStats` schema 7 with additive `audit_*` fields (`pso_live`, `comm_live`, …) |
| `trt/bridge_d3d12.h` | Boundary header between the guest D3D12 bridge and the `ones_*` layer |
| `guest/d3d12.def` | Guest-side D3D12 export definition file |
| `scripts/psarc_oodle.py` | Own PSARC reader (lists/extracts entries using the local copy's Oodle runtime via Wine; no game data or Oodle binary included) |

## What is excluded and why

- **Game files and assets** (TLOU executables, paks, textures, audio, PSARC contents) — copyrighted; not redistributable. The PSARC script contains no keys or data.
- **Extracted or translated shaders** (`*.dxil`, `*.dxbc`) and the shader catalog (`catalog.bin`, `cohort.inc`, generated `catalog.h`) — derived from or keyed to game shaders; not redistributable.
- **Driver binaries** (`D3D12Core.bin`, `umd12ddi.bin`, `scdxil.dll`, `newbe.dll`, `oo2core_9_win64.dll`) — proprietary binaries.
- **Console package and deploy tooling** (`*.msix`, `deploy*` scripts, `run*.py`, `pack*.sh`, `localbackup/*.cfg`, `settings.ini`) — not committed to this tree because they contain operator paths and console-specific material; the `.msix`, certificate and configuration files for build .570 are published as assets of GitHub Release [v0.2.54.570](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.570), with install steps in [INSTALL.md](../INSTALL.md).
- **Logs, captures and bundles** (`*.log`, `*.png` outside `docs/`, `*.zip`, `*.jsonl`) — may contain private paths, tags or console data; excluded.
- **Vendored third-party code** (miniz, stb_image, dr_mp3, stb_vorbis, qrcodegen, FSR shaders, Wine/vkd3d, D3DCompiler, dxil-spirv, SPIRV-Cross, DesktopMode_uwp-derived files) — retains its own licence; see [CREDITS.md](../CREDITS.md).
- **Rest of the host** (`main.cpp`, swapchain, launcher, dashboard, Steam shims, full `src/trt` tree) — not part of the TLOU-specific compatibility subset; the snapshot only illustrates the layer described in the architecture docs.

## State at .570

Verified: source scan with no private IPs, credentials, e-mails or `/home/` paths; H3 `defer_place=3` (`CommSlab` 4 MiB slabs + 4 KiB small-resource alignment) cut committed-memory rounding waste 385 → 68 MiB and freed 412 MiB `priv` at the menu (3,155 → 2,743 MiB) and 275 MiB at end of load (4,521 → 4,246 MiB); the guest `Buffer` pool patch (`pool8`, 512 MiB / 8 chunks) removes the `Buffer` assert; rolling GPU drops with `drop_gpu_auto_*` released 1,326–1,497 resources / ~658–694 MiB over a run. With the combo (`defer_place=3` + `pool8` + `rs0125low`) the load has stayed alive >1,000 s and reached the next resource wave, dying `HALT CreatePlacedResource 0x8007000e` while still ~50–100 MiB short. The prologue scene is still not reached. `.570` (shared dummy + slab reclaim) was installed but its results were still in progress at snapshot time. Measurements: [`docs/why-no-prologue.md`](../docs/why-no-prologue.md).

Pending: closing the last ~50–100 MiB at the wave instant (shared dummy + slab reclaim in `.570`; remaining levers), reaching the playable scene, fixing the device-lost path (`0x887a0001` invalid-call seen with aggressive auto-drop), and confirming the warm cache keeps the new prologue entries.

## Licence

Own code here is covered by the repository [LICENSE](../LICENSE). Third-party components keep their own licences; see [CREDITS.md](../CREDITS.md).
