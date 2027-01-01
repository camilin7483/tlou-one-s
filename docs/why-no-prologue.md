# Why the prologue does not start (builds .530 → .570)

Build .555 reached the main menu with the native rendered background and loaded the prologue for ~13 minutes before dying at the 5,120 MiB UWP commit ceiling. Builds .556–.569 audited where that memory went and cut the gap until the load runs for 30+ minutes in the spinner and dies in the next resource wave, ~50–100 MiB short. Build .570 (shared dummy + slab reclaim) was installed on 31 December at 23:28; its results were still in progress when this page was written. The character never appears on screen. This page collects the measurements: where the memory goes, what the engine does when CONTINUE is pressed, and every lever that was tried.

## Short answer

- The UWP host on an Xbox One S in Developer Mode gets a hard **5,120 MiB** commit limit (`AppMemoryUsageLimit`; `GlobalMemoryStatusEx` reports `totalPageFile = 5120 MB`, and writable memory-mapped views count against it too).
- At .555 the measured need was **~540–800 MiB** more than what fits, and freeing a few hundred MiB only moved the OOM later.
- The .563 audit showed the big reclaimable block was not textures or PSOs: the host's own committed-resource placement rounded every small resource up to a large heap (**385 MiB wasted at end of load**, 71% of allocations in the 64–256 KiB range). The guest `Buffer` pool assert (a host ASTRA patch limiting `ALLOCATION_RENDER_BUFFER` to 192 MiB) was the next wall.
- `.564` H3 (`defer_place=3`: 4 KiB alignment for small committed resources + 4 MiB `CommSlab` slabs) cut the rounding waste 385 → 68 MiB, freeing 412 MiB `priv` at the menu and 275 MiB at end of load. `pool8` (`patch 2c495b8 0000002000000000`, 512 MiB / 8 chunks) removes the `Buffer` assert.
- With the combo (`defer_place=3` + `pool8` + `rs0125low` + rolling GPU drops) the load survives ~30 min (up to t≈1,813 s) in the spinner. It dies in the resource wave after the PSO phase: 2× 8192² BC4 fmt 80 (42 MiB each) plus ~300–400 resources raise `dcm` 724→1,071 and `priv` 4,974→5,110 in 5–6 s (`HALT CreatePlacedResource 0x8007000e`). The engine is greedy: every MiB freed is consumed and it returns to the same ceiling.
- GPU drops reclaim accounting (1,326–1,497 resources / 658–694 MiB over a run) but in the wave window they do not lower `priv`: slab space stays until the slab empties and large committed resources are retained/reused by the driver. `.569`'s watchdog auto-drop never reached its target, and an aggressive 500 ms age caused device removed `0x887a0001` by dropping resources still in use. About 50–100 MiB short at the wave instant and ~100–300 MiB to finish the wave.
- The frontend (`Menu2::RootGame` and `preload-list-main-menu`) is still never unloaded by the engine, and `SpawnPlayerAtContinue` has never been observed.

## Where the memory goes

At the `.568b` failure (long pool8 + `defer_place=3` + `rs025` + rolling drops run, 33 min, t=1,813 s after CONTINUE):

| value | at failure | notes |
|---|---:|---|
| `priv` (commit_private) | 5,108 MiB | limit 5,120; `used` 4,944 |
| `dcm` (deferred committed) | 1,336 MiB | rose 724→1,071 during the final 5–6 s wave |
| `def` (logical deferred pools unmaterialized) | 284 MiB | still not materialized at failure |
| `pso_live` | 9,533 | ~6,557 are catalog/static; lazy records only ~650 (~110 real) after the .563 census |
| `comm_mib` / `comm_live` | 547 MiB / 12,844 | small committed resources held in 4 MiB slabs |
| `Buffer` guest pool | 489 / 512 MiB used | 22 MiB free; 512 MiB since `pool8` (was 192 MiB / 3 chunks) |
| `gpu` ledger | 758 MiB | was 618 before `pool8` |
| drops | 1,497 resources / 694 MiB | rolling `mark_ms=0` drops over the run |

The `.563` audit values before H3 (menu → end of load): committed-resource rounding waste 130 → 385 MiB (50% of allocations); the `<4 MiB` small-resource block 429 → 661–673 MiB (~99% `MEM_PRIVATE prot=4`, not GPU); PSO census 1,750 → 7,206 live (catalog/static ~6,557, lazy ~650 records/≈110 real, so lazy eviction is not a lever). A GPU drop in the menu (2,195–2,238 resources) returned −284/−289 MiB `priv` immediately (−388 at 20 s, `host_other`), but dropping while the menu draws removes the device.

