# OpenBros

**An unofficial Android launcher and native port project for [Battle Brothers](https://battlebrothersgame.com/).**

OpenBros aims to run the original PC game, using your own DRM-free GOG copy, on 64-bit Android phones
and tablets. No streaming, and no Windows emulator running underneath: the game's code is translated
to ARM64 once, on the phone itself or on your PC, then started from a launcher built for touch screens.

> [!WARNING]
> **Early development.** Campaigns and battles can be played on a real phone, also with the Legends mod, but
> only one phone has been tested so far. Expect crashes and missing pieces. See [Project status](#project-status).

## Screenshots

Taken on a phone, with the Legends mod.

![The OpenBros launcher with its main menu](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.1.0-m7/launcher.jpg)

| World map | Battle | Marketplace |
| --- | --- | --- |
| ![The company travelling on the world map](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.1.0-m7/world-map.jpg) | ![A battle against direwolves on the hex grid](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.1.0-m7/battle.jpg) | ![Buying and selling in a town's marketplace](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.1.0-m7/marketplace.jpg) |

## The game

Battle Brothers is a turn-based tactical RPG by [Overhype Studios](https://www.overhypestudios.com/).
You lead a mercenary company through a gritty, low-fantasy medieval world: take contracts, travel an
open world map, hire and equip your men, and fight battles on a hex grid where the dead stay dead.

It suits a tablet or phone well, but it was made for a mouse, a keyboard and a desktop monitor.
OpenBros is an attempt to bring that same PC version, with its DLCs, saves and mods, to Android.

**You need to own the game.** OpenBros includes no game files. It is built around the
[GOG version](https://www.gog.com/en/game/battle_brothers); v1.5.2.3 is the version used for
testing. The Steam executable is DRM-protected and is refused.

## The launcher

On first start, OpenBros asks for your copy of the game. Once it is imported, you get a menu styled after
Battle Brothers' own main menu: a painted background, a hanging red banner, the OpenBros shield, and a column
of buttons that open wooden dialogs. The pictures and fonts are read from **your** copy of the game; OpenBros
ships none of them. It works with touch, a gamepad or a keyboard, always in landscape.

| Button | What it does |
| --- | --- |
| **Play** | Starts the game. |
| **Saved Games** | Import, export, delete and restore saves. |
| **Mods** | Pick a mod profile, switch mods on or off, and see which expansions were found. |
| **Options** | Game menu size, frame rate, screen shape, vibration and save backups. |
| **Game Files** | Import your GOG folder, prepare the game on the device or import a prepared zip. |
| **Storage** | See and clear caches and old save backups. |

**Mod profiles.** *Vanilla* plays without mods. *Legends* and *Reforged* have exactly the mods on that they
need, and tell you if a required one is missing. *Custom* is your own choice: if you switch a mod in Legends
or Reforged, the change goes into Custom and the profile itself stays as it is. Switching a mod off never
deletes the file. The launcher reads what your mods say about each other: it lists mods that do not go together,
and leaves what to do about it to you. The profiles do not include any mods: add mod zips to the `data` folder of your game, then
use **Sync Again** in **Game Files**.

**Save backups.** Before the game overwrites a save, the old version is kept as a backup, up to three per
save, also for Ironman. You can restore the latest one in **Saved Games**, or copy all saves to a folder
of your choice.

> [!IMPORTANT]
> Saves live in the app's private storage, and **uninstalling OpenBros deletes them**. Export anything
> you care about first.

**Playing.** Tap to click, drag to move the map, pinch to zoom, hold for a tooltip and tap with two
fingers for a right click. Back opens the game's own menu, and the keyboard appears when you tap a text
field. **OpenBros Options** in the game's menu opens a panel for menu size, frame rate, volume and vibration.
Holding View (Select) on a gamepad or pressing F11 opens it too.

**Keyboard.** A real keyboard works as on a PC, also for the keys that mods add. Without one, **Show Keyboard** in
**OpenBros Options** puts a PC keyboard on the screen. Tap Ctrl, Alt or Shift and then another key for a
combination, or tap something in the game while one of them is lit. It goes away when you connect a real one.

**Menu size.** The game's menus are sized for your screen. Switch **Scaled menus** off in the options to have them as
small as on a PC.

## Trying it out

This is for testers and developers. Expect problems, and export saves you care about.

**You need**

- An ARM64 device with Android 10 or newer, with room for a second copy of the game's data
- The DRM-free GOG version of Battle Brothers, installed on a PC or copied from one

**1. Install the launcher**

Download the APK from the [latest release](https://github.com/dariusaTUFFjr/openbros/releases/latest) and
install it. For newer test builds, signed-in GitHub users can download `openbros-arm64-debug-apk` from a
successful [CI run](https://github.com/dariusaTUFFjr/openbros/actions/workflows/ci.yml), or you can build the
project in `android/`.

**2. Import and play**

1. Copy the Battle Brothers folder to your device. Add mod zips to its `data` folder if you want any.
2. Open the launcher, tap **Choose Folder** and pick the folder that contains `win32` and `data`.
3. OpenBros copies the game and prepares it for your device. This is needed only once and took about five minutes on the test phone.
   You can stop it and go on later with **Prepare Here**.
4. When the menu appears, tap **Play**.

After a game update, sync the folder again in **Game Files**. If OpenBros says that the code was made with an
older version, tap **Prepare Here**.

The first release and the apps from CI runs are test builds called **OpenBros Test**. A later signed version
will install as a separate app with its own data, so export your saves before you switch.

### Preparing on a PC instead

This makes the same files. It helps if your device has little memory, or if you set up several devices. You need
Windows with WSL2 (Ubuntu, with LLVM/LLD 18, Clang 18, CMake and Mesa GLES).

From the repository folder, build the translator. The script expects WSL to run as root and builds in
`/root/openbros/build-recomp`:

```powershell
wsl -u root -e bash tools/wsl_gate.sh
```

Then translate your copy of the game:

```powershell
.\tools\prepare_for_phone.ps1 -GameDir "C:\GOG Games\Battle Brothers" -RunWslCrossCompile
```

This creates `openbros-prepared.zip` in the game folder. Don't leave out `-RunWslCrossCompile`, or the zip will
contain no translated code. If the zip is in the folder that you choose in the launcher, it is imported and
nothing is prepared on the device. Otherwise, tap **Import Zip** and choose it.

> [!CAUTION]
> Only import a prepared zip that **you** made. It contains native code that runs inside the app, and
> its checksums detect damage, not tampering. A zip made from the game is also not yours to share.

## Project status

Tested on one phone so far (OPPO, Android 16), with the GOG version 1.5.2.3 and the Legends mod.

| Area | State |
| --- | --- |
| Launcher, importing the game, mod switches, save manager | Usable |
| Preparing the game on the device | Works; about five minutes on the test phone, and the same code as made on a PC |
| Starting the game | Works; about 18 seconds to the main menu with Legends |
| New campaign | Works; creating a world with Legends takes about a minute |
| World map, towns and trading | Work on the test phone |
| Battles | Work on the test phone |
| Saving and loading | Work on the test phone |
| Touch controls | Work on the test phone |
| Gamepad | Works in menus, on the map and in battle, but only tested with a simulated gamepad |
| Mouse and keyboard in the game | Written, untested |
| Sound effects and music | Played on the test phone, but not yet checked by ear |
| Automatic save backups | Made on the test phone; restoring one in the launcher is untested |
| Leaving the app and coming back | Works on the test phone |
| Legends mod | Works, version 20.0.10 |
| Reforged and other large mods | Untested |
| Tablets | Untested |

## How it works

1. **Translate.** A tool in the app, also available for the PC, converts the game's 32-bit Windows code to
   ARM64 using LLVM.
2. **Replace Windows.** OpenBros supplies its own versions of the Windows, OpenGL and audio functions
   the game calls, backed by Android and OpenGL ES 3.2.
3. **Show the UI.** The game's menus are web pages, so an Android WebView takes the place of the
   desktop UI library.

For the details, see the [architecture](docs/ARCHITECTURE.md), [roadmap](ROADMAP.md) and
[development log](STATUS.md). These describe the design and milestones, including parts not yet
connected in the Android app; the table above is the better guide to what works.

## Contributing

Bug reports and pull requests are welcome, especially logs from real devices. Please run
`tools/wsl_gate.sh` before opening a pull request, and never attach game files, translated code or a
prepared zip.

## Legal

OpenBros is a fan project. It is not affiliated with or endorsed by Overhype Studios or GOG. Battle
Brothers and its assets belong to their respective owners. OpenBros does not bypass DRM.

The code is available under the [MIT License](LICENSE). It builds on
[OpenWSE2](https://github.com/dariusaTUFFjr/openwse2); other components are listed in the
[third-party notices](THIRD_PARTY_NOTICES.md).
