# Changelog

## [Unreleased]

### 29 December 2026 · builds .382 → .388

- `.382`–`.385`: revised PSO watchdog/timeout handling and added `defer_place` heap placement (virtualize a deferred pool's first small placement instead of materializing the whole heap). Restored the 24 old-pool compute shaders to valid SM 5.1 DXBC (`3270aab2` remains blocked by nested loops and wave ops) and translated/injected 38 menu pixel shaders using Wine's builtin `d3dcompiler_47` (vkd3d-shader) with SM 5.1 resource-array expansion.
- Catalog grew from 9,946 to 11,904 entries, including 1,951 bulk-validated DXBC outputs and a 309-entry validated ready batch.
- Confirmed audio output working on the console (supersedes the earlier digital-silence observation). Corrected the missing-asset conclusion: all 35 texture dictionaries and 58,202 textures parse; the apparent failures came from a PSARC manifest parser bug that dropped the last name of each manifest (`epic.psarc`, `mp-common.psarc` and numbered dictionary slots never existed).
- `.386`–`.387`: native DXIL tuning with `dxil_native=2`, P1/P2 `D3D12Core.dll` capability patch (device SM 6.6), early `scdxil.dll` bring-up, `SC_DLL` import patch and UMD one-byte scan-step patch. Added native blacklist (wave ops `fdcbb54d`/`cddfc901`, poison cases, crash tag `3963995e`), `native_parallel`, 16 MiB PSO worker stacks, SEH containment and abort-to-catalog policy. `psocache=1` still device-removes on `GetCachedBlob` for native SM 6 PSOs and stays off.
- `.388`: hybrid native run rendered the pendant loading screen with its real texture at about 52 fps; 256 `native pick`, 64 `native gfx pso ok` (sum ≈630 s, median 1.47 s, max 55.1 s), 185 `native -> catalog` fallbacks (169 wave, 13 SM > 6.5, 2 poison, 1 crash). Worker SEH on `vs=f20df5fc`/`ps=0e6cc934` was contained and switched the rest of the boot to the catalog (`native compile abort -> rest of boot uses catalog`), but eight in-flight native creates timed out twice, reaching `abandoned=16`; the `abandoned>=16` guard then rejected every later create — including SM 5.1 catalog/stub PSOs — with `0x887a0004` in 0 ms (1,465 failed `gfx begin/done` pairs, 1,658 absorbed HALTs). At about 2,069 s the guest bound a null PSO and `D3D12Core.dll+0x238f54` crashed reading `0xCC` (`faults=9`, 107,442 presents). Fixes are queued for `.389`: catalog-first default, `native_parallel=2`, hard blacklist of the SEH pair, immediate abort return, fixed abandoned check, soft handling of cascade-written blacklist entries.
- Added `docs/shot-385-menu.png` and `docs/shot-388-pendant.png`.
- Added `compat-layer/` curated own-source snapshot and READMEs, bilingual `docs/architecture.md`/`docs/architecture.es.md`, and bilingual `CREDITS.md`/`CREDITS.es.md`.
- Removed the RAM memory chart from both READMEs, deleted `docs/loading.svg` and its generator `tools/plot.py`; the raw `.81` CSV samples remain.
- Scope unchanged: no game files, no extracted or translated shaders, no shader catalog, no console package and no playable port.

### 28 December 2026 · builds .350 → .381

- Expanded the SM 5.1 catalog to 9,940 entries (2,637 + 7,300 + 3) and replaced three oversized old-pool compute outputs with optimized DXBC (`.350`–`.372`).
- Traced the `0x887a0006` menu-world GPU hang to wave-emulated compute shader `3270aab2` (`790_0`); stubbing it cleared the hang (`.373`–`.375`). A per-shader native SM 6 toggle failed with `0x887a0005` (`.376`).
- Fixed a missing `ISteamUserStats::RequestCurrentStats` vtable slot that caused an access violation; moved native PSO creation to a dedicated 4 MiB-stack worker per calling thread to fix a `SC_DLL.dll` stack overflow (`0xc00000fd`) (`.377`–`.378`).
- Fixed `CreateGraphicsPipelineState` `0x80070057` ("File Integrity Problem") by clearing the input layout and replacing missing VS/PS stages in compatible stub pairs; reached LANGUAGE, GAME DATA, BRIGHTNESS and ADJUSTMENTS (`.378`–`.380`).
- With `stub_missing=1` and `skip_cs_refs` covering `3270aab2` plus the 24 old-pool compute tags from the hang ring, `.381` passed the Sony/Naughty Dog/Iron Galaxy logos and PRESS ANY KEY to reach The Last of Us Part I main menu (THE LAST OF US / LEFT BEHIND / OPTIONS / EXTRAS / QUIT TO DESKTOP) with "Building Shaders: Main Story 26% | Left Behind 36%" in the corner.
- Noted the live-stream H.264 encoder still rejected the D3D11 device manager even with `D3D11_CREATE_DEVICE_VIDEO_SUPPORT`; evidence captures were taken with Device Portal screenshots.
- Added `docs/shot-381-language.png` and `docs/shot-381-menu.png`; updated both READMEs. Scope unchanged: no game files, extracted or translated shaders, shader catalog, console package or playable port.

### 26 December 2026 · builds .329 → .349

- Native DXIL path: fixed the `umd12ddi.dll` backwards `DXBC` scanner crash with a one-byte scan-step patch (`.329`–`.334`); `.335` compiled native VS/PS/CS DXIL through `scdxil` and rendered the pendant for ~145 s at ~50–55 fps before a shader-specific device removal (`0x887a0020`) on compute shader `504_0` (`fdcbb54d`, one of two wave-op shaders in the sampled set; both work through the SM 5.1 catalog).
- Isolated the 50× native slowdown to the SM 6.6 capability patch (`.336`–`.337`); split the patch into P1/P2 and showed only P2 raises the reported device shader model (`[device+0x224]`), while P1 alone leaves SM 5.1 and native SM 6 shaders are rejected (`.338`–`.342`).
- Explained the `CreateRootSignature 0x80004005` on the VS blob as benign: the game then creates the real root signature from the paired PS blob carrying `RTS0`.
- Fixed the multi-minute loader stalls: eight pixel-shader catalog outputs compiled with optimization disabled (`/Od`, 1.1–2.6 MB) serialized pipeline creation for 434–514 s each. Seven were recompiled with `/O1` (32–92 KB); the loader then advanced from `world-home-dict-1` (queue head 22) to `part-actor-t1x-flashlight` (head 96) in ~130 s with 929 graphics pipelines and a memory peak near 3.9 GiB (`.343`–`.347`). One 2.6 MB `/Od` output (`1eadba3e`) still resists `/O1`.
- Automated the catalog cycle (`wave.py`: extract raw DXIL, `dxil-spirv` + `convert3`, HLSL preparation, D3DCompiler under Wine, signature validation, injection); the catalog grew from 1,332 to 1,386 pixel/vertex entries plus compute entries, with handling for 16+ sampler arrays, dead `t113`, `SV_Position` ordering, `[loop]`, and 64-bit shaders via SM 6.0 `.wide` + lowering.
- Added the harvest path for the remaining untranslated SM 6.0 shaders: patching the game's fatal-assert traps (`tlou-i-l` RVAs `0x1ec2933`, `0x1ec29f4`, `int3`→`nop`) lets the game continue after failed pipeline creations; one 125 s run exposed 188 unique untranslated shaders with zero worker faults, and build .349 (`harvest=1`) writes their raw DXIL to `LocalState\miss\<ref>.dxil` without log caps.
- Audited memory (992 MiB retained primary upload heap, inert lazy-residency path, counterproductive >4800 MiB trim), missing assets (17 `texturedict3` paks, `mus-cinematics.bnk`, `epic.psarc`, `mp-common.psarc`), guest audio silence, and the `sm51.cfg` patches (48 s of injected boot sleeps removable via `site` overrides).
- Added the build .349 loading capture (`docs/shot-349.png`) and updated both READMEs (English and Spanish).
- Scope unchanged: no game files, no extracted or translated shaders, no shader catalog, no console package and no playable port.

### 26 December 2026 · build .328

- Documented progress from build .82 to .328: the SM 6.0 → SM 5.1 DXBC shader catalog reached 1,332 pixel/vertex entries plus compute entries; the .325 run halted on untranslated pixel shader `fa2e768e`; work pivoted to the native DXIL path.
- Recorded the native DXIL results: .326 brought up the capability patch and `scdxil.dll` but lost the device at `CreatePipelineLibrary`; .327 fixed the pipeline-library wrapper and rendered the Firefly pendant loading screen for a full 240 s window (10,508 presentations, about 52 fps, zero faults, zero untranslated shaders, zero device loss).
- Noted that pipeline creation in .327 was slow (37 unique compute pipelines and 1 graphics pipeline in 240 s) and that the `.328` native-only run was still in progress at publication.
- Added the build .327 loading screenshot (`docs/shot-327.png`) and 41 sanitized numeric samples (`docs/run-327.csv`).
- Added a Spanish README (`README.es.md`); replaced the German README. English and Spanish are now the two maintained languages.
- Kept the scope explicit: no game files, no extracted or translated shaders, no shader catalog, no console package and no playable port.

### Initial publication

- Documented the Xbox One S compatibility work through the .82 launch.
- Added two build .81 loading captures, the hardware probe, 71 sanitized samples and a reproducible chart.
- Separated verified startup milestones from the open menu, audio, input and gameplay tests.
