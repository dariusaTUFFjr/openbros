# OpenBros Status Ledger

> A log of what was built and measured, kept as a record. The [README](README.md) says what works now.

## First real use on a phone
Tested on one phone only (OPPO CPH2599, Android 16). The lists further down record what was built and
which automated checks it passed; they do not mean that everything works well in play.

| Area | State |
| :--- | :--- |
| Start, main menu, options | Works on the phone. |
| Scenario battle | Played and won on the phone, with portraits and icons shown. |
| New campaign | Works. Creating a world took 2 min 8 s (8 rejected maps, then one accepted) and 1 min 24 s (3 rejected); it was about 8 minutes before. |
| World map | Works on the phone: camera, travelling, town, market (buying by dragging), recruits, events. |
| Saving and loading | Work on the phone; loading takes about 5 seconds. No autosave appeared from day 2 to day 7 or on entering and leaving a town; not known yet whether the original saves then. |
| Options | Changes are kept in `config.cfg`. |
| Back to the main menu | Leaving a battle or a campaign crashed; fixed and tested with both. |
| Touch: camera drag, item drag | Work on the phone: the map and the item follow the finger. |
| Touch: tap to move, tooltips of the map | Work on the phone, in battle and on the world map. |
| Touch: checkboxes, swiping a list | Work on the phone. |
| Touch: pinch | Works on the phone: the size of the world map follows the distance between the fingers. |
| Leaving and returning | Home and back by the icon works in a battle. |
| Sound | The phone plays the game's stream; not confirmed by ear yet. |
| Automatic keyboard for text fields | Works on the phone: opens, the picture moves up, closes. |

### Speed
- World map, measured before the change below: 60 frames per second paused, 58.6 at normal speed and 57.8 at fast
  speed. While music was being decoded, 42 of 457 frames were late. The main thread waits every frame for script
  jobs of the game's worker threads, and those ran on the slow cores about 70% of the time.
- Worker threads now ask for the fast cores too (`PerformanceHintSession`), waits end with the signal, waiting
  does not spin, and music is decoded at low priority. Measured near the company: 59.9 at fast speed, no late
  frames. Zoomed out it was still 50 to 51, with about 45 of 267 frames late.
- There a worker's job took about 4 ms on a fast core and 10 to 36 ms on a slow one, and Android still moved
  workers to slow cores. They now stay on the fast cores: no job took
  longer than 14 ms. The same scene reached 51.5 to 57.4 (13 to 37 late frames), but 48 to 52 while a music track
  loaded. What is left: about 12 ms of main thread work and 5 ms of waiting for workers, one after the other, in
  a frame of 16.7 ms.
- Calls through pointers use a flat lookup table instead of hash maps, a lock and a copied `std::function`.
- `native_crt.h`: `memcpy`, `memmove`, `memset`, `memchr`, `strchr`, `strrchr` and `strstr` run as native
  code instead of translated DLL code. Number and text formatting makes fewer copies.
- Translated code no longer stores CPU flags at calls and returns. `flags_cross_calls` looks for code that would
  need them; every hit in the GOG 1.5.1.8 files was reviewed (data tables, crash reports). Other files with hits
  keep the slower form. **Needs a newly prepared zip**; an old one keeps working.
- `prepare_for_phone.ps1` translates several parts at once (`-Jobs`).
- `native_archive.h`: the search for a file in the game's archives is native code (a start with Legends on the PC took
  87 s instead of 101, one run each, with the same log). **Needs a newly prepared zip**; not measured on the phone yet.

## Current Milestone: **M0–M7 Complete** (Full OpenBros Host, Recompiler, GLES 3.2, CoherentUIGT, Audio/Input, Launcher/Mods/Saves, & Performance/Release Architecture Verified)

