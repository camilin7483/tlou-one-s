# Why the prologue does not start yet (builds .530 → .584)

At build .584 the prologue finally renders a frame on the console, but the run still does not become playable. H7 zswap with the fast sweep (64 KiB blocks, LZ4, 1,024 MiB pool) plus per-thread suspend during restore (`zswap_suspend=1`) carried the load through the PSO phase (`pso_live` ~9,547) and the resource wave (`dcm` 1,346, `cmb` 1,041, `def` 284, `priv` 5,106 MiB) with zero corruption and zero lost pages. Run `c584h_2` (`sm51.aggr3.cfg`) then **rendered the prologue frame** at t≈195 s after CONTINUE (capture below) and died about two seconds later on the intermittent `Single Frame Upload` assertion (`dynamic-buffer.cpp:50`, 5,505,280 B), a flake also seen in `.570` without zswap. The scene has not advanced beyond that frame; retries were in progress at publication. Later runs (`c584h_3`, `c584j`) also exposed a guest logical cap in `LoadingHeap::Alloc()` once the resource wave proceeds. This page collects the measurements: where the memory goes, what the engine does when CONTINUE is pressed, and every lever that was tried.

![Build .584 first rendered prologue frame](shot-584-prologue.png)

First rendered prologue frame, build .584 (1 January 2027): Sarah in bed in the dark bedroom, with heavy mesh/dither artifacts. Captured at t≈195 s after CONTINUE in `c584h_2`; the process died at t≈197 s on the `Single Frame Upload` assertion.

## Short answer

