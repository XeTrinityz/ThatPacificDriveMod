# That Pacific Drive Mod

An in-game mod menu for Pacific Drive on PC. It works with keyboard and mouse or a controller, and nothing changes in the game until you turn a row on.

The menu runs on [xtkit](https://github.com/XeTrinityz/xtkit), the kit my mods share.

## What it does

The menu has a page for each part of the game.

- Player: Invincibility, no fall, storm or radiation damage, health regeneration, move speed, jump height, kick strength and noclip. The Tools tab has unbreakable tools, tool power, vacuum reach, harvest yield and instant scanning. The Camera tab has a free camera, Hide HUD and third person.
- Car: Infinite fuel and battery, an unbreakable car, repair and refuel. The Parts tab lists every slot with its part and health, to repair, remove or swap, plus builds that fit a full set. Upgrades and handling have their own tabs, the Looks tab has paint and decals, and the Cosmetics tab fits any cosmetic.
- Travel: Go to the crosshair or your map pin, to the nearest anchor, exit, gateway, loot or building, or to a spot you saved. Bring the car to you, go back to the garage, open a gateway and reveal the route map.
- World: Weather, time of day and clock speed. The Run tab has the storm timer, zone events, anomalies and radiation. The Progress tab has the main story, research, equipment, the logbook and expeditions.
- Items: An inventory editor for the backpack, trunk, lockers and currencies. Add any item in the game. There are tabs for crafting and for stack, item and container sizes.
- Settings: Layout, menu size and side, opacity, the open key and the controller options.

Most rows are switches, and turning one off puts the game back. Rows that are on stay on through loads and game restarts. The free camera always starts off. Some rows are one-off actions. Anything that changes your save for good asks first.

Rows that can't work right now, like car rows in the main menu, show a lock and the reason.

## Requirements

- Pacific Drive on Steam.
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) x64. It comes in the zip as `winmm.dll`.
- DirectX 11 or DirectX 12.

## Install

1. Open the game folder. In Steam, right-click Pacific Drive, then Manage, then Browse local files.
2. Copy the `PenDriverPro` folder from the zip into it and let it merge. You end up with `winmm.dll` next to `PenDriverPro-Win64-Shipping.exe` in `PenDriverPro\Binaries\Win64`, and `plugins\ThatPacificDriveMod.asi` beside it.
3. Start the game.

If another mod already gave you an ASI loader as `winmm.dll`, `version.dll` or `dinput8.dll`, keep yours and copy only the `plugins` folder.

When you update, copy the new files over the old ones. Your settings stay.

## Controls

The menu has two layouts. Keyboard and mouse gets a window you click around in. A controller gets a sheet at the side of the screen. It follows whatever you used last, and Settings can pin one.

| Action | Keyboard | Controller |
|---|---|---|
| Open or close | F1 | Both sticks pressed in |
| Use the mouse in the menu | F2 | |
| Move | Arrow keys | D-pad |
| Change a value | Left, Right | D-pad left, right |
| Select or toggle | Enter | A |
| Back | Backspace | B |
| Previous or next tab | Page Up, Page Down | LB, RB |
| Reset a row | Delete | Y |
| A row's options | Space | X |

Both layouts take these keys. While the keyboard and mouse layout has the mouse, Delete and Space stay with the menu and don't reach the game.

The game keeps running while the menu is open, so you can drive with it up. You can change the open key in Settings, and turn off opening with the sticks there too.

While the free camera is on, it takes the keys, mouse and sticks it flies with. Its controls show at the top of the screen. T, Y or Triangle puts you where the camera is, and in the car the car comes too.

### Hotkeys

With keyboard and mouse, point at a switch, slider, choice or button, press B and then the key you want, like F3 or Shift + F3. You can also click the small keycap after its name. Backspace takes it off again. The key works with the menu open or closed, and a message says what it did. On a slider it goes between the normal value and yours.

## Settings and logs

Everything lives in `Win64\plugins\ThatPacificDriveMod`.

- `settings.toml` holds your settings and hotkeys. Delete it to go back to defaults.
- `spots.toml` holds the spots you saved on the Teleport page.
- `logs\ThatPacificDriveMod.log` is this run. `logs\ThatPacificDriveMod.prev.log` is the run before.

When the game starts, the mod asks GitHub if there's a newer version and tells you if there is. It never downloads anything. Turn it off with Check for Updates in Settings, on the About tab.

## Other mods

The mod changes no game files. Pak mods work beside it.

If a game update breaks something, the rows that need it lock with a reason and the rest of the menu keeps working.

## Reporting a problem

Send `ThatPacificDriveMod.log` from the run where it went wrong. If the game crashed or you restarted it, send `ThatPacificDriveMod.prev.log` too.

## Known limits

- The game has no player model, so in third person you show as a plain grey figure that carries the tool you hold.
- Kill Yourself won't run in the garage or in Ironcar.

## Uninstall

Delete `winmm.dll`, `plugins\ThatPacificDriveMod.asi` and the `plugins\ThatPacificDriveMod` folder from `PenDriverPro\Binaries\Win64`. Keep `winmm.dll` if another mod uses it.

## Building

You need Visual Studio 2022 or newer with the C++ desktop workload and its CMake tools. vcpkg comes with Visual Studio.

The mod builds on xtkit. Clone it into `external\xtkit`, or set `XTKIT_DIR` to a checkout you already have.

```
git clone https://github.com/XeTrinityz/xtkit.git external/xtkit
powershell -NoProfile -ExecutionPolicy Bypass -File dev/build.ps1 -Preset release
python external/xtkit/dev/pack.py
```

The zip is written to `dist`. `pack.py` needs `pefile` (`pip install pefile`).

## Credits

- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) by ThirteenAG, MIT
- [Dear ImGui](https://github.com/ocornut/imgui), MIT
- [MinHook](https://github.com/TsudaKageyu/minhook), BSD 2-Clause
- [toml++](https://github.com/marzer/tomlplusplus), MIT
- [JSON for Modern C++](https://github.com/nlohmann/json), MIT
- [FreeType](https://freetype.org), FreeType License
- [zlib](https://zlib.net), zlib License
- [Manrope](https://github.com/sharanda/manrope) and [Space Grotesk](https://github.com/floriankarsten/space-grotesk), SIL Open Font License
- [Dumper-7](https://github.com/Encryqed/Dumper-7) by Encryqed, which mapped out the game
- ikeepcalm and the [Pacific Together](https://github.com/ikeepcalm/pacific-together) team, whose research and held item code helped with third person, MIT

Their licence texts ship in `plugins\ThatPacificDriveMod\licenses`.

## License

All rights reserved. Free to download and use for yourself. Re-uploading, selling, modifying or reusing any of it needs
my permission. See `LICENSE`.