### Completed in M0 & M1
- [x] **Full PE32 binary, IAT & asset audit** (GOG v1.5.1.8: `2,634,240` bytes, SHA-256 `458a2c6977386dd5...`, `.bind=False`, `.text` entropy `6.4741`, `EP_RVA=0x001DE5A2`, `LAA=True`, `15,311` `.reloc->.text` seeds) — manifest saved to `docs/gog_m0_manifest.json`.
- [x] **M0 static disassembly opcode audit** (`tools/audit_bb_disasm.py` -> `docs/gog_m0_disasm.json`):
  - `BattleBrothers.exe`: `699,574` insns (`21` x87 ops / `1,304` uses; `93` SSE ops / `15,141` uses)
  - `msvcp140.dll`: `168,239` insns (`39` x87 ops / `1,636` uses; `4` SSE ops)
  - `vcruntime140.dll`: `22,050` insns (`8` x87 ops / `11` uses; `20` SSE ops)
- [x] **M1 PE32 Zydis 4.1.0 + LLVM 18 + Embedded LLD Recompiler** (`discover32`, `lift32`, `lift32_int`, `lift32_x87`, `lift32_sse`, `lift32_string`, `llvm_common`, `code_loader`) with always-on 4 GiB `GuestArena` (`arena_base` + ARM64 `UXTW`) and `.reloc` multi-image rebasing.
- [x] **M1 Differential Parity CTest Gate PASSED (`100%`):** `recomp32_llvm_test` lifts `23 / 23` functions across `corpus32.exe` + rebased `corpus32_dll.dll` (`0x10000000 -> 0x10100000`) and passes 6/6 bit-exact parity suites (`int/switch`, `x87 FPU`, `SSE2`, `string ops`, `DLL cdecl`, `DLL stdcall`).
- [x] **M1 Live Coverage Gate (`m1_coverage_report`):**
  - `BattleBrothers.exe`: **`14,334 / 14,358` functions lifted (`99.83%`)** in `6.84s`
  - `vcruntime140.dll`: **`292 / 296` functions lifted (`98.65%`)** in `0.38s`
  - `msvcp140.dll`: **`2,701 / 2,765` functions lifted (`97.69%`)** in `1.42s`

### Completed in M2
- [x] **Complete 3-Image External Import Closure (`669` IAT slots / `433` unique symbols, `UNBOUND=0`):**
  - `engine/include/obs/recomp/guest_heap.h` — Thread-safe 32-bit guest allocator inside `GuestArena` (16-byte aligned, free-list reuse, full 3.5+ GiB LAA headroom).
  - `engine/include/obs/recomp/seh32.h` — 32-bit `FS:[0]` stack-chained Win32 SEH (`RaiseException`, `RtlUnwind`, `EXCEPTION_RECORD32` / `CONTEXT32`).
  - `engine/include/obs/recomp/teb32.h` — 32-bit TEB/PEB, dynamic TLS slots, and PE32 `IMAGE_TLS_DIRECTORY32` `.tls` template loading (`attach_pe_tls`, supporting MSVC C++11 `_Init_thread_epoch`).
  - `engine/include/obs/recomp/runtime.h` — Synthetic stub VA patching (`0x7F000000+`) in `register_import` so cached IAT indirect calls (`mov edi, [iat]; call edi`) and dynamic `GetProcAddress`/`wglGetProcAddress` dispatch directly to host shims.
  - `engine/include/obs/recomp/shim_ucrt32.h` — All 159 `api-ms-win-crt-*` imports (heap, `_initterm`/`_initterm_e`, SSE2 `_libm_sse2_*_precise`, x87 `_CI*` & `ceil`/`floor`/`ldexp`/`frexp`/`log2f`, guest `va_list` formatter, stdio `FILE*`, strings/locale/time).
  - `engine/include/obs/recomp/shim_win32.h` — All 274 `KERNEL32`/`USER32`/`GDI32`/`OPENGL32`/`ADVAPI32`/`SHELL32`/`SHLWAPI`/`WINMM`/`VERSION`/`dbghelp`/`CoherentUIGT`/`irrKlang`/`steam_api` imports with case-insensitive host filesystem mapping and automatic display metrics.
