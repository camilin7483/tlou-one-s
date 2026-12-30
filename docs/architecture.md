# Compatibility-layer architecture (through build .541)

This document describes the own compatibility layer that lets the Windows PC build of The Last of Us Part I run under the Tiramisu UWP host on an Xbox One S in Developer Mode. It matches the curated reference snapshot in [`compat-layer/`](../compat-layer/README.md). The snapshot is not a standalone buildable tree: it omits the rest of the host, vendored third-party code, binaries, configuration, logs, the shader catalog and every game file.

## Component map

```text
tlou-i-l.exe (PE64 guest)
    │  Win32 / D3D12 / WASAPI / Steam calls
    ▼
src/trt  ── guest bridge and API thunks (kernel32, ws2, winhttp, crypt32, Steam shims, VFS)
    │  D3D12 bridge (bridge_d3d12.*)
    ▼
host/src/host/ones_*  ── D3D12 compatibility layer (this repository's compat-layer/)
    ├── ones_objects.h        object lifetimes and descriptor bookkeeping
    ├── ones_pipelines.h      PSO creation, VS/PS pairing, stubs, native-vs-catalog routing
    ├── ones_heap.h           heap/upload accounting, low-priority placement, defer_place
    ├── ones_memmap.h         VirtualQuery buckets and top regions for the memory report
    ├── ones_stub.h           SM 5.1 no-op VS/PS/CS stubs with compatible signatures
    ├── ones_catalog.*        memory-mapped shader catalog lookup (not distributed)
    ├── ones_dxil*.h          DXIL container parsing and native backend bring-up
    ├── ones_scache.h         driver compile-cache shim (scache.dll, 512 MiB store on D:)
    ├── d3d12_trace.h         PSO workers, watchdog, SEH containment, thread dumps, diagnostics
    └── ones_compute.h, ones_staging.h, ones_psocache.h, ones_transfer.h, probes
    │
    ├── D3D12Core.dll  ── SM 5.1 default patched to SM 6.6 (P1/P2)
    │      └── scdxil.dll / newbe  ── native DXIL back end (SM ≤ 6.5)
    └── SM 5.1 catalog ── pre-translated DXBC pairs (catalog.bin, not distributed)
```

## Host and guest bridge

