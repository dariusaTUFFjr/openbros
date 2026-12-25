# OpenBros Roadmap (M0–M7)

> The plan from the start of the project, kept as a record. Some of it was built in another way or dropped, for example the
> button dock (`VisualControlsEditor`), the launcher with four tabs and its nine languages. The [README](README.md) says what is there.

Every milestone ends with a measurable host-side or on-device proof before moving forward.
This roadmap reflects our verified M0 binary/asset audit of Battle Brothers v1.5.2.3 and all locked
design decisions.

## Locked Architecture Decisions

1. **DRM-Free GOG Input:** Target genuine DRM-free GOG `BattleBrothers.exe`. Fail fast with a clear
   diagnostic if a SteamStub-wrapped `.bind` / encrypted-`.text` executable is supplied. Never
   implement DRM bypass.
2. **Multi-Image Recompilation (MSVC v140):** Recompile the user's `msvcp140.dll` (101 C++ STL
   imports) and `vcruntime140.dll` (21 imports incl. `__CxxFrameHandler3`, `_CxxThrowException`,
   `__RTDynamicCast`) alongside `BattleBrothers.exe`; natively shim UCRT (`api-ms-win-crt-*`, 98
   imports) and Win32 DLLs.
3. **Always-On 4 GiB `arena_base` + Built-in 4 GB Patch:** Every lifted memory operand uses ARM64
   `ADD Xd, Xbase, Waddr, UXTW` (with a 4 GiB contiguous reservation and `0x00000000..0x00010000`
   null guard). Every shim accesses guest memory via `GuestArena::guest_ptr<T>()`. Full 4 GiB LAA
   headroom (`>= 3.0–3.5 GiB` usable) is enforced unconditionally for Legends/Reforged.
4. **Direct OpenGL 3.3 Compat → Native Android OpenGL ES 3.2:** All 17 shaders in `data_001.dat`
   are simple GLSL `#version 130` and there are 0 `.dds` files. Skip Mesa/Zink overhead and shim
   directly onto EGL + GLES 3.20.
5. **Coherent GT (`CoherentUIGT.dll` v1.11.0.0) → Android WebView (OpenWSE2 UX Philosophy):**
   Shim the 34 imported `CoherentUIGT.dll` symbols onto a transparent native ARM64 `WebView` layered
   over the game `SurfaceView`, with `coui://` mod-order interception, injected JS touch→mouse/drag/
   scroll/right-click bridge for jQuery 2.1.4 + `jquery.event.drag-2.2` + `aciScrollBar`, DOM
   hit-test pass-through, built-in `setUIScale` scaling, optional virtual trackpad/cursor toggle,
   and optional mobile-friendly CSS polish.
6. **Dual Translation Workflow & Target:** Support both Windows/WSL PC prep (`prepare_for_phone`)
   and on-device LLVM 18 + LLD compilation, targeting Android 10+ (API 29) ARM64.
7. **Complete Controls & Mobile UX:** Direct hex touch (tap, 1-finger pan, 2-finger pinch zoom,
   long-press hover tooltip), fast right-click (2-finger tap + HUD toggle), customizable combat
   hotkey dock (`VisualControlsEditor`), UI zoom slider (`setUIScale` + WebView zoom), and full
   hardware mouse, keyboard, and gamepad support (including `.cur` cursors).
8. **Modding, DLCs & Standalone Compose Launcher:** Full drop-in `data/*.zip` parity (`mod_hooks`,
   MSU, Legends, Reforged), in-launcher Mod Manager (enable/disable/load order), all official DLCs,
   PC↔Android `SaveManager`, and a clean standalone rebrand of OpenWSE2's Jetpack Compose launcher.
9. **Full OpenWSE2 Rigor:** `-Wall -Wextra -Werror`, header-check compilation, ASan/UBSan CI,
   32-bit recomp CTest parity corpus, and hard milestone exit gates.

---

## Milestones & Hard Verification Gates

