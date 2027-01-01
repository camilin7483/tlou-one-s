# Why the prologue does not start (builds .530 → .581)

Build .555 reached the main menu with the native rendered background and loaded the prologue for ~13 minutes before dying at the 5,120 MiB UWP commit ceiling. Builds .556–.570 audited where that memory went and cut the gap until the load ran 30+ minutes in the spinner and died in the next resource wave, ~50–100 MiB short. **Build .573 (H7 zswap) broke that wall**: a user-space pagefile over the guest CPU arenas freed 638 MiB net in one sweep, dropped `guest_commit` from 1,930 to 646 MiB, kept `priv` at a peak of 4,859 MiB and carried the load past the wave where .570 died at t≈96 s, alive at t=400 s with zero faults. The character still never appears on screen: the sweep took 586 s and presents stalled later without a fault. Builds .574–.581 optimize the sweep (64 KiB blocks, dedicated thread, bigger pool) and are still in progress. This page collects the measurements: where the memory goes, what the engine does when CONTINUE is pressed, and every lever that was tried.

## Short answer

- The UWP host on an Xbox One S in Developer Mode gets a hard **5,120 MiB** commit limit (`AppMemoryUsageLimit`; `GlobalMemoryStatusEx` reports `totalPageFile = 5120 MB`, and writable memory-mapped views count against it too).
- At .555 the measured need was **~540–800 MiB** more than what fits, and freeing a few hundred MiB only moved the OOM later.
- The .563 audit showed the big reclaimable block was not textures or PSOs: the host's own committed-resource placement rounded every small resource up to a large heap (**385 MiB wasted at end of load**, 71% of allocations in the 64–256 KiB range). The guest `Buffer` pool assert (a host ASTRA patch limiting `ALLOCATION_RENDER_BUFFER` to 192 MiB) was the next wall.
- `.564` H3 (`defer_place=3`: 4 KiB alignment for small committed resources + 4 MiB `CommSlab` slabs) cut the rounding waste 385 → 68 MiB, freeing 412 MiB `priv` at the menu and 275 MiB at end of load. `pool8` (`patch 2c495b8 0000002000000000`, 512 MiB / 8 chunks) removes the `Buffer` assert.
- With the combo (`defer_place=3` + `pool8` + `rs0125low` + rolling GPU drops) the load survives ~30 min (up to t≈1,813 s) in the spinner. It dies in the resource wave after the PSO phase: 2× 8192² BC4 fmt 80 (42 MiB each) plus ~300–400 resources raise `dcm` 724→1,071 and `priv` 4,974→5,110 in 5–6 s (`HALT CreatePlacedResource 0x8007000e`). The engine is greedy: every MiB freed is consumed and it returns to the same ceiling.
- GPU drops reclaim accounting (1,326–1,497 resources / 658–694 MiB over a run) but in the wave window they do not lower `priv`: slab space stays until the slab empties and large committed resources are retained/reused by the driver. `.569`'s watchdog auto-drop never reached its target, and an aggressive 500 ms age caused device removed `0x887a0001` by dropping resources still in use. About 50–100 MiB short at the wave instant and ~100–300 MiB to finish the wave.
- **H7 zswap (`.571`–`.573`) is the lever that broke the 5,120 MiB ceiling**: a pagefile inside the process for the guest CPU arenas (READONLY pages + VEH; zero pages decommitted, cold pages miniz-compressed into a pool and decommitted; restore on demand). Census: ~92–95 % cold, ~19 % all-zero, ratio ~35 % → ~45 % of the materialized arenas recoverable (~600–680 MiB). Active `c573b` sweep 1 freed **638 MiB net** (155 zero + 719→232 compressed), `guest_commit` 1,930 → 646 MiB, `priv` peak **4,859**; the load passes the wave where .570 died at t≈96 s and stays alive at t=400 s with `faults=0` and 1,731 restores.
- **What is left now**: make the sweep fast (it took 586 s, ~2.6 ms/page, and the 256 MiB pool filled with 35k `nopool` pages) and see whether the load reaches the scene — after t≈154 `pso_live` stays at 6,655 and presents stall around t≈240–400 with no fault. Builds .574–.581 are optimizing the sweep (64 KiB blocks, dedicated thread, pool 1024) and are still in progress; the scene is still not reached.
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
| H7 `zswap` user-space pagefile (`.571`–`.573`, `zswap=2`) | census ~92–95 % cold, ~19 % zero → ~45 % of arenas recoverable (~600–680 MiB); active `c573b` sweep 1 frees 638 MiB net (155 zero + 719→232 compressed), `guest_commit` 1,930→646 MiB, `priv` peak 4,859; load passes the `.570` wave and lives to t=400 s, `faults=0`, 1,731 restores; sweep takes 586 s and the 256 MiB pool fills (`nopool` 35k) | works, keep (optimize sweep) |
| `drop_gpu_auto_*` watchdog (`.569`, 4800/4400/500/500) | 35 passes / 782 res / 390 MiB never reached the 4400 target; aggressive 500 ms age caused device removed `0x887a0001` (dropped resources still in use); dropping large committed resources does not lower `priv` in the wave window | not enough |