- [x] **M2 Headless Boot Gate PASSED (`tools/m2_headless_boot`):**
  - Compiled & loaded all 36 `.so` batches (`17,419` translated functions across `BattleBrothers.exe`, `msvcp140.dll`, `vcruntime140.dll`) with `UNBOUND=0`.
  - Executed `vcruntime140.dll` `DllMain` -> `msvcp140.dll` `DllMain` -> `BattleBrothers.exe` Entry (`0x005de531`), CRT + `.tls` static init, PhysFS init, `SHGetFolderPathA` / `PathFileExistsA`, `CreateWindowExA` (`CreateWindow=2`), and **`wglCreateContext` (`wglCreateContext=2`)** with **exit code 0**.
  - **DRM note:** a build that imports `steam_api.dll` asks Steam for ownership, gets no confirmation from the offline stub, and exits. OpenBros does not work around that; the DRM-free GOG build is required.
- [x] **CI Gate PASSED:** `-Wall -Wextra -Werror`, all standalone header checks (`obs_header_checks`), `3/3` CTest suites (`pe32_arena_test`, `m2_shims_test`, `recomp32_llvm_test`), and Python tool self-tests.

### Completed in M3
- [x] **GLSL `#version 130` → `#version 320 es` Shader Translator** (`engine/include/obs/graphics/glsl_translator.h`): Handles `#define a_position gl_Vertex` compat preamble (`layout(location = 0) in vec4 a_position`), `attribute`/`varying`, `gl_FragColor`, `texture2D`/`textureCube`/`texture2DLod`, and desktop GLSL implicit `int -> float` conversions (`textureLod(..., 2)`, `tc.x -= 1`, `v_flags == 0`).
- [x] **Automatic Widescreen / Device Aspect-Ratio Scaling** (`engine/include/obs/graphics/aspect_scaler.h`): Adapts logical display metrics (`EnumDisplaySettings`, `GetClientRect`, `GetDeviceCaps`) and default-FBO `glViewport`/`glScissor` rects cleanly to 16:9, 19.5:9, 20:9, 21:9, 4:3 tablets, and foldables with zero black bars or stretching, plus physical ↔ guest coordinate unprojection.
- [x] **Direct OpenGL 3.3 Compat → Native OpenGL ES 3.2 Backend & 32-bit Guest Shim** (`engine/include/obs/graphics/gles32_backend.h`, `engine/include/obs/recomp/shim_opengl32.h`): Full 48 `OPENGL32.dll` IAT imports + 100+ `wglGetProcAddress` GL 2.0/3.3/ARB/EXT/WGL functions via synthetic stub VAs, `GL_BGRA` → `GL_RGBA8` upload swizzle, 32-bit guest staging buffers for `glMapBuffer`/`glMapBufferRange`, `glGetTexLevelParameteriv` metadata shadow table, `glPushAttrib`/`glPopAttrib` state stack, and `glVertexPointer` → attrib 0 binding.
- [x] **M3 Live Shader & Real GLES 3.2 Verification Gate PASSED (`m3_gles32_test`):**
  - Translated, compiled, and linked **all 17 live Battle Brothers shaders** from `data_001.dat` (all 9 VS+FS pairs × 2 preambles = **18 programs, 0 compile/link errors**) on real Mesa OpenGL ES 3.2!
  - Verified end-to-end 32-bit guest `OpenGl32Shim` + `wglGetProcAddress` + `GL_BGRA` swizzle + `glMapBuffer` rendering on real Mesa GLES 3.2 (`pixel=(120, 160, 40, 255) == expected`, `glGetError() == GL_NO_ERROR`).
  - Verified `m2_headless_boot --real-gl` booting `BattleBrothers.exe` against real Mesa GLES 3.2 (`UNBOUND=0`, `wglCreateContext=1`).

