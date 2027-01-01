# Compatibility-layer architecture (through build .581)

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
    ├── ones_objects.h        object lifetimes, descriptor bookkeeping, CommResource wrapper
    ├── ones_pipelines.h      PSO creation, VS/PS pairing, stubs, native-vs-catalog routing
    ├── ones_heap.h           heap/upload accounting, defer_place=3, CommSlab slabs
    ├── ones_memmap.h         VirtualQuery buckets, top regions and Small breakdown for the memory report
    ├── ones_drop.h           orphan-record drop, GPU drop/auto-drop and PSO/comm audit JSON
    ├── ones_stub.h           SM 5.1 no-op VS/PS/CS stubs with compatible signatures
    ├── ones_catalog.*        memory-mapped shader catalog lookup (not distributed)
    ├── ones_dxil*.h          DXIL container parsing and native backend bring-up
    ├── ones_scache.h         driver compile-cache shim (scache.dll, 1 GiB store on D:)
    ├── ones_zswap.h          H7 user-space pagefile for guest CPU arenas (READONLY+VEH, miniz pool, decommit)
    ├── d3d12_trace.h         PSO workers, 45 s idle reap, watchdog, SEH containment, thread dumps, diagnostics
    └── ones_compute.h, ones_staging.h, ones_psocache.h, ones_transfer.h, probes
        trt/ones_gpu.h        guest GPU budget accessors (ram2 / ring128 patch surface), GpuStats schema 7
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

- **Objects and descriptors (`ones_objects.h`)** — reference counting, object wrappers and descriptor/heap bookkeeping between the guest's D3D12 calls and the host. `.560`–`.570` add a `CommResource` wrapper (`ID3D12Resource2`) installed through `CommWrapHook`/`g_comm_wrap_hook` in `d3d12_trace.h`: small resources are wrapped in `CommResource` with per-resource tracking, `comm_swap_dummy` and `comm_touch` mark liveness, and `res_unwrap` restores the native object in views and barriers. `LazyPso` gains a bind timestamp and bind count (`last_bind_ms`/`binds`), and `pso_census`/`pso_free_cold` back the PSO endpoints.
- **Pipelines (`ones_pipelines.h`)** — routes each shader to one of three sources:
  1. **Catalog** — a pre-translated SM 5.1 DXBC pair keyed by tag/reference. Catalog-first is the .389+ default.
  2. **Native DXIL** — the original SM 6 DXIL compiled by the console driver's `scdxil`/`newbe` back end when the device advertises SM 6.6.
  3. **Stub** — a signature-compatible no-op shader used when a shader is missing or skipped. Graphics stages are paired: if either VS or PS lacks a shader, both are replaced by compatible stubs and the input layout is cleared, because a lone stub paired with a real stage fails linkage with `0x80070057`. `mixed_models()` (.540–.541) re-does mixed catalog+DXIL pairs entirely catalog-only.
  - A 64-entry exact in-memory `OneSPsoDedupe` (.392) absorbs repeated creates (~75k hits during the .400 "Building Shaders" run).
  - **Lazy native PSOs (`.542`–`.543`).** A graphics/compute PSO create returns a placeholder SM 5.1 stub PSO immediately; the real native PSO is compiled on first bind (`SetPipelineState`/`Reset`/`ClearState`/`CreateCommandList`). "Building Shaders" (~100,000 PSOs, ~19 h serialized native) now finishes in ~6.5 min. ~16 PSOs whose blob was already freed stay on the stub (`lazy bind skip (blob gone)`), visible as horizontal banding. `.543` replaces the ~830 B pending record with a compact `LazyPso` (~64 B: interned render state, shared InputLayout pool): 1,607 records, ~1 MB. Knobs `lazy_pso=1`, `lazy_pso_mb=256`.
  - `List::ResourceBarrier` (.399) filters ALIASING barriers naming committed resources (`RB-ALIAS-DROP`, cap 8): placed resources keep the barrier, but `defer_place=1` backs placed resources with committed ones (`virtual_committed()`), and the D3D12Core aliasing validator rejects ALIASING barriers over committed resources with `0x80070057`, which surfaced as `LIST-CLOSE FAIL` and device removal `887a0020` at the first frame.
