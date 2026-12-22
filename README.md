# OpenBros

**An unofficial Android launcher and native port project for [Battle Brothers](https://battlebrothersgame.com/).**

OpenBros aims to run the original PC game, using your own DRM-free GOG copy, on 64-bit Android phones
and tablets. No streaming, and no Windows emulator running underneath: the game's code is translated
to ARM64 ahead of time on your PC, then started from a launcher built for touch screens.

> [!WARNING]
> **Early development: not playable on a phone yet.** The launcher is usable. The game itself has only
> been recorded booting and drawing its first frames in a Linux test build. There is no confirmed
> gameplay on a real Android device. See [Project status](#project-status).

## The game

Battle Brothers is a turn-based tactical RPG by [Overhype Studios](https://www.overhypestudios.com/).
You lead a mercenary company through a gritty, low-fantasy medieval world: take contracts, travel an
open world map, hire and equip your men, and fight battles on a hex grid where the dead stay dead.

It suits a tablet or phone well, but it was made for a mouse, a keyboard and a desktop monitor.
OpenBros is an attempt to bring that same PC version, with its DLCs, saves and mods, to Android.

**You need to own the game.** OpenBros includes no game files. It is built around the
[GOG version](https://www.gog.com/en/game/battle_brothers); v1.5.1.8 is the version used for
testing. The Steam executable is DRM-protected and is refused.

## The launcher

A dark, iron-and-gold launcher with a bottom bar on phones and a side rail on tablets.

| Tab | What you can do |
| --- | --- |
| **Home** | Import your GOG folder and prepared ARM64 zip, see whether both are ready, pick a mod profile, open your saves, and press **PLAY**. |
| **Mods** | See which official DLCs were found and switch individual mods on or off. |
| **Settings** | Choose 30 FPS, 60 FPS or uncapped, and pick a folder for mirroring saves. |
| **Advanced** | Clear the translated-code cache or old save backups, and open the save manager. |

**Mod profiles.** *Vanilla*, *Legends*, *Reforged* and *Custom* each remember their own set of enabled
mods. Switching a mod off hides it from the game and never deletes the file. The profiles do not
include any mods: add mod zips to the `data` folder of your game, then use **Resync Folder**.

**Save manager.** Export saves, restore the latest backup, delete a save while keeping a backup, or
copy saves to a mirror folder with **Sync Mirror Now**. Importing PC saves exists but has not been
tested thoroughly.

> [!IMPORTANT]
> Saves live in the app's private storage, and **uninstalling OpenBros deletes them**. Export anything
> you care about first. Automatic Ironman backups during play do not work yet.

**In-game menu.** Open it with the on-screen **Menu** button, Start on a gamepad, or F11. It has UI
scale, a 30 FPS battery saver, volume, vibration and a hotkey dock with separate Battle and World
buttons, though most dock keys do not reach the game yet. Exiting to the launcher does not save your game.

## Trying it out

This is for testers and developers. Expect it not to work.

**You need**

- An ARM64 device with Android 10 or newer, with room for a second copy of the game's data
- A Windows PC with Python and WSL2 (Ubuntu, with LLVM/LLD 18, Clang 18, CMake and Mesa GLES)
- The DRM-free GOG version of Battle Brothers

**1. Prepare the game on your PC**

From the repository folder, build the translator. The script expects WSL to run as root and builds in
`/root/openbros/build-recomp`:

```powershell
wsl -u root -e bash tools/wsl_gate.sh
```

Then translate your copy of the game:

```powershell
.\tools\prepare_for_phone.ps1 -GameDir "C:\GOG Games\Battle Brothers" -RunWslCrossCompile
```

This creates `openbros-prepared.zip` in the game folder. Don't leave out `-RunWslCrossCompile`,
or the zip will contain no translated code.

**2. Install the launcher**

There is no official release yet. Signed-in GitHub users can download `openbros-arm64-debug-apk` from
a successful [CI run](https://github.com/dariusaTUFFjr/openbros/actions/workflows/ci.yml), or you can
build the project in `android/`.

**3. Import and launch**

1. Copy the Battle Brothers folder and `openbros-prepared.zip` to your device.
2. On **Home**, tap **Select GOG Folder** and choose the folder that contains `win32` and `data`.
3. Tap **Import ARM64 Zip** and choose `openbros-prepared.zip`.
4. When Home shows the GOG binaries as ready and at least one ARM64 batch, tap **PLAY**.

After a game update, clear the ARM64 cache in **Advanced**, then prepare and import a new zip.

> [!CAUTION]
> Only import a prepared zip that **you** made. It contains native code that runs inside the app, and
> its checksums detect damage, not tampering. A zip made from the game is also not yours to share.

## Project status

| Area | State |
| --- | --- |
| Launcher, mod switches, save manager | Usable |
| Translating the game's code to ARM64 | Builds, with known accuracy bugs |
| Booting and drawing first frames | Recorded on Linux only |
| Game menus and touch on Android | Not working: the UI connection and touch routing are incomplete |
| Mouse, keyboard and gamepad in the game | Incomplete: most input does not reach the game yet |
| Sound effects | Implemented, with a known playback-timing bug; not confirmed on a device |
| Music | Not implemented (no OGG decoder yet) |
| Leaving the app and coming back | Restarts the game; unsaved progress is lost |
| Large mods such as Legends and Reforged | Untested |

Some launcher options are visible but do nothing yet: **Resume Day**, the UI scale and aspect-ratio
controls, haptics, the Ironman backup and hotkey-dock switches in Settings, and the app language.

## How it works

1. **Translate.** A PC tool converts the game's 32-bit Windows code to ARM64 using LLVM.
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