- **Host UWP (`Cam.TiramisuSaveTest`)** — Tiramisu-derived UWP shell. It loads the Windows guest image, runs the offline virtual filesystem for the local game install, applies `LocalState\sm51.cfg` patches and knobs, exposes settings, remote keyboard input and telemetry, and keeps the log ring. Upstream: [Tiramisu](https://github.com/xanstomper/Tiramisu).
- **Guest bridge (`src/trt`)** — Win32/NT thunks and D3D12 bridge inside the guest process. It translates guest API calls to host services and forwards D3D12 object creation to the `ones_*` layer. `bridge_d3d12.h` is included in the snapshot as the bridge boundary.
- **Steam/user shims** — small host-side vtables (for example `ISteamUserStats`) so the game's Steam integration initializes. A missing slot at index 0 of the user-stats vtable caused an access violation in `GetStatInt32` (fixed in .377).

## `ones_*` compatibility layer

- **Objects and descriptors (`ones_objects.h`)** — reference counting, object wrappers and descriptor/heap bookkeeping between the guest's D3D12 calls and the host.
- **Pipelines (`ones_pipelines.h`)** — routes each shader to one of three sources:
  1. **Catalog** — a pre-translated SM 5.1 DXBC pair keyed by tag/reference. Catalog-first is the .389+ default.
  2. **Native DXIL** — the original SM 6 DXIL compiled by the console driver's `scdxil`/`newbe` back end when the device advertises SM 6.6.
  3. **Stub** — a signature-compatible no-op shader used when a shader is missing or skipped. Graphics stages are paired: if either VS or PS lacks a shader, both are replaced by compatible stubs and the input layout is cleared, because a lone stub paired with a real stage fails linkage with `0x80070057`. `mixed_models()` (.540–.541) re-does mixed catalog+DXIL pairs entirely catalog-only.
  - A 64-entry exact in-memory `OneSPsoDedupe` (.392) absorbs repeated creates (~75k hits during the .400 "Building Shaders" run).
  - `List::ResourceBarrier` (.399) filters ALIASING barriers naming committed resources (`RB-ALIAS-DROP`, cap 8): placed resources keep the barrier, but `defer_place=1` backs placed resources with committed ones (`virtual_committed()`), and the D3D12Core aliasing validator rejects ALIASING barriers over committed resources with `0x80070057`, which surfaced as `LIST-CLOSE FAIL` and device removal `887a0020` at the first frame.
- **Stubs (`ones_stub.h`)** — SM 5.1 stubs with paired VS/PS output signatures and a fixed compute stub tag.
- **Heap and memory (`ones_heap.h`)** — tracks committed, deferred and upload heaps against the 5,120 MiB UWP limit. The .382–.385 cycle added `defer_place` (modes 0/1/2): when a deferred pool receives its first small placement, the layer creates a committed resource of the exact resource size and virtualizes the rest of the pool instead of materializing the whole heap. Earlier findings: a 992 MiB primary upload heap stayed retained, the lazy-residency path was inert and the >4800 MiB trim was counterproductive; guest OOM surfaces as device removal `0x887a0020`.
- **Catalog (`ones_catalog.cpp`, `ones_index.h`)** — memory-maps `catalog.bin` (header `TMCAT001`, version 1), which stores tag→DXBC pairs. The catalog is **not** distributed in this repository. At .388 it holds 11,904 pairs / 11,145 unique tags (about 405 MB): the 24 restored old-pool compute shaders, 38 menu pixel shaders, 1,951 bulk-validated DXBC outputs and a 309-entry validated ready batch. `3270aab2` remains blocked (nested loops plus wave ops), and three unbounded-resource-array compute shaders (`83bc6505`, `c6e19bb5`, `c0d241fa`) plus geometry shader `37ff0df8` are unsupported.
- **Driver compile cache (`ones_scache.h`)** — shims the token/SID imports for `scache.dll` (the 9 `ShaderCache_*` exports used by `umd12ddi.dll`), separates `SCacheTmp`/`SCacheS`, resizes the store (`scache_x=32` → 512 MiB), redirects it to `D:\DevelopmentFiles\scache2` (survives package reinstalls) and flushes every 8 `AddLocalValue`. Warm hits reached 99.5% (96.9% vs 8% cold) and took a native boot to the menu in 3.2–3.7 min instead of 67.2 min; the store caps at 512 MiB with `idx` stalled at 576 KB, so new prologue entries are not yet reused. This replaces `psocache` as the persistent cache.
- **Memory map (`ones_memmap.h`)** — VirtualQuery buckets and the top 48 regions, served over `GET /api/one-s-mem`.
- **Tracing and probes (`d3d12_trace.h`, `ones_compute.h`, `ones_staging.h`, `ones_transfer.h`)** — PSO worker lifecycle, shader/model tracing, staging-ring diagnostics, `trt_thread_dump` (all-thread snapshot via `NtGetNextThread`, labels from `SetThreadName`), watchdog triggers `main-cpu-stall`/`presents-stall`, `GET /api/one-s-dump`, `GET /api/one-s-mem`, and probe counters.

## PSO watchdog, SEH and abort policy

Native DXIL compilation can take seconds to tens of seconds and a bad shader can crash the driver's LLVM-based compiler (`newbe`). The host therefore runs each PSO create on a dedicated worker (`TrtBigStackRunner`, a reused 16 MiB-stack thread per calling guest thread) with a timeout:

- short timeout for stubs, 120 s after the .387 fix (was 20 s, which killed valid stub creates during contention);
- 300 s for native/catalog creates, overridable with `TRT_PSO_TIMEOUT_MS`; `.392` also adds a 180 s legacy timeout only for shaders >64 KiB;
- SEH catches `ACCESS_VIOLATION`, `ILLEGAL_INSTRUCTION`, `DATATYPE_MISALIGNMENT` and `IN_PAGE_ERROR` in the worker and returns `E_FAIL` instead of terminating the process;
- a timeout or fault marks `native_abort`: the triggering PSO falls back to the catalog, the rest of the boot routes all shaders to the catalog, and the failing tag is persisted to `LocalState\native_blacklist.txt`. Since .540–.541 `timeout` is no longer persisted as hard and old `timeout` entries are ignored.

`native_parallel` (4 by default since .392; 2 in .389) gates how many SM > 5.1 compilations may enter `newbe` at once; it does not help native throughput because the driver lock serializes `newbe`. Catalog SM 5.1 and stub creates do not take the gate.

**Fixed in .389–.392.** `on_big_stack` had an `abandoned>=16` condition that rejected every later create — including catalog and stub PSOs — with `DXGI_ERROR_UNSUPPORTED` (`0x887a0004`) in 0 ms. After the SEH on `f20df5fc`/`0e6cc934`, eight in-flight native creates timed out twice (300 s each), reaching `abandoned=16`; the run then logged 1,465 failed `gfx begin`/`gfx done` pairs and 1,658 absorbed HALTs until the guest bound a null PSO and `D3D12Core.dll+0x238f54` crashed reading `0xCC`. The `abandoned` check was fixed, abort now returns immediately, the SEH pair is hard-blacklisted, and saved `fail`/`timeout` entries are soft preferences. The diagnostic-only `.389–.392` work (query guard `query_allowed`/`ts_mask=0`, `check_raw_error` `RAW-LIST-ERR`) showed the first catalog-first failures were ordinary D3D12 call errors, not query imbalance.

## Native DXIL / SM 6 path

The console's D3D12 runtime reports SM 5.1 by default but ships `scdxil.dll` (a DXIL compiler accepting up to SM 6.5) and the driver's `newbe` component. The native path (`ones_dxil_native.h`, `ones_native_wave.h`, `ones_dxil.h`):

1. Patches `D3D12Core.dll` capabilities:
   - **P1** raises the default shader model `0x51 → 0x66`;
   - **P2** clamps the reported ceiling `0x60085 → 0x60065`.
   Only P2 raises the device's reported shader model (`[device+0x224]`); P1 alone leaves SM 5.1 and native SM 6 creates fail immediately (`CS create ms=0 hr=80004005`).
2. Brings up `scdxil.dll` early by `LoadLibrary` or self-map and patches the `SC_DLL` import table (`LoadLibraryW` / `GetProcAddress`) so the runtime resolves the new back end.
3. Applies the UMD backwards-`DXBC` scanner patch (`scan-step=1`): the game's DXBC containers carry odd chunk offsets, and the original 4-byte scanner stepped past the DXIL chunk pointer (`umd12ddi.dll` `0xC0000005`).
4. Routes DXIL to `scdxil` up to `native_max_sm=65` (the console's `SM 6.6` device still rejects SM > 6.5 DXIL) and uses a fixed blacklist for wave-op shaders (`fdcbb54d`, `cddfc901`), poison cases and crash tags (`3963995e`; the .388 SEH pair `f20df5fc`, `0e6cc934`).

Knobs (`LocalState\sm51.cfg`): `dxil_native=0/1/2` (off / fallback / native-first), `dxil_cap`, `dxil_p1`, `dxil_p2`, `dxil_bed`, `dxil_scdll`, `native_max_sm`, `native_parallel`, `native_wave_blacklist`, `native_fallback`, `native_blacklist`, `native_blacklist_persist`, `defer_place`, `stub_missing`, `skip_cs_refs`, `skip_gfx_refs`, `psocache`, `psocache_mb`.

Known limits:

- `psocache=1` still causes device removal on `GetCachedBlob` for native SM 6 PSOs (`0x887a0005` then `0x887a0020`) and stays disabled in `ones_psocache.h`; `ones_scache.h` is the working driver compile cache.
- Native-first is slow: in .388, 64 logged `native gfx pso ok` creates summed ≈630 s (median 1.47 s, max 55.1 s), and C++ host logs show 4.5–4.7 cores busy while four `newbe` compiles run. Catalog-first (.393–.398) measured 1.24 PSO/s (≈86 min for ~6,370 PSOs) native-first vs ≥10.4 PSO/s catalog (stage 5 in ~10–13 min), about 8–10× faster.
- The native manual START path hits the UWP ceiling: `CreatePlacedResource`/`CreateComputePipelineState 0x8007000e` at `priv` 5,085–5,097 of 5,120 MiB (.530), and in .541 the device was removed with `887a0020` at 6,759 s / `priv` 5,089 MiB. The guest exe budget table carries a 6-byte patch (`id 0xd5` Static PSARC 9.25 → 32 MiB, `id 3` CPU Mem 1,092 → 1,792 MiB, kind=2 constant `0x31a200000` → `0x345e00000`) that cleared the `Static PSARC` allocator assertion; the host stack overflow (`0xc00000fd`) in the device-lost path is still open.

## Logging, telemetry and performance

- `one-diag` emits JSON with uptime, stage, `used`/`peak` MiB, `presents`, `fps100`, `faults`, worker stats and I/O counters, plus `main_done` and CPU fields (.392); `one_diag_s` controls the period.
- `one-local` lines trace PSO routing (`native pick`, `native -> catalog ... reason=...`), worker events (`pso worker SEH fault`, `native compile abort`) and gfx results (`native gfx pso ok`, `gfx done hr=...`).
- `harvest=1` writes untranslated DXIL blobs to `LocalState\miss\<ref>.dxil`; `submit_trace=1` traces per-submission GPU work; `shader_log`, `log_hot` and `quiet` tune verbosity.
- Instrumentation added in .389–.541: `trt_thread_dump` (all-thread snapshot via `NtGetNextThread`, labels from `SetThreadName`), watchdog triggers `main-cpu-stall`/`presents-stall`, `GET /api/one-s-dump`, `GET /api/one-s-mem`.
- In .388 the renderer held 46–58 fps during stage 5 while shader compilation ran; in .541 the prologue loaded at ~45 fps. The bottleneck is memory and compiler/cache throughput, not presentation rate.

## Test status through .541

Verified on the console:

- first-run LANGUAGE/GAME DATA/BRIGHTNESS/ADJUSTMENTS and the .381 main-menu path;
- audio output confirmed working (supersedes the early digital-silence observation);
- all 35 texture dictionaries and 58,202 textures parse; no assets are missing from the local install (the earlier failures were a PSARC manifest parser bug that dropped the last name);
- .388 pendant loading screen renders with its real texture at about 52 fps under the native DXIL path;
- SEH containment of a `newbe` fault without killing the process, and catalog fallback for the triggering shader;
- .399 catalog-first reaches the menu with 0 `LIST-CLOSE FAIL` and 0 `Device removed` over 1,472 s after the ALIASING barrier fix;
- .400 catalog-first "Building Shaders" completes (99,485 PSOs: 73,492 graphics + 25,993 computes; 25,991 `translated CS`, ~75k dedupe hits; 12%/36% → gone), then reaches Story → New Game → Challenge → Moderate → START;
- .520 native boot with `ones_scache.h` reaches the menu with the rendered native background (`docs/shot-520-menu.png`): 67.2 min cold-ish vs 3.2–3.7 min warm (99.5% hits);
- .530 6-byte guest exe budget patch clears the `Static PSARC` allocator assertion (5/5 before the patch);
- .540–.541 `mixed_models()` cuts `80070057` failures to 11 (vs 73) with no SEH, timeouts, aborts or HALT, loading 110 min to ~4,950 PSOs / `priv` 5,089 MiB.

Pending verification:

- the prologue scene: .541 stops at ~4,950 PSOs with device removal `887a0020` at 6,759 s; the character has not been seen or moved on screen;
- freeing 200–300 MiB under the 5,120 MiB UWP ceiling and fixing the host `0xc00000fd` in the device-lost path;
- extending the scache store past its 512 MiB cap (`val` 511 MB, `idx` stuck at 576 KB) so new prologue entries are reused across boots;
- the old-pool/indirect `0x887a0006` hang (START in .400, menu loop in .470);
- menu audio, physical controller input and save/reload; "Building Shaders" never completes in native mode (1–4% / 7–17%).

## See also

- [Architecture in Spanish](architecture.es.md)
- [Compatibility-layer snapshot](../compat-layer/README.md)
- [Credits](../CREDITS.md)
- [Main README](../README.md)