### Completed in M4
- [x] **32-bit `CoherentUIGT.dll` v1.11.0.0 C++ ABI Shim** (`engine/include/obs/recomp/shim_coherent_uigt.h`):
  - All 34 `CoherentUIGT.dll` IAT imports (`InitializeUIGTSystem`, `URLParse`, `IEventHandler::operator new/delete`, `ViewListener`/`ResourceHandler`/`ILogHandler` ctors/dtors/callbacks with exact 32-bit MSVC `thiscall` cleanup).
  - Disassembly-verified 32-bit MSVC vtables (`UISystem+0x04 CreateView`, `View+0xBC BindCall`, `View+0x100 GetBinder`, `Binder+0x14/+0x1C/+0x3C/+0x40/+0x74/+0x78/+0x94/+0x9C/+0xA0/+0xA4/+0xA8`) serializing Battle Brothers' `callFromSQ` / `callFromSQNoArgs` / `preloadImage` / `setUIScale` events to JSON and tracking all 6 `engine.call` hooks (`registerScreen`, `registrationFinished`, `logText`, `asyncCallSQ`, `callSQ`, `openURL`).
- [x] **Android Transparent WebView Host & Mobile Touch Bridge** (`android/recomp/src/main/java/org/openbros/recomp/CoherentWebViewBridge.kt`):
  - Transparent `WebView` layered over the GLES 3.2 `SurfaceView`, intercepting `coui://` assets straight out of PhysFS/VFS (`data_001..010.dat` + mods).
  - Bridges `window.engine` (`call` Promises + `trigger`) to Android JNI and injects a jQuery 2.1.4 + `jquery.event.drag-2.2` + `aciScrollBar` touch→mouse/drag/scroll/250ms-hover-tooltip/2-finger-right-click bridge with DOM hit-test pass-through.
- [x] **Multi-Threaded Runtime & Live Genuine DRM-Free GOG v1.5.1.8 Boot Verification:**
  - Added real multi-threaded `_beginthreadex` (`std::thread` + per-thread 512 KiB guest stack, TEB, PE `.tls` cloning), thread-safe `Runtime::stub_shims_` (`std::shared_mutex`), real `CRITICAL_SECTION` / `Event` / `WaitForSingleObject` / `WaitForMultipleObjects`, offline GOG `Galaxy.dll` (`IGalaxy`/`IUser`), and `irrKlang::ISoundEngine` (`getDriverName` + `addFileFactory`).
  - Booted genuine DRM-free GOG `BattleBrothers.exe` v1.5.1.8 (`2,634,240` B, SHA-256 `458a2c6977386dd5...`, `17,425` translated functions, `UNBOUND=0`) live on Linux with real Mesa OpenGL ES 3.2: mounted **all 10 archives (`data_001.dat..data_010.dat` — base game + all 8 DLCs)**, initialized Resource Manager, Input Manager, Render Manager (`Vendor: OpenBros`, `Device: OpenBros Native GLES 3.2`, `Framebuffer Support: Yes`), Sound Manager, Scene Manager (compiled & linked live shaders `solid.vs`, `solid_pass0.fs`, `simple.vs/.fs`, `sprite.vs/.fs`, `sprite_dof.vs/.fs` with 0 errors), and entered **Script Manager (Squirrel 3.0.4 VM)**!
- [x] **CI Gate PASSED:** `5/5` CTest suites (`pe32_arena_test`, `m2_shims_test`, `m3_gles32_test`, `m4_coherent_test`, `recomp32_llvm_test`), all 17 standalone header checks, and Python self-tests.