- **Stubs (`ones_stub.h`)** — SM 5.1 stubs with paired VS/PS output signatures and a fixed compute stub tag.
- **Heap and memory (`ones_heap.h`)** — tracks committed, deferred and upload heaps against the 5,120 MiB UWP limit. The .382–.385 cycle added `defer_place` (modes 0/1/2): when a deferred pool receives its first small placement, the layer creates a committed resource of the exact resource size and virtualizes the rest of the pool instead of materializing the whole heap. Earlier findings: a 992 MiB primary upload heap stayed retained, the lazy-residency path was inert and the >4800 MiB trim was counterproductive; guest OOM surfaces as device removal `0x887a0020`. `.544`–`.551` add the guest GPU budget `patch` lines (`ram2`: upload ring 990→256, texture staging 256→64, readback 64→16 MiB; `ring128`: upload ring 256→128), cutting the `gpu` ledger 1,720 → 746 → 618 MiB and −1,044 MiB `commit_private` at the menu; the patched values live in the release `sm51.cfg` and their guest accessors in `trt/ones_gpu.h`. Discarded after testing: staging 64→32/48 and deformer 162→48 (boot hang/assert), `ring64`, `readback8`, `defer_place=2`, `TEXTURE` 800/3068/1200, `PSO_CACHE` 384→64, `deferred_vmem_threshold_mb=1`, `file_arena` (`err=1455`). `.556`–`.563` findings: H6a `CPU_MEM` 1,792→1,092 boots only with Static PSARC 11 MiB and gains ~0 MiB; H6b `DEFORMER` 128 asserts in `DeformerBufferAllocatorWin::Initialize`; H4 `scache` keeps ~0 MiB of RAM (file I/O) and `mapped_mb` stays at 441 (`catalog.bin` ~386 MiB + guest views). The `.563` audit measured committed-resource rounding waste at 130 MiB (menu) → 385 MiB (end of load), the `<4 MiB` small block at 429 → 661–673 MiB (~99% `MEM_PRIVATE prot=4`), and PSOs at 1,750 → 7,206 live (~6,557 catalog/static, lazy ~650 records/≈110 real). **H3 `defer_place=3` (`.564`)** aligns small committed resources to 4 KiB and allocates them from 4 MiB `CommSlab` slabs (`CommHist`): waste 385→68 MiB (12%), placements 762→545, `priv` menu −412 MiB (3,155→2,743) and end of load −275 MiB (4,521→4,246), driver grants 7,851 / denies 1,316. **`pool8` (`patch 2c495b8 0000002000000000`)** restores the guest `ALLOCATION_RENDER_BUFFER` row (RVA `0x2c495b0`, size field `0x2c495b8`, kind 7) from the host ASTRA patch's 3 chunks/192 MiB to 8 chunks/512 MiB (`ChunkedBufferMemoryAllocator`, 64 MiB chunks); it removes the `Buffer` assert (`vertex-stream.cpp:106`), other values break boot.
- **Catalog (`ones_catalog.cpp`, `ones_index.h`)** — memory-maps `catalog.bin` (header `TMCAT001`, version 1), which stores tag→DXBC pairs. The catalog is **not** distributed in this repository. At .388 it holds 11,904 pairs / 11,145 unique tags (about 405 MB): the 24 restored old-pool compute shaders, 38 menu pixel shaders, 1,951 bulk-validated DXBC outputs and a 309-entry validated ready batch. `3270aab2` remains blocked (nested loops plus wave ops), and three unbounded-resource-array compute shaders (`83bc6505`, `c6e19bb5`, `c0d241fa`) plus geometry shader `37ff0df8` are unsupported.
- **Driver compile cache (`ones_scache.h`)** — shims the token/SID imports for `scache.dll` (the 9 `ShaderCache_*` exports used by `umd12ddi.dll`), separates `SCacheTmp`/`SCacheS`, resizes the store (`scache_x=32` → 512 MiB; since `.553` `scache_x=64` → 1 GiB: geometry 1→64 MiB/8,192 entries, 64 KiB→4 MiB/1,024, 16 MiB→1 GiB), redirects it to `D:\DevelopmentFiles\scache2` (survives package reinstalls) and flushes every 8 `AddLocalValue`. Warm hits reached 99.5% (96.9% vs 8% cold) and took a native boot to the menu in 3.2–3.7 min instead of 67.2 min; the .541 store capped at 512 MiB with `idx` stalled at 576 KB. `.553` adds `std::shared_mutex g_sc_rw` so provider calls cannot overlap the every-8-`AddLocal` auto-flush, which had corrupted `SCacheS`; the warm `.553` run kept 14,080/14,081 hits on the existing store. This replaces `psocache` as the persistent cache.
- **Memory map (`ones_memmap.h`)** — VirtualQuery buckets, the top 48 regions and the `Small` breakdown (`<4 MiB`) by class × type × protect with `cage_kb`, served over `GET /api/one-s-mem`.
- **Host endpoints and stack reap (`.554`–`.555`)** — `GET /api/one-s-host` reports host stats and `POST /api/one-s-drop-menu` (`ones_drop.h`, swapchain) drops orphan PSO records, receipts, dedupe refs and tags (frees only ~0.2–0.3 MiB: 23–30 records, 4 refs, 64 dedupe refs, 7,817–9,252 tags). `TrtBigStackRunner` auto-reaps idle PSO workers after 45 s (`g_big_stack_reap_seq`), 17 → 8–10 stacks of 16 MiB (−224 MiB). `.560`–`.569` add `GET /api/one-s-pso`, `POST /api/one-s-pso-free?ttl=`, `GET /api/one-s-comm`, `POST/GET /api/one-s-drop-gpu` and `GET /api/one-s-read?rva=&n=` (`.566`). `audit_drop_gpu(mark,n,min_mb,idle_ms,min_age_ms,force,max_mb)` drops tracked GPU resources; `audit_drop_gpu_auto(auto_mb,target_mb,age_ms)` runs from the watchdog thread with cfg `drop_gpu_auto_mb`/`drop_gpu_target_mb`/`drop_gpu_age_ms`/`drop_gpu_every_ms` (off by default). Drops free accounting (rolling `mark_ms=0` drops released 1,326–1,497 resources / ~658–694 MiB per run) but slab space is held until the slab empties and large committed resources are retained/reused by the driver, so `priv` does not fall during the wave; a 500 ms age caused device removed `0x887a0001` by dropping resources still in use.
- **User-space pagefile — H7 zswap (`.571`–`.581`, `ones_zswap.h`)** — compresses the guest CPU arenas (`APP_CPU_LP`, `CPU_MEM`, `LOADING_HEAP`, `PSO_PRE_LOADING`, …) inside the process to stay under the 5,120 MiB UWP commit limit. `zswap_tick()` runs from the watchdog each tick and cycles ARM → WINDOW → EVAL → PROCESS → RESTORE. It only touches `state==0x1000 && backing==materialized` extents returned by `trt_va_zswap_scan()` (`bridge_kernel32.cpp`); D3D12 heaps, placed resources and upload rings live outside the guest cage and are never touched. ARM `VirtualQuery`-checks and marks pages `PAGE_READONLY` via `VirtualProtectFromApp`; a process-wide vectored exception handler (`zswap_veh`) catches writes, marks the page `hot`, and restores `PAGE_READWRITE` (if the guest decommitted the page meanwhile, it defers to `CONTINUE_SEARCH`). After `zswap_window_ms`, cold pages are processed in 250 ms slices under one `std::mutex` (no malloc/log under the lock): zero pages are `VirtualFree(MEM_DECOMMIT)`-freed, non-zero pages are compressed with miniz into a fixed open-addressed blob table backed by a `VirtualAllocFromApp` chunk pool, then decommitted. Access to a zero/compressed page restores it (`VirtualAllocFromApp(MEM_COMMIT)` + `mz_uncompress`), and kernel-bound ranges are materialized through the registered range hook (`trt_va_prepare_data_range` / `trt_va_set_zswap_hook`). Guest `VirtualQuery` stays synthetic (pages look committed) and `zswap_forget_range` drops state when the guest decommits/releases. **Knobs (`sm51.cfg`)**: `zswap=0/1/2` (off / census / active), `zswap_high_mb` (start threshold, default 4400), `zswap_pool_mb` (default 256; 1024 in the fast combo), `zswap_sweep_s` (default 30), `zswap_window_ms` (default 5000), `zswap_stride` (census sampling stride, default 16), `zswap_level`/`zswap_codec` (compressor choice; `.576`+). `.573` measured 638 MiB net freed in one sweep (155 zero + 719→232 compressed), `guest_commit` 1,930→646 MiB, `priv` peak 4,859, 1,731 restores with 0 loss; the sweep took 586 s (~2.6 ms/page) and the 256 MiB pool filled. `.574`–`.581` optimize it with 64 KiB blocks, a dedicated worker thread and a bigger pool (in progress). The gated guest `Buffer`/GPU behavior is unchanged.
- **Tracing and probes (`d3d12_trace.h`, `ones_compute.h`, `ones_staging.h`, `ones_transfer.h`)** — PSO worker lifecycle, shader/model tracing, staging-ring diagnostics, `trt_thread_dump` (all-thread snapshot via `NtGetNextThread`, labels from `SetThreadName`), watchdog triggers `main-cpu-stall`/`presents-stall`, `GET /api/one-s-dump`, `GET /api/one-s-mem`, `GET /api/one-s-host`, and probe counters; `.569` adds `one-diag` fields `pso_live`, `pso_lazy`, `pso_stub`, `pso_stub_real`, `pso_ph`, `pso_real`, `pso_fail`, `pso_evict`, `comm_live`, `comm_mib`, `comm_waste_mib`, `comm_cands`, `comm_drops`, `comm_freed_mib`, and `/api/one-s-gpu` schema 7 adds the `audit_*` fields additively.