`mapped` (file views: `catalog.bin` ~386 MiB + guest views) sits at 441 MiB throughout and is outside `commit_private`; the .561 audit confirmed `scache` retains ~0 MiB of RAM (file I/O, no mappings).

At the failure the last allocations are the wave's placed resources. The exact symptom varies with the run: `.555` guest page-commit fault in `LOADING_HEAP` (`0xc0000005`), `c567d` `Buffer` assert (`[F:56576 T:402653184]`), `c568b` `HALT CreatePlacedResource 0x8007000e` → guest fault `+0x1ee183c`, warm runs a `Single Frame Upload` assert (5,505,280 B, `dynamic-buffer.cpp:50`); `c569a` device removed `0x887a0001` invalid-call from the aggressive auto-drop. The ceiling is always the same.

## What the engine does on CONTINUE

Instrumented with log-only cave hooks in .555 (`TaskManagerMainMenu::EndTask` RVA `0x12dc248`, `LoadRegistry::RemoveWantLoad` `0x2307d10`, `LevelMgr::UnloadLevel` `0x22d24e0`, `TaskManager::SpawnPlayerAtContinue` `0x1cbfc58`):

- The same frame SELECT is pressed on CONTINUE: `EndTask` ×1 → `RemoveWantLoad` ×2 (`menu`, `menu-scene`) → `UnloadLevel` ×26 → `ReleaseLoadedVramPages`. The engine **already tears down the menu title levels**; forcing it again is redundant.
- `SpawnPlayerAtContinue` was called **0 times** before the failure (it runs when the player actor spawns on an already loaded level); still not observed through .569.
- Memory does not drop at the transition: `priv` 3,140 (STORY) → 3,223 → 3,391 (spinner) → 3,533 (t=5 s). With the P1 preload patch `PSO_PRE_LOADING` is already 0 in the menu, so there is nothing big left to release.
- What stays alive during the whole load is the frontend process `Menu2::RootGame` and the packages preloaded by `PreloadPackageList("preload-list-main-menu")`. `EndTask`'s only UI step over `Menu2::RootGame` is a `ret`; `PackageMgr::ClearPackage` is for login pages. There is no exposed close/destructor to call mid-load, and the loading spinner is drawn by that frontend.

## Levers tried

