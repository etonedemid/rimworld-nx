# rimworld-nx

RimWorld 1.7 on the Nintendo Switch, as homebrew. It runs the official Linux ARM64 build of the game.

There are no game files here, and the program does not start without them.

## Install

You need a Switch with Atmosphère, RimWorld on Steam, and about 1 GB on the SD card.

1. Get the ARM64 build of the game. In the Steam console (`steam://open/console`):

   `download_depot 294100 294117 5452307918941253236`

2. Copy what is in the folder that it names to `/switch/rimworld-nx/game` on the SD card.
3. Expansions: copy their folders from `Data` of your installed game (it must be the same version, 1.7.5041) to `/switch/rimworld-nx/game/Data`.
4. Copy `rimworld-nx.nro` from the [releases](https://github.com/etonedemid/rimworld-nx/releases) to `/switch/rimworld-nx`.

Saves are in `/switch/rimworld-nx/saves`, the log is `/switch/rimworld-nx/lx.log`.

The Switch cannot read most file names with foreign letters. Before copying, give the language files in `Data/*/Languages` a plain name, the same one everywhere: `Russian.tar`. The same goes for saves, and for language folders in mods.

## Mods

Copy their folders to `/switch/rimworld-nx/game/Mods`. Or run `tools/mods.py CARD` on Linux: it packs the mods that are active in the game there into one file and switches them on.

After a change of mods the game closes: start it again. With mods, do that after a change of language too. Combat Extended needs the line `@hostheap=1400` in the file `/switch/rimworld-nx/args.txt`.

## Controls

The buttons follow Ludeon's own Steam Deck layout. The game shows the names of the Deck's buttons.

| Switch | Does |
|---|---|
| Right stick, touch | Pointer |
| ZR, right stick click, tap | Left click |
| ZL, hold a finger | Right click |
| Left stick, two fingers | Move the camera |
| L, R, pinch | Zoom |
| A / B | Accept / Cancel |
| X | Architect menu |
| Y | Pause |
| D-pad left / right | Slower / faster |
| D-pad up | Rotate |
| D-pad down | Middle click |
| Left stick click | Shift |
| Plus, Minus | Menu |

A text field opens the software keyboard.

## Build

You need devkitPro with `switch-dev` and `switch-zlib`, `aarch64-linux-gnu-gcc`, the .NET SDK, and Mesa NVK for the Switch. Put the ARM64 build of the game into `deps/rimworld-arm64` and [mesa-switch](https://github.com/danfromtico/mesa-switch), for its headers, into `ref/mesa-switch`, then:

`NVK=FOLDER tools/build.sh`, where `FOLDER` has `libvulkan.a`, `libexpat.a` and `libzstd.a`.

The runtime is [lxnx](https://github.com/etonedemid/lxnx), grown to run glibc and .NET.

## Notice

Portions of the materials used to create this content/mod are trademarks and/or copyrighted works of Ludeon Studios Inc. All rights reserved by Ludeon. This content/mod is not official and is not endorsed by Ludeon.

What the NRO is built from, and the licences: [THIRD-PARTY.md](THIRD-PARTY.md).
