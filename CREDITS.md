# Credits and third-party notices

This journal documents a compatibility layer built around the PC release of The Last of Us Part I. It redistributes no game assets, extracted or translated shaders, shader catalog, console package, Oodle runtime or third-party source. The reference snapshot in [`compat-layer/`](compat-layer/README.md) contains only code written for this project.

## Game and platform

- **The Last of Us Part I** — developed by **Naughty Dog** and published by **Sony Interactive Entertainment**. All game code, shaders, textures, audio, names and imagery belong to their respective owners. This is an independent research journal, not affiliated with or endorsed by Naughty Dog or Sony. Screenshots in `docs/` are original captures from the operator's own console and copy of the game.
- **Xbox One S / Xbox Developer Mode** — Microsoft console and UWP platform. The console, its system files and its Direct3D 12 runtime (`D3D12Core.dll`, `umd12ddi.dll`) are not distributed here.

## Host and compatibility layer

- **Tiramisu** — upstream UWP host by [xanstomper/Tiramisu](https://github.com/xanstomper/Tiramisu), used as the base for the experimental host `Cam.TiramisuSaveTest`. Tiramisu retains its own licence.
- **eanjohnson/greenhouse** — published technique for the DXIL backporter and running SM 6.6-on-an-SM-6.5 driver (`docs/architecture/dxil-backporter.md`, `docs/writeups/sm66-on-a-65-driver.md`). `ones_dxil_native.h` reimplements the published behaviour from scratch; no greenhouse code was copied.
- **DesktopMode_uwp / Win32Bridge** by Pedro1234-code (Pdawg11239), MIT licence — public design studied for upstream Tiramisu bridge components (activation contexts, shell links); no verbatim source is included in this repository. The MIT notice is retained in the upstream host's `THIRD_PARTY_NOTICES.md`.
- **AMD FidelityFX Super Resolution (FSR 1/FSR 3)** — MIT-licensed upscaling/frame-generation shaders vendored in the upstream host tree; not included in this repository.

## Build and shader-translation toolchain

- **Microsoft DirectX / D3D12 / D3DCompiler (`fxc`, `d3dcompiler_47`) and DXC** — Windows SDK / DirectX SDK tools used offline to compile and validate SM 5.1 DXBC and to reflect shader interfaces. Binaries are not redistributed.
- **Wine** — used offline to run `fxc` and the built-in `d3dcompiler_47` (`vkd3d-shader 2.1`) under `bwrap`. Wine retains its LGPL licence.
- **vkd3d** (WineHQ) — shader compiler backend behind Wine's built-in `d3dcompiler_47`; used to compile the large menu pixel shaders with SM 5.1 resource-array expansion.
- **dxil-spirv** — DXIL-to-SPIR-V converter used offline in the catalog pipeline.
- **SPIRV-Cross** — SPIR-V-to-HLSL translation through the project's patched `convert3` step.
- **LLVM 19 (`clang-cl`, `lld-link`)** — cross-compilation of the UWP host and local tooling. LLVM retains its Apache-2.0 with LLVM exception licence.
- **Oodle Data Compression (`oo2core_9_win64.dll`)** — RAD Game Tools / Epic Games Oodle runtime, used from the operator's own game installation by the PSARC extraction script. Neither Oodle nor any game data is distributed here.
- **Python 3 standard library** (`hashlib`, `json`, `re`, `struct`, `subprocess`, `zlib`) — used by the PSARC and utility scripts in this repository.
- **ffmpeg** — used in upstream host documentation to encode promo captures; optional tooling, not part of the compatibility runtime.

## Libraries vendored in the upstream host (not in this repository)

The upstream Tiramisu host tree bundles third-party libraries under their own licences: **miniz**, **stb_image**, **dr_mp3**, **stb_vorbis** and **qrcodegen**. None of those files are copied into `compat-layer/` or redistributed here.

## Own work

The compatibility-layer source in `compat-layer/host/`, `compat-layer/trt/`, `compat-layer/guest/` and `compat-layer/scripts/` was written for this project unless a file header states otherwise. The PSARC parser (`compat-layer/scripts/psarc_oodle.py`) is own code; the Oodle codec it calls exists only in the operator's local game copy. Project documentation, captures and the build history in this journal are covered by [LICENSE](LICENSE).

## Trademarks

The Last of Us is a trademark of Sony Interactive Entertainment LLC. Xbox is a trademark of Microsoft Corporation. All other names are property of their respective owners.