| lever | effect | verdict |
|---|---|---|
| `ram2` guest GPU budget (upload ring 990→256, texture staging 256→64, readback 64→16 MiB) | −974 MiB `gpu` ledger, −1,044 MiB `commit_private` at the menu; load still reaches the ceiling | works, keep |
| `ring128` (upload ring 256→128) | −128 MiB (`gpu` 746→618); only safe extra GPU cut | works, keep |
| `staging` 64→32/48, `deformer` 162→48, `ring64`, `readback8`, `defer_place=2` | boot stalls or asserts (`Single Frame Upload`, `DeformerBufferAllocatorWin::Initialize`) | discarded |
| lazy native PSO (`.542`) | "Building Shaders" (~100k PSOs; ~19 h serialized native) finishes in ~6.5 min as placeholders compiled on first bind; ~16 PSOs whose blob was already freed fall back to stub | works, keep |
| `TrtBigStackRunner` reap (`.555`) | 17→8 stacks of 16 MiB: −224 MiB idle release; load goes from ~3 min to ~13 min | works, keep |
| `POST /api/one-s-drop-menu` (`.554`–`.555`) | frees ~0.2 MiB of orphan PSO records, receipts, dedupe refs, tags; plus one stack reap | hygiene only |
| P1 `preload-nop`: NOP the two `PreloadPackageList("preload-list-prologue")` calls (RVA `0x12dc8f0`, `0x12dcb8b`) | menu −415 MiB (`PSO_PRE_LOADING` 274→0; 99,249→64,819 PSOs), load starts −285 MiB lower, engine refills to the same ceiling; survives 27.3 min | not enough |
| P2 probe: force `EndTask` from `SpawnPlayerAtContinue` | function never called before OOM; engine already calls `EndTask` | inert |
| `TEXTURE` budget 3,580→800 MiB (also 3,068 / 1,200) | engine does not use the row as a placement cap: same ramp, same ceiling | discarded |
| `PSO_CACHE` 384→64 MiB | boot assert at ~34 s (`PSO Cache`) | discarded |
| `deferred_vmem_threshold_mb=1` | boot assert in `Single Frame Upload`; keep 16 | discarded |
| `file_arena` (placeholder + `MapViewOfFile3FromApp`) | fails `err=1455 ERROR_COMMITMENT_LIMIT` | discarded |
| `scache` 1 GiB (`scache_x=64`) | removes the 512 MiB store cap; the PSO phase that took ~27 min cold (~423 native PSOs, 13.6/min) completes in ~13 s warm (`AddLocal` 293, `val` 589→597 MB, same 440 PSOs) | works, keep |
| H6a `CPU_MEM` 1,792→1,092 (`.559`–`.560`) | boot asserts on `Static PSARC` with Static PSARC 32 MiB; boots with Static 11 MiB but ~0 MiB gain | not a lever |
| H6b `DEFORMER` 128 | asserts in `DeformerBufferAllocatorWin::Initialize` | discarded |
| H4 `scache` RAM | ~0 MiB retained (file I/O, no mappings); `mapped_mb=441` constant | not a lever |
| H3 `defer_place=3` + `CommSlab` + 4 KiB small align (`.563`–`.564`) | rounding waste 385→68 MiB (12%), placements 762→545, `priv` menu −412 MiB (3,155→2,743), end load −275 MiB (4,521→4,246); driver grants 7,851 / denies 1,316 | works, keep |
| `pool8`: `patch 2c495b8 0000002000000000` (512 MiB / 8 chunks) | removes the guest `Buffer` assert (`vertex-stream.cpp:106`); load survives t≈78→490 s then dies at commit ceiling; other row values (±) break boot | works, keep |
| GPU drop in CONTINUE (H2, `.565`–`.568`) | safe, saves ~180–185 MiB `host_other`; in the menu it removes the device; with H3 only ~430–770 MiB are candidates and slabs are not; rolling `mark_ms=0` drops release 1,326–1,497 res / 658–694 MiB per run but `priv` does not drop in the wave window | not enough |
| `drop_gpu_auto_*` watchdog (`.569`, 4800/4400/500/500) | 35 passes / 782 res / 390 MiB never reached the 4400 target; aggressive 500 ms age caused device removed `0x887a0001` (dropped resources still in use); dropping large committed resources does not lower `priv` in the wave window | not enough |

## What would make the prologue load

1. Close the last **~50–100 MiB** at the wave instant (~100–300 MiB to finish the wave; the original plan estimated 540–800 MiB for the whole prologue): reclaim the slab space and committed resources that drops already release in accounting so `priv` actually falls during the 10–20 s wave. `.570` (shared dummy + slab reclaim) targets this; its results were still in progress. Beyond that: a real hard limit on texture/render-target streaming or unloading the `Menu2::RootGame` frontend and `preload-list-main-menu` packages at CONTINUE (requires engine-side work; no safe API exists).
2. The guest-side `LOADING_HEAP`/`APP_CPU_LP`/`CPU_MEM` arenas and chunks outside arenas remain live working set; `dcm` grows to 1,100–1,336 MiB and `def` sits at 284 MiB.
3. Nothing in the shader path blocks the load: the warm `scache` compresses the PSO phase from ~27 min to ~13 s, and lazy PSOs removed pipeline creation as the boot bottleneck.

## State of the console at .570

- Package `Cam.TiramisuSaveTest_0.2.54.570_x64__zr4gwe8bkbg0y` installed 31 December 2026 ~23:28 local. MSIX snapshot sha256 `2e245a7101f00adbf5613dd1a1a12e72c1e3e0f2b71d212d330d93c2d6d32356` (156,251,983 B).
- `sm51.cfg` `md5 e4646253235d0d9db3becc57af6850de`: `defer_place=3`, `patch 2c495b8 0000002000000000` (512 MiB / 8 chunks), ram2 + ring128, `lazy_pso=1`, `scache_x=64`, native DXIL, no P1.
- `screeninfo.cfg` `md5 50065ee544b76f446cd397379395ff97`: `RenderScale=0.125` with shadows/refraction/LOD 0 (`rs0125low`).
- `settings.ini` with `deferred_vmem_threshold_mb=16`.
- `D:\DevelopmentFiles\scache2` holds the 1 GiB-capable store.
- `.570` (shared dummy + slab reclaim) was installed but has no result report yet; the last measured runs are `.568` (combo) and `.569` (drop gates + watchdog auto-drop).

## See also

- [Install guide](../INSTALL.md) · [Architecture](architecture.md) · [Main README](../README.md) · [Español](why-no-prologue.es.md)