| Milestone | Core Deliverables | Hard Verification Gate (Exit Criteria) |
| --- | --- | --- |
| **M0 · Binary, Asset & Scaffold Audit** | Verified PE32/IAT/shader/UI audit scripts (`tools/audit_bb_pe32.py`, `tools/audit_bb_data.py`), SteamStub `.bind` detector, `GuestArena` / `Pe32Image` / `CpuState` / `Teb32` foundation, CMake + CTest + CI green. Re-run `audit_bb_pe32.py` on DRM-free GOG `BattleBrothers.exe` to extract x87 opcode histogram, `CoherentUIGT.dll` call-site vtable offsets, and PC GL trace. | Host CTest + header checks + ASan/UBSan + CI green; DRM-free GOG exe verified with zero `.bind` encryption and complete Coherent/irrKlang vtable map. |
| **M1 · PE32 Lifter, Multi-Image Discovery & Arena** | Port OpenWSE2's Zydis + LLVM 18 + LLD lifter (`discover.cpp`, `lift_r1*.cpp`, `abi_contract.h`, `code_loader.h`) to `ZYDIS_MACHINE_MODE_LONG_COMPAT_32` + `ZYDIS_STACK_WIDTH_32`, 4-byte stack ops, always-on `arena_base` `UXTW` addressing, x87 FPU (`st[0..7]`/`fcw`/`fsw`) lifting, 32-bit `cdecl`/`stdcall`/`thiscall`/`fastcall` ABI keeper analysis, and PDB-less `.reloc` + switch-table + multi-image (`exe` + `msvcp140` + `vcruntime140`) discovery + dynamic trap fallback. | Synthetic 32-bit MSVC/clang C/C++ parity corpus (integers, SSE2, x87 FPU, strings, switch tables, multi-DLL calls, C++ exceptions) passes 100% differential parity on Linux x64 and ARM64 under LLVM 18. |
| **M2 · Win32, UCRT & `FS:[0]` SEH Boot** | Complete 32-bit `FS:[0]` stack-chained SEH (`RaiseException`, `RtlUnwind`, `_except_handler4_common` / `__CxxFrameHandler3` interop via translated `vcruntime140.dll`), 32-bit `stdcall`/`cdecl` thunk wrappers for UCRT (98 imports) and Win32 (`KERNEL32`, `USER32`, `GDI32`, `ADVAPI32`, `SHELL32` `SHGetFolderPathA`, `SHLWAPI`, `WINMM`, `VERSION`, `dbghelp`, offline `steam_api.dll`), and `C:\BattleBrothers` SAF VFS mount layout. | Translated DRM-free GOG `BattleBrothers.exe` + `msvcp140.dll` + `vcruntime140.dll` boots headlessly on Linux x64/ARM64, initializes PhysFS, mounts `data_001.dat`, initializes Squirrel 3.0.4 VM, and reaches `wglCreateContext` with 0 unhandled imports. |
| **M3 · Direct GL 3.3 Compat → GLES 3.2 Renderer** | Implement `wgl*` + EGL context shim, automatic device aspect-ratio/widescreen scaling (`EnumDisplaySettings`/`GetClientRect` + dynamic GLES & WebView viewport for 16:9, 20:9, 21:9, tablets, foldables), and `opengl32.dll` + `wglGetProcAddress` dispatch to native Android GLES 3.2. Translate all 17 verified GLSL `#version 130` shaders to GLSL ES 3.20 with persistent binary program cache and sprite-atlas PNG upload path. | Tactical battlefield, world map, fog of war, water, solid outlines, and DOF sprite layers render at 60 FPS with native aspect-ratio scaling on Mali-G68 and Adreno with pixel-verified alpha and zero shader-compile hitches. |
| **M4 · Coherent GT v1.11 → Android WebView Bridge** | Implement `CoherentUIGT.dll` 34-import C++ ABI shim (`InitializeUIGTSystem`, `UISystem`, `View`, `ViewListener`, `ResourceHandler`, `URLParse`, `IEventHandler`, `ILogHandler`), JNI `WebViewClient.shouldInterceptRequest` for `coui://` backed by guest `ResourceHandler` (preserving exact PhysFS/mod load order), transparent `WebView` overlay above `SurfaceView`, `ui/screens.js` bridge (`registerScreen`, `registrationFinished`, `logText`, `openURL`, `callSQ`, `asyncCallSQ` ↔ `callFromSQ`, `callFromSQNoArgs`, `preloadImage`, `setUIScale`), jQuery 2.1.4 touch→mouse/drag/wheel/right-click bridge, DOM hit-test pass-through, and optional virtual trackpad/cursor mode. | Main menu, new campaign, character sheet, inventory drag-and-drop, perk tree, town shops, events, and tooltips work 1:1 with zero JS console errors and clean touch/scroll/right-click ergonomics. |
| **M5 · Audio, Haptics, Overlays & Full Input Stack** | Implement `irrKlang.dll` (`createIrrKlangDevice`, `ISoundEngine`, `ISound`, `ISoundSource`, `addFileFactory`) backed by `stb_vorbis`/`dr_wav` stereo mixer feeding `AAudioDevice` (`audio.h`, `audio_worker.h`, `aaudio_device.h`) + sound-driven **combat haptics** (`combat_haptics.h` matching `shield_hit`, `armor_pierce`, `decapitate`, `crossbow_fire`, `level_up`, `coins`). Port OpenWSE2's **in-game overlays** (`QuickOptionsOverlay` 4 tabs: Picture/Controls/Audio/Session with WebView UI Scale 75%–150%, Hover-Tooltip Delay 150–400 ms, Touch Dock toggle, FPS Cap, Safe Exit; `InGameKeyboardOverlay`), **Visual Touch Controls Editor** (`ControlsEditorScreen.kt`, `VisualControlsEditor.kt`, `TouchIcons*.kt`, `touch_icons.h`, `touch_overlay_render.h`) with **Tactical Combat** + **World Map** scenes & **Issue #16 non-ASCII custom button labels**, unified `input_hub.h` + **Hex Touch Gestures** (tap, 1-finger pan, 2-finger pinch zoom, 250 ms hold hover tooltip, 2-finger right-click), **Visual Gamepad Editor & Chords** (`GamepadBindings.kt`, `GamepadEditorDialog.kt`, `VisualGamepadPanel`), and **native PC mouse & keyboard** (`CapturedPointerTracker.kt`, `NativeKeyboardMapper.kt`, hotplug auto-hide touch docks, custom `.cur` cursors). | Zero AAudio underruns over a 30-minute battle; haptics fire cleanly on combat impacts; every tactical action, tooltip, item equip, and hotkey works seamlessly via touch, native keyboard+mouse, or controller. |
| **M6 · Standalone Compose Launcher, Mods, DLCs, Storage & Saves** | Clean standalone rebrand of OpenWSE2's **4-tab adaptive Compose launcher** (`Home`, `Mods`, `Settings`, `Advanced`; bottom bar on phones / nav rail on tablets; Iron & Gold UI kit; Play / Resume Last Save / Active Mod Pack hero panel), **controller-navigable launcher** (`WseFocus.kt`), **9-language per-app localization** (`AppLanguage.kt` + `values-{ar,de,es,ja,pt,pt-rBR,ru,zh-rCN}`), **dynamic mod art & accent colors** (`ModuleArt.kt` reading `data_001.dat` / mod banners), **Dual-Path SAF + direct POSIX VFS** (`WseSafBridge.kt`, `saf_vfs_jni.cpp`, `saf_vfs.h`, `caching_vfs.h`, `UserStorage.kt`), **isolated `:recomp` process & keep-alive foreground services** (`R4StartupService.kt`, `GameKeepAliveService.kt`, `R4ForegroundService.kt`), **non-destructive VFS hide-list Mod Manager** (`data/*.zip` toggle, named profiles *Vanilla*/*Legends*/*Reforged*, detected DLCs `data_002`–`data_010`), **MSU mod keybind auto-detector** (`mod_controls_detector.h`), **lossless `config.cfg` editor** (`ProgressiveDisclosureCard` + presets), and **Ironman-safe `SaveManager.kt` + `SaveManagerDialog.kt`** (atomic backups, pre-delete backup, restore, PC↔Android SAF import/export, mirror sync, `.sav` metadata parser, Ironman auto-backup toggle). | Load a 100-day PC Legends save on Android (verifying 3.5+ GiB arena headroom), fight a 24-unit battle, save atomically, and reload cleanly on PC with identical state; full launcher navigable by touch, controller, or KBM in all 9 languages. |
| **M7 · Performance, Diagnostics, Release & Dual Prep Pipeline** | PGO `-O3` batch builds, **PC Pre-Prep script & verified zip import** (`prepare_for_phone.ps1`/`.bat`, `PreparedZipManifest.kt` hashing all 3 binaries), on-device LLVM 18 compilation progress UI, **Safe-Area cutouts / foldable / multi-window / refresh-rate cap** (`RecompGameActivity.kt`), **thermal throttling & frame pacing** (`performance.h`: 60 FPS / 30 FPS battery-saver), **Android ADPF performance hints** (`perf_hint.h`/`.cpp`), optional **CAS sharpening post-FX** (`postfx_shaders.h`), **accessible logs & `smaps` memory breakdown** (`GameLog.kt`, `smaps_summary.h`, `AdvancedScreen.kt` cache clear rows), **silent GitHub Release update checker** (`UpdateChecker.kt`), **deterministic session record/replay & soak driver** (`session_replay.h`, `scripted_input.h`), **OpenGL 3.3 call capture & offline `simpleperf` symbolizer** (`tools/symbolize_perf.py`), and signed GitHub Actions release APK + 60-minute thermal/OOM soak. | CI green across host, ASan/UBSan, ARM64 recomp, and signed Android APK; deterministic replay soak passes with zero regressions; cold-start-to-battle < 15 s with zero memory leaks. |

