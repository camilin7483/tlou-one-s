# Créditos y avisos de terceros

Este diario documenta una capa de compatibilidad construida alrededor de la versión de PC de The Last of Us Part I. No redistribuye assets del juego, shaders extraídos o traducidos, catálogo de shaders, paquete para consola, runtime de Oodle ni código de terceros. La instantánea de referencia en [`compat-layer/`](compat-layer/README.es.md) contiene solo código escrito para este proyecto.

## Juego y plataforma

- **The Last of Us Part I** — desarrollado por **Naughty Dog** y publicado por **Sony Interactive Entertainment**. Todo el código, los shaders, las texturas, el audio, los nombres y las imágenes del juego pertenecen a sus respectivos dueños. Este es un diario de investigación independiente, sin afiliación ni respaldo de Naughty Dog ni Sony. Las capturas en `docs/` son tomas originales de la consola y la copia del juego del operador.
- **Xbox One S / Xbox Developer Mode** — consola y plataforma UWP de Microsoft. La consola, sus archivos de sistema y su runtime Direct3D 12 (`D3D12Core.dll`, `umd12ddi.dll`) no se distribuyen aquí.

## Host y capa de compatibilidad

- **Tiramisu** — host UWP original de [xanstomper/Tiramisu](https://github.com/xanstomper/Tiramisu), usado como base del host experimental `Cam.TiramisuSaveTest`. Tiramisu conserva su propia licencia.
- **eanjohnson/greenhouse** — técnica publicada del DXIL backporter y de correr SM 6.6 sobre un driver SM 6.5 (`docs/architecture/dxil-backporter.md`, `docs/writeups/sm66-on-a-65-driver.md`). `ones_dxil_native.h` reimplementa el comportamiento publicado desde cero; no se copió código de greenhouse.
- **DesktopMode_uwp / Win32Bridge** de Pedro1234-code (Pdawg11239), licencia MIT — diseño público estudiado para componentes del puente en el Tiramisu upstream (contextos de activación, shell links); no se incluye código literal en este repositorio. El aviso MIT se conserva en el `THIRD_PARTY_NOTICES.md` del host upstream.
- **AMD FidelityFX Super Resolution (FSR 1/FSR 3)** — shaders de upscaling/frame-generation con licencia MIT embebidos en el árbol del host upstream; no se incluyen en este repositorio.

## Cadena de compilación y traducción de shaders

- **Microsoft DirectX / D3D12 / D3DCompiler (`fxc`, `d3dcompiler_47`) y DXC** — herramientas del Windows SDK / DirectX SDK usadas offline para compilar y validar DXBC SM 5.1 y para reflejar interfaces de shader. Los binarios no se redistribuyen.
- **Wine** — usado offline para correr `fxc` y el `d3dcompiler_47` builtin (`vkd3d-shader 2.1`) bajo `bwrap`. Wine conserva su licencia LGPL.
- **vkd3d** (WineHQ) — backend de compilación detrás del `d3dcompiler_47` builtin de Wine; se usó para compilar los shaders de píxel gigantes del menú con expansión de resource arrays SM 5.1.
- **dxil-spirv** — conversor DXIL a SPIR-V usado offline en el pipeline del catálogo.
- **SPIRV-Cross** — traducción SPIR-V a HLSL mediante el paso `convert3` parcheado del proyecto.
- **LLVM 19 (`clang-cl`, `lld-link`)** — compilación cruzada del host UWP y herramientas locales. LLVM conserva su licencia Apache-2.0 con excepción LLVM.
- **Oodle Data Compression (`oo2core_9_win64.dll`)** — runtime de RAD Game Tools / Epic Games Oodle, usado desde la instalación propia del juego por el script de extracción PSARC. No se distribuye Oodle ni datos del juego.
- **Biblioteca estándar de Python 3** (`hashlib`, `json`, `re`, `struct`, `subprocess`, `zlib`) — usada por los scripts PSARC y utilitarios de este repositorio.
- **ffmpeg** — usado en documentación del host upstream para codificar capturas promocionales; herramienta opcional, no forma parte del runtime de compatibilidad.

## Bibliotecas embebidas en el host upstream (no están en este repositorio)

El árbol del Tiramisu upstream incluye bibliotecas de terceros bajo sus propias licencias: **miniz**, **stb_image**, **dr_mp3**, **stb_vorbis** y **qrcodegen**. Ninguno de esos archivos se copia a `compat-layer/` ni se redistribuye aquí.

## Trabajo propio

El código de la capa de compatibilidad en `compat-layer/host/`, `compat-layer/trt/`, `compat-layer/guest/` y `compat-layer/scripts/` fue escrito para este proyecto salvo que la cabecera del archivo indique otra cosa. El parser PSARC (`compat-layer/scripts/psarc_oodle.py`) es código propio; el códec Oodle que invoca existe solo en la copia local del juego del operador. La documentación, las capturas y el historial de builds de este diario están cubiertos por [LICENSE](LICENSE).

## Marcas registradas

The Last of Us es una marca de Sony Interactive Entertainment LLC. Xbox es una marca de Microsoft Corporation. Todos los demás nombres son propiedad de sus respectivos dueños.