## What would make the prologue load

The commit wall is no longer the blocker at the 5,120 MiB mark — H7 zswap frees 638 MiB net and keeps the process alive with `priv` ≤ 4,859 MiB. What remains:

1. **Make the sweep fast and finish the job.** The `.573` sweep took 586 s (miniz on 4 KiB pages, ~2.6 ms/page) and only completed 1 of 24 scheduled sweeps; the 256 MiB pool filled after 719 MiB of input. Builds .574–.581 move to 64 KiB blocks, a dedicated worker thread and a 1,024 MiB pool (fast sweep measured at ~40–50 s for 1,199 MiB in evidence). Wait for a report before claiming results.
2. **Reach the scene.** Even with memory healthy, `.573` never advanced past the spinner: `pso_live` stayed at 6,655 after t≈154 and presents froze around t≈240–400 without any guest fault. Whether that is the known presents flake or a zswap interaction is still open.
3. Beyond that: a real hard limit on texture/render-target streaming or unloading the `Menu2::RootGame` frontend and `preload-list-main-menu` packages at CONTINUE (requires engine-side work; no safe API exists) is no longer on the critical path.

## State of the console at .570

- Package `Cam.TiramisuSaveTest_0.2.54.581_x64__zr4gwe8bkbg0y` built 1 January 2027 (MSIX snapshot sha256 `3743361c2235cd3fe573893312266fe326e9a370a22d5634fbc108d3c540ac45`, 156,274,817 B); deploy581 was running at snapshot time.
- Release `sm51.cfg` (recommended zswap combo): `defer_place=3`, `patch 2c495b8 0000002000000000` (`pool8`, 512 MiB / 8 chunks), ram2 + ring128, `lazy_pso=1`, `scache_x=64`, native DXIL, `zswap=2` fast codec (`zswap_level=1`, `zswap_codec=2`, `zswap_pool_mb=1024`, `zswap_high_mb=3900`, `zswap_sweep_s=12`, `zswap_window_ms=4000`).
- `screeninfo.cfg` `rs0125low`: `RenderScale=0.125` with shadows/refraction/LOD 0.
- `D:\DevelopmentFiles\scache2` holds the 1 GiB-capable store.
- Measured zswap results are from `.573` (`c573b`, `plan-zswap.md`): 638 MiB net freed, `priv` peak 4,859, alive at t=400 s, no scene. `.574`–`.581` evidence shows the fast sweep at ~40–50 s for 1,199 MiB and intermittent `Single Frame Upload` / a `.579` corruption assert; those are in progress and not attributed.
- Console incident: reinstalling the same package version via WDP uninstalls and wipes LocalState (profile + save); the profile was rebuilt with New Game and `CONTINUE/Prologue` returned. Always ship a new build version.

## See also

- [Install guide](../INSTALL.md) · [Architecture](architecture.md) · [Main README](../README.md) · [Español](why-no-prologue.es.md)