- The UWP host on an Xbox One S in Developer Mode gets a hard **5,120 MiB** commit limit (`AppMemoryUsageLimit`; `GlobalMemoryStatusEx` reports `totalPageFile = 5120 MB`, and writable memory-mapped views count against it too).
- At .555 the measured need was **~540–800 MiB** more than what fits, and freeing a few hundred MiB only moved the OOM later.
- The .563 audit showed the big reclaimable block was not textures or PSOs: the host's own committed-resource placement rounded every small resource up to a large heap (**385 MiB wasted at end of load**, 71% of allocations in the 64–256 KiB range). The guest `Buffer` pool assert (a host ASTRA patch limiting `ALLOCATION_RENDER_BUFFER` to 192 MiB) was the next wall.
- `.564` H3 (`defer_place=3`: 4 KiB alignment for small committed resources + 4 MiB `CommSlab` slabs) cut the rounding waste 385 → 68 MiB, freeing 412 MiB `priv` at the menu and 275 MiB at end of load. `pool8` (`patch 2c495b8 0000002000000000`, 512 MiB / 8 chunks) removes the `Buffer` assert.
- With the combo (`defer_place=3` + `pool8` + `rs0125low` + rolling GPU drops) the load survives ~30 min (up to t≈1,813 s) in the spinner. It dies in the resource wave after the PSO phase: 2× 8192² BC4 fmt 80 (42 MiB each) plus ~300–400 resources raise `dcm` 724→1,071 and `priv` 4,974→5,110 in 5–6 s (`HALT CreatePlacedResource 0x8007000e`). The engine is greedy: every MiB freed is consumed and it returns to the same ceiling.
- GPU drops reclaim accounting (1,326–1,497 resources / 658–694 MiB over a run) but in the wave window they do not lower `priv`: slab space stays until the slab empties and large committed resources are retained/reused by the driver. `.569`'s watchdog auto-drop never reached its target, and an aggressive 500 ms age caused device removed `0x887a0001` by dropping resources still in use. About 50–100 MiB short at the wave instant and ~100–300 MiB to finish the wave.
- **H7 zswap (`.571`–`.573`) broke the 5,120 MiB ceiling**: a pagefile inside the process for the guest CPU arenas (READONLY pages + VEH; zero blocks decommitted, cold blocks compressed into a pool and decommitted; restore on demand). Census: ~92–95 % cold, ~19 % all-zero, ratio ~35 % → ~45 % of the materialized arenas recoverable (~600–680 MiB). Active `c573b` sweep 1 freed **638 MiB net** (155 zero + 719→232 compressed), `guest_commit` 1,930 → 646 MiB, `priv` peak 4,859; it carried the load past the wave where .570 died at t≈96 s.
- **`.574`–`.581` fast sweep** replaced 4 KiB pages with 64 KiB blocks, a dedicated worker thread, LZ4 (`zswap_codec=2`) and a 1,024 MiB pool: 947–1,127 MiB cold processed in **29–43 s** (LZ4 ratio 0.37–0.41, pool 333–442 MiB, **735–888 MiB net per sweep**, `guest_commit` 199–459 MiB against the 1,930 baseline).
- **`.582`** added a per-slot CRC (`corrupt=`), `zswap_skip_base` and `zswap_cool_sweeps`: `c582a` kept `corrupt=0` through seq8 (`rst_comp=6872`, `lost=0`, `fail=0`), proving the codec and table byte-exact and pointing at a **memory race in restore** (another thread reads zeros or loses a write while the block is committed and copied). `cool=255` reduced restores but did not remove the failure. **`.583`** `NtSuspendProcess` hung the process and was discarded.
- **`.584` per-thread suspend** (`zswap_suspend=1`: `ntdll!NtGetNextThread` + `SuspendThread`/`ResumeThread` around restore commit+copy) removed the corruption: `corrupt=0`, `lost=0`, `fail=0`, `susp_fail=0`, **0 poison in >12 runs**. The guest completes the PSO phase (`pso_live` ~9,532–9,548) and reaches the resource wave (`cmb` ~1,041, `dcm` 1,346–1,435, `def` 284, `priv` 4.6–5.1k). GPU drops with `mark=1` or rolling were discarded: they end in device removed `0x887a0005`/`0x887a0001` (t≈147–156 s).
- **`c584h_2` rendered the prologue frame** (`docs/shot-584-prologue.png`; seq1 `comp_in=998M comp_out=362M` in 34.7 s plus 126M zero; seq16 `susp_ok=17006 susp_fail=0 corrupt=0 lost=0 fail=0`; at t=195 `priv` 5,106, `used` 4,873, `pso_live` 9,547, `dcm` 1,346, `cmb` 1,041, `def` 284, `Buffer` 489/512). It died at t≈197 (drive `t_end`=202) on `*** ASSERTION: pData / Allocation failed: 5505280 bytes 256 aligned in ndlib/render/ngen/dynamic-buffer.cpp:50. Single Frame Upload` → `FATAL VEH: unhandled exception 0x80000003 in tid=2088 at 000001E2771B4189` (`tlou-i-l.exe+0x3b4189`). The flake occurs in roughly half the runs and also in `.570` without zswap. **The scene does not advance beyond this frame; retries were in progress.**
- Later `.584` runs (`c584h_3`, `c584j`) hit a **guest logical cap**: `LoadingHeap::Alloc() - Out of main level heap memory!` at `+0x1ee2f4c`. The exe budget table (`RVA 0x2c47f90`, rows `{id,kind,size,align,name}`) has row 19 (`id 0x55`, kind 6) `LOADING_HEAP = 2,032 MiB` at RVA `0x2c481f8`; the engine asserts when its logical arena fills even if only ~620–920 MiB are materialized. Patching the row cfg-only requires bumping `APP_CPU_LP` (row 1, `0x2c47fb8`) and the platform constant (`0x3b23ad`) by the same delta. With **+1,024 MiB** (`sm51.lh3g2.cfg`) the load reaches t=229 s (pso 8,654, `priv` 4,247) before the same assert; +1,536/+2,048 MiB stayed stuck at the Firefly logo while the GPU was dirty from earlier device removals — after a real reboot the `sm51.lh4g.cfg` (+2,048) run `c584q` was in progress at publication.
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

At the `.584h_2` rendered frame (t=195 s, 2 s before death): `priv` 5,106 MiB, `used` 4,873, `pso_live` 9,547, `dcm` 1,346, `cmb` 1,041, `def` 284, `Buffer` 489/512 used. The fast zswap sweep moved far more than the `.573` single sweep: seq1 compressed 998 MiB of input to 362 MiB in 34.7 s and freed 126 MiB of zero blocks; `guest_commit` across fast-sweep runs sits at 199–459 MiB against the 1,930 baseline, with the pool at 333–442 MiB and 735–888 MiB net freed per sweep. The memory ceiling is no longer what stops the load at the frame; the `Single Frame Upload` assert and the `LoadingHeap` logical cap are.

The `.563` audit values before H3 (menu → end of load): committed-resource rounding waste 130 → 385 MiB (50% of allocations); the `<4 MiB` small-resource block 429 → 661–673 MiB (~99% `MEM_PRIVATE prot=4`, not GPU); PSO census 1,750 → 7,206 live (catalog/static ~6,557, lazy ~650 records/≈110 real, so lazy eviction is not a lever). A GPU drop in the menu (2,195–2,238 resources) returned −284/−289 MiB `priv` immediately (−388 at 20 s, `host_other`), but dropping while the menu draws removes the device.