## PSO watchdog, SEH and abort policy

Native DXIL compilation can take seconds to tens of seconds and a bad shader can crash the driver's LLVM-based compiler (`newbe`). The host therefore runs each PSO create on a dedicated worker (`TrtBigStackRunner`, a 16 MiB-stack thread reused per calling guest thread; `.555` reaps idle workers after 45 s, 17 → 8–10 stacks) with a timeout:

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
- The native START path hits the UWP ceiling: `CreatePlacedResource`/`CreateComputePipelineState 0x8007000e` at `priv` 5,085–5,097 of 5,120 MiB (.530), `887a0020` at 6,759 s / `priv` 5,089 MiB (.541), and in `.555` the guest page-commit fault in `LOADING_HEAP` (`0xc0000005` at `0x932fe00000`, `tlou-i-l.exe+0x257b184`) at `priv` 5,101–5,105 MiB after ~13 min of load. The guest exe budget table carries a 6-byte patch (`id 0xd5` Static PSARC 9.25 → 32 MiB, `id 3` CPU Mem 1,092 → 1,792 MiB, kind=2 constant `0x31a200000` → `0x345e00000`) that cleared the `Static PSARC` allocator assertion; the host stack overflow (`0xc00000fd`) in the device-lost path is still open. Full measurement table in [`why-no-prologue.md`](why-no-prologue.md): at OOM, guest arenas 1,497–1,573 MiB, guest chunks outside arenas 382–405, GPU heaps 618, placed resources 1,146–1,428, host `prot4` 682 and `prot20` 56, with 540–796 MiB of logical deferred pools unmaterialized — a ~540–800 MiB deficit that tuning does not close. Since `.564`–`.568` the gap narrowed: H3 freed 412 MiB at the menu / 275 MiB at end of load and `pool8` removed the `Buffer` assert; the combo (`defer_place=3` + `pool8` + `rs0125low` + rolling drops) survives 33 min in the spinner and dies in the next resource wave: `HALT CreatePlacedResource 0x8007000e` → guest fault `+0x1ee183c` at `priv` 5,108, `dcm` 1,336, `def` 284, `pso_live` 9,533, `Buffer` 489/512 used; the wave carries 2× 8192² BC4 fmt 80 (42 MiB each) and raises `dcm` 724→1,071 in 5–6 s. Warm runs die at t≈72–76 s at `priv` 5,097–5,109; about 50–100 MiB short at the wave instant and ~100–300 MiB to finish it. `.570` (shared dummy + slab reclaim) was installed on 31 December 23:28; `.571`–`.573` follow with H7 zswap, which freed 638 MiB net and carried the load past the wave (see [`why-no-prologue.md`](why-no-prologue.md)).

