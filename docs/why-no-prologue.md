# Why the prologue does not start (builds .530 → .555)

Build .555 reaches the main menu with the native rendered background and starts loading the prologue for ~13 minutes, then dies at the 5,120 MiB UWP commit ceiling. The character never appears on screen. This page collects the measurements behind that conclusion: where the memory goes, what the engine does when CONTINUE is pressed, and every lever that was tried.

## Short answer

- The UWP host on an Xbox One S in Developer Mode gets a hard **5,120 MiB** commit limit (`AppMemoryUsageLimit`; `GlobalMemoryStatusEx` reports `totalPageFile = 5120 MB`, and writable memory-mapped views count against it too).
- Entering Story → CONTINUE makes the engine allocate render targets, texture pools and PSOs until it hits that limit. At failure `priv` is 5,101–5,105 MiB.
- At that moment the engine still has **540–796 MiB of logical deferred pools it has not materialized yet**, and the measured need is **~540–800 MiB more** than what fits. Freeing a few hundred MiB only moves the OOM later.
- The two big guest-side blocks (guest arenas ~1.55 GiB, GPU heaps + placed resources ~1.9 GiB) and the fixed host/PE/heap block (~0.74 GiB) are live data, not cache. The frontend (`Menu2::RootGame` and `preload-list-main-menu`) is never unloaded by the engine, and the prologue preload is issued from the main menu itself.

## Where the memory goes at OOM

Measured with `GET /api/one-s-mem` + `one-diag` in .553–.555 (values in MiB; `commit_private` 5,060–5,032, `one-diag priv` 5,104–5,105).

| block | menú .553 | load, near OOM | notes |
|---|---:|---:|---|
| guest arenas (sum of 7) | 1,349 | 1,497–1,573 | APP_CPU_LP 671–740, CPU_MEM 524–525, LOADING_HEAP 300–305, APP_FLEX 2, PSO_PRE_LOADING 222→0 |
| guest chunks inside the cage, outside arenas | 28 | 382–405 | 46 regions of 4–18 MiB (thread stacks / job chunks); counted in `host_other` by the report |
| GPU heaps materialized (ledger `gpu`) | 618 | 618 | after ram2 + ring128 (was 1,720 in .541) |
| placed resources (`prot404` − 618) | 556 | 1,146–1,428 | texture/render targets created with `CreateCommittedResource2` |
| host fixed `prot4` (PE image, stacks, DLLs/heaps) | 682 | 682 | includes 17×16 MiB `TrtBigStackRunner` stacks before .555; 8–10 after |
| host `prot20` (RX) | 56 | 56 | constant from stage 5 |
| small remainder (host+cage <4 MiB, unlisted) | ~342 | ~650 | residual after the blocks above |
| **total `commit_private`** | **~3,631** | **5,032–5,060** | limit 5,120 |
| deferred pools still logical (not materialized) | 1,342 | 796 | 540 with RenderScale 0.125 + low settings; each 256 MiB pool materializes when the engine starts filling it |

`mapped` (file views: `catalog.bin` ~386 MiB + guest views) sits at 441 MiB and is outside `commit_private`.

At the failure the last allocations are batches of placed resources / PSOs: `CreatePlacedResource`, `CreateCommittedResource2` or `CreateComputePipelineState` return `0x8007000e`, the device is removed with `887a0020`, and the host usually faults with `0xc00000fd` in a worker or the guest faults at `0xc0000005`. The exact symptom varies with the run (`.553` `HALT CreatePlacedResource`, `.554` same, `.555` page-commit fault in `LOADING_HEAP`, P1 `HALT Device removed` after `pso create slow` ~13 s); the ceiling is always the same.

## What the engine does on CONTINUE

Instrumented with log-only cave hooks in .555 (`TaskManagerMainMenu::EndTask` RVA `0x12dc248`, `LoadRegistry::RemoveWantLoad` `0x2307d10`, `LevelMgr::UnloadLevel` `0x22d24e0`, `TaskManager::SpawnPlayerAtContinue` `0x1cbfc58`):

- The same frame SELECT is pressed on CONTINUE: `EndTask` ×1 → `RemoveWantLoad` ×2 (`menu`, `menu-scene`) → `UnloadLevel` ×26 → `ReleaseLoadedVramPages`. The engine **already tears down the menu title levels**; forcing it again is redundant.
- `SpawnPlayerAtContinue` was called **0 times** before the OOM (it runs when the player actor spawns on an already loaded level).
- Memory does not drop at the transition: `priv` 3,140 (STORY) → 3,223 → 3,391 (spinner) → 3,533 (t=5 s). With the P1 preload patch `PSO_PRE_LOADING` is already 0 in the menu, so there is nothing big left to release.
- What stays alive during the whole load is the frontend process `Menu2::RootGame` and the packages preloaded by `PreloadPackageList("preload-list-main-menu")` (~480–556 MiB of placed + UI per the forensic breakdown). `EndTask`'s only UI step over `Menu2::RootGame` is a `ret`; `PackageMgr::ClearPackage` is for login pages. There is no exposed close/destructor to call mid-load, and the loading spinner is drawn by that frontend.

## Levers tried

