# Instalación — The Last of Us Part I en Xbox One S con la capa de compatibilidad

Esta guía instala el host de compatibilidad experimental Tiramisu (`Cam.TiramisuSaveTest` 0.2.54.584) y todo lo necesario para llegar al menú principal, **empezar** a cargar el prólogo y renderizar su primer fotograma en una Xbox One S en modo desarrollador. Lee primero [qué hace y qué no hace esta build](#qué-hace-y-qué-no-hace-esta-build).

Necesitas tu propia copia de **The Last of Us Part I** para Windows. Ni este repositorio ni su release distribuyen archivos del juego.

---

## Assets del release

Descarga todos los archivos del GitHub Release **v0.2.54.584**:

<https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.584>

| Archivo | Tamaño (bytes) | SHA-256 | Para qué sirve |
| --- | ---: | --- | --- |
| `Tiramisu-NativeCache.msix` | 156.277.859 | `e88a173d1dd5f0356512e0bbb57eefe820c51f5ffc91cbca7c44d51703052f57` | Paquete del host de compatibilidad, versión 0.2.54.584 |
| `CamOneLocal.cer` | 1.052 | `acc8761766554e8fee8ac75eda236c76eb708df1540d18b116f201b508bfb49d` | Certificado de firma del paquete |
| `sm51.cfg` | 1.441 | `d16f598027c45f634929dbc04e02d244d1ca6fd0d2c3b904c794959f10825a0b` | Config recomendada del host (`sm51.aggr3.cfg`: `defer_place=3` + `pool8` 512 MiB + ram2 + ring128 + PSO perezoso + scache 1 GiB + DXIL nativo + `zswap=2` códec rápido, pool 1024, `zswap_suspend=1`, `zswap_cool_sweeps=3`, sweep 8 s, ventana 1000 ms) |
| `settings.ini` | 1.175 | `adaa2a1e9e9d5f4e811a433f8539fc8f519c6bc91b25978842cf01d823a9be89` | Ajustes del host con `auto_launch=TLOU-OneS-Local` y `deferred_vmem_threshold_mb=16` |
| `screeninfo.cfg` | 1.835 | `3c5bda931c058302cbbcc034ebdb2508f6dd80f172ace4da242038b2a022eaf3` | Config de pantalla del juego, `rs0125low` (`RenderScale=0.125`, calidad al mínimo) |
| `compat-layer-0.584.tar.gz` | 157.981 | `6f169fde317fa74671c74094892d323a940397d3c33de691576c88a6dbb85661` | Instantánea del código de `compat-layer/` (documentación/paridad; no hace falta para instalar) |
| `SHA256SUMS` | — | — | Sumas de verificación de los archivos anteriores |

Verifica antes de instalar:

```sh
sha256sum -c SHA256SUMS
```

(En Windows, compara la salida de `certutil -hashfile <archivo> SHA256` con la tabla.)

---

## Qué hace y qué no hace esta build

- **Llega al menú principal** con el fondo nativo renderizado (enredaderas, maceta, cortinas, atardecer). "Building Shaders" completa en unos 6,5 minutos gracias a la ruta lazy de PSO nativo.
- **Empieza a cargar el prólogo** (Story → CONTINUE) y, con la configuración recomendada (`sm51.cfg` + `screeninfo.cfg` `rs0125low`), **renderiza el primer fotograma del prólogo** (Sarah en la cama, habitación a oscuras) a t≈195 s tras CONTINUE. H7 zswap con el sweep rápido (bloques de 64 KiB, LZ4, pool de 1.024 MiB) y suspensión por hilo (`zswap_suspend=1`) completa la fase de PSO (`pso_live` ~9.547) y la ola de recursos (`dcm` 1.346, `cmb` 1.041, `def` 284, `priv` 5.106 MiB) con `corrupt=0`, `lost=0`, `fail=0`.
- **Todavía no alcanza una escena jugable.** La corrida que renderizó el primer fotograma (`c584h_2`) murió unos dos segundos después en la aserción esporádica `Single Frame Upload` (`Allocation failed: 5505280 bytes 256 aligned in ndlib/render/ngen/dynamic-buffer.cpp:50`, `FATAL VEH 0x80000003` en `tlou-i-l.exe+0x3b4189`; el fallo aparece en ~2/4 corridas y también en .570 sin zswap). Las corridas siguientes chocaron con un tope lógico del invitado, `LoadingHeap::Alloc() - Out of main level heap memory!` (fila de presupuesto `LOADING_HEAP` de 2.032 MiB; se están probando ajustes del cfg). Al publicar esto había reintentos en curso; ninguna corrida conocida avanza más allá del primer fotograma. Instala siempre una versión nueva del paquete: reinstalar la misma versión vía WDP borra `LocalState` (perfil y guardado). Las mediciones están en [`docs/why-no-prologue.es.md`](docs/why-no-prologue.es.md) (y [`docs/why-no-prologue.md`](docs/why-no-prologue.md) en inglés).
- No incluye: catálogo de shaders, shaders extraídos o traducidos, archivos del driver ni archivos del juego.

---

## Requisitos

- Xbox One S en modo desarrollador (las mediciones se tomaron en una Xbox One S; el techo de 5.120 MiB aplica al sandbox UWP del modo desarrollador).
- La Xbox y tu teléfono/PC en la misma red Wi-Fi.
- Una cuenta Microsoft y una cuenta de desarrollador gratuita de Microsoft Partner Center (las cuentas Individual son gratis).
- Un navegador y, opcionalmente, Git Bash / WSL / una terminal Linux o macOS para la instalación por línea de comandos.
- Los archivos de PC de The Last of Us Part I (la versión cuyo `tlou-i-l.exe` mide 60.442.112 bytes, MD5 `27179453f5b28aaa6e91385fca5c7329`).

---

## Paso 1 — Activar el modo desarrollador

1. En la Xbox, abre **Microsoft Store**, busca **Xbox Dev Mode** e instálalo.
2. Abre la app; muestra un **código de activación**. Anótalo.
3. En tu teléfono o PC, regístrate en Partner Center: <https://developer.microsoft.com/en-us/microsoft-store/register/> (las cuentas Individual son gratis).
4. En Partner Center ve a **Xbox configuration → Devices** (<https://partner.microsoft.com/xboxconfig/devices>), escribe el código de activación y pulsa **Agree and activate**.
5. De vuelta en la Xbox, abre **Xbox Dev Mode** y elige **Switch to Dev Mode** (o **Switch and restart**). La consola se reinicia.
6. Tras el reinicio, abre **Dev Home** (la pantalla de inicio del modo desarrollador).

## Paso 2 — Activar el Device Portal y el ajuste de memoria

1. En **Dev Home**, ve a **Home → Remote Access → Remote Access Settings**.
2. Activa **Enable Xbox Device Portal**.
3. Activa **Require authentication**, define usuario y contraseña, y guarda. Los usarás para entrar al portal. Anota la dirección que muestra (parecida a `https://<ip>:11443`); `<ip>` es la dirección de tu Xbox.
4. En **Dev Home**, ve a **Settings** y activa **"Treat UWP apps as games by default"**. Esto concede a la app el sobre de memoria de 5 GB; sin ello la app puede cerrarse justo después de abrir.

Sustituye cada `<ip>` de abajo por la dirección de tu consola (por ejemplo la que aparece en Remote Access Settings). No publiques tu contraseña del portal ni la IP de tu consola.

## Paso 3 — Parchear tu propio ejecutable del juego (Parche B)

La capa de compatibilidad parchea el presupuesto de memoria del ejecutable invitado en tres lugares. Usa una copia de tu propio juego y conserva el original. Estas posiciones corresponden a la build cuyo `tlou-i-l.exe` mide **60.442.112 bytes, MD5 `27179453f5b28aaa6e91385fca5c7329`**. No las apliques a otra build.

Haz estas tres ediciones de 8 bytes en `tlou-i-l.exe` con cualquier editor hexadecimal (los offsets son desde el inicio del archivo; las direcciones virtuales se dan como referencia):

| Offset del archivo | Dirección virtual | Bytes originales | Reemplazar por | Qué es |
| --- | --- | --- | --- | --- |
| `0x2C473D8` | `0x142C47FD8` | `00 00 40 44 00 00 00 00` | `00 00 00 70 00 00 00 00` | `ALLOCATION_CPU_MEMORY` 1.092 → 1.792 MiB |
| `0x2C483B8` | `0x142C48FB8` | `00 00 94 00 00 00 00 00` | `00 00 00 02 00 00 00 00` | `ALLOCATION_FIOS_STATIC_PSARC` 9,25 → 32 MiB |
| `0x3B17AD` | `0x1403B23AD` | `00 00 20 1A 03 00 00 00` | `00 00 E0 45 03 00 00 00` | total del contexto kind=2 `0x31A200000` → `0x345E00000` |

Verifica el resultado: el exe parcheado debe medir 60.442.112 bytes y tener MD5 `4fd2f0fe56835c7ce0dafd8e403203de`. Si tu MD5 es distinto, editaste los bytes o la build equivocados.

El `sm51.cfg` estable aplica el resto de parches de memoria en tiempo de ejecución (`ram2` + `ring128` + `pool8` del pool `Buffer` de 512 MiB) sobre la imagen invitada cargada. Esas líneas `patch` también dependen exactamente de esta build del juego.

## Paso 4 — Instalar el paquete

Prueba primero la web del Device Portal:

1. Abre en el navegador la dirección del portal del Paso 2: `https://<ip>:11443`. Elige **Advanced → Continue** ante el aviso de certificado.
2. Entra con el usuario y la contraseña del portal.
3. Ve a **My games & apps → Add**.
4. En **App package** elige `Tiramisu-NativeCache.msix`. Deja **Dependencies** vacío. En el Device Portal actual **no hay casilla de Certificate**; no la busques. Pulsa **Add**.
5. Espera a que termine la instalación. El paquete instalado es `Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y`.

Si la instalación por web falla (error de firma o de subida), usa el instalador por línea de comandos, que envía el `.msix` y el `.cer` juntos:

```sh
git clone https://github.com/xanstomper/Tiramisu.git
cd Tiramisu
export DP_HOST=<ip>
export DP_USER=<usuario_portal>
export DP_PASS=<contraseña_portal>
bash tools/deploy.sh install ./Tiramisu-NativeCache.msix ./CamOneLocal.cer
```

Coloca antes `Tiramisu-NativeCache.msix` y `CamOneLocal.cer` en la carpeta `Tiramisu`. Un resultado correcto termina con `INSTALL OK`. Para confirmar, revisa la lista de paquetes del portal o la API de WDP buscando `Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y`.

**No** abras ni instales `CamOneLocal.cer` en tu PC y no lo pongas en la casilla Dependencies; es solo para la firma del paquete en la Xbox.

## Paso 5 — Abrir una vez y subir los archivos de configuración

1. En la Xbox, abre **Dev Home → My games & apps**, selecciona **TiramisuNativeCache** (`Cam.TiramisuSaveTest`) y pulsa **A**. Esta primera ejecución crea la carpeta `LocalState` del paquete. Cierra la app (o usa force-stop en el portal) antes de subir archivos.
2. En el Device Portal (`https://<ip>:11443`) abre **File Explorer → LocalAppData → Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y → LocalState**.
3. Sube estos dos archivos a `LocalState` (sobrescribe si ya existen):
   - `sm51.cfg`
   - `settings.ini`
4. Ve a `LocalState\drive_c\users\player\Saved Games\The Last of Us Part I\users\1\` (crea las carpetas si faltan) y sube:
   - `screeninfo.cfg`
5. Opcional: crea un `tiramisu.log` vacío en `LocalState` para encontrar el log fácilmente en File Explorer.

Notas sobre los archivos de configuración:

- `settings.ini` trae `auto_launch=TLOU-OneS-Local`, así que la app lanza el juego automáticamente al arrancar el host. Si prefieres lanzarlo a mano, borra esa línea (o sube una copia sin ella) y usa `POST http://<ip>:9127/api/launch/TLOU-OneS-Local` o el tile del juego en Dev Home.
- Mantén `deferred_vmem_threshold_mb=16` en `settings.ini`. Ponerlo en `1` rompe el arranque con una aserción de `Single Frame Upload`.
- No cambies `sm51.cfg` a `scache_x=32`; el almacén de 1 GiB (`scache_x=64`) conserva las entradas tibias del menú y persiste las compilaciones nuevas. `sm51.cfg` también fija `defer_place=3` (alineación 4 KiB para recursos chicos committed + slabs `CommSlab` de 4 MiB), `lazy_pso=1`, `scache_dir=D:\DevelopmentFiles\scache2`, los parches `ram2`/`ring128`, el parche `pool8` `patch 2c495b8 0000002000000000` (512 MiB / 8 chunks; otros valores rompen el arranque) y el sweep rápido de H7 zswap: `zswap=2`, `zswap_high_mb=3900`, `zswap_pool_mb=1024`, `zswap_sweep_s=8`, `zswap_window_ms=1000`, `zswap_level=1`, `zswap_codec=2`, `zswap_suspend=1`, `zswap_cool_sweeps=3`.
- `screeninfo.cfg` es la config de pantalla `rs0125low` (`RenderScale=0.125`, calidad al mínimo). Se incluye para que una instalación nueva parta del estado probado. El juego no la reescribe al caer.

## Paso 6 — Poner tus propios archivos del juego en la consola

El host busca el juego en `D:\DevelopmentFiles\TiramisuGames`. La carpeta probada es `TLOU-OneS-Local`.

1. Inicia la app instalada una vez (Paso 5) para que existan las carpetas. Si subiste `settings.ini` con `auto_launch`, el juego puede intentar arrancar ahora; está bien, ciérralo tras comprobar las carpetas (force-stop en el portal).
2. Sube tu copia local completa del juego, incluido el `tlou-i-l.exe` parcheado del Paso 3 y todas las DLL, paks y carpetas de assets a su lado, a:
   - `D:\DevelopmentFiles\TiramisuGames\TLOU-OneS-Local\`
   - En **File Explorer** del Device Portal esto es **DevelopmentFiles → TiramisuGames → TLOU-OneS-Local**. Crea las carpetas si no existen.
3. No renombres la carpeta del juego: el auto-lanzamiento y los ajustes probados usan `TLOU-OneS-Local`.

Opciones de subida, de la más rápida a la más lenta:

- **Dashboard LAN (`http://<ip>:9127`)**: con el host en marcha, abre el dashboard en un PC/teléfono y sube la carpeta del juego o un ZIP llamado `TLOU-OneS-Local`. El dashboard crea/usa `TLOU-OneS-Local`; espera a que termine la transferencia.
- **Subida directa del exe parcheado** con la app en marcha y el juego detenido. Usa un cliente que envíe todo el cuerpo en un solo PUT (por ejemplo `curl --data-binary`). Una subida cancelada o reintentada puede dejar al host respondiendo `409 already uploading` unos dos minutos; si pasa, haz force-stop, reabre la app e inténtalo de nuevo:

  ```sh
  curl -X PUT --data-binary @tlou-i-l.exe \
    "http://<ip>:9127/api/upload-file?game=TLOU-OneS-Local&rel=tlou-i-l.exe&batch=1"
  ```

- **File Explorer del Device Portal** para el resto de archivos (subir un árbol grande es lento; para el grueso de los datos del juego conviene el dashboard).

El ejecutable dentro de la consola debe ser el **parcheado**. Confirma que es el archivo del Paso 3 (MD5 `4fd2f0fe56835c7ce0dafd8e403203de`).

## Paso 7 — Ejecutarlo

1. Abre la app desde **Dev Home → My games & apps**. Con `auto_launch=TLOU-OneS-Local` lanza el juego sola; si no, envía `POST http://<ip>:9127/api/launch/TLOU-OneS-Local` o pulsa el tile del juego en la biblioteca de Dev Home.
2. Primer arranque (`D:\DevelopmentFiles\scache2` vacío): la biblioteca de "Building Shaders" termina en unos 6,5 minutos (ruta lazy de PSO nativo) y el host llega al menú principal varios minutos después de iniciar. Con el scache tibio (el almacén conserva ~14.000+ entradas del menú en `D:\DevelopmentFiles\scache2`) el menú aparece en unos 2–4 minutos. El primer arranque puede tardar algo más.
3. Navegación con el teclado remoto del host (las teclas virtuales llegan al juego):
   - **Enter** — PRESS ANY KEY
   - **Enter** — menú principal (THE LAST OF US / LEFT BEHIND / OPTIONS / EXTRAS / QUIT TO DESKTOP)
   - **Space** — cierra el aviso de "Building Shaders"
   - **Enter** sobre STORY → **CONTINUE (Prologue)** → **Space/Enter** para iniciar la carga
   - Lista del menú: STORY → CONTINUE (Prologue) / NEW GAME / LOAD GAME
4. Comportamiento esperado:
   - El fondo del menú se renderiza nativo (enredaderas, planta, cortinas, atardecer). Las bandas horizontales en algunos elementos vienen de unos pocos PSOs cuyo blob ya estaba liberado en el primer bind y cayeron a stub.
   - "Building Shaders" completa por la ruta lazy; no se queda en 1–4%.
   - CONTINUE inicia la carga del prólogo: spinner a ~43–45 fps. Con la configuración recomendada la carga llega al primer fotograma del prólogo (Sarah en la cama, habitación a oscuras, con artefactos fuertes de malla/dither) a t≈195 s, y después en la mayoría de las corridas el proceso muere ~2 s más tarde en la aserción esporádica `Single Frame Upload` y la app se cierra. Las corridas que la pasan chocan con `LoadingHeap::Alloc() - Out of main level heap memory!`. La escena no avanza más allá de ese primer fotograma; no se alcanza la escena jugable.

---

## Solución de problemas

| Síntoma | Qué hacer |
| --- | --- |
| La app abre y se cierra al instante | Asegúrate de que **Treat UWP apps as games by default** está activo en Dev Home → Settings (Paso 2) y relanza. |
| El portal muestra aviso de certificado | Normal. **Advanced → Continue**. |
| La instalación web falla con error de firma | Usa el instalador por línea de comandos del Paso 4 con `Tiramisu-NativeCache.msix` + `CamOneLocal.cer`. |
| `INSTALL OK` pero la app no aparece o la versión difiere | Revisa en la lista de paquetes `Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y`; puede seguir seleccionada una instalación vieja. Desinstala las viejas (eso borra su `LocalState`, así que respalda antes `D:\DevelopmentFiles\scache2` si quieres conservarlo). |
| El arranque falla con una aserción de `CPU Mem` / `Static PSARC` / `Memory::ValidateContext` | El exe no es el parcheado (Parche B) o es otra versión del juego. Restaura tu original, reaplica las tres ediciones del Paso 3, confirma MD5 `4fd2f0fe56835c7ce0dafd8e403203de` y vuelve a subirlo. |
| El arranque falla con una aserción de `Single Frame Upload` o se cuelga | Fallo esporádico de arranque; haz force-stop y relanza la app hasta un par de veces. No pongas `deferred_vmem_threshold_mb=1`; mantenlo en `16`. |
| Atascado en "Building Shaders" / etapa 5 para siempre | Comprueba que `sm51.cfg` está en el `LocalState` del paquete correcto y contiene `lazy_pso=1`; revisa el reloj de la consola y reinícala una vez. |
| "Building Shaders" tarda muchísimo o el arranque es lento | Esperado con `D:\DevelopmentFiles\scache2` en frío; los arranques tibios reutilizan ~14.000+ entradas. No borres la carpeta scache salvo que aceptes reconstruirla en frío (~67 min para el almacén nativo completo; la ruta lazy acorta la espera del menú pero la reconstrucción del almacén es lenta). |
| El dashboard LAN (`:9127`) no carga | Misma Wi-Fi que la Xbox y usa `http://`, no `https://`. Comprueba que la app está en marcha (el host debe estar abierto) y que subiste la config. |
| La subida al dashboard falla con `409 already uploading` | Una subida anterior quedó cortada. Espera ~2 minutos o haz force-stop y reabre la app, y reintenta; usa `curl --data-binary` sin reintentos del cliente. |
| El fotograma del prólogo se renderiza y luego la app se cierra | Aserción esporádica `Single Frame Upload` (`dynamic-buffer.cpp:50`, 5.505.280 B), vista en ~2/4 corridas y también en .570 sin zswap. Relanza y reintenta (mantén el mismo cfg; el sweep rápido y la suspensión por hilo ya están activos). Los reintentos pueden chocar en cambio con `LoadingHeap::Alloc() - Out of main level heap memory!`, un tope lógico del invitado que se sigue parcheando. La escena no avanza más allá del primer fotograma; véase [`docs/why-no-prologue.es.md`](docs/why-no-prologue.es.md). |
| El menú se dibuja pero el prólogo nunca aparece | Limitación conocida de esta build: la carga llega al primer fotograma renderizado del prólogo en la mayoría de las corridas pero no avanza más allá (aserción esporádica `Single Frame Upload` / tope lógico `LoadingHeap`). Véase [`docs/why-no-prologue.es.md`](docs/why-no-prologue.es.md). |

No cambies esto mientras pruebas: `deferred_vmem_threshold_mb=16` (1 rompe el arranque), `scache_x=64` (32 vuelve a topar el almacén en 1 GiB), `psocache=0` (`psocache=1` pierde el dispositivo en esta consola), `defer_place=3`, `zswap_suspend=1` con `zswap_codec=2` y `zswap_cool_sweeps=3` (mantienen fuera la carrera de restauración y la corrupción) y las líneas `ram2`/`ring128`/`pool8` de `sm51.cfg` (el parche `pool8` `patch 2c495b8 0000002000000000` debe conservar su valor exacto; otros valores rompen el arranque).

---

## Véase también

- [Por qué no arranca el prólogo — mediciones](docs/why-no-prologue.es.md) ([English](docs/why-no-prologue.md))
- [Arquitectura](docs/architecture.es.md) ([English](docs/architecture.md))
- [README principal](README.es.md) ([English](README.md))
- [Host Tiramisu upstream](https://github.com/xanstomper/Tiramisu)
- [Install guide in English](INSTALL.md)