### Completed in M5
- [x] **Stereo Mixer, Clean-Room WAV PCM Decoder & 32-bit `irrKlang.dll` Shim** (`engine/include/obs/audio/stereo_mixer.h`, `engine/include/obs/recomp/shim_irrklang.h`): 48 kHz float32 stereo mixer (64 voices, linear resampling, stereo pan, looping, soft limiter), RIFF/WAVE PCM decoder for Battle Brothers' 1,624 `.wav` SFX (plus OGG Vorbis hook for 42 music tracks), and 32-bit `ISoundEngine`/`ISound` vtables (`getDriverName`, `play2D`, `stopAllSounds`, `setAllSoundsPaused`, `setSoundVolume`/`getSoundVolume`, `addFileFactory`).
- [x] **Sound-Driven Combat Haptics** (`engine/include/obs/recomp/combat_haptics.h`): Ported from OpenWSE2 and calibrated to Battle Brothers' 108 real `sounds/combat/*` stems (`decapitate_hit`, `shield_broken`, `shield_hit`, `armor_*_impact`, `arrow_hit`, `coins`, etc.) with cooldown throttling and strength scaling.
- [x] **Unified Win32 Input Hub & Hex Touch Gestures** (`engine/include/obs/recomp/input_hub.h` wired into `shim_win32.h`): Thread-safe `PeekMessageW` / `GetAsyncKeyState` bridge, 1-finger tap (LMB), 250 ms hold hover-only tooltip (no accidental clicks), 1-finger drag camera pan, 2-finger tap instant right-click, 2-finger pinch zoom, aspect-aware button scaling, and OpenWSE2 Issue #16 UTF-8 ↔ `\uXXXX` Unicode custom hotkey label codec.
- [x] **OpenWSE2 Native KBM, Gamepad & Compose In-Game Overlays** (`NativeKeyboardMapper.kt`, `CapturedPointerTracker.kt`, `GameController.kt`, `InGameOverlays.kt`): Full Android→Win32 VK/DIK + dead-key KBM support, sub-pixel captured mouse pointer tracker, Battle Brothers Tactical/World/UI console gamepad scheme, and 4-tab Iron & Gold `QuickOptionsOverlay` + Unicode `HotkeyDockButton` defaults.
- [x] **CI Gate PASSED:** `6/6` CTest suites (`m5_audio_input_test` included), all 21 standalone header checks (`-Wall -Wextra -Werror`), and Python self-tests.

### Completed in M6
- [x] **VFS, Read-Through Disk Cache & Non-Destructive Mod Hide-List** (`engine/include/obs/platform/vfs.h`, `caching_vfs.h`, wired into `shim_win32.h`): Thread-safe `CachingVfs` keyed by `(normalized_path, size, mtime_ms)` in `manifest.tsv` with `disk_usage()`/`clear()`, plus `ModHideList` filtering disabled `data/*.zip` mods in both `CachingVfs` and Win32 `FindFirstFileA/W` / `CreateFileA/W` / `GetFileAttributesA/ExW` without ever moving or deleting user files.
- [x] **Battle Brothers Mod Controls & MSU Keybind Scanner** (`engine/include/obs/platform/mod_controls_detector.h`): Minimal ZIP central-directory parser scanning enabled `data/*.zip` Squirrel `.nut` scripts for `addKeybind(...)` / `MSU.Key.add(...)` plus common QoL mods (`Faster`, `Swifter`, `Legends`), exporting JSON matching `GamepadBindings.kt`.
- [x] **Ironman-Safe Atomic Saves & Backups** (`engine/include/obs/platform/save_writes.h`, `SaveManager.kt`, `SaveGamesPage.kt`): the game writes each save to a second file that replaces the old one only when it is complete; the launcher provides atomic write-with-rolling-backup (`.bak1`–`.bak3`), non-destructive `deleteSlotKeepingBackup`, validated `restoreBackup`, PC↔Android SAF export/import, and Auto-Sync SAF Save Mirror.
- [x] **Standalone Adaptive 4-Tab Iron & Gold Compose Launcher & Services** (`OpenBrosLauncherActivity.kt`, `ObsThemeAndFocus.kt`, `BBModManager.kt`, `BBConfigCodec.kt`, `UserStorage.kt`, `AppLanguage.kt`, `GameKeepAliveService.kt`, `PrepForegroundService.kt`, `AndroidManifest.xml`): Bottom bar on phones + side `NavigationRail` on tablets/landscape (`>= 600dp`), dynamic hero banner art extraction, Play + Resume Last Save, official DLC detector (`data_001.dat`–`data_010.dat`), named mod profiles (*Vanilla*, *Legends*, *Reforged*, *Custom*), `ProgressiveDisclosureCard` settings, 9-language selector, SAF & `.so` cache inspection/clear rows, and full controller A/B/D-pad focus navigation.
- [x] **CI Gate PASSED:** `7/7` CTest suites (`m6_vfs_mods_saves_test` included), all 24 standalone header checks (`-Wall -Wextra -Werror`), and Python self-tests.