## Logging, telemetry and performance

- `one-diag` emits JSON with uptime, stage, `used`/`peak` MiB, `presents`, `fps100`, `faults`, worker stats and I/O counters, plus `main_done` and CPU fields (.392); `one_diag_s` controls the period.
- `one-local` lines trace PSO routing (`native pick`, `native -> catalog ... reason=...`), worker events (`pso worker SEH fault`, `native compile abort`) and gfx results (`native gfx pso ok`, `gfx done hr=...`).
- `harvest=1` writes untranslated DXIL blobs to `LocalState\miss\<ref>.dxil`; `submit_trace=1` traces per-submission GPU work; `shader_log`, `log_hot` and `quiet` tune verbosity.
- Instrumentation added in .389–.541: `trt_thread_dump` (all-thread snapshot via `NtGetNextThread`, labels from `SetThreadName`), watchdog triggers `main-cpu-stall`/`presents-stall`, `GET /api/one-s-dump`, `GET /api/one-s-mem`.
- In .388 the renderer held 46–58 fps during stage 5 while shader compilation ran; in .555 the prologue loaded at ~43–45 fps. The bottleneck is memory, not presentation rate; lazy PSOs removed pipeline creation as the boot bottleneck.

## Test status through .581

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
- .542–.543 lazy native PSOs finish "Building Shaders" in ~6.5 min instead of ~19 h serialized; `LazyPso` holds 1,607 records in ~1 MB.
- .544–.553 `ram2` + `ring128` cut the `gpu` ledger to 618 MiB (−1,044 MiB `commit_private` at the menu); the 1 GiB scache with `g_sc_rw` flush serialization kept 14,080/14,081 warm hits.
- .554–.555 `GET /api/one-s-host`, `POST /api/one-s-drop-menu` (~0.2–0.3 MiB freed, hygiene only) and the 45 s stack reap (17 → 8–10 stacks, −224 MiB). `.555` reaches the menu with the rendered background (`docs/shot-555-menu.png`, `docs/shot-555-story.png`; those captures use the P1 preload-nop test cfg) and loads the prologue ~13 min at ~43–45 fps before the ceiling.
- .560–.564 `.563` audit build (rounding waste, small-block and PSO census; GPU drop in the menu returns −284/−289 MiB `priv` immediately but removes the device; H2 drop in CONTINUE is safe, ~180–185 MiB `host_other`); H3 `.564` cuts rounding waste 385→68 MiB and `priv` menu 3,155→2,743 / end of load 4,521→4,246; `pool8` removes the `Buffer` assert; the combo stays alive >1,000 s and the 33 min run dies in the next wave ~50–100 MiB short.
- .569 drop endpoints and watchdog auto-drop work (35 passes/782 res/390 MiB; aggressive 500 ms age causes device removed `0x887a0001`); drops free accounting but do not lower `priv` in the wave window.
- .571–.573 H7 zswap: census ~92–95 % cold, ~19 % zero, ~45 % of materialized arenas reclaimable; active `c573b` sweep 1 freed 638 MiB net (155 zero + 719→232 compressed), `guest_commit` 1,930→646 MiB, `priv` peak 4,859, load passes the `.570` wave and lives to t=400 s (`faults=0`, 1,731 compressed + 13 zero restores, 0 loss). Not reached the scene: `pso_live` stuck at 6,655 after t≈154 and presents froze at t≈240–400 without fault; sweep took 586 s and the 256 MiB pool filled. `.574`–`.581` fast-sweep optimization is in progress (evidence: ~40–50 s for 1,199 MiB; intermittent `Single Frame Upload` flake and a `.579` corruption assert under investigation).

Pending verification:

- the playable scene: zswap carries the load past the memory wave, but the fast sweep (`zswap=2` 64 KiB blocks) is still in progress and the scene has not been reached (`pso_live` stuck at 6,655 and presents stalled after t≈154–400 in `.573`);
- fast sweep results (`.574`–`.581`), the `.579` corruption assert (`iQword=32772`), the intermittent `Single Frame Upload` flake, the host `0xc00000fd` in the device-lost path and the device removed `0x887a0001` from aggressive auto-drops;
- confirming the 1 GiB scache keeps the new prologue entries across boots;
- the old-pool/indirect `0x887a0006` hang (START in .400, menu loop in .470);
- menu audio, physical controller input and save/reload; "Building Shaders" never completes in native mode (1–4% / 7–17%), which lazy PSOs now make non-blocking.

## See also

- [Architecture in Spanish](architecture.es.md)
- [Compatibility-layer snapshot](../compat-layer/README.md)
- [Credits](../CREDITS.md)
- [Main README](../README.md)