---

## OpenWSE2 Feature Parity Matrix (from `openwse2_features_for_battle_brothers.md`)

Every non-compiler feature from OpenWSE2 is explicitly tracked below:

- **Launcher Shell, Design System & Localization (M6–M7):** Adaptive 4-tab Compose launcher (`Home`/`Mods`/`Settings`/`Advanced`, phone bottom bar + tablet nav rail), Iron & Gold UI kit, `WseFocus.kt` controller navigation, 9-language `AppLanguage.kt`, `ModuleArt.kt` dynamic mod art/accents, `UpdateChecker.kt` GitHub Releases banner.
- **Storage, Caching & Background Lifecycle (M6–M7):** Dual-path SAF + fast POSIX VFS (`WseSafBridge.kt`, `saf_vfs.h`), read-through disk cache (`caching_vfs.h`), persistent `UserStorage.kt` (`filesDir/bb/user/`), `prepare_for_phone.ps1`/`.bat` + `PreparedZipManifest.kt`, isolated `:recomp` game process (`R4StartupService.kt`), `GameKeepAliveService.kt` + `R4ForegroundService.kt`.
- **Mod Manager, DLCs & Config (M6):** Non-destructive VFS hide-list Mod Manager for stacked `data/*.zip` + named profiles + `data_002`–`data_010` DLC detection, lossless `config.cfg` editor (`ProgressiveDisclosureCard` + presets), automatic MSU mod keybind detector (`mod_controls_detector.h`).
- **Save Manager & Ironman Safety (M6):** Atomic write/delete backups, restore, PC↔Android SAF import/export, mirror sync, `.sav` header metadata inspector, crash-safe Ironman auto-backup toggle. *(Warband's `.txt` Character Editor intentionally omitted — Battle Brothers has no plain-text character export.)*
- **In-Game Overlays, Touch, Gamepad & Native KBM (M5):** 4-tab `QuickOptionsOverlay`, `InGameKeyboardOverlay`, `VisualControlsEditor` + vector icons (`Tactical Combat` + `World Map` scenes), Issue #16 non-ASCII custom button labels, `input_hub.h` + Hex Touch Gestures (tap, pan, pinch zoom, 250 ms hover tooltip, 2-finger right-click), `VisualGamepadPanel` + `GamepadBindings.kt` + chords, `CapturedPointerTracker.kt` + `NativeKeyboardMapper.kt` with hotplug auto-hide.
- **Display, Performance & Thermals (M3, M7):** Automatic device aspect-ratio/widescreen scaling (`aspect_scaler.h` — done in M3), safe-area cutouts/foldable/multi-window (`RecompGameActivity.kt`), `performance.h` thermal throttling & 60/30 FPS pacing, `perf_hint.cpp` ADPF hints, optional CAS sharpening (`postfx_shaders.h`). *(Vulkan `:vkprobe` / Turnip / PanVK loader intentionally omitted — M3 targets native Android OpenGL ES 3.2 directly.)*
- **Audio & Haptics (M5):** Direct `AAudioDevice` + `audio.h`/`audio_worker.h` stereo mixer + sound-driven `combat_haptics.h`.
- **Diagnostics, Cache & Automated QA (M0–M7):** `GameLog.kt` mirroring `log.html` + `bb_report.txt` + `smaps_summary.h`, `AdvancedScreen.kt` cache clear controls, `session_replay.h` + `scripted_input.h` deterministic soak driver, GL 3.3 call capture, `tools/symbolize_perf.py`, `tools/wsl_gate.sh` & `.github/workflows/ci.yml` (done in M0–M4).
