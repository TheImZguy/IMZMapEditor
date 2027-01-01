# IMZ Map Editor

![IMZ Map Editor](images/banner.png)

A map editor for GTA VI (game build 1.0.2.1), as a ViceHook plugin. Tested with ViceHook 0.3.2; it uses only
calls that ViceHook 0.2.1 to 0.5.0 all have.

Official author on gta6-mods.fr: TheImZguy

Mod page: https://gta6-mods.fr/en/imz-map-editor/

## Install

Needs ViceHook (`ViceHook.dll` in your mods folder) and game build 1.0.2.1. Download the zip from Releases.


Copy `build\IMZMapEditor.asi` into the mods folder next to `ViceHook.dll`, and the contents of `data\` into a folder
named `IMZMapEditor` beside it:

    mods\IMZMapEditor.asi
    mods\IMZMapEditor\props.txt, vehicles.txt, peds.txt

Maps are saved in `mods\IMZMapEditor\Maps\`. Maps in `Maps\Autoload\` load every time the game starts.

## Keys

| Key | |
|---|---|
| F1 | open / close the editor (Settings > Editor Key changes it) |
| W A S D, Q / E (or Space / Ctrl), mouse | fly the camera; Shift faster, Alt slower |
| H | hide / show the menu; arrows, Enter, Backspace work the menu; Enter on a number row (position, rotation…) lets you type the value, or +n to add |
| Left click or F | place what you're holding / select what the crosshair is on (Shift adds to the selection) |
| Left click (hold) | on something selected: drag it; it stands on whatever the crosshair is on (ground, roofs, ramps, other props). A quick click still just selects |
| Right click (hold) | drag the selection along the ground |
| I J K L, U / O | move the selection forward / left / back / right, down / up (relative to the camera) |
| Z / X | turn |
| Tab | move mode / rotate mode (in rotate mode I K pitch, J L roll, U O turn) |
| C | copy what the crosshair is on (also the game's own objects) |
| Delete | delete; Shift+Delete hides the game's own object under the crosshair |
| G | stand the selection on the ground |
| Ctrl+Z, Ctrl+S | undo, save |
| Esc | stop placing / clear the selection |
| B (in a model list) | favourite |

Crosshair colours: white nothing, blue a world object, yellow one of yours, green placing.

## Controller (Xbox / XInput pads)

| Button | What it does |
|---|---|
| LB + R3 | open or leave the editor |
| Left stick / right stick | fly / look |
| RT / LT | fly up / down |
| L3 | fast flying on or off |
| View | show or hide the menu |
| D-pad, A, B | menu: choose, select, back |
| A | place, or select what you look at (hold to drag it). With the menu shown, A works the menu after you use the d-pad and the world after you move a stick |
| LB / RB | turn |
| D-pad (menu hidden) | raise / lower and slide, or tilt in rotate mode |
| R3 | switch move / rotate mode |
| Y | copy |
| X | delete |
| B | stop placing (back to the list) or clear the selection |
| Start | undo |

## Features

- 15,017 props named from the game files (`tools/make_catalog.py` over an OpenRage archetype catalogue), in 16
  categories, with their sizes; every vehicle; peds. Search (all words must match, `|` for either), favourites,
  recently used, and a live preview of the model under the menu cursor.
- Placing stands the model on the surface under the crosshair (optionally leaning with the slope), with grid and
  angle snapping.
- Multi-select, group move and turn, drag with the mouse, exact position and rotation by typing.
- Frozen / physics, collision, visible, invincible per item.
- Copy tools: line, circle and grid of the selected item.
- Hide the game's own objects (saved with the map).
- Select the game's own props, vehicles (anyone inside but a player gets out) and peds to make them part of your map: move, turn or delete them like your own (undo gives them back).
- Undo (200 steps), autosave, load on start (kept apart from the map you edit, and can be unloaded), coordinate export.

## Building

Run `build.bat` (Visual Studio 2022 or the Build Tools with C++). The ViceHook 0.5.0 SDK is in `sdk\vicehook`.

## Credits

Entity creation (`src/spawn.cpp`) and parts of `src/util.cpp` are adapted from Kerosene
(MIT License, Copyright (c) 2026 ACDevkit and the Kerosene contributors). The ViceHook SDK is MIT licensed
(Copyright (c) 2026 Ethan Aldrich); see `sdk\vicehook\LICENSE`. `data\vehicles.txt` and `data\peds.txt` come from Kerosene.
Prop names were matched with the name vocabulary of OpenRage (MIT License, Copyright (c) 2026 OpenRage contributors).
`data\props.txt` holds names and box sizes only: no game files are included.
