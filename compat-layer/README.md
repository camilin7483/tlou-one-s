# Compatibility layer — curated reference snapshot

Own source subset of the TLOU-OneS compatibility layer, captured at build .584 (1 January 2027). It explains and accompanies [`docs/architecture.md`](../docs/architecture.md).

This is a **reference snapshot, not a standalone buildable tree**. It includes only files written for this project; the rest of the host, the guest bridge implementation, build scripts, vendored libraries, binaries, configuration, logs, the shader catalog and all game data are intentionally excluded. The console package and the configuration files it needs are published in GitHub Release [v0.2.54.584](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.584) (see [INSTALL.md](../INSTALL.md)), not in this tree.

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
| `host/ones_zswap.h` | H7 user-space pagefile for the guest CPU arenas (`.571`–`.584`): 64 KiB blocks, dedicated worker, extreme-level miniz or inline LZ4 (`zswap_codec`), `PAGE_READONLY` arming + VEH hot/restore, zero-block `MEM_DECOMMIT`, compression into a fixed blob table + `VirtualAllocFromApp` pool, on-demand restore, range hook for kernel-bound buffers; `.582` adds per-slot CRC (`corrupt=`), `zswap_skip_base` and `zswap_cool_sweeps`; `.584` adds `zswap_suspend` (per-thread suspend via `ntdll!NtGetNextThread` + `SuspendThread`/`ResumeThread` around commit+copy); `zswap_tick()` driven from the host watchdog |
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
- **Console package and deploy tooling** (`*.msix`, `deploy*` scripts, `run*.py`, `pack*.sh`, `localbackup/*.cfg`, `settings.ini`) — not committed to this tree because they contain operator paths and console-specific material; the `.msix`, certificate and configuration files for build .584 are published as assets of GitHub Release [v0.2.54.584](https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.584), with install steps in [INSTALL.md](../INSTALL.md).
- **Logs, captures and bundles** (`*.log`, `*.png` outside `docs/`, `*.zip`, `*.jsonl`) — may contain private paths, tags or console data; excluded.
- **Vendored third-party code** (miniz, stb_image, dr_mp3, stb_vorbis, qrcodegen, FSR shaders, Wine/vkd3d, D3DCompiler, dxil-spirv, SPIRV-Cross, DesktopMode_uwp-derived files) — retains its own licence; see [CREDITS.md](../CREDITS.md).
- **Rest of the host** (`main.cpp`, swapchain, launcher, dashboard, Steam shims, full `src/trt` tree) — not part of the TLOU-specific compatibility subset; the snapshot only illustrates the layer described in the architecture docs.

## State at .584

Verified: source scan with no private IPs, credentials, e-mails or `/home/` paths; `ones_zswap.h` is the only own-source header changed since the .581 snapshot (the rest of the subset is byte-identical; the .581 snapshot itself differed from .570 only in `ones_zswap.h`). H7 zswap (`.571`–`.573`): census found ~92–95 % of sampled guest arena pages cold, ~19 % all-zero, non-zero pages compress to ~30–40 % → ~45 % of the materialized arenas reclaimable (~600–680 MiB). `.574`–`.581` fast sweep: 64 KiB blocks, dedicated worker thread, LZ4 codec (`zswap_codec=2`), pool 1024; 947–1,127 MiB cold processed in 29–43 s (LZ4 ratio 0.37–0.41, pool 333–442 MiB, net 735–888 MiB per sweep, `guest_commit` 199–459 MiB vs the 1,930 baseline). `.582` adds per-slot CRC (`corrupt=`) and `zswap_skip_base`/`zswap_cool_sweeps`: `c582a` kept `corrupt=0` through seq8 (`rst_comp=6872`, `lost=0`, `fail=0`), proving the codec/table byte-exact and pointing at a memory race in restore; `cool=255` did not remove it. `.583` `NtSuspendProcess` hung the process and was discarded. `.584` per-thread suspend (`zswap_suspend=1`: `ntdll!NtGetNextThread` + `SuspendThread`/`ResumeThread` around restore commit+copy) gave `corrupt=0`, `lost=0`, `fail=0`, `susp_fail=0` and 0 poison runs in >12 runs; it completes the PSO phase (`pso_live` ~9,532–9,548) and reaches the resource wave (`cmb` ~1,041, `dcm` 1,346–1,435, `def` 284, `priv` 4.6–5.1k). `c584h_2` with `sm51.aggr3.cfg` **rendered the prologue frame** (`docs/shot-584-prologue.png`: seq1 `comp_in=998M comp_out=362M` in 34.7 s, zero 126M; seq16 `susp_ok=17006 susp_fail=0 corrupt=0 lost=0 fail=0`; at t=195 `priv` 5,106, `used` 4,873, `pso_live` 9,547, `dcm` 1,346, `cmb` 1,041, `def` 284, `Buffer` 489/512), then died ~2 s later (t≈197) on the known flaky `Single Frame Upload` assertion (`dynamic-buffer.cpp:50`, `Allocation failed: 5505280 bytes 256 aligned`, `FATAL VEH 0x80000003` at `tlou-i-l.exe+0x3b4189`). Retries were in progress at publication; the game is not playable. Later runs `.584h_3`/`.584j` hit the guest logical cap `LoadingHeap::Alloc() - Out of main level heap memory!` (budget row 19 `LOADING_HEAP` 2,032 MiB at RVA `0x2c481f8`; +1,024 MiB extends the load to t=229 s). Measurements: [`docs/why-no-prologue.md`](../docs/why-no-prologue.md).

Pending: passing the `Single Frame Upload` assert reliably and confirming the load advances past the first frame; the `LoadingHeap` logical cap (row 19 + `APP_CPU_LP` `0x2c47fb8` + platform constant `0x3b23ad`); a stable playable scene with input and save; and confirming the warm cache keeps the new prologue entries.

## Licence

Own code here is covered by the repository [LICENSE](../LICENSE). Third-party components keep their own licences; see [CREDITS.md](../CREDITS.md).