`mapped` (file views: `catalog.bin` ~386 MiB + guest views) sits at 441 MiB throughout and is outside `commit_private`; the .561 audit confirmed `scache` retains ~0 MiB of RAM (file I/O, no mappings).

At the earlier OOM failures the last allocations were the wave's placed resources. The exact symptom varies with the run: `.555` guest page-commit fault in `LOADING_HEAP` (`0xc0000005`), `c567d` `Buffer` assert (`[F:56576 T:402653184]`), `c568b` `HALT CreatePlacedResource 0x8007000e` → guest fault `+0x1ee183c`, warm runs a `Single Frame Upload` assert (5,505,280 B, `dynamic-buffer.cpp:50`); `c569a` device removed `0x887a0001` invalid-call from the aggressive auto-drop. At `.584` the commit ceiling is gone: the run that renders the frame dies on `Single Frame Upload` (`0x80000003` at `tlou-i-l.exe+0x3b4189`), and runs that keep the wave going hit `LoadingHeap::Alloc() - Out of main level heap memory!`.

## What the engine does on CONTINUE

Instrumented with log-only cave hooks in .555 (`TaskManagerMainMenu::EndTask` RVA `0x12dc248`, `LoadRegistry::RemoveWantLoad` `0x2307d10`, `LevelMgr::UnloadLevel` `0x22d24e0`, `TaskManager::SpawnPlayerAtContinue` `0x1cbfc58`):

- The same frame SELECT is pressed on CONTINUE: `EndTask` ×1 → `RemoveWantLoad` ×2 (`menu`, `menu-scene`) → `UnloadLevel` ×26 → `ReleaseLoadedVramPages`. The engine **already tears down the menu title levels**; forcing it again is redundant.
- `SpawnPlayerAtContinue` was called **0 times** before the failure (it runs when the player actor spawns on an already loaded level); still not observed through .584.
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
| H7 `zswap` user-space pagefile (`.571`–`.573`, `zswap=2`) | census ~92–95 % cold, ~19 % zero → ~45 % of arenas recoverable (~600–680 MiB); active `c573b` sweep 1 frees 638 MiB net (155 zero + 719→232 compressed), `guest_commit` 1,930→646 MiB, `priv` peak 4,859; load passes the `.570` wave and lives to t=400 s, `faults=0`, 1,731 restores; sweep takes 586 s and the 256 MiB pool fills (`nopool` 35k) | works, keep |
| fast zswap sweep `.574`–`.581` (64 KiB blocks, worker thread, LZ4, pool 1024) | 947–1,127 MiB cold in 29–43 s; LZ4 ratio 0.37–0.41, pool 333–442 MiB, net 735–888 MiB/sweep, `guest_commit` 199–459 MiB vs 1,930; fixes along the way: `.574` `lz_ht` size, `.576` `VirtualAlloc`/`VirtualFree` hooks, `.577` armed bits/READONLY, `.578` partial `forget_range`, `.579` `prepare_data_range` + READONLY-only VEH, `.580` decompress to `Z.io` before commit+copy, `.581` cooldown (`cool[]`) | works, keep |
| `.582` CRC + skip/cool (`ZsSlot.crc`, `corrupt=`, `zswap_skip_base`, `zswap_cool_sweeps`) | `c582a` kept `corrupt=0` through seq8 (`rst_comp=6872`, `lost=0`, `fail=0`): codec/table byte-exact, the poison is a restore memory race; `cool=255` reduces restores but not the failure | diagnostic, keep |
| `.583` `NtSuspendProcess` around restore | hung the process at the first restore (host API dead, guest frozen) | discarded |
| `.584` per-thread suspend (`zswap_suspend=1`: `ntdll!NtGetNextThread` + `SuspendThread`/`ResumeThread`, opt-in) | `corrupt=0`, `lost=0`, `fail=0`, `susp_fail=0`, 0 poison in >12 runs; completes PSO phase (`pso_live` ~9,532–9,548) and reaches the resource wave (`cmb` ~1,041, `dcm` 1,346–1,435, `def` 284); `c584h_2` renders the prologue frame, then dies on the flaky `Single Frame Upload` assert | works, keep |
| GPU drops with `mark=1` / rolling at `.584` | `c584d`/`c584e`/`c584f` drop 2,725 resources / 116–124 MiB but hit device removed `0x887a0005`/`0x887a0001` at t≈147–156 (engine uses dropped resources in persistent command lists) | discarded |
| `LOADING_HEAP` row 19 +1,024 MiB (`sm51.lh3g2.cfg`, plus `APP_CPU_LP` `0x2c47fb8` and platform constant `0x3b23ad`) | boots and extends the load from t=114 to t=229 s (pso 8,654, `priv` 4,247) before the same `LoadingHeap::Alloc()` assert; +1,536/+2,048 MiB stuck at the Firefly logo before reboot, `sm51.lh4g.cfg` (+2,048) in progress after a real reboot | partial, under test |
| `drop_gpu_auto_*` watchdog (`.569`, 4800/4400/500/500) | 35 passes / 782 res / 390 MiB never reached the 4400 target; aggressive 500 ms age caused device removed `0x887a0001` (dropped resources still in use); dropping large committed resources does not lower `priv` in the wave window | not enough |

