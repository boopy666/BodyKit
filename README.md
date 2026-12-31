# BodyKit

Live weight gain for GTA VI's Jason and Lucia: the body fills out as they eat, in the order you choose, and slims after
lean days. A standalone [ViceHook](https://github.com/0x000NULL/vicehook) plugin (no Kerosene needed) for the Xbox Series
build **1.0.2.1** running on PC under a ViceHook layer: tested on Vodka and Larp More Better 0.9.1, and made for Vodka
Continued and the other larp forks, darner and VIctory too. Single player and offline only.

This repository holds the source. Players: take `BodyKit.asi` from [Releases](../../releases), and see the release's
README for installing and using it.

## Features

- **Live gain**: past the game's 125-calorie daily cap, every bite grows the body by its food, for either character,
  and either can feed the other. **Daily loss** after a lean day and a night's sleep.
- **Pace** (Slow, Normal, Fast, Custom), **Gain Order** per body region (Balanced, Apple, Pear, Hourglass, Even, Custom),
  **keyframes** between the character's own body and the full weight, **fullness** that swells the belly for a while.
- Every copy of a character shaped (companion, wardrobe preview, pause-menu model); the **pause menu's weight** follows;
  **Arms Clear Hips**; weights kept **per save slot**; **Hold Weight**, **Who Gains**, **Weight History**, **Profiles**.
- The **Body Shape** editor: 36 body sliders, 30 face sliders, clothes fit, bounce, saved shapes.
- A stats overlay and menu on ViceHook's overlay (F1; on a pad RB + d-pad down).

## Building

Windows, Visual Studio 2022 (or its Build Tools) with **Desktop development with C++**. Double-click `build.bat`, or run
it from a Developer Command Prompt. It writes `build\BodyKit.asi`. The ViceHook SDK it builds against is in
`sdk/vicehook` (headers and the export list; `build.bat` makes `ViceHook.lib` from `ViceHook.def`). Builds are
reproducible (`/Brepro`): the same source and compiler give the same bytes.

Every push is built by GitHub Actions (`.github/workflows/build.yml`); a tag `v*` attaches `BodyKit.asi` and its SHA-256
to a release.

To try a build, copy `build\BodyKit.asi` into your layer's `mods` folder beside `ViceHook.dll`. Its log lines go to
`ViceHook.log` there, prefixed `[BodyKit]`.

## Layout

| Path | What |
|---|---|
| `src/main.cpp` | Entry point: the script loop, the top page, Settings, About, other-mod detection |
| `src/ui.cpp` | The overlay menu and stats panel, keys and pad, `bodykit.ini` |
| `src/core.cpp` | Log, notifications, ini files, the ped resolver |
| `src/bodyshape.cpp` | Body Shape (sliders, the pose hook, face, fit, bounce, standing height, copies, Arms Clear Hips) and Live Gain (weight, calories, sleep, fullness, gain order, keyframes, pause-menu weight, history, profiles, all menus) |
| `src/fitness.cpp` | The game's per-character fitness records and the bite counter |
| `src/saves.cpp` | Which save slot the game loads and writes |
| `src/eat_count.inc` | Heavy Weight's bite patch for the fitness script, unchanged |
| `src/bk.h` | Shared declarations, the version and the game build |
| `sdk/vicehook` | The ViceHook SDK (MIT) |

All game addresses are for build 1.0.2.1 (PE timestamp `0x6AF783D4`). Every routine BodyKit calls or hooks has its first
bytes checked before use; anything that doesn't match switches its feature off and says why in the log.

## Contributing

Issues and pull requests are welcome. When reporting a problem, attach `ViceHook.log` and say which layer (and version)
you use. Keep changes to one feature per pull request, and run `build.bat` before sending one.

## Licence and credits

GPL-3.0-or-later ([LICENSE](LICENSE)). BodyKit stands on the work of others: Heavy Weight by sweetbellly (GPL-3.0), Kerosene
by ACDevkit and contributors (MIT), the Modmee Character Editor (GPL-3.0), the research of KLVS and Z-ROX (GPL-3.0),
SixNG / OpenVI (GPL-3.0) and ViceHook by Ethan Aldrich (MIT). See [CREDITS.md](CREDITS.md) and [licenses/](licenses).

GTA VI is Rockstar Games' and Take-Two's. This repository holds none of their files and isn't affiliated with them.
