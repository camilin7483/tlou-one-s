# The Last of Us Part I on Xbox One S

Xbox One S compatibility research with Tiramisu UWP

**Status on 22 December 2026 · Loading screen reached. Main menu and gameplay remain unverified.** The PC version runs through an experimental compatibility host in Xbox Developer Mode. The console renders the rotating Firefly pendant locally. This project is independent of the game and console publishers.

[Console evidence](#console-evidence) · [What remains](#what-remains) · [Sample data](docs/run-81.csv) · [Deutsch](README.de.md)

### Demo

| Build .81 at 184 seconds | Same run at 663 seconds |
| --- | --- |
| ![Firefly emblem facing the camera on the black loading screen](docs/pendant.png) | ![The pendant seen edge-on over eleven minutes into the same run](docs/last-frame.png) |

The pendant keeps turning. The difference between these frames shows why a growing presentation counter alone cannot establish progress toward the menu.

## What changed

| Build | What the team observed | What it tells us |
| --- | --- | --- |
| .67 | Shader 395_0 created its pipeline and the audio engine initialized. Loading continued for over 24 minutes. | Those earlier errors no longer explain the full wait. |
| .68 | The host moved audio refill notifications to the device clock. In seven sampled log excerpts, all 18 visible packets contained 508–553 frames. In three .67 excerpts, 105 of 106 contained just 1–6. | The refill loop improved. The sampled audio was still silent. |
| .69 | A file cursor fix and a virtual Enter test left the loading screen visible for over seven minutes. | Neither experiment established the cause. The trace still showed physical controller routing. |
| .70–.74 | Instrumentation located a main-thread wait inside CommonGameInit. The renderer distributed shader loading in batches of 128. | A waiting thread can coexist with active shader work. |
| .81 | The trace went beyond render-b through deformer, wait-core and post. All six initialization markers appeared. | The earlier wait is no longer the last visible milestone. The next transition needs tracing. |
| .82 | The console selected the new package and accepted a launch request. | The .81 measurements below belong to a separate run. |

## Console evidence

![Time series of app memory and cumulative presentations on Xbox One S](docs/loading.svg)

**Build 0.2.54.81.** The final sample at 713.469 seconds recorded 20,152 presentations. All 71 samples reported zero worker faults and zero out-of-memory events. App memory peaked at 4,418 MiB, leaving 702 MiB under the measured UWP limit. That margin applies to this loading sequence. A playable scene could use more.

The audio log still showed zero output peaks and a rising drop counter, with 26,233 drops reported at mixer tick 56,500. A FIOS scheduling warning appeared after the sixth marker. Neither observation establishes the cause of the stall.

<details>
<summary>Hardware probe and measurement method</summary>

![Original console probe showing 5120 MiB available to UWP, no AVX2, and Direct3D feature level 12.0](docs/probe.png)

The earlier standalone probe created a Direct3D 12 device and graphics queue. It reported a 5,120 MiB app budget, no AVX2 and feature level 12.0. The host uses a Shader Model 5.1 translation path. Pipeline creation and correct shader output require separate tests.

The table contains only six numeric fields from a single run. Timestamps use process uptime. The screenshot labels use elapsed capture time rounded to whole seconds. The final screenshot precedes the final telemetry sample. To validate the table and regenerate the chart with Python 3, run the following from the repository root.

```sh
python3 tools/plot.py
```

</details>

## What remains

1. **Find the next unfinished task.** Trace the first wait after INIT-6 and identify its producer, completion signal and return value. Check the FIOS warning against that timeline before changing synchronization.
2. **Verify the menu visually.** Capture a readable menu and a selection made with a physical Xbox controller. Confirm that the menu can be reopened after a cold launch.
3. **Restore audible output.** Compare nonzero samples before and after mixing, check queue saturation and verify sound at the console. Local simulated-device tests do not establish speaker output.
4. **Test the prologue.** Load a playable scene, move the character, save and reload. Measure frame times, shader output and memory in that scene before quoting gameplay FPS.

## Scope

This repository contains progress notes, original console captures, a numerical sample table and a chart generator. It does not distribute the game, extracted shaders, a console package or a playable port. See [Tiramisu](https://github.com/xanstomper/Tiramisu) for the upstream host.

## Contributing

See [how to report a reproducible observation](CONTRIBUTING.md).

## Security

Read the [security and privacy policy](SECURITY.md) before sharing evidence.

## License

See [LICENSE](LICENSE) for the scope of reuse and third-party material.

## Author

[camilin7483](https://github.com/camilin7483) maintains this test journal.
