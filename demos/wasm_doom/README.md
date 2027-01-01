<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar

SPDX-License-Identifier: BSD-2-Clause
-->

# Doom as a plugin

```sh
python3 demos/wasm_doom/play.py
```

downloads Doom, compiled to WebAssembly, from [its own releases](https://github.com/jacobenget/doom.wasm), builds the
demo, and starts it. It needs Python, CMake 3.20 and a C++17 compiler. SDL 3 is used if it is installed; if not, it is
downloaded from [its releases](https://github.com/libsdl-org/SDL) and built, too. Both downloads are checked with
SHA-256, and stay in `demos/wasm_doom/build` (or `--build-dir`).

Keys: arrows, Ctrl fires, Space opens doors, Shift runs, `,` and `.` step aside, `1` to `7` choose weapons, Tab is the
map, Esc the menu. F12 hides the numbers in the corner, and shows them again. Page Down saves the game, and Page Up goes
back to it, also after a restart. Doom's own menu for that has no function here.

## What it shows

- Megabytes of old C run with 10 functions of this program and 20 MiB of memory, and can reach nothing else. Whatever
  goes wrong in there ends Doom, and not the demo.
- Each call runs in pieces (`wasm::instance::finish` with a number of steps), so that the window can be closed while
  Doom is busy.
- **Saving needs no help from Doom.** `wasm::instance::save` writes all that the plugin has, in the middle of a fight if
  need be, and `restore` takes it back. The demo adds what it knows itself: the time, and which song plays.
- No float is used in the interpreter; it would play in a kernel.
- A frame takes about 2.5 million steps, which is 4 to 8 ms on a PC. Doom wants 35 frames in a second. The numbers in the
  corner say what it takes now: they are averages of half a second, without the time that the demo itself needs. The
  steps come from `wasm::instance::steps_taken`.

## What `play.py` changes in the module

The download stays as it is; the demo runs a copy with two changes.

- **Sound.** The module was made with an empty sound driver, but the game still calls it, and all recordings and songs
  are in its data. The ten empty functions now call this program: through `writeSaveGame`, with numbers that no saved
  game has, as the module imports nothing for sound. `doom_sound.hpp` mixes the recordings, and plays the songs as the
  chip of old sound cards did (Yamaha's OPL2, in a simple form), with integers only.
- **The picture.** 97 of 100 steps made it larger and gave it colors, byte by byte. SDL does that for nearly nothing, so
  one comparison is turned around to skip it, and the demo takes Doom's own picture of 320 x 200 pixels out of the
  plugin's memory.

The demo knows that copy by its SHA-256. Any other module with the same functions runs, too, as it comes: without sound,
and the download itself is shown with about 7 frames in a second.

## Licenses

The demo is as free as reloco. Doom is under the GPL, version 2, and the shareware episode in the module belongs to id
Software; so neither is part of reloco, and the demo does not come with them.
