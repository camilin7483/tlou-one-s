# The Last of Us Part I on Xbox One S

Xbox One S compatibility research with Tiramisu UWP

**Status on 26 December 2026 · Build .328 · Loading screen reached. Main menu and gameplay remain unverified.** The PC version runs through an experimental compatibility host in Xbox Developer Mode. The console renders the rotating Firefly pendant locally. Build .327 did so on a new native DXIL path, without halt, worker faults or device loss. This project is independent of the game and console publishers.

[Console evidence](#console-evidence) · [What remains](#what-remains) · [Sample data](docs/run-81.csv) · [Build .327 samples](docs/run-327.csv) · [Español](README.es.md)

### Demo

| Build .81 at 184 seconds | Same run at 663 seconds |
| --- | --- |
| ![Firefly emblem facing the camera on the black loading screen](docs/pendant.png) | ![The pendant seen edge-on over eleven minutes into the same run](docs/last-frame.png) |

The pendant keeps turning. The difference between these frames shows why a growing presentation counter alone cannot establish progress toward the menu.

![Firefly pendant loading screen from build .327 on Xbox One S](docs/shot-327.png)

Build .327 loading screen, 26 December 2026. Same scene, now drawn through the native DXIL path instead of the SM 5.1 translation catalog.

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
| .327 | The pipeline-library wrapper was fixed so the native probe is accepted and untranslated SM 6 shaders pass through to the driver. The full 240 s window ran with no halt, no faults, zero untranslated shaders and no device loss; the console rendered the pendant at about 52 fps (10,508 presentations). Pipeline creation was slow: 37 unique compute pipelines and 1 graphics pipeline in 240 s, against 763 compute pipelines in 139 s before the pivot. The DXIL back end appears to compile the SM 5.1 catalog shaders through `dxbc2dxil`, and the pipeline-library cache had been invalidated. | The loading screen now works without the translation catalog being on the critical path for missing shaders, but pipeline creation rate became the visible cost. |
| .328 | Built and packed with `dxil_native=2`, a native-only setting intended to skip the SM 5.1 catalog and hand the original DXIL 6.0 to the driver directly. Its run was still in progress on 26 December 2026. | No result is claimed for .328 yet. |

<details>
<summary>Host configuration and runtime patches</summary>

The Tiramisu UWP host (`Cam.TiramisuSaveTest`) continued through builds .82 → .328. `LocalState\sm51.cfg` carries runtime patches: `site 2196dc2 1e4d8e0`, `patch 20ce2f6 488b41e0493940307f12` (restores the original guest bytes and fixes an old worker fault at `0x20ce302`), `parallel_pso=1`, `quiet=0`, plus the `dxil_native` knob. `settings.ini` uses `auto_launch=TLOU-OneS-Local`; the offline VFS runs the local install with hardware Direct3D 12 only.

The native path adds a small header (`ones_dxil_native.h`) that patches the `D3D12Core.dll` capability patterns (P1/P2 → SM 6.6), brings up `scdxil.dll` by `LoadLibrary` or self-map, and patches the `SC_DLL` import table for `LoadLibraryW` / `GetProcAddress`. This repository does not include that code or the shader catalog.

</details>

## Console evidence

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

1. **Verify the .328 native-only run.** Let `dxil_native=2` finish its window and record startup time, unique pipeline count, presentations, device loss and untranslated shaders against .327.
2. **Measure driver compile time.** Time each `CreateGraphicsPipelineState` and `CreateComputePipelineState` call on the console to separate DXIL back-end compilation (including any `dxbc2dxil` round-trip for catalog shaders) from GPU execution. A pipeline-library cache that survives between runs would make the comparison meaningful.
3. **Screen more shaders for harder DXIL features.** The census covered 1,120 unique blobs and found no wave or quad operations and one `switch`. Expand it to the rest; wave, quad and switch-heavy shaders are where a native DXIL path is most likely to behave differently from the catalog.
4. **Retire the catalog stubs.** Seventeen pixel shaders and one compute shader are still temporary stubs from optimization timeouts. Any of them can stop a later pipeline.
5. **Reach the main menu visually.** Capture a readable menu and a selection made with a physical Xbox controller. Confirm that the menu can be reopened after a cold launch.
6. **Restore audible output.** Audio output remains unverified. Compare nonzero samples before and after mixing, check queue saturation and verify sound at the console. Local simulated-device tests do not establish speaker output.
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