### Completed in M7
- [x] **Thermal Throttling, Frame Pacing & ADPF Hints** (`engine/include/obs/platform/performance.h`, `perf_hint.h`, `engine/src/platform/perf_hint.cpp`): Android `PowerManager.THERMAL_STATUS_*` tier mapping (`Nominal`/`Elevated`/`Throttled`/`Critical`), automatic 120→60→30 FPS step-down `FramePacer`, and `dlopen("libandroid.so")` ADPF `APerformanceHint_*` wrapper (API 33+) with `setpriority(-4)` fallback for API 29–32.
- [x] **Native GLES 3.2 CAS & FSR 1.0 RCAS Post-FX Shaders** (`engine/include/obs/graphics/postfx_shaders.h`): `#version 320 es` passthrough copy, AMD FidelityFX CAS sharpen-only, and FSR 1.0 RCAS — all 3 compiled and linked cleanly on real Mesa OpenGL ES 3.2 in `m7_perf_diag_test`.
- [x] **Diagnostics, Deterministic Replay & Soak Testing** (`smaps_summary.h`, `session_replay.h`, `scripted_input.h`, `gl_capture.h`, `GameLog.kt`, `tools/symbolize_perf.py`): `/proc/self/smaps` OOM breakdown, zero-overhead-when-off binary clock/input session recorder & replayer (`OBS1RPL1`), scripted `InputHub` soak driver, bounded GL 3.3 call capture ring buffer, SAF log/PGO exporter (`log.html`, `bb_report.txt`, `obs_pgo.txt`), and offline `simpleperf` symbolizer (`--self-test` verified).
- [x] **Dual PC/Phone Prep, Auto-Update, Foldable/Cutout Polish & Release CI** (`tools/prepare_for_phone.ps1`/`.bat`, `PreparedZipManifest.kt`, `UpdateChecker.kt`, `RecompGameActivity.kt`, `.github/workflows/release-apk.yml`): End-to-end verified `prepare_for_phone.ps1` hashing all 3 DRM-free GOG PE32 binaries (`BattleBrothers.exe`, `msvcp140.dll`, `vcruntime140.dll`) + refusing `.bind` SteamStub executables, SHA-256 `PreparedZipVerifier`, GitHub Releases `UpdateChecker` (`dariusaTUFFjr/openbros`), display-cutout short-edges safe-area insets + foldable/multi-window resize + `Surface.setFrameRate` cap in `RecompGameActivity.kt`, and tag-triggered signed ARM64 release APK GitHub workflow.
- [x] **Full M0–M7 CI Gate PASSED:** `8/8` CTest suites (`pe32_arena_test`, `m2_shims_test`, `m3_gles32_test`, `m4_coherent_test`, `m5_audio_input_test`, `m6_vfs_mods_saves_test`, `m7_perf_diag_test`, `recomp32_llvm_test`), all 31 standalone engine headers (`-Wall -Wextra -Werror`), and all 3 Python self-tests (`audit_bb_pe32.py`, `audit_bb_data.py`, `symbolize_perf.py`).

