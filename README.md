# The Last of Us Part I on Xbox One S

Xbox One S compatibility research with Tiramisu UWP

**Status on 28 December 2026 · Build .381 · Main menu reached. Prologue, gameplay and audio remain unverified.** The PC version runs through an experimental compatibility host in Xbox Developer Mode. After the first-run setup screens (LANGUAGE, GAME DATA, BRIGHTNESS, ADJUSTMENTS), the console renders the boot logos and reaches The Last of Us Part I main menu when the suspected old-pool compute shaders are replaced by stubs and the catalog-only path is used. The shader catalog has 9,940 entries, and the main menu still reports background shader building at 26% / 36%. This project is independent of the game and console publishers.

[Console evidence](#console-evidence) · [What remains](#what-remains) · [Sample data](docs/run-81.csv) · [Build .327 samples](docs/run-327.csv) · [Español](README.es.md)

### Demo

| Build .81 at 184 seconds | Same run at 663 seconds |
| --- | --- |
| ![Firefly emblem facing the camera on the black loading screen](docs/pendant.png) | ![The pendant seen edge-on over eleven minutes into the same run](docs/last-frame.png) |

The pendant keeps turning. The difference between these frames shows why a growing presentation counter alone cannot establish progress toward the menu.

![Firefly pendant loading screen from build .327 on Xbox One S](docs/shot-327.png)

Build .327 loading screen, 26 December 2026. Same scene, now drawn through the native DXIL path instead of the SM 5.1 translation catalog.

![Riley Abel tag loading screen from build .349 on Xbox One S](docs/shot-349.png)

Build .349 loading screen, 26 December 2026. The loader now progresses past the first loading stage quickly; the screen shows the Riley Abel tag while the catalog path runs.

![LANGUAGE setup screen from build .380 on Xbox One S](docs/shot-381-language.png)

Build .380 first-run LANGUAGE screen, 28 December 2026. Remote keyboard input selected CONTINUE to reach GAME DATA, BRIGHTNESS and ADJUSTMENTS.

![The Last of Us Part I main menu reached with build .381 on Xbox One S](docs/shot-381-menu.png)

Build .381 main menu, 28 December 2026. The list shows THE LAST OF US, LEFT BEHIND, OPTIONS, EXTRAS and QUIT TO DESKTOP; the corner reports "Building Shaders: Main Story 26% | Left Behind 36%". The background is black in this capture because most computed lighting passes are stubbed.

## What changed

| Build | What the team observed | What it tells us |
| --- | --- | --- |
| .67 | Shader 395_0 created its pipeline and the audio engine initialized. Loading continued for over 24 minutes. | Those earlier errors no longer explain the full wait. |
| .68 | The host moved audio refill notifications to the device clock. In seven sampled log excerpts, all 18 visible packets contained 508–553 frames. In three .67 excerpts, 105 of 106 contained just 1–6. | The refill loop improved. The sampled audio was still silent. |
| .69 | A file cursor fix and a virtual Enter test left the loading screen visible for over seven minutes. | Neither experiment established the cause. The trace still showed physical controller routing. |
| .70–.74 | Instrumentation located a main-thread wait inside CommonGameInit. The renderer distributed shader loading in batches of 128. | A waiting thread can coexist with active shader work. |
| .81 | The trace went beyond render-b through deformer, wait-core and post. All six initialization markers appeared. | The earlier wait is no longer the last visible milestone. The next transition needs tracing. |
| .82 | The console selected the new package and accepted a launch request. | The .81 measurements below belong to a separate run. |
| .170–.324 | A custom offline toolchain (dxil-spirv, a patched SPIRV-Cross `convert3`, D3DCompiler under Wine, plus preparation, validation and injection scripts) translated hundreds of Shader Model 6.0 pixel, vertex and compute shaders into SM 5.1 DXBC. The catalog grew to 1,332 pixel/vertex entries plus compute entries. Preserving `SV_Position` and the input register layout removed a class of `0x80070057` PSO errors, and several `pixelsTable` count bugs were fixed. Seventeen pixel shaders and one compute shader were left as temporary stubs after their optimization timed out. The last wave, .324, added 5 pixel, 1 vertex and 1 compute shader. | Pixel and vertex coverage became broad enough that the next blocker was a single missing shader rather than the catalog as a whole. |
| .325 | Translated the .324 wave, then halted at `CreateGraphicsPipelineState` with `0x887a0004` on missing pixel shader `fa2e768e` at 139.5 s. Six untranslated references were identified: four pixel, one vertex and one compute shader. | Continuing wave by wave would keep chasing missing shaders. The team looked for a way to stop translating them. |
| .326 | Native DXIL path introduced. The console reports SM 5.1 only as a patchable default in `D3D12Core.dll`, and its driver ships a DXIL back end (`scdxil.dll`) that accepts DXIL up to SM 6.5 once loaded early. A census of the 1,120 unique DXIL blobs extracted so far found no wave or quad operations and one `switch` (already translated). The first native run applied the capability patch, resolved `SCDxil_IsStageSupportedByNewBE` and patched the `SC_DLL` imports, but the device was removed at `CreatePipelineLibrary` because the host lost its pipeline-library wrapper. | The native path came up far enough to be worth fixing. |
| .327 | The pipeline-library wrapper was fixed so the native probe is accepted and untranslated SM 6 shaders pass through to the driver. The full 240 s window ran with no halt, no faults, zero untranslated shaders and no device loss; the console rendered the pendant at about 52 fps (10,508 presentations). Pipeline creation was slow: 37 unique compute pipelines and 1 graphics pipeline in 240 s, against 763 compute pipelines in 139 s before the pivot. | The loading screen now works without the translation catalog being on the critical path for missing shaders, but pipeline creation rate became the visible cost. |
| .328 | Catalog-only run: 763 compute and 343 graphics pipelines in 80 s, 243 s clean, 5,656 presentations, zero faults, zero untranslated shaders. | The catalog path is fast; the loader then waits in `world-home-dict-1`. |
| .329–.334 | Native-only hand-off crashed in `umd12ddi.dll` (`0xC0000005`) in its backwards `DXBC` scanner: the game's DXBC containers carry odd chunk offsets and the scanner stepped 4 bytes at a time from a DXIL chunk pointer. Padded, aligned containers were rejected by the UMD's tight-packing validator. Fixed with a one-byte scan-step patch (`DXILCAP UMD scan-step=1`). | Native graphics pipeline creation was blocked by container alignment, not by DXIL itself. |
| .335 | Native-only (`dxil_native=2`, full SM 6.6 cap) compiled DXIL VS/PS/CS through `scdxil` and rendered the pendant for ~145 s at ~50–55 fps (7,229 presentations), then `GetDeviceRemovedReason 0x887a0020` at compute shader `504_0` (`fdcbb54d`). A census tied the failure to the only two wave-op shaders in the sampled set (`fdcbb54d`, `cddfc901`: `WaveActiveBitAnd/Or` plus `atomicrmw and` on groupshared); both work through the SM 5.1 catalog. | Native DXIL works on this console; the remaining device removal is shader-specific. |
| .336–.337 | Isolated the native slowdown to the SM 6.6 capability patch: with it, 80 compute pipelines in 330 s (50× slower, 0 faults, 16,898 presentations); without it (`dxil_cap=0`) the catalog path creates 764 compute + 336 graphics pipelines in 80 s (median 215 ms per compute PSO). A 600 s window showed the loader advances through stages and requests new SM 6.0 shaders. | The SM 6.6 cap patch slows all pipeline compilation; the catalog path is fast with it off. |
| .338–.342 | Split the capability patch into P1 (default SM 0x51→0x66) and P2 (clamp 0x60085→0x60065). Only P2 raises the reported device shader model (`[device+0x224]`); P1 alone leaves SM 5.1 and native SM 6 shaders are rejected immediately (`CS create ms=0 hr=80004005`, run hangs at stage 2). The `CreateRootSignature 0x80004005` on the VS blob is benign: the game then obtains the real root signature from the paired PS blob that carries `RTS0`. Memory audit: 992 MiB primary upload heap retained, lazy-residency path inert, >4800 MiB trim counterproductive; OOM surfaces as device removal `0x887a0020`. Asset audit: 17 `texturedict3` paks plus `mus-cinematics.bnk`, `epic.psarc` and `mp-common.psarc` are absent from the local copy; guest audio remains digital silence while Wwise/WASAPI stays live. | Native compile must stay selective; memory and streaming need their own fixes. |
| .338–.347 | Catalog cycle automated (`wave.py`): extract raw DXIL from log hex, `dxil-spirv` + `convert3`, HLSL preparation, D3DCompiler under Wine, signature validation, injection into the catalog. Special cases: 16+ sampler arrays, dead `t113`, `SV_Position` first in the input struct, `[loop]`, and 64-bit shaders via SM 6.0 `.wide` + lowering. The catalog grew from 1,332 to 1,386 pixel/vertex entries plus compute entries. | Missing-shader waves now take one automated cycle. |
| .343–.347 | Root cause of the multi-minute stalls found: eight pixel-shader catalog outputs had been compiled with optimization disabled (`/Od`, 1.1–2.6 MB). Each one serialized pipeline creation for 434–514 s and blocked the loader's queues. Seven were recompiled with `/O1` (32–92 KB). The loader then moved from `world-home-dict-1` (queue head 22) to `part-actor-t1x-flashlight` (head 96) in ~130 s with 929 graphics pipelines, and the memory peak fell to ~3.9 GiB. One 2.6 MB `/Od` output (`1eadba3e`) still resists `/O1`. | The stall was compiler throughput on oversized `/Od` blobs, not a loader deadlock. |
| .347–.349 | Patching the game's fatal-assert trap (`tlou-i-l` RVAs `0x1ec2933` and `0x1ec29f4`, `int3`→`nop`) lets the game continue after a failed `CreateGraphicsPipelineState`. One 125 s run exposed 188 unique untranslated SM 6.0 shaders with zero worker faults. Build .349 adds `harvest=1`, which writes each untranslated raw DXIL blob to `LocalState\miss\<ref>.dxil` without log caps; its 420 s run collects the batch for the next translation wave. | The remaining shader set can be gathered in one run instead of one wave per halt. |
| .350–.372 | The catalog grew to 9,940 entries (2,637 + 7,300 + 3) and three oversized old-pool compute outputs were replaced with optimized builds. The GPU hang on entering the menu world persisted. | More coverage and smaller blobs did not remove the hang by themselves. |
| .373–.376 | Per-submission tracing (`submit_trace=1`) isolated the `0x887a0006` hang to wave-emulated compute shader `3270aab2` (`790_0`). Replacing that compute pipeline with a no-op stub eliminated the hang and let the loader proceed; a per-shader native SM 6 toggle for the same shader returned `0x887a0005` and was abandoned. | One compute shader, not the catalog size or memory, caused the first GPU hang. |
| .377 | Fixed a missing `ISteamUserStats::RequestCurrentStats` entry at slot 0 of the host's Steam user-stats vtable (the shifted slots caused an access violation in `GetStatInt32`). The next failure was a `0xc00000fd` stack overflow in `SC_DLL.dll` while compiling a graphics PSO on a small guest worker stack. | Host shim bugs and guest stack size, not game logic, were the next blockers. |
| .378–.379 | Native PSO creation was moved to a dedicated 4 MiB-stack worker per calling host thread, clearing the stack overflow and reaching the first-run LANGUAGE screen. A stubbed VS paired with a real PS failed with `0x80070057`, which the game reports as "File Integrity Problem" and exits; clearing the input layout alone was not enough because the VS→PS output signature still mismatched. | Stub stages must be signature-compatible in pairs. |
| .380 | Forcing `stub_ps` whenever `stub_vs` was used fixed the linkage failure. The game completed LANGUAGE, GAME DATA, BRIGHTNESS and ADJUSTMENTS via remote keyboard input, then stopped at the Sony logo because a missing PS paired with a real VS still stalled pipeline creation. | First-run setup is passable by remote input; the remaining hang came from another mixed real/stub PSO pair. |
| .381 | When either graphics stage lacks a translated shader, both VS and PS are replaced by compatible stubs and the input layout is cleared; the runtime `skip_cs_refs` list also stubs `3270aab2` and the 24 old-pool compute shaders that appear in the menu-world hang ring. The console then passed the Sony Interactive Entertainment, Naughty Dog and Iron Galaxy logos, the PRESS ANY KEY prompt and reached The Last of Us Part I main menu (THE LAST OF US / LEFT BEHIND / OPTIONS / EXTRAS / QUIT TO DESKTOP). The main menu reports "Building Shaders: Main Story 26% | Left Behind 36%" in the corner. | The main menu is reachable on the console; visual effects are incomplete because many untranslated shaders and 25 compute shaders are stubbed. |

<details>
<summary>Host configuration and runtime patches</summary>

The Tiramisu UWP host (`Cam.TiramisuSaveTest`) continued through builds .82 → .349. `LocalState\sm51.cfg` carries runtime patches and knobs: `site 2196dc2 1e4d8e0`, `patch 20ce2f6 488b41e0493940307f12` (restores the original guest bytes), `parallel_pso=1`, `quiet=0`, `dxil_native` (0/1/2), `dxil_cap`, `dxil_p1`, `dxil_p2`, `dxil_bed`, `dxil_scdll`, and `harvest=1` for the missing-shader dump. For harvesting, two extra patches (`patch 1ec2933 90`, `patch 1ec29f4 90`) turn the fatal-assert traps into no-ops. The cfg-patches audit also found that `site 1fc4e09 1e4d8e0` and `site 1f6b867 1e4d764` remove 48 s of injected boot sleeps, and that the old `bg token wait` bypass is no longer applied because the console guest image is already modified at the expected bytes. `settings.ini` uses `auto_launch=TLOU-OneS-Local`; the offline VFS runs the local install with hardware Direct3D 12 only.

The native path adds a small header (`ones_dxil_native.h`) that patches `D3D12Core.dll` capability patterns (P1/P2 → SM 6.6), brings up `scdxil.dll` by `LoadLibrary` or self-map, and patches the `SC_DLL` import table for `LoadLibraryW` / `GetProcAddress`. This repository does not include that code or the shader catalog.


The .381 test configuration uses `dxil_native=0`, `harvest=1`, `stub_missing=1`, `parallel_pso=1`, `submit_trace=1`, `psocache=0`, `skip_cs_refs=<3270aab2 plus the 24 old-pool compute tags>`, and the three assert/site patches. Host changes outside this repository include a dedicated 4 MiB-stack thread per calling thread for native PSO creation, signature-compatible pairing of missing graphics stages, and the Steam user-stats vtable slot fix. Pipeline cache persistence (`psocache=1`) is broken on this console (`GetCachedBlob` then device removal) and stays off. The host also exposes an HTTP live-stream endpoint, but its H.264 encoder refused the D3D11 device manager even with `D3D11_CREATE_DEVICE_VIDEO_SUPPORT`; the documented captures were taken with Device Portal screenshots.
</details>

## Console evidence

**Build .381 (28 December 2026).** After a real console reboot, build .381 reached the first-run LANGUAGE screen about 3.5 minutes after host start, then completed GAME DATA, BRIGHTNESS and ADJUSTMENTS through the host's HTTP remote-control keyboard interface (virtual keys 32 and 13). With `stub_missing=1` and `skip_cs_refs` covering `3270aab2` plus the 24 old-pool compute shaders from the hang ring, it passed the Sony Interactive Entertainment, Naughty Dog and Iron Galaxy logos, the PRESS ANY KEY prompt and reached The Last of Us Part I main menu without a device removal. The menu listed THE LAST OF US, LEFT BEHIND, OPTIONS, EXTRAS and QUIT TO DESKTOP, with "Building Shaders: Main Story 26% | Left Behind 36%" in the corner. Audio remained digital silence and the menu background was black because the compute and lighting passes were stubbed. Captures: [docs/shot-381-language.png](docs/shot-381-language.png) and [docs/shot-381-menu.png](docs/shot-381-menu.png).

**Build .343 / .344 (26 December 2026).** After the `/O1` rebuild of seven oversized pixel shaders, a run reached 764 compute and 929 graphics pipelines in about 130 s; the loader diagnostic moved from `world-home-dict-1` (queue head 22) to `part-actor-t1x-flashlight` (head 96), with app memory peaking around 3.9 GiB instead of 4.5 GiB. The run then halted at `CreateGraphicsPipelineState` (`0x80004005`) on the next untranslated SM 6.0 shader wave.

**Build .349 harvest (26 December 2026).** With the fatal-assert trap patched to `nop`, a 125 s run logged 188 unique untranslated SM 6.0 shaders with zero worker faults and continued rendering. The 420 s `harvest=1` run collects the raw DXIL blobs for those references under `LocalState\miss\` for the next catalog wave.

**Build .327 (26 December 2026).** Over a 240 s window the console logged 10,508 presentations at about 52 fps (`fps100` 5,179 in the final diagnostic). The probe summary read `sm=66 control=1 trans=4/4 vertex=32/32 startup=3/3 intro=2/2 removed=00000000`. The same diagnostics reported zero worker faults, zero out-of-memory events, zero untranslated shaders and no device loss. App memory peaked at 3,659 MiB of the 5,120 MiB limit. Only 37 unique compute pipelines and one graphics pipeline were created during the window, so the frame rate describes the loading scene, not pipeline throughput. The 41 sanitized samples are in [docs/run-327.csv](docs/run-327.csv).

**Build 0.2.54.81.** The final sample at 713.469 seconds recorded 20,152 presentations. All 71 samples reported zero worker faults and zero out-of-memory events. App memory peaked at 4,418 MiB, leaving 702 MiB under the measured UWP limit. That margin applies to this loading sequence. A playable scene could use more.

The audio log still showed zero output peaks and a rising drop counter, with 26,233 drops reported at mixer tick 56,500. A FIOS scheduling warning appeared after the sixth marker. Neither observation establishes the cause of the stall.

![Time series of app memory and cumulative presentations on Xbox One S](docs/loading.svg)

<details>
<summary>Hardware probe and measurement method</summary>

![Original console probe showing 5120 MiB available to UWP, no AVX2, and Direct3D feature level 12.0](docs/probe.png)

The earlier standalone probe created a Direct3D 12 device and graphics queue. It reported a 5,120 MiB app budget, no AVX2 and feature level 12.0. Pipeline creation and correct shader output require separate tests.

The .81 table contains only six numeric fields from a single run. Timestamps use process uptime. The screenshot labels use elapsed capture time rounded to whole seconds. The final screenshot precedes the final telemetry sample. To validate the table and regenerate the chart with Python 3, run the following from the repository root.

```sh
python3 tools/plot.py
```

</details>

## What remains

1. **Translate the harvested wave.** Pull `LocalState\miss\*.dxil` from build .349 and run the automated catalog cycle (extract → convert → prepare → compile → validate → inject), handling the known special cases.
2. **Make the native path fast.** Implement the selective per-pipeline shader-model override (raise `[device+0x224]` to 0x66 only while compiling untranslated DXIL shaders) so the catalog path stays fast while the native back end handles leftovers; verify P2-only and the per-PSO caller patch.
3. **Rebuild `1eadba3e`.** One 2.6 MB `/Od` pixel shader still resists the fxc optimizer; try other optimization strategies or alternative compilation paths.
4. **Fix memory pressure.** Release the retained 992 MiB primary upload heap, activate the lazy-residency path, remove or raise the >4800 MiB trim, and shrink the embedded catalog in `.rdata`; the harvest run peaked near 4.8 GiB of the 5,120 MiB limit.
5. **Restore missing assets and audio.** Acquire a complete 1.1.4 install for the 17 `texturedict3` paks, `lut0/default-color-gray.dds`, `soundbank4/mus-cinematics.bnk`, `epic.psarc` and `mp-common.psarc`; check the mixer thread rate and FIFO drops, and verify speaker output at the console.
6. **Restore real compute output and menu visuals.** Replace the 24 stubbed old-pool compute shaders (and `3270aab2`) with correct SM 5.1 translations, and translate the remaining untranslated SM 6 shaders; currently the main menu renders over a black background without effects. Verify a cold boot reaches the menu with the real shaders and confirm selection with a physical Xbox controller.
7. **Test the prologue.** Load a playable scene, move the character, save and reload. Measure frame times, shader output and memory in that scene before quoting gameplay FPS.

## Scope

This repository contains progress notes, original console captures, numerical sample tables and a chart generator. It does not distribute the game, extracted or translated shaders, the shader catalog, a console package or a playable port. See [Tiramisu](https://github.com/xanstomper/Tiramisu) for the upstream host.

## Contributing

See [how to report a reproducible observation](CONTRIBUTING.md).

## Security

Read the [security and privacy policy](SECURITY.md) before sharing evidence.

## License

See [LICENSE](LICENSE) for the scope of reuse and third-party material.

## Author

[camilin7483](https://github.com/camilin7483) maintains this test journal.
