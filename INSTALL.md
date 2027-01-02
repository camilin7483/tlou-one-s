# Install — The Last of Us Part I compatibility layer on Xbox One S

This guide installs the experimental Tiramisu compatibility host (`Cam.TiramisuSaveTest` 0.2.54.584) and everything it needs to reach the main menu, **start** loading the prologue and render its first frame on an Xbox One S in Developer Mode. Read [what this build does and does not do](#what-this-build-does-and-does-not-do) first.

You need your own copy of **The Last of Us Part I** for Windows. No game files are distributed in this repository or its release.

---

## Release assets

Download all files from the GitHub Release **v0.2.54.584**:

<https://github.com/camilin7483/tlou-one-s/releases/tag/v0.2.54.584>

| File | Size (bytes) | SHA-256 | Purpose |
| --- | ---: | --- | --- |
| `Tiramisu-NativeCache.msix` | 156,277,859 | `e88a173d1dd5f0356512e0bbb57eefe820c51f5ffc91cbca7c44d51703052f57` | Compatibility host package, version 0.2.54.584 |
| `CamOneLocal.cer` | 1,052 | `acc8761766554e8fee8ac75eda236c76eb708df1540d18b116f201b508bfb49d` | Signing certificate for the package |
| `sm51.cfg` | 1,441 | `d16f598027c45f634929dbc04e02d244d1ca6fd0d2c3b904c794959f10825a0b` | Recommended host runtime config (`sm51.aggr3.cfg`: `defer_place=3` + `pool8` 512 MiB + ram2 + ring128 + lazy PSO + scache 1 GiB + native DXIL + `zswap=2` fast codec, pool 1024, `zswap_suspend=1`, `zswap_cool_sweeps=3`, sweep 8 s, window 1000 ms) |
| `settings.ini` | 1,175 | `adaa2a1e9e9d5f4e811a433f8539fc8f519c6bc91b25978842cf01d823a9be89` | Host settings with `auto_launch=TLOU-OneS-Local` and `deferred_vmem_threshold_mb=16` |
| `screeninfo.cfg` | 1,835 | `3c5bda931c058302cbbcc034ebdb2508f6dd80f172ace4da242038b2a022eaf3` | Game display config, `rs0125low` (`RenderScale=0.125`, all quality settings at minimum) |
| `compat-layer-0.584.tar.gz` | 157,981 | `6f169fde317fa74671c74094892d323a940397d3c33de691576c88a6dbb85661` | Snapshot of the `compat-layer/` source (documentation/parity; not needed to install) |
| `SHA256SUMS` | — | — | Checksums of the files above |

Verify before installing:

```sh
sha256sum -c SHA256SUMS
```

(On Windows, compare `certutil -hashfile <file> SHA256` output against the table.)

---

## What this build does and does not do

- **Reaches the main menu** with the native rendered background (vines, potted plant, curtains, sunset). "Building Shaders" completes in about 6.5 minutes thanks to the lazy native PSO path.
- **Starts loading the prologue** (Story → CONTINUE) and, with the recommended configuration (`sm51.cfg` + `rs0125low` `screeninfo.cfg`), **renders the first prologue frame** (Sarah in bed in the dark bedroom) at about t≈195 s after CONTINUE. H7 zswap with the fast sweep (64 KiB blocks, LZ4, 1,024 MiB pool) and per-thread suspend (`zswap_suspend=1`) completes the PSO phase (`pso_live` ~9,547) and the resource wave (`dcm` 1,346, `cmb` 1,041, `def` 284, `priv` 5,106 MiB) with `corrupt=0`, `lost=0`, `fail=0`.
- **Does not reach a playable scene yet.** The run that rendered the first frame (`c584h_2`) died about two seconds later on the flaky `Single Frame Upload` assertion (`Allocation failed: 5505280 bytes 256 aligned in ndlib/render/ngen/dynamic-buffer.cpp:50`, `FATAL VEH 0x80000003` at `tlou-i-l.exe+0x3b4189`; the flake appears in ~2/4 runs and also in .570 without zswap). Later runs hit a guest logical cap, `LoadingHeap::Alloc() - Out of main level heap memory!` (2,032 MiB `LOADING_HEAP` budget row; cfg bumps under test). Retries were in progress at publication; no run is known to advance past the first frame. Always install a new package version: reinstalling the same version via WDP wipes `LocalState` (profile and save). See [`docs/why-no-prologue.md`](docs/why-no-prologue.md) for the measurements, and [`docs/why-no-prologue.es.md`](docs/why-no-prologue.es.md) for Spanish.
- Not included: shader catalog, extracted or translated shaders, driver files, game files.

---

## Requirements

- Xbox One S in Developer Mode (the measurements were taken on an Xbox One S; the 5,120 MiB ceiling applies to the Developer Mode UWP sandbox).
- Xbox and your phone/computer on the same Wi-Fi network.
- A Microsoft account and a free Microsoft Partner Center developer account (Individual accounts are free).
- A browser and, optionally, Git Bash / WSL / a Linux or macOS terminal for the command-line install fallback.
- The Windows PC game files for The Last of Us Part I (version whose `tlou-i-l.exe` is 60,442,112 bytes, MD5 `27179453f5b28aaa6e91385fca5c7329`).

---

## Step 1 — Enable Developer Mode

1. On the Xbox, open the **Microsoft Store**, search for **Xbox Dev Mode**, and install it.
2. Open the app; it shows an **activation code**. Write it down.
3. On your phone or computer, register at Partner Center: <https://developer.microsoft.com/en-us/microsoft-store/register/> (Individual accounts are free).
4. In Partner Center go to **Xbox configuration → Devices** (<https://partner.microsoft.com/xboxconfig/devices>), enter the activation code, and click **Agree and activate**.
5. Back on the Xbox, open **Xbox Dev Mode** and choose **Switch to Dev Mode** (or **Switch and restart**). The console restarts.
6. After the restart, open **Dev Home** (the Dev Mode home screen).

## Step 2 — Enable the Device Portal and the memory setting

1. In **Dev Home**, go to **Home → Remote Access → Remote Access Settings**.
2. Turn ON **Enable Xbox Device Portal**.
3. Turn ON **Require authentication**, set a username and password, and save. You will use these to sign in to the portal. Write down the portal address shown (it looks like `https://<ip>:11443`); `<ip>` is your Xbox's address.
4. In **Dev Home**, go to **Settings** and turn ON **"Treat UWP apps as games by default"**. This grants the app the 5 GB memory envelope; without it the app can close right after opening.

Replace every `<ip>` below with your console's address (for example the one shown in Remote Access Settings). Never share your portal password or your console IP publicly.

## Step 3 — Patch your own game executable (Patch B)

The compatibility layer patches the guest exe's memory budget in three places. Use a copy of your own game; keep the original safe. These offsets are tied to the build whose `tlou-i-l.exe` is **60,442,112 bytes, MD5 `27179453f5b28aaa6e91385fca5c7329`**. Do not apply them to another build.

Make these three 8-byte edits in `tlou-i-l.exe` with any hex editor (offsets are from the start of the file; the virtual addresses are given for reference):

| File offset | Virtual address | Original bytes | Replace with | Meaning |
| --- | --- | --- | --- | --- |
| `0x2C473D8` | `0x142C47FD8` | `00 00 40 44 00 00 00 00` | `00 00 00 70 00 00 00 00` | `ALLOCATION_CPU_MEMORY` 1,092 → 1,792 MiB |
| `0x2C483B8` | `0x142C48FB8` | `00 00 94 00 00 00 00 00` | `00 00 00 02 00 00 00 00` | `ALLOCATION_FIOS_STATIC_PSARC` 9.25 → 32 MiB |
| `0x3B17AD` | `0x1403B23AD` | `00 00 20 1A 03 00 00 00` | `00 00 E0 45 03 00 00 00` | kind=2 context total `0x31A200000` → `0x345E00000` |

Verify the result: the patched exe must be 60,442,112 bytes with MD5 `4fd2f0fe56835c7ce0dafd8e403203de`. If your MD5 differs, you edited the wrong bytes or the wrong game build.

The stable `sm51.cfg` applies the rest of the runtime memory patches (`ram2` + `ring128` + `pool8` 512 MiB `Buffer` pool) to the loaded guest image. Those `patch` lines also depend on the exact same game build.

## Step 4 — Install the package

Try the Device Portal website first:

1. Open the portal address from Step 2 in a browser: `https://<ip>:11443`. Choose **Advanced → Continue** for the certificate warning.
2. Sign in with the portal username and password.
3. Go to **My games & apps → Add**.
4. In **App package** choose `Tiramisu-NativeCache.msix`. Leave **Dependencies** empty. There is **no Certificate box** on the current Xbox Device Portal; do not look for one. Click **Add**.
5. Wait until the install finishes. The installed package is `Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y`.

If the website install fails (signature or upload error), use the command-line installer, which sends the `.msix` and the `.cer` together:

```sh
git clone https://github.com/xanstomper/Tiramisu.git
cd Tiramisu
export DP_HOST=<ip>
export DP_USER=<portal_user>
export DP_PASS=<portal_password>
bash tools/deploy.sh install ./Tiramisu-NativeCache.msix ./CamOneLocal.cer
```

Put `Tiramisu-NativeCache.msix` and `CamOneLocal.cer` in the `Tiramisu` folder first. A good result ends with `INSTALL OK`. To confirm, check the packages list in the portal or via the WDP API for `Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y`.

Do **not** open or install `CamOneLocal.cer` on your computer and do not put it in the Dependencies box; it is only for the Xbox package signature.

## Step 5 — Launch once, then upload the configuration files

1. On the Xbox, open **Dev Home → My games & apps**, select **TiramisuNativeCache** (`Cam.TiramisuSaveTest`) and press **A**. This first run creates the package's `LocalState` folder. Close the app (or use force-stop in the portal) before uploading files.
2. In the Device Portal (`https://<ip>:11443`) open **File Explorer → LocalAppData → Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y → LocalState**.
3. Upload these two files into `LocalState` (overwrite if they exist):
   - `sm51.cfg`
   - `settings.ini`
4. Go to `LocalState\drive_c\users\player\Saved Games\The Last of Us Part I\users\1\` (create the folders if missing) and upload:
   - `screeninfo.cfg`
5. Optionally create an empty `tiramisu.log` in `LocalState` to make the log easy to find in File Explorer.

Notes on the config files:

- `settings.ini` contains `auto_launch=TLOU-OneS-Local`, so the app launches the game automatically once the host starts. If you prefer to launch manually, remove that line (or upload a copy without it) and use `POST http://<ip>:9127/api/launch/TLOU-OneS-Local` or the Dev Home game tile.
- Keep `deferred_vmem_threshold_mb=16` in `settings.ini`. Setting it to `1` breaks the boot with a `Single Frame Upload` assertion.
- Do not edit `sm51.cfg` to `scache_x=32`; the 1 GiB store (`scache_x=64`) keeps the warm menu entries and persists new compilations. `sm51.cfg` also sets `defer_place=3` (4 KiB alignment for small committed resources + 4 MiB `CommSlab` slabs), `lazy_pso=1`, `scache_dir=D:\DevelopmentFiles\scache2`, the `ram2`/`ring128` patches, the `pool8` patch `patch 2c495b8 0000002000000000` (512 MiB / 8 chunks; other values break boot), and the H7 zswap fast sweep: `zswap=2`, `zswap_high_mb=3900`, `zswap_pool_mb=1024`, `zswap_sweep_s=8`, `zswap_window_ms=1000`, `zswap_level=1`, `zswap_codec=2`, `zswap_suspend=1`, `zswap_cool_sweeps=3`.
- `screeninfo.cfg` is the `rs0125low` display config (`RenderScale=0.125`, minimum quality settings). It is included so a fresh install starts from the tested state. The game does not rewrite it on crash.

## Step 6 — Put your own game files on the console

The host looks for the game under `D:\DevelopmentFiles\TiramisuGames`. The tested game folder is `TLOU-OneS-Local`.

1. Start the installed app once (Step 5) so the folders exist. If you uploaded `settings.ini` with `auto_launch`, the game may try to start now; that is fine, close it after the folder check (force-stop in the portal).
2. Upload your complete local game copy, including the patched `tlou-i-l.exe` from Step 3 and every DLL, pak and asset folder beside it, to:
   - `D:\DevelopmentFiles\TiramisuGames\TLOU-OneS-Local\`
   - In Device Portal **File Explorer** this is **DevelopmentFiles → TiramisuGames → TLOU-OneS-Local**. Create the folders if they do not exist.
3. Do not rename the game folder: the auto-launch target and the tested settings use `TLOU-OneS-Local`.

Upload options, fastest first:

- **LAN dashboard (`http://<ip>:9127`)**: with the host running, open the dashboard on a computer/phone and upload the game folder or a ZIP named `TLOU-OneS-Local`. The dashboard creates/uses `TLOU-OneS-Local`; wait for the transfer to finish.
- **Direct upload of the patched exe** while the app is running and the game is not. Use a client that sends the whole body in one PUT (for example `curl --data-binary`). A canceled or retried upload can leave the host answering `409 already uploading` for about two minutes; if that happens, force-stop and re-open the app, then try again:

  ```sh
  curl -X PUT --data-binary @tlou-i-l.exe \
    "http://<ip>:9127/api/upload-file?game=TLOU-OneS-Local&rel=tlou-i-l.exe&batch=1"
  ```

- **Device Portal File Explorer** for the rest of the files (uploading a large tree is slow; prefer the dashboard for the bulk of the game data).

The game executable inside the console must be the **patched** one. Confirm it is the file from Step 3 (MD5 `4fd2f0fe56835c7ce0dafd8e403203de`).

## Step 7 — Run it

1. Start the app from **Dev Home → My games & apps**. With `auto_launch=TLOU-OneS-Local` it launches the game itself; otherwise send `POST http://<ip>:9127/api/launch/TLOU-OneS-Local` or press the game tile in the Dev Home library.
2. First boot (empty `D:\DevelopmentFiles\scache2`): the "Building Shaders" library finishes in about 6.5 minutes (lazy native PSO path) and the host reaches the main menu several minutes after start. With a warm scache (the store keeps ~14,000+ menu entries in `D:\DevelopmentFiles\scache2`) the menu comes up in roughly 2–4 minutes. Boot may take a bit longer on the very first run.
3. Navigation with the host's remote keyboard (virtual keys go to the game):
   - **Enter** — PRESS ANY KEY
   - **Enter** — main menu (THE LAST OF US / LEFT BEHIND / OPTIONS / EXTRAS / QUIT TO DESKTOP)
   - **Space** — dismiss the "Building Shaders" notice
   - **Enter** on STORY → **CONTINUE (Prologue)** → **Space/Enter** to start the load
   - Menu list: STORY → CONTINUE (Prologue) / NEW GAME / LOAD GAME
4. Expected behavior:
   - Menu background renders natively (vines, plant, curtains, sunset). Horizontal banding on a few elements comes from a small number of PSOs whose blobs were already freed at first bind and fell back to stubs.
   - "Building Shaders" completes on the lazy path; it is not stuck at 1–4%.
   - CONTINUE starts the prologue load: loading spinner at ~43–45 fps. With the recommended configuration the load reaches the first prologue frame (Sarah in bed, dark bedroom, with heavy mesh/dither artifacts) at about t≈195 s, then in most runs the process dies ~2 s later on the flaky `Single Frame Upload` assertion and the app exits. Later runs that pass it hit `LoadingHeap::Alloc() - Out of main level heap memory!`. The scene does not advance beyond that first frame; the playable scene is not reached.

---

## Troubleshooting

| Symptom | What to do |
| --- | --- |
| App opens then closes immediately | Make sure **Treat UWP apps as games by default** is ON in Dev Home → Settings (Step 2), then relaunch. |
| Portal shows a certificate warning | Normal. **Advanced → Continue**. |
| Web install fails with a signature error | Use the command-line installer in Step 4 with `Tiramisu-NativeCache.msix` + `CamOneLocal.cer`. |
| `INSTALL OK` but the app does not appear / version differs | Re-check the package list for `Cam.TiramisuSaveTest_0.2.54.584_x64__zr4gwe8bkbg0y`; an older install may still be selected. Uninstall older packages (this wipes their `LocalState`, so back up `D:\DevelopmentFiles\scache2` first if you want to keep it). |
| Start fails with an assertion mentioning `CPU Mem` / `Static PSARC` / `Memory::ValidateContext` | The exe is not the patched Patch B build, or it is a different game version. Restore your original, re-apply the three edits from Step 3, confirm MD5 `4fd2f0fe56835c7ce0dafd8e403203de`, and upload again. |
| Start fails with a `Single Frame Upload` assertion or a boot hang | Boot flake; force-stop and relaunch the app up to a few times. Do not set `deferred_vmem_threshold_mb=1`; keep `16`. |
| Stuck at "Building Shaders" / stage 5 forever | Check `sm51.cfg` was uploaded to the right package's `LocalState` and contains `lazy_pso=1`; check the device clock/reboot once. |
| "Building Shaders" takes very long or startup is slow | Expected on a cold `D:\DevelopmentFiles\scache2`; warm boots reuse ~14,000+ entries. Do not delete the scache folder unless you accept a cold rebuild (~67 min for the full native store; the lazy PSO path shortens the menu wait but the store rebuild is slow). |
| LAN dashboard (`:9127`) does not load | Same Wi-Fi as the Xbox, and use `http://` not `https://`. Check the app is running (the host must be open) and `settings.ini`/config uploaded. |
| Upload to dashboard fails with `409 already uploading` | A previous upload was interrupted. Wait ~2 minutes or force-stop and relaunch the app, then retry; use `curl --data-binary` without client retries. |
| Prologue frame renders then the app closes | Known flaky `Single Frame Upload` assertion (`dynamic-buffer.cpp:50`, 5,505,280 B), seen in ~2/4 runs and also in .570 without zswap. Relaunch and retry (keep the same cfg; the fast sweep and per-thread suspend are already active). Retries may instead hit `LoadingHeap::Alloc() - Out of main level heap memory!`, a guest logical cap still being patched. The scene does not advance beyond the first frame yet; see [`docs/why-no-prologue.md`](docs/why-no-prologue.md). |
| Menu renders but the prologue never appears | Known limitation of this build: the load reaches the first rendered prologue frame in most runs but does not advance beyond it (flaky `Single Frame Upload` assert / `LoadingHeap` logical cap). See [`docs/why-no-prologue.md`](docs/why-no-prologue.md). |

Do not change these while testing: `deferred_vmem_threshold_mb=16` (1 breaks boot), `scache_x=64` (32 re-caps the 1 GiB store), `psocache=0` (`psocache=1` removes the device on this console), `defer_place=3`, `zswap_suspend=1` with `zswap_codec=2` and `zswap_cool_sweeps=3` (they keep the restore race and corruption out), and the `ram2`/`ring128`/`pool8` patch lines in `sm51.cfg` (the `pool8` patch `patch 2c495b8 0000002000000000` must keep its exact value; other values break boot).

---

## See also

- [Why the prologue does not start — measurements](docs/why-no-prologue.md) ([Español](docs/why-no-prologue.es.md))
- [Architecture](docs/architecture.md) ([Español](docs/architecture.es.md))
- [Main README](README.md) ([Español](README.es.md))
- [Tiramisu upstream host](https://github.com/xanstomper/Tiramisu)
- [Guía de instalación en español](INSTALL.es.md)
