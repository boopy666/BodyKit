# Credits

BodyKit is licensed GPL-3.0-or-later. It stands on the work of others:

- **Kerosene** by ACDevkit and the Kerosene contributors (MIT, github.com/ACDevkit/Kerosene). BodyKit's Body Shape
  (`src/bodyshape.cpp`) is Kerosene's Body Shape, taken whole and extended; the ped resolver in `src/core.cpp` and
  `build.bat` follow Kerosene's. Kerosene's MIT licence is in full in
  `licenses/Kerosene-MIT.txt`.

- **Heavy Weight** by sweetbellly (GPL-3.0-or-later, github.com/sweetbellly/heavy-weight-kerosene): the research and code
  behind 1.0.0's bites and fitness records (`src/fitness.cpp`, `eat_count.inc` unchanged), save slots
  (`src/saves.cpp`), the pause menu's weight, every copy of a character, Arms Clear Hips and the text hook's chain in
  front of VISE (`src/bodyshape.cpp`). Thank you.
- **Modmee Character Editor** by Modmee (GPL-3.0-or-later, github.com/Modmee/modmee-character-editor): the method
  behind Body Shape, which Kerosene wrote again with Modmee's permission.
- **KLVS and Z-ROX** (GPL-3.0-or-later): the research and data Modmee's editor is built on (the body-control store
  chain, the setter and the bone look-up). Their notice asks every work made from it to credit "KLVS and Z-ROX".
- **SixNG** by holdmysocks, the library behind **OpenVI** by TheoBIET (GPL-3.0): the game's own names of its body
  controls.
- **ViceHook** by Ethan Aldrich (MIT, `licenses/ViceHook-MIT.txt`): the plugin loader and SDK in `sdk/vicehook` (its `LICENSE` and `NOTICE.md`
  there, including the GTA VI NativeDB, CC BY 4.0).

BodyKit's own additions (Live Gain, the calorie trigger, meal detection, Daily Loss, Gain Order, Fullness, Saved
Shapes, the stats overlay and the menu) were
written for this project.

GTA VI is Rockstar Games' and Take-Two's. BodyKit holds none of their material and isn't affiliated with them.