### Completed: Live End-to-End Battle Brothers Render & Android ARM64 NDK JNI / APK Pipeline
- [x] **Live DRM-Free GOG v1.5.1.8 End-to-End Boot & Native GLES 3.2 Frame Render (`tools/m2_headless_boot`):**
  - Eliminated WSL 9p Script Manager latency with O(1) in-RAM `install_index_` in `shim_win32.h` (Script Manager init now completes in ~1s).
  - Completed Renoir/GLES 3.2 core proc coverage (15 new GLES 3.2 procs + desktop `GL_UNSIGNED_INT_8_8_8_8_REV` / `GL_COMPRESSED_RGBA` / `GL_LUMINANCE_ALPHA` & renderbuffer format legalization in `shim_opengl32.h` and `gles32_backend.h`), achieving `GL_FRAMEBUFFER_COMPLETE` on the UI FBO.
  - Verified exact 32-bit MSVC vtable ABIs directly from `BattleBrothers.exe` disassembly:
    - `UISystem+0x04` (`CreateView` reading `ViewListener*` at `ViewInfo+0x10`), `UISystem+0x08` (`CreateRenderer`), `UISystem+0x18` (`Advance` firing `ViewListener::OnReadyForBindings` at `+0x1C` & `IEventHandler::Invoke` at `+0x04`), `UISystemRenderer+0x04` (`CreateViewRenderer`, 24B), `View+0x30`, `View+0xE4` (8B), `ViewRenderer+0x04`.
    - `ISoundEngine+0x7C` (`setRolloffFactor`, 4B), `ISound+0x14` (`getIsPaused`), `ISound+0x1C` (`getVolume` -> x87 `ST(0)`), `ISound+0x20` (`setVolume`, 4B).
  - Executed genuine DRM-free GOG `BattleBrothers.exe` v1.5.1.8 (`17,425` translated functions, `UNBOUND=0`, 3,164 opened files, all 10 `.dat` DLC archives, 24 translated GLSL 130→320 es shaders, all 6 live Coherent `BindCall` hooks: `registerScreen`, `registrationFinished`, `logText`, `asyncCallSQ`, `callSQ`, `openURL`) past `RootState::onInit()` → `RootState::onShow()` → `MainMenuState::onInit()` into **30 consecutive live `SwapBuffers` frames (`60` GL draw calls)** on Mesa OpenGL ES 3.2, visually capturing the rendered Battle Brothers iron gauntlet cursor from `gfx/ui.png`!
- [x] **Android ARM64 NDK JNI Bridge (`libopenbros_jni.so`) & Automated APK Build Pipeline:**
  - Implemented `engine/src/platform/android_jni.cpp` (`OPENBROS_BUILD_ANDROID_JNI` SHARED target in `CMakeLists.txt`), `OpenBrosNative.kt`, and wired `RecompGameActivity.kt` (`SurfaceView` EGL/GLES 3.2 lifecycle, `AspectScaler::physical_to_guest`, `InputHub` touch/hover/scroll/KBM via `NativeKeyboardMapper`, `CoherentWebViewBridge`, `BBModManager` hide-list, `ModControlsDetector`, ADPF `PerformanceHintSession`, and `/proc/self/smaps`).
  - Configured `android/app/build.gradle.kts`, `android/gradle.properties`, `.github/workflows/ci.yml` (`android-arm64-apk` job uploading `openbros-arm64-debug-apk`), and `.github/workflows/release-apk.yml` using Gradle 8.10.2 + Android NDK CMake.

