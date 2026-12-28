# The Last of Us Part I en Xbox One S

Investigación de compatibilidad en Xbox One S con Tiramisu UWP

**Estado al 28 de diciembre de 2026 · Build .381 · Menú principal alcanzado. Prólogo, jugabilidad y audio siguen sin verificar.** La versión de PC se ejecuta mediante un host de compatibilidad experimental en modo desarrollador de Xbox. Tras las pantallas de configuración inicial (LANGUAGE, GAME DATA, BRIGHTNESS, ADJUSTMENTS), la consola dibuja los logos de arranque y llega al menú principal de The Last of Us Part I cuando los compute shaders sospechosos del pool viejo se reemplazan por stubs y se usa la ruta solo con catálogo. El catálogo de shaders tiene 9.940 entradas y el menú principal sigue informando compilación de shaders en segundo plano al 26% / 36%. Este proyecto es independiente de los editores del juego y de la consola.

[Evidencia en consola](#evidencia-en-consola) · [Qué falta](#qué-falta) · [Datos de muestra](docs/run-81.csv) · [Muestras de la build .327](docs/run-327.csv) · [English](README.md)

### Demo

| Build .81 a los 184 segundos | La misma ejecución a los 663 segundos |
| --- | --- |
| ![Emblema Firefly de frente sobre la pantalla de carga negra](docs/pendant.png) | ![El colgante visto de canto once minutos después de la misma ejecución](docs/last-frame.png) |

El colgante sigue girando. La diferencia entre estos fotogramas muestra por qué un contador de presentaciones creciente no basta para demostrar avance hacia el menú.

![Pantalla de carga del colgante Firefly de la build .327 en Xbox One S](docs/shot-327.png)

Pantalla de carga de la build .327, 26 de diciembre de 2026. La misma escena, ahora dibujada mediante la ruta DXIL nativa en lugar del catálogo de traducción SM 5.1.

![Pantalla de carga de la placa Riley Abel de la build .349 en Xbox One S](docs/shot-349.png)

Pantalla de carga de la build .349, 26 de diciembre de 2026. El loader ya pasa rápido de la primera etapa y muestra la placa de Riley Abel mientras corre la ruta del catálogo.

![Pantalla de configuración LANGUAGE de la build .380 en Xbox One S](docs/shot-381-language.png)

Pantalla LANGUAGE inicial de la build .380, 28 de diciembre de 2026. La entrada remota de teclado seleccionó CONTINUE para llegar a GAME DATA, BRIGHTNESS y ADJUSTMENTS.

![Menú principal de The Last of Us Part I alcanzado con la build .381 en Xbox One S](docs/shot-381-menu.png)

Menú principal de la build .381, 28 de diciembre de 2026. La lista muestra THE LAST OF US, LEFT BEHIND, OPTIONS, EXTRAS y QUIT TO DESKTOP; en la esquina informa "Building Shaders: Main Story 26% | Left Behind 36%". El fondo se ve negro en esta captura porque la mayoría de las pasadas de iluminación por cómputo están reemplazadas por stubs.

## Qué cambió

| Build | Qué observó el equipo | Qué nos dice |
| --- | --- | --- |
| .67 | El shader 395_0 creó su pipeline y el motor de audio se inicializó. La carga continuó más de 24 minutos. | Esos errores anteriores ya no explican la espera completa. |
| .68 | El host pasó las notificaciones de refill de audio al reloj del dispositivo. En siete extractos de log muestreados, los 18 paquetes visibles contenían entre 508 y 553 frames. En tres extractos de .67, 105 de 106 contenían apenas 1–6. | El bucle de refill mejoró. El audio muestreado seguía en silencio. |
| .69 | Un arreglo del cursor de archivo y una prueba de Enter virtual dejaron la pantalla de carga visible más de siete minutos. | Ninguno de los experimentos estableció la causa. El trazado seguía mostrando enrutamiento del mando físico. |
| .70–.74 | La instrumentación localizó una espera del hilo principal dentro de CommonGameInit. El renderizador repartía la carga de shaders en lotes de 128. | Un hilo en espera puede coexistir con trabajo de shaders activo. |
| .81 | El trazado avanzó más allá de render-b, deformer, wait-core y post. Aparecieron los seis marcadores de inicialización. | La espera anterior ya no es el último hito visible. La siguiente transición necesita trazarse. |
| .82 | La consola seleccionó el paquete nuevo y aceptó una solicitud de lanzamiento. | Las mediciones de .81 de abajo pertenecen a una ejecución distinta. |
| .170–.324 | Una cadena de herramientas offline propia (dxil-spirv, una versión parcheada de SPIRV-Cross `convert3`, D3DCompiler bajo Wine, más scripts de preparación, validación e inyección) tradujo cientos de shaders de píxel, vértice y cómputo de Shader Model 6.0 a DXBC SM 5.1. El catálogo creció hasta 1.332 entradas de píxel/vértice más las de cómputo. Conservar `SV_Position` y el diseño de registros de entrada eliminó una clase de errores de PSO `0x80070057`, y se corrigieron varios errores de conteo de `pixelsTable`. Diecisiete shaders de píxel y uno de cómputo quedaron como stubs temporales tras agotar el tiempo de optimización. La última oleada, .324, agregó 5 de píxel, 1 de vértice y 1 de cómputo. | La cobertura de píxel y vértice llegó a ser lo bastante amplia como para que el siguiente bloqueo fuera un solo shader faltante y no el catálogo completo. |
| .325 | Se tradujo la oleada de .324 y luego el proceso se detuvo en `CreateGraphicsPipelineState` con `0x887a0004` por el shader de píxel faltante `fa2e768e`, a los 139,5 s. Se identificaron seis referencias sin traducir: cuatro de píxel, una de vértice y una de cómputo. | Seguir oleada por oleada implicaba perseguir shaders faltantes sin fin. El equipo buscó una forma de dejar de traducirlos. |
| .326 | Se introdujo la ruta DXIL nativa. La consola declara SM 5.1 solo como un valor por defecto parcheable en `D3D12Core.dll`, y su controlador incluye un back-end DXIL (`scdxil.dll`) que acepta DXIL hasta SM 6.5 una vez cargado temprano. Un censo de los 1.120 blobs DXIL únicos extraídos hasta entonces no encontró operaciones wave ni quad y sí un `switch` (ya traducido). La primera ejecución nativa aplicó el parche de capacidades, resolvió `SCDxil_IsStageSupportedByNewBE` y parcheó las importaciones de `SC_DLL`, pero el dispositivo se perdió en `CreatePipelineLibrary` porque el host perdió su envoltorio de biblioteca de pipelines. | La ruta nativa llegó lo bastante lejos como para valer la pena corregirla. |
| .327 | Se corrigió el envoltorio de la biblioteca de pipelines para aceptar la sonda nativa y dejar pasar al controlador los shaders SM 6 sin traducir. La ventana completa de 240 s transcurrió sin detenciones, sin fallos, con cero shaders sin traducir y sin pérdida de dispositivo; la consola renderizó el colgante a unos 52 fps (10.508 presentaciones). La creación de pipelines fue lenta: 37 pipelines de cómputo únicos y 1 de gráficos en 240 s, frente a 763 de cómputo en 139 s antes del giro. | La pantalla de carga ya funciona sin que el catálogo de traducción esté en la ruta crítica para shaders faltantes, pero la tasa de creación de pipelines pasó a ser el costo visible. |
| .328 | Ejecución solo con catálogo: 763 pipelines de cómputo y 343 de gráficos en 80 s, 243 s limpios, 5.656 presentaciones, cero fallos y cero shaders sin traducir. | La ruta del catálogo es rápida; después el loader espera en `world-home-dict-1`. |
| .329–.334 | El paso solo nativo falló en `umd12ddi.dll` (`0xC0000005`) en su escáner inverso de `DXBC`: los contenedores DXBC del juego tienen offsets de chunk impares y el escáner avanzaba de 4 en 4 bytes desde un puntero de chunk DXIL. Los contenedores alineados con relleno fueron rechazados por el validador de empaquetado contiguo del UMD. Se corrigió parcheando el paso del escáner a 1 byte (`DXILCAP UMD scan-step=1`). | La creación nativa de pipelines de gráficos estaba bloqueada por la alineación del contenedor, no por el DXIL. |
| .335 | El modo solo nativo (`dxil_native=2`, cap SM 6.6 completo) compiló VS/PS/CS DXIL con `scdxil` y renderizó el colgante ~145 s a ~50–55 fps (7.229 presentaciones); luego `GetDeviceRemovedReason 0x887a0020` en el shader de cómputo `504_0` (`fdcbb54d`). Un censo atribuyó el fallo a los únicos dos shaders wave del conjunto muestreado (`fdcbb54d`, `cddfc901`: `WaveActiveBitAnd/Or` más `atomicrmw and` en groupshared); ambos funcionan por el catálogo SM 5.1. | El DXIL nativo funciona en esta consola; la pérdida de dispositivo restante es específica de shaders. |
| .336–.337 | Se aisló la lentitud nativa al parche de capacidades SM 6.6: con él, 80 pipelines de cómputo en 330 s (50× más lento, 0 fallos, 16.898 presentaciones); sin él (`dxil_cap=0`) la ruta del catálogo crea 764 de cómputo + 336 de gráficos en 80 s (mediana 215 ms por PSO de cómputo). Una ventana de 600 s mostró que el loader avanza por etapas y pide nuevos shaders SM 6.0. | El parche de cap SM 6.6 frena toda la compilación de pipelines; la ruta del catálogo es rápida con él apagado. |
| .338–.342 | Se separó el parche de capacidades en P1 (default SM 0x51→0x66) y P2 (clamp 0x60085→0x60065). Solo P2 sube el shader model reportado del dispositivo (`[device+0x224]`); P1 solo deja SM 5.1 y los shaders SM 6 nativos se rechazan al instante (`CS create ms=0 hr=80004005`, el run queda colgado en stage 2). El `CreateRootSignature 0x80004005` sobre el blob VS es benigno: el juego luego obtiene la root signature real del blob PS emparejado que trae `RTS0`. Auditoría de memoria: 992 MiB del upload heap primario retenidos, ruta de residencia diferida inerte, trim >4800 MiB contraproducente; la falta de memoria se manifiesta como device removal `0x887a0020`. Auditoría de assets: faltan 17 paks de `texturedict3`, `mus-cinematics.bnk`, `epic.psarc` y `mp-common.psarc`; el audio del invitado sigue en silencio digital mientras Wwise/WASAPI está vivo. | La compilación nativa debe ser selectiva; memoria y streaming necesitan arreglos propios. |
| .338–.347 | Ciclo del catálogo automatizado (`wave.py`): extraer DXIL crudo del hex del log, `dxil-spirv` + `convert3`, preparación HLSL, D3DCompiler bajo Wine, validación de firmas e inyección en el catálogo. Casos especiales: arrays de 16+ samplers, `t113` muerto, `SV_Position` primero en el struct de entrada, `[loop]` y shaders de 64 bits vía `.wide` de SM 6.0 + lowering. El catálogo creció de 1.332 a 1.386 entradas de píxel/vértice más las de cómputo. | Las oleadas de shaders faltantes ahora cuestan un ciclo automatizado. |
| .343–.347 | Causa raíz de los atascos de varios minutos: ocho salidas PS del catálogo se habían compilado con optimización desactivada (`/Od`, 1,1–2,6 MB). Cada una serializaba la creación de pipelines 434–514 s y bloqueaba las colas del loader. Siete se recompilaron con `/O1` (32–92 KB). El loader pasó de `world-home-dict-1` (head de cola 22) a `part-actor-t1x-flashlight` (head 96) en ~130 s con 929 pipelines de gráficos, y el pico de memoria bajó a ~3,9 GiB. Una salida `/Od` de 2,6 MB (`1eadba3e`) todavía resiste a `/O1`. | El atasco era rendimiento del compilador sobre blobs `/Od` gigantes, no un deadlock del loader. |
| .347–.349 | Parchear las trampas de assert fatal del juego (RVA `0x1ec2933` y `0x1ec29f4` de `tlou-i-l`, `int3`→`nop`) deja que el juego siga tras un `CreateGraphicsPipelineState` fallido. Un run de 125 s expuso 188 shaders SM 6.0 sin traducir únicos con cero fallos de worker. La build .349 agrega `harvest=1`, que escribe cada DXIL crudo sin traducir a `LocalState\miss\<ref>.dxil` sin topes de log; su run de 420 s junta el lote para la próxima oleada de traducción. | El conjunto de shaders faltantes se puede reunir en un run en vez de una oleada por detención. |
| .350–.372 | El catálogo creció a 9.940 entradas (2.637 + 7.300 + 3) y se reemplazaron tres salidas de cómputo sobredimensionadas del pool viejo por builds optimizadas. El cuelgue de GPU al entrar al mundo del menú persistió. | Más cobertura y blobs más chicos no eliminaron el cuelgue por sí solos. |
| .373–.376 | El trazado por envío (`submit_trace=1`) aisló el cuelgue `0x887a0006` en el compute shader con emulación wave `3270aab2` (`790_0`). Reemplazar su pipeline de cómputo por un stub no-op eliminó el cuelgue y dejó avanzar al loader; un toggle nativo SM 6 por shader para el mismo shader devolvió `0x887a0005` y se descartó. | Un shader de cómputo, no el tamaño del catálogo ni la memoria, causaba el primer cuelgue de GPU. |
| .377 | Se corrigió una entrada faltante de `ISteamUserStats::RequestCurrentStats` en el slot 0 de la vtable de user-stats de Steam del host (los slots corridos provocaban una violación de acceso en `GetStatInt32`). El siguiente fallo fue un desbordamiento de pila `0xc00000fd` en `SC_DLL.dll` al compilar un PSO gráfico en un worker del invitado con pila chica. | Errores del shim del host y el tamaño de pila del invitado, no la lógica del juego, fueron los siguientes bloqueos. |
| .378–.379 | La creación nativa de PSO pasó a un worker dedicado de 4 MiB de pila por hilo llamante, eliminando el desbordamiento y alcanzando la pantalla inicial LANGUAGE. Un VS con stub emparejado con un PS real falló con `0x80070057`, que el juego informa como "File Integrity Problem" y cierra; limpiar solo el input layout no alcanzó porque la firma de salida VS→PS seguía sin coincidir. | Las etapas con stub deben ser compatibles de a pares. |
| .380 | Forzar `stub_ps` cada vez que se usaba `stub_vs` corrigió el fallo de linkage. El juego completó LANGUAGE, GAME DATA, BRIGHTNESS y ADJUSTMENTS mediante entrada remota de teclado y luego se detuvo en el logo de Sony porque un PS faltante emparejado con un VS real todavía trababa la creación del pipeline. | La configuración inicial ya se puede pasar con entrada remota; el cuelgue restante venía de otro par real/stub mezclado. |
| .381 | Cuando una de las etapas gráficas carece de shader traducido, VS y PS se reemplazan por stubs compatibles y se limpia el input layout; la lista `skip_cs_refs` en tiempo de ejecución también pone stubs a `3270aab2` y a los 24 compute shaders del pool viejo que aparecen en el anillo del cuelgue del mundo del menú. La consola pasó los logos de Sony Interactive Entertainment, Naughty Dog e Iron Galaxy, el aviso PRESS ANY KEY y llegó al menú principal de The Last of Us Part I (THE LAST OF US / LEFT BEHIND / OPTIONS / EXTRAS / QUIT TO DESKTOP). El menú principal muestra "Building Shaders: Main Story 26% | Left Behind 36%" en la esquina. | El menú principal es alcanzable en la consola; los efectos visuales están incompletos porque muchos shaders sin traducir y 25 compute shaders están como stubs. |

<details>
<summary>Configuración del host y parches en tiempo de ejecución</summary>

El host Tiramisu UWP (`Cam.TiramisuSaveTest`) continuó entre las builds .82 y .349. `LocalState\sm51.cfg` incluye parches y perillas en tiempo de ejecución: `site 2196dc2 1e4d8e0`, `patch 20ce2f6 488b41e0493940307f12` (restaura los bytes originales del invitado), `parallel_pso=1`, `quiet=0`, `dxil_native` (0/1/2), `dxil_cap`, `dxil_p1`, `dxil_p2`, `dxil_bed`, `dxil_scdll`, y `harvest=1` para el volcado de shaders faltantes. Para la recolección se agregan dos parches (`patch 1ec2933 90`, `patch 1ec29f4 90`) que convierten las trampas de assert fatal en no-ops. La auditoría de cfg también encontró que `site 1fc4e09 1e4d8e0` y `site 1f6b867 1e4d764` quitan 48 s de sleeps inyectados en el arranque, y que el viejo bypass del `bg token wait` ya no se aplica porque la imagen del invitado en la consola ya está modificada en los bytes esperados. `settings.ini` usa `auto_launch=TLOU-OneS-Local`; el VFS offline ejecuta la instalación local solo con Direct3D 12 por hardware.

La ruta nativa agrega una cabecera pequeña (`ones_dxil_native.h`) que parchea los patrones de capacidad de `D3D12Core.dll` (P1/P2 → SM 6.6), levanta `scdxil.dll` con `LoadLibrary` o auto-mapeo y parchea la tabla de importaciones de `SC_DLL` para `LoadLibraryW` / `GetProcAddress`. Este repositorio no incluye ese código ni el catálogo de shaders.


La configuración de prueba .381 usa `dxil_native=0`, `harvest=1`, `stub_missing=1`, `parallel_pso=1`, `submit_trace=1`, `psocache=0`, `skip_cs_refs=<3270aab2 más los 24 tags de cómputo del pool viejo>` y los tres parches de asserts/sites. Los cambios de host fuera de este repositorio incluyen un hilo dedicado de 4 MiB de pila por hilo llamante para la creación nativa de PSO, el emparejamiento de etapas gráficas faltantes con stubs compatibles de firma y el arreglo del slot de la vtable de user-stats de Steam. La persistencia de caché de pipelines (`psocache=1`) está rota en esta consola (`GetCachedBlob` y luego pérdida de dispositivo) y permanece apagada. El host también expone un endpoint de streaming en vivo por HTTP, pero su encoder H.264 rechazó el device manager de D3D11 incluso con `D3D11_CREATE_DEVICE_VIDEO_SUPPORT`; las capturas documentadas se tomaron con capturas de pantalla de Device Portal.
</details>

## Evidencia en consola

**Build .381 (28 de diciembre de 2026).** Tras un reinicio real de la consola, la build .381 alcanzó la pantalla LANGUAGE inicial unos 3,5 minutos después de arrancar el host y luego completó GAME DATA, BRIGHTNESS y ADJUSTMENTS mediante la interfaz de control remoto HTTP del host (teclas virtuales 32 y 13). Con `stub_missing=1` y `skip_cs_refs` cubriendo `3270aab2` más los 24 compute shaders del pool viejo del anillo del cuelgue, pasó los logos de Sony Interactive Entertainment, Naughty Dog e Iron Galaxy, el aviso PRESS ANY KEY y llegó al menú principal de The Last of Us Part I sin pérdida de dispositivo. El menú lista THE LAST OF US, LEFT BEHIND, OPTIONS, EXTRAS y QUIT TO DESKTOP, con "Building Shaders: Main Story 26% | Left Behind 36%" en la esquina. El audio siguió en silencio digital y el fondo del menú se vio negro porque las pasadas de cómputo e iluminación estaban como stubs. Capturas: [docs/shot-381-language.png](docs/shot-381-language.png) y [docs/shot-381-menu.png](docs/shot-381-menu.png).

**Build .343 / .344 (26 de diciembre de 2026).** Tras recompilar con `/O1` siete shaders de píxel sobredimensionados, un run alcanzó 764 pipelines de cómputo y 929 de gráficos en unos 130 s; el diagnóstico del loader pasó de `world-home-dict-1` (head de cola 22) a `part-actor-t1x-flashlight` (head 96), con la memoria de la app en un pico cercano a 3,9 GiB en lugar de 4,5 GiB. Luego el run se detuvo en `CreateGraphicsPipelineState` (`0x80004005`) en la siguiente oleada de shaders SM 6.0 sin traducir.

**Build .349, recolección (26 de diciembre de 2026).** Con las trampas de assert fatal parcheadas a `nop`, un run de 125 s registró 188 shaders SM 6.0 sin traducir únicos con cero fallos de worker y siguió renderizando. El run de 420 s con `harvest=1` junta los blobs DXIL crudos de esas referencias en `LocalState\miss\` para la próxima oleada del catálogo.

**Build .327 (26 de diciembre de 2026).** Durante una ventana de 240 s la consola registró 10.508 presentaciones a unos 52 fps (`fps100` 5.179 en el diagnóstico final). El resumen de sonda fue `sm=66 control=1 trans=4/4 vertex=32/32 startup=3/3 intro=2/2 removed=00000000`. Los mismos diagnósticos informaron cero fallos de worker, cero eventos de falta de memoria, cero shaders sin traducir y ninguna pérdida de dispositivo. La memoria de la app tuvo un pico de 3.659 MiB sobre el límite de 5.120 MiB. Solo se crearon 37 pipelines de cómputo únicos y un pipeline de gráficos durante la ventana, así que la tasa de cuadros describe la escena de carga, no el rendimiento de creación de pipelines. Las 41 muestras saneadas están en [docs/run-327.csv](docs/run-327.csv).

**Build 0.2.54.81.** La muestra final, a los 713,469 segundos, registró 20.152 presentaciones. Las 71 muestras informaron cero fallos de worker y cero eventos de falta de memoria. La memoria de la app tuvo un pico de 4.418 MiB, con 702 MiB libres bajo el límite medido de UWP. Ese margen aplica a esta secuencia de carga. Una escena jugable podría consumir más.

El log de audio seguía mostrando cero picos de salida y un contador de descartes en ascenso, con 26.233 descartes en el tick 56.500 del mezclador. Apareció una advertencia de planificación FIOS después del sexto marcador. Ninguna de las dos observaciones establece la causa del estancamiento.

![Serie temporal de memoria de la app y presentaciones acumuladas en Xbox One S](docs/loading.svg)

<details>
<summary>Sonda de hardware y método de medición</summary>

![Sonda original de la consola: 5120 MiB disponibles para UWP, sin AVX2 y nivel de características 12.0 de Direct3D](docs/probe.png)

La sonda independiente anterior creó un dispositivo y una cola de gráficos de Direct3D 12. Informó un presupuesto de app de 5.120 MiB, sin AVX2 y nivel de características 12.0. La creación de pipelines y la salida correcta de shaders requieren pruebas separadas.

La tabla de .81 contiene solo seis campos numéricos de una única ejecución. Las marcas de tiempo usan el tiempo de actividad del proceso. Las etiquetas de las capturas usan el tiempo transcurrido redondeado a segundos. La captura final precede a la última muestra de telemetría. Para validar la tabla y regenerar el gráfico con Python 3, ejecutar desde la raíz del repositorio:

```sh
python3 tools/plot.py
```

</details>

## Qué falta

1. **Traducir la oleada recolectada.** Bajar `LocalState\miss\*.dxil` de la build .349 y correr el ciclo automatizado del catálogo (extraer → convertir → preparar → compilar → validar → inyectar), contemplando los casos especiales conocidos.
2. **Hacer rápida la ruta nativa.** Implementar el override selectivo de shader model por pipeline (subir `[device+0x224]` a 0x66 solo mientras se compilan shaders DXIL sin traducir) para que la ruta del catálogo siga veloz mientras el back-end nativo resuelve los restantes; verificar P2 solo y el parche del llamador por PSO.
3. **Recompilar `1eadba3e`.** Un shader de píxel `/Od` de 2,6 MB todavía resiste al optimizador de fxc; probar otras estrategias de optimización o vías alternativas de compilación.
4. **Corregir la presión de memoria.** Liberar los 992 MiB retenidos del upload heap primario, activar la ruta de residencia diferida, quitar o subir el trim >4800 MiB y achicar el catálogo embebido en `.rdata`; el run de recolección tuvo un pico cercano a 4,8 GiB del límite de 5.120 MiB.
5. **Restablecer assets y audio faltantes.** Conseguir una instalación 1.1.4 completa para los 17 paks de `texturedict3`, `lut0/default-color-gray.dds`, `soundbank4/mus-cinematics.bnk`, `epic.psarc` y `mp-common.psarc`; revisar la tasa del hilo mezclador y los descartes de la FIFO, y verificar salida por altavoz en la consola.
6. **Restaurar la salida real de cómputo y los visuales del menú.** Reemplazar los 24 compute shaders stubeados del pool viejo (y `3270aab2`) por traducciones SM 5.1 correctas, y traducir los shaders SM 6 restantes; actualmente el menú principal se dibuja sobre un fondo negro sin efectos. Verificar que un arranque en frío llegue al menú con los shaders reales y confirmar la selección con un mando físico de Xbox.
7. **Probar el prólogo.** Cargar una escena jugable, mover al personaje, guardar y recargar. Medir tiempos de cuadro, salida de shaders y memoria en esa escena antes de citar FPS de juego.

## Alcance

Este repositorio contiene notas de progreso, capturas originales de la consola, tablas numéricas de muestra y un generador de gráficos. No distribuye el juego, shaders extraídos o traducidos, el catálogo de shaders, un paquete para consola ni un port jugable. Véase [Tiramisu](https://github.com/xanstomper/Tiramisu) para el host original.

## Contribuir

Véase [cómo informar una observación reproducible](CONTRIBUTING.md).

## Seguridad

Leer la [política de seguridad y privacidad](SECURITY.md) antes de compartir evidencia.

## Licencia

Véase [LICENSE](LICENSE) para el alcance de reutilización y el material de terceros.

## Autor

[camilin7483](https://github.com/camilin7483) mantiene este diario de pruebas.