| lever | effect | verdict |
|---|---|---|
| `ram2` guest GPU budget (upload ring 990→256, texture staging 256→64, readback 64→16 MiB) | −974 MiB `gpu` ledger, −1,044 MiB `commit_private` at the menu; load still reaches the ceiling | works, keep |
| `ring128` (upload ring 256→128) | −128 MiB (`gpu` 746→618); only safe extra GPU cut | works, keep |
| `staging` 64→32/48, `deformer` 162→48, `ring64`, `readback8`, `defer_place=2` | boot stalls or asserts (`Single Frame Upload`, `DeformerBufferAllocatorWin::Initialize`) | discarded |
| lazy native PSO (`.542`) | "Building Shaders" (~100k PSOs; ~19 h serialized native) finishes in ~6.5 min as placeholders compiled on first bind; ~16 PSOs whose blob was already freed fall back to stub (horizontal bands in the menu background) | works, keep |
| `TrtBigStackRunner` reap (`.555`) | 17→8 stacks of 16 MiB: −224 MiB idle release; load goes from ~3 min to ~13 min | works, keep |
| `POST /api/one-s-drop-menu` (`.554`–`.555`) | frees ~0.2 MiB of orphan PSO records, receipts, dedupe refs, tags; plus one stack reap | hygiene only |
| P1 `preload-nop`: NOP the two `PreloadPackageList("preload-list-prologue")` calls (RVA `0x12dc8f0`, `0x12dcb8b`) | menu −415 MiB (`priv` 3,535→3,120; `PSO_PRE_LOADING` 274→0; 99,249→64,819 PSOs), load starts −285 MiB lower, but the engine refills to the same ceiling; survives 27.3 min instead of 13 min, same OOM | not enough |
| P2 probe: force `EndTask` from `SpawnPlayerAtContinue` | function never called before OOM; engine already calls `EndTask` | inert |
| `TEXTURE` budget 3,580→800 MiB (also 3,068 / 1,200) | boot/menu OK with consistent sums, but the engine does not use the row as a placement cap: same ramp, same ceiling, `def` 796 at OOM | discarded |
| `PSO_CACHE` 384→64 MiB | boot assert at ~34 s (`PSO Cache`) | discarded |
| `deferred_vmem_threshold_mb=1` | boot assert in `Single Frame Upload`; keep 16 | discarded |
| `file_arena` (placeholder + `MapViewOfFile3FromApp`) | fails `err=1455 ERROR_COMMITMENT_LIMIT`; writable views count against commit on this console | discarded |
| `scache` 1 GiB (`scache_x=64`, warm preserved, 14,080 hits / 0 miss) | removes the 512 MiB store cap so new prologue compiles persist; does not change the memory ceiling | works, keep |
| `screeninfo.cfg` A/B — `TextureStreaming=1` | menu +247 MiB, dies earlier at t≈155 s | worse |
| `screeninfo.cfg` A/B — `RenderScale=0.25` | menu −172 MiB `priv`, −154 MiB placed; dies at t≈485 s | not enough |
| `screeninfo.cfg` A/B — `RenderScale=0.125` + shadows/refraction/LOD 0 | menu `priv` 2,985, placed 385; materializes one more pool wave (`def` 796→540), survives ~813 s (3.6×), dies at the same ceiling with `def=540` still unmaterialized | not enough |

## What would make the prologue load

The gap is a **hard cap or an unload**, not tuning:

1. Release or cap **~540–800 MiB** inside the guest/engine before it reaches 5,120 MiB: a real hard limit on texture/render-target streaming, unload of the `Menu2::RootGame` frontend and `preload-list-main-menu` packages at CONTINUE (requires engine-side work; no safe API exists), or the remaining host/guest budget rows (`DEFORMER_BUFFER` 162→128 is −34 MiB, `GPU_READBACK_RING` 16→8 is −8 MiB — both minor).
2. The guest-side `LOADING_HEAP`/`APP_CPU_LP`/`CPU_MEM` arenas (~1.55 GiB at OOM) and the 382–405 MiB of guest chunks outside arenas are live working set; `LOADING_HEAP` alone grew 86→305 MiB and `APP_CPU_LP` 523→740 MiB across the load.
3. Nothing in the shader path blocks the load: the SM 5.1 catalog covers 0 of the 25,981 unique level compute shaders, but that no longer matters because the native path compiles the prologue shaders on demand (lazy PSO + scache).

## State of the console at .555

- Package `Cam.TiramisuSaveTest_0.2.54.555_x64__zr4gwe8bkbg0y`, stable config `sm51.cfg` (`md5 209fd23de28c5ef805d16af196aa7e1e`: ram2 + ring128 + `lazy_pso=1` + `scache_x=64` + native DXIL, no P1).
- `screeninfo.cfg` restored to the original (`RenderScale=0.5`, all quality 0; md5 `52c8dc9d31495b4f01d6a86c379d022c`).
- `settings.ini` `deferred_vmem_threshold_mb=16`.
- `D:\DevelopmentFiles\scache2` holds the 1 GiB-capable store (~550 MB used, warm menu entries kept).
- Builds .556–.558 were cfg-only experiments (P1, P2 probe, texture budget, screeninfo A/B); no newer package was built.

## See also

- [Install guide](../INSTALL.md) · [Architecture](architecture.md) · [Main README](../README.md) · [Español](why-no-prologue.es.md)
