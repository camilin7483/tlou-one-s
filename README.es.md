# The Last of Us Part I en Xbox One S

Investigación de compatibilidad en Xbox One S con Tiramisu UWP

**Estado al 26 de diciembre de 2026 · Build .328 · Pantalla de carga alcanzada. El menú principal y el juego siguen sin verificar.** La versión de PC se ejecuta mediante un host de compatibilidad experimental en modo desarrollador de Xbox. La consola renderiza localmente el colgante Firefly en rotación. La build .327 lo hizo con una nueva ruta DXIL nativa, sin detenciones, fallos de worker ni pérdida del dispositivo. Este proyecto es independiente de los editores del juego y de la consola.

[Evidencia en consola](#evidencia-en-consola) · [Qué falta](#qué-falta) · [Datos de muestra](docs/run-81.csv) · [Muestras de la build .327](docs/run-327.csv) · [English](README.md)

### Demo

| Build .81 a los 184 segundos | La misma ejecución a los 663 segundos |
| --- | --- |
| ![Emblema Firefly de frente sobre la pantalla de carga negra](docs/pendant.png) | ![El colgante visto de canto once minutos después de la misma ejecución](docs/last-frame.png) |

El colgante sigue girando. La diferencia entre estos fotogramas muestra por qué un contador de presentaciones creciente no basta para demostrar avance hacia el menú.

![Pantalla de carga del colgante Firefly de la build .327 en Xbox One S](docs/shot-327.png)

Pantalla de carga de la build .327, 26 de diciembre de 2026. La misma escena, ahora dibujada mediante la ruta DXIL nativa en lugar del catálogo de traducción SM 5.1.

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
| .327 | Se corrigió el envoltorio de la biblioteca de pipelines para aceptar la sonda nativa y dejar pasar al controlador los shaders SM 6 sin traducir. La ventana completa de 240 s transcurrió sin detenciones, sin fallos, con cero shaders sin traducir y sin pérdida de dispositivo; la consola renderizó el colgante a unos 52 fps (10.508 presentaciones). La creación de pipelines fue lenta: 37 pipelines de cómputo únicos y 1 de gráficos en 240 s, frente a 763 de cómputo en 139 s antes del giro. El back-end DXIL parece compilar los shaders del catálogo SM 5.1 mediante `dxbc2dxil`, y la caché de la biblioteca de pipelines se había invalidado. | La pantalla de carga ya funciona sin que el catálogo de traducción esté en la ruta crítica para shaders faltantes, pero la tasa de creación de pipelines pasó a ser el costo visible. |
| .328 | Compilada y empaquetada con `dxil_native=2`, un ajuste solo nativo pensado para omitir el catálogo SM 5.1 y entregar el DXIL 6.0 original directamente al controlador. Su ejecución seguía en curso el 26 de diciembre de 2026. | Todavía no se afirma ningún resultado para .328. |

<details>
<summary>Configuración del host y parches en tiempo de ejecución</summary>

El host Tiramisu UWP (`Cam.TiramisuSaveTest`) continuó entre las builds .82 y .328. `LocalState\sm51.cfg` incluye parches en tiempo de ejecución: `site 2196dc2 1e4d8e0`, `patch 20ce2f6 488b41e0493940307f12` (restaura los bytes originales del invitado y corrige un antiguo fallo de worker en `0x20ce302`), `parallel_pso=1`, `quiet=0`, más el interruptor `dxil_native`. `settings.ini` usa `auto_launch=TLOU-OneS-Local`; el VFS offline ejecuta la instalación local solo con Direct3D 12 por hardware.

La ruta nativa agrega una cabecera pequeña (`ones_dxil_native.h`) que parchea los patrones de capacidad de `D3D12Core.dll` (P1/P2 → SM 6.6), levanta `scdxil.dll` con `LoadLibrary` o auto-mapeo y parchea la tabla de importaciones de `SC_DLL` para `LoadLibraryW` / `GetProcAddress`. Este repositorio no incluye ese código ni el catálogo de shaders.

</details>

## Evidencia en consola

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

1. **Verificar la ejecución solo nativa de .328.** Dejar que `dxil_native=2` termine su ventana y registrar tiempo de arranque, pipelines únicos, presentaciones, pérdida de dispositivo y shaders sin traducir frente a .327.
2. **Medir el tiempo de compilación del controlador.** Cronometrar en la consola cada llamada a `CreateGraphicsPipelineState` y `CreateComputePipelineState` para separar la compilación del back-end DXIL (incluido cualquier ida y vuelta por `dxbc2dxil` de los shaders del catálogo) de la ejecución en GPU. Una caché de la biblioteca de pipelines que sobreviva entre ejecuciones daría sentido a la comparación.
3. **Examinar más shaders en busca de rasgos DXIL más exigentes.** El censo cubrió 1.120 blobs únicos y no encontró operaciones wave ni quad, y sí un `switch`. Ampliarlo al resto: los shaders con wave, quad y muchos `switch` son donde una ruta DXIL nativa más probablemente se comporte distinto del catálogo.
4. **Retirar los stubs del catálogo.** Diecisiete shaders de píxel y uno de cómputo siguen siendo stubs temporales por tiempos de optimización agotados. Cualquiera de ellos puede detener un pipeline más adelante.
5. **Llegar al menú principal de forma visible.** Capturar un menú legible y una selección hecha con un mando físico de Xbox. Confirmar que el menú se puede reabrir tras un arranque en frío.
6. **Restablecer salida audible.** La salida de audio sigue sin verificar. Comparar muestras distintas de cero antes y después de la mezcla, revisar la saturación de la cola y verificar el sonido en la consola. Las pruebas locales con dispositivo simulado no demuestran salida por altavoz.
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
