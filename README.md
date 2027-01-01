# IMZ Map Editor

![IMZ Map Editor](images/banner.png)

A map editor for GTA VI (game build 1.0.2.1), as a ViceHook plugin. Tested with ViceHook 0.33.0. It needs only
calls that ViceHook 0.2.1 to 0.5.0 all have; newer ones are used where they exist (keeping mouse clicks from the game:
0.12.0; counting what other plugins spawned: 0.22.0).

Official author on gta6-mods.fr: TheImZguy

Mod page: https://gta6-mods.fr/en/imz-map-editor/

## Install

Needs ViceHook (`ViceHook.dll` in your mods folder) and game build 1.0.2.1. Download the zip from Releases.

Copy `build\IMZMapEditor.asi` into the mods folder next to `ViceHook.dll`, and the contents of `data\` into a folder
named `IMZMapEditor` beside it:

    mods\IMZMapEditor.asi
    mods\IMZMapEditor\props.txt, vehicles.txt, peds.txt, actions.txt
    mods\IMZMapEditor\Scripts\

Maps are saved in `mods\IMZMapEditor\Maps\`. Maps in `Maps\Autoload\` load every time the game starts.

## Keys

| Key | |
|---|---|
| F1 | open / close the editor. Settings > Editor Key, or `editor_key=` in `settings.ini`, changes it: F1 to F12, Num * / - +, Home, End, Page Up, Page Down, Pause, Scroll Lock, \ [ ] ; ' , . |
| W A S D, Q / E (or hold Ctrl / Space), mouse | fly the camera; Shift faster, Alt slower |
| H | hide / show the menu; arrows, Enter, Backspace work the menu; Enter on a number row (position, rotation…) lets you type the value, or +n to add |
| Left click or F | place what you're holding / select what the crosshair is on (Shift adds to the selection) |
| Left click (hold) | on something selected: drag it; it stands on whatever the crosshair is on (ground, roofs, ramps, other props). A quick click still just selects |
| Right click (hold) | drag the selection along the ground |
| Mouse wheel | while dragging: farther / nearer (it then hangs in front of the camera until you let go); Shift+wheel turns it. Otherwise it turns what you hold or have selected, or sets the fly speed |
| I J K L, U / O | move the selection forward / left / back / right, down / up (relative to the camera) |
| Z / X | turn |
| Tab | move mode / rotate mode (in rotate mode I K pitch, J L roll, U O turn) |
| C | copy what the crosshair is on (also the game's own objects) |
| Delete | delete; Shift+Delete hides the game's own object under the crosshair |
| G | stand the selection on whatever is right under it: the ground, a roof, a table, the water, another prop |
| T | stick the selection to the nearest of your items: flush against it, turned the same way. While placing: the magnet on / off |
| E (editor closed) | use a scripted door or button you stand next to; D-pad right on a controller |
| Ctrl+Z, Ctrl+Y (or Ctrl+Shift+Z), Ctrl+S | undo, redo, save |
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
| D-pad up / down while dragging | farther / nearer |
| Start, LT+Start | undo, redo |

## Features

- 15,017 props named from the game files (`tools/make_catalog.py` over an OpenRage archetype catalogue), in 16
  categories, with their sizes; every vehicle; peds. Search (all words must match, `|` for either), favourites,
  recently used, and a live preview of the model under the menu cursor.
- Placing stands the model on the surface under the crosshair (optionally leaning with the slope), with grid and
  angle snapping.
- Multi-select, group move and turn, drag with the mouse, exact position and rotation by typing.
- Frozen / physics, collision, visible, invincible per item. With Frozen off a prop falls and can be knocked over. The map
  is saved with the place you put it, not where it rolled to; turn Frozen on again to keep where it lies. One that is far
  away waits until you're near, so it doesn't fall through a part of the city that isn't loaded. Collision, Visible and
  Invincible don't change the saved place either.
- Copy tools: line, circle and grid of the selected item.
- **Scripts**: Selection > Script makes a prop, or everything you selected as one structure, move and react. Ready ones: Spin,
  Lift, Swing, Door, Button, Launch Pad, Mine, Light, Effect, Float and Path, each with its settings in the menu. Write your
  own in Lua: see `Scripts\HOW-TO.txt`. They're saved with the map by name (send the .lua files along with it), and can't
  reach files, the internet or other programs.
- **People**: Selection > What It Does gives a ped something to do (dance, sit, smoke, guard, walk around...; `actions.txt`
  holds the list), a side (your friend, your enemy, the red or the blue team) and a weapon. Sides fight when you leave the
  editor. Current Map > Put Everything Back undoes the damage.
- Two maps in one: turn on Map File > Load > Add To This Map.
- Building on water: the crosshair stops on the sea, a river or a pool (Snapping > Build On Water).
- Sticking pieces together: T, or Snapping > Magnet while placing.
- Hide the game's own objects (saved with the map).
- Select the game's own props, vehicles (anyone inside but a player gets out) and peds to make them part of your map: move, turn or delete them like your own (undo gives them back).
- An item is on the map from the moment you ask for it: one the game is still making, or couldn't make, is saved too, and
  Current Map > Try Again makes it again (autoloaded maps' items too; those also get a second try by themselves). Large maps have no item limit of their own.
- The game stops a script at 98 vehicles and 120 peds: the editor shows how many you have, warns before the limit, and
  keeps the rest waiting on the map (they are made when there's room).
- Clicks and the wheel are kept from the game while the editor is on (ViceHook 0.12.0 or later).
- Current Map lists what you put on the map: Props, Vehicles and Peds, each by category, and the world objects you hid.
  The item under the menu cursor is selected (Delete removes it, G stands it on what is under it); Enter goes to it and opens
  its settings, Backspace comes back to the list. Select All Of These takes a whole list at once.
- Undo and redo (200 steps: placing, moving, deleting, the switches, hiding world objects), autosave, load on start (kept apart from the map you edit, and can be unloaded), coordinate export.

## Changes in 1.1.0

- Lua scripts on props and structures, with 11 ready ones.
- What people do, whose side they're on and what they carry.
- Adding a map to the one you're editing, building on water, sticking pieces together.
- Current Map is sorted into lists of props, vehicles and peds by category, and Enter on an item opens it for editing.
- Frozen: Off works for props. They were always made without physics, so they never fell. **Maps saved with Frozen off will
  now really fall**: turn Frozen on for what should stay put.
- A slow create is waited for 12 seconds, and one that comes later still is removed: no second copy.
- Saving while a map loads keeps everything; loading or clearing no longer lets the old map's items into the new one.
- Redo; undo also covers Frozen, Collision, Visible, Invincible, Freeze All / Unfreeze All, and hiding or showing world objects.
- 17 more editor keys. F1 is also one of Kerosene's keys (Ghost Observer under larp, Spooner under Vodka): Num * is free under both.
- A click that hits nothing keeps what you have selected; Esc (B on a controller) lets go of it.
- The Ctrl shortcuts no longer fly the camera down, Esc in a typing box only closes the box, and Alt+Tab no longer leaves
  a key stuck.
- Mouse look no longer stops a moment after the editor opens under Tequila, which takes the mouse back for the game.
- Clicks and the wheel no longer reach the game; vehicle and ped counter; G finds roofs, tables and props; the wheel
  brings what you drag nearer or farther.

## Building

Run `build.bat` (Visual Studio 2022 or the Build Tools with C++). The ViceHook 0.5.0 SDK is in `sdk\vicehook`.

## Credits

Entity creation (`src/spawn.cpp`) and parts of `src/util.cpp` are adapted from Kerosene
(MIT License, Copyright (c) 2026 ACDevkit and the Kerosene contributors), and so is the way things are let go of with
physics and late creates are removed in `src/editor.cpp` and `src/spawn.cpp` (Maksim1235678901's release fix, Kyuhl's object create). The ViceHook SDK is MIT licensed
(Copyright (c) 2026 Ethan Aldrich); see `sdk\vicehook\LICENSE`. `data\vehicles.txt` and `data\peds.txt` come from Kerosene.
Lights, effects, explosions, the launch, moving a prop that has physics, weapons for peds and their fights follow
Kerosene too. The scenario names in `data\actions.txt` are from VISE (MIT License). Scripts run on Lua 5.4.9
(MIT License, Copyright (c) 1994-2026 Lua.org, PUC-Rio; `lua\LICENSE-Lua.txt`), changed where it says `IMZ`.
Prop names were matched with the name vocabulary of OpenRage (MIT License, Copyright (c) 2026 OpenRage contributors).
`data\props.txt` holds names and box sizes only: no game files are included.