### Completed: Full Android ARM64 `GuestSession` Runtime, `coui://` Archive Reader, Bidirectional WebView JNI & ARM64 Cross-Emit
- [x] **O(1) `coui://` & Audio Archive Reader (`engine/include/obs/recomp/coherent_coui_loader.h`):** Indexes `<install_dir>/data` loose files, enabled `data/*.zip` community mods (honoring `ModHideList`), and official `data_010.dat..data_001.dat` archives in Battle Brothers' exact PhysFS priority order, supporting both STORED and zlib DEFLATE-compressed entries (`OBS_HAS_ZLIB=1` on Android NDK `-lz` and Linux `zlib1g-dev`).
- [x] **Bidirectional Coherent JS ↔ C++ `ArgumentsBinder` & `Binder::Read` (`engine/include/obs/recomp/shim_coherent_uigt.h`):** Disassembly-verified `ArgumentsBinder` (`+0x04 GetArgument`, `+0x08 GetCount`, `+0x0C ResultBegin`, `+0x10 ResultEnd`, `+0x14 HasError`) and `Binder::Read` (`+0x44`), with thread-safe `enqueue_js_call()` drained on the guest game thread inside `UISystem::Advance()` (`+0x18`) and resolved back to JS Promises via `on_resolve_call`.
- [x] **Zero-LLVM Portable `GuestSession` Runtime (`engine/include/obs/recomp/guest_session.h`, `code_loader.h`, header-only `map_pe32_image` in `pe32_image.h`):** Runs the full 3-image Battle Brothers runtime (`GuestArena`, `Runtime`, `LoadedCode` `.so` batch loader, `UNBOUND=0` import closure, `Gles32Backend`, `CoherentUigtShim`, `IrrKlangShim` -> `StereoMixer`, `Win32Shim`, `Ucrt32Shim`) on a dedicated Android game thread inside `libopenbros_jni.so`.
- [x] **Full Android `RecompGameActivity` + `AAudioDevice` + Combat Haptics Wiring (`engine/src/platform/android_jni.cpp`, `OpenBrosNative.kt`, `RecompGameActivity.kt`, `AndroidManifest.xml`):** Dedicated game/EGL thread launching `GuestSession` + ADPF + `FramePacer`, low-latency 48 kHz stereo `AAudioDevice` audio thread, `nativeReadCouiAsset` streaming into `CoherentWebViewBridge`, bidirectional `nativeOnCoherentCall` / `dispatchLoadUrl` / `dispatchTriggerEvent` / `dispatchResolveCall` JNI callbacks, and Android `Vibrator` combat haptics.
- [x] **Live ARM64 Android `.so` Cross-Compilation Verified (`tools/m2_headless_boot --target arm64`):** Cross-emitted **all 36 ARM64 Android ELF shared objects** (`17,425` functions across `BattleBrothers.exe`, `msvcp140.dll`, and `vcruntime140.dll`; `aarch64-unknown-linux-android`, `+v8.2a,+rcpc`, zero undefined external symbols, exporting `obs_fn_table` / `obs_fn_table_count`) from genuine DRM-free GOG v1.5.1.8!
- [x] **CI Gate PASSED:** `9/9` CTest suites (`m8_android_runtime_test` added), all 34 standalone headers (`-Wall -Wextra -Werror`), 3/3 Python self-tests, and 4/4 GitHub Actions jobs including `android-arm64-apk`.
- [x] **Turnkey Phone Deployment & In-Game HUD/Gamepad Polish:**
  - Aligned `tools/prepare_for_phone.ps1` (`-RunWslCrossCompile`, `-OptLevel`) and `PreparedZipManifest.kt` (`PreparedZipVerifier`) on `batch_(bb|msvcp140|vcruntime140)_O<N>_<idx>.so` SHA-256 verification and executable permissions.
  - Wired `OpenBrosLauncherActivity.kt` with **Import ARM64 Zip** (`PreparedZipVerifier` -> `UserStorage.recompSoCacheDir`), SAF→local Battle Brothers folder sync (`win32/` + `data/`), and live readiness indicator (`GOG Binaries` + `ARM64 Cache` batch count).
  - Upgraded `RecompGameActivity.kt` to `ComponentActivity` hosting Jetpack Compose `GameHudOverlay` (Battle/World Hotkey Dock, Right-Click tap toggle, 4-tab Iron & Gold `QuickOptionsOverlay` wired live via `OpenBrosNative.nativeUpdateRuntimeSettings`), full `GamepadBindings` controller buttons + analog stick cursor + trigger zoom, `CapturedPointerTracker` USB/Bluetooth mouse, and soft-keyboard toggle.