## What would make the prologue load

The 5,120 MiB commit wall is no longer the blocker: the fast zswap sweep frees 735–888 MiB net per sweep and the per-thread suspend keeps the restore race out. What remains:

1. **Get past the flaky `Single Frame Upload` assert and confirm the load advances past the first frame.** `c584h_2` rendered the prologue frame at t≈195 s and died at t≈197 s on `*** ASSERTION: pData / Allocation failed: 5505280 bytes 256 aligned in ndlib/render/ngen/dynamic-buffer.cpp:50. Single Frame Upload` (`FATAL VEH 0x80000003` at `tlou-i-l.exe+0x3b4189`). The same flake appears in roughly half the runs and in `.570` without zswap; retries in progress were trying to catch a run that survives it.
2. **Clear the guest logical cap in `LoadingHeap::Alloc()`.** Once the resource wave runs, later `.584` runs (`c584h_3`, `c584j`) assert `LoadingHeap::Alloc() - Out of main level heap memory!` at `+0x1ee2f4c`: budget row 19 `LOADING_HEAP` 2,032 MiB at RVA `0x2c481f8`, with `APP_CPU_LP` (`0x2c47fb8`) and the platform constant (`0x3b23ad`) raised by the same delta. +1,024 MiB extends the load to t=229 s; larger bumps are under test.
3. **Reach a stable scene.** Confirm the prologue advances, accepts input and saves; the frontend is still never unloaded and `SpawnPlayerAtContinue` has not been observed.

## State of the console at .584

- Package `Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y` built 1 January 2027 (MSIX snapshot sha256 `e88a173d1dd5f0356512e0bbb57eefe820c51f5ffc91cbca7c44d51703052f57`, 156,277,859 B); `deploy584` was running retries (`c584i`/`c584o`/`c584p`/`c584q`, latest under `sm51.lh4g.cfg` after a real reboot) at snapshot time.
- Release `sm51.cfg` (`sm51.aggr3.cfg`, md5 `5031ca7cc23b221fad95f3740a135ffc`, 1,441 B): `defer_place=3`, `patch 2c495b8 0000002000000000` (`pool8`, 512 MiB / 8 chunks), ram2 + ring128, `lazy_pso=1`, `scache_x=64`, native DXIL, `zswap=2` fast codec (`zswap_level=1`, `zswap_codec=2`, `zswap_pool_mb=1024`, `zswap_high_mb=3900`, `zswap_sweep_s=8`, `zswap_window_ms=1000`, `zswap_suspend=1`, `zswap_cool_sweeps=3`).
- `screeninfo.cfg` `rs0125low` (`screeninfo.rs0125low.cfg`, md5 `50065ee544b76f446cd397379395ff97`, 1,835 B): `RenderScale=0.125` with shadows/refraction/LOD 0.
- `D:\DevelopmentFiles\scache2` holds the 1 GiB-capable store.
- Measured results at `.584` are from `c584h_2` (`deploy584/evidence`): prologue frame rendered at t≈195 s (`docs/shot-584-prologue.png`); died at t≈197 s on the `Single Frame Upload` assert. Later runs hit `LoadingHeap::Alloc()` as the next wall. Retries in progress; no run is known to advance past the first frame.
- Console incident: reinstalling the same package version via WDP uninstalls and wipes LocalState (profile + save); the profile was rebuilt with New Game and `CONTINUE/Prologue` returned. Always ship a new build version.

## See also

- [Install guide](../INSTALL.md) · [Architecture](architecture.md) · [Main README](../README.md) · [Español](why-no-prologue.es.md)
