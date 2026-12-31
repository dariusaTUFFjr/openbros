# OpenBros

**An unofficial Android launcher and native port project for [Battle Brothers](https://battlebrothersgame.com/).**

OpenBros aims to run the original PC game, using your own DRM-free GOG copy, on 64-bit Android phones
and tablets. No streaming, and no Windows emulator running underneath: the game's code is translated
to ARM64 once, on the phone itself or on your PC, then started from a launcher built for touch screens.

> [!WARNING]
> **This is a beta.** Campaigns and battles can be played on a real phone, also with the Legends mod, but
> only one phone has been tested so far. Expect crashes and missing pieces. See [Project status](#project-status).

## Screenshots

Taken on a phone, with the Legends mod.

![The OpenBros launcher with its main menu](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.20-beta/launcher.jpg)

| World map | Battle | Marketplace |
| --- | --- | --- |
| ![The company travelling on the world map](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.20-beta/world-map.jpg) | ![A battle against direwolves on the hex grid](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.20-beta/battle.jpg) | ![Buying and selling in a town's marketplace](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.20-beta/marketplace.jpg) |

OpenBreditor, the editor for your brothers and your stash:

| Gear and stash | Perks | Attributes |
| --- | --- | --- |
| ![A brother in the middle of his gear, with his attributes and the stash](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.20-beta/editor-gear.jpg) | ![The perks of a brother](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.20-beta/editor-perks.jpg) | ![The attributes and talents of a brother](https://github.com/dariusaTUFFjr/openbros/releases/download/v0.20-beta/editor-attributes.jpg) |

## The game

Battle Brothers is a turn-based tactical RPG by [Overhype Studios](https://www.overhypestudios.com/).
You lead a mercenary company through a gritty, low-fantasy medieval world: take contracts, travel an
open world map, hire and equip your men, and fight battles on a hex grid where the dead stay dead.

It suits a tablet or phone well, but it was made for a mouse, a keyboard and a desktop monitor.
OpenBros is an attempt to bring that same PC version, with its DLCs, saves and mods, to Android.

**You need to own the game.** OpenBros includes no game files. It is built around the
[GOG version](https://www.gog.com/en/game/battle_brothers); v1.5.2.3 is the version used for
testing.

**The Steam version does not work.** OpenBros is not a new engine that only reads the game's data files: it
translates the game's own program, `BattleBrothers.exe`, into code for your device. Steam encrypts exactly that
file with its copy protection. OpenBros does not remove copy protection, so the launcher tells you and stops. The
GOG version is the same game without it.

## The launcher

On first start, OpenBros asks for your copy of the game. Once it is imported, you get a menu styled after
Battle Brothers' own main menu: a painted background, a hanging red banner, the OpenBros shield, and a column
of buttons that open wooden dialogs. The pictures and fonts are read from **your** copy of the game; OpenBros
ships none of them. It works with touch, a gamepad or a keyboard, always in landscape.

| Button | What it does |
| --- | --- |
| **Play** | Starts the game. |
| **Saved Games** | Your saves, sorted by mod profile. Import, export, delete and restore them, one by one or all in one zip. |
| **OpenBreditor** | Edit the brothers of any save. |
| **Mods** | Pick a mod profile, switch mods on or off, and see which expansions were found. |
| **Options** | Game menu size, battle button size, frame rate, screen shape, vibration, save backups, update notices, and a safe mode. |
| **Game Files** | Import your GOG folder, prepare the game on the device or import a prepared zip. |
| **Storage** | See and clear caches and old save backups. |

**Mod profiles.** *Vanilla* plays without mods. *Legends* and *Reforged* have exactly the mods on that they
need, and tell you if a required one is missing. *Custom* is your own choice: if you switch a mod in Legends
or Reforged, the change goes into Custom and the profile itself stays as it is. Switching a mod off never
deletes the file. The launcher reads what your mods say about each other: it lists mods that do not go together,
and leaves what to do about it to you. The profiles do not include any mods: add mod zips to the `data` folder of your game, then
use **Sync Again** in **Game Files**.

**OpenBreditor.** An editor for your brothers that runs inside the game. Choose a save in the launcher. To
open it from the game's menu during a campaign too, switch that on in **Options**: otherwise it is not loaded, because some
mods refuse to start next to an editor. The first page has your brother in the middle with everything he wears, his
attributes, and the company's stash, where you can add any item. Other pages change attributes and talents, traits, backgrounds and
injuries, perks, looks, and nearly every other value the game keeps about him. It has no list of its own: it asks the
running game which items, traits and perks exist, so it also finds those that mods add. An edit that the game or a mod
refuses is taken back, and **Undo** goes back step by step. Nothing is written until you tap **Save**, and you can save
under a new name.

**Save backups.** Before the game overwrites a save, the old version is kept as a backup, up to three per
save, also for Ironman. You can restore any of them in **Saved Games**, or copy all saves to a folder
of your choice.

> [!IMPORTANT]
> Saves live in the app's private storage, and **uninstalling OpenBros deletes them**. Use **Export All**
> in **Saved Games** first.

**Updates.** At most twice a day the launcher asks GitHub for a new version of OpenBros, and GitHub and Nexus Mods for
newer versions of your mods. Nexus Mods recognizes a zip by its checksum; for other mods the launcher uses the GitHub
page that they name themselves. A button shows what is new. It only opens the page and installs nothing by itself.
This is the only thing OpenBros goes online for; you can turn it off in **Options**. The game itself, with its mods,
stays offline.

**Playing.** Tap to click, drag to move the map, pinch to zoom, hold for an info box and tap with two
fingers for a right click. With Reforged, holding an item longer also shows the one that is worn, for comparison. Back opens the game's own menu, and the keyboard appears when you tap a text
field. **OpenBros Options** in the game's menu opens a panel for menu and button size, frame rate, volume and vibration.
Holding View (Select) on a gamepad or pressing F11 opens it too.

**Keyboard.** A real keyboard works as on a PC, also for the keys that mods add. Without one, **Show Keyboard** in
**OpenBros Options** puts a PC keyboard on the screen. Tap Ctrl, Alt or Shift and then another key for a
combination, or tap something in the game while one of them is lit. It goes away when you connect a real one.

**Menu size.** The game's menus are sized for your screen. Switch **Scaled menus** off in the options to have them as
small as on a PC. **Battle buttons** makes the skills and the other buttons of a battle up to twice as large, as far as
there is room.

## Trying it out

This is a beta. Expect problems, and export saves you care about.

**You need**

- An ARM64 device with Android 10 or newer and a processor from about 2018 or later, with room for a second copy
  of the game's data
- The DRM-free GOG version of Battle Brothers, installed on a PC or copied from one

**1. Install the launcher**

Download the APK from the [latest release](https://github.com/dariusaTUFFjr/openbros/releases/latest) and
install it. For newer test builds, signed-in GitHub users can download `openbros-arm64-debug-apk` from a
successful [CI run](https://github.com/dariusaTUFFjr/openbros/actions/workflows/ci.yml), or you can
[build it yourself](#building-the-app).

**2. Import and play**

1. Copy the Battle Brothers folder to your device. Add mod zips to its `data` folder if you want any.
2. Open the launcher, tap **Choose Folder** and pick the folder that contains `win32` and `data`.
3. OpenBros copies the game and prepares it for your device. This is needed only once and took about five minutes on the test phone.
   You can stop it and go on later with **Prepare Here**.
4. When the menu appears, tap **Play**.

After a game update, sync the folder again in **Game Files**. If OpenBros says that the code was made with an
older version, tap **Prepare Here**: some mods can crash the older code. Only the parts that changed are translated again.

The beta and the apps from CI runs are called **OpenBros Beta** on your device. A later signed version
will install as a separate app with its own data, so export your saves before you switch.

### Preparing on a PC instead

This makes the same files. It helps if your device has little memory, or if you set up several devices. You need
Windows with WSL2 (Ubuntu 24.04). Install the tools there once:

```powershell
wsl -u root -e bash -c "apt update && apt install -y build-essential cmake python3 llvm-18-dev liblld-18-dev clang-18 lld-18 zlib1g-dev libzstd-dev libxml2-dev libedit-dev libffi-dev libncurses-dev libcurl4-openssl-dev libegl-dev libgles-dev libegl-mesa0 libgl1-mesa-dri"
```

Get the code:

```powershell
git clone https://github.com/dariusaTUFFjr/openbros.git
```

From the repository folder, build the translator. The script expects WSL to run as root and builds in
`/root/openbros/build-recomp`:

```powershell
wsl -u root -e bash tools/wsl_gate.sh
```

Then translate your copy of the game:

```powershell
.\tools\prepare_for_phone.ps1 -GameDir "C:\GOG Games\Battle Brothers" -RunWslCrossCompile
```

`tools\prepare_for_phone.bat "C:\GOG Games\Battle Brothers"` does the same.

This creates `openbros-prepared.zip` in the game folder. Don't leave out `-RunWslCrossCompile`, or the zip will
contain no translated code. If the zip is in the folder that you choose in the launcher, it is imported and
nothing is prepared on the device. Otherwise, tap **Import Zip** and choose it.

> [!CAUTION]
> Only import a prepared zip that **you** made. It contains native code that runs inside the app, and
> its checksums detect damage, not tampering. A zip made from the game is also not yours to share.

### Building the app

You need JDK 17, Gradle 8.10.2, the Android SDK (platform 35) and its NDK. The translator that goes into the app is built first, on
Linux or in WSL; this takes a while, because it builds LLVM:

```bash
export ANDROID_NDK=/path/to/the/ndk
bash tools/build_android_llvm.sh ~/openbros-llvm-android
bash tools/build_android_translator.sh ~/openbros-llvm-android
```

Then run `gradle :app:assembleDebug` in `android/`. The [CI workflow](.github/workflows/ci.yml) has every step.

## Project status

Tested on one phone so far (OPPO, Android 16), with the GOG version 1.5.2.3, and the Legends, Reforged and ROTU mods.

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
| Keyboard in the game | Works, tested with a simulated keyboard |
| On-screen keyboard | Works on the test phone |
| Mouse in the game | Written, untested |
| OpenBreditor | Works on the test phone with the plain game, Legends and Reforged |
| Sound effects and music | Played on the test phone, but not yet checked by ear |
| Automatic save backups | Made on the test phone; restoring one in the launcher is untested |
| Leaving the app and coming back | Works on the test phone |
| Legends mod | Works, version 20.0.10 |
| Reforged mod | Works: campaigns, battles, saves and the editor. The world map runs at 30 to 60 frames per second, depending on zoom, speed and how warm the device is |
| ROTU mod | Works: campaigns, battles and saves. Battles can stutter |
| Other large mods | Untested |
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
