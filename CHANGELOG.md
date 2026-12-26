# Changelog

## [Unreleased]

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
