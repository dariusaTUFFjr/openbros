# OpenBros Technical Architecture

> Written as a design. Details can differ from the code by now; the [README](../README.md) says what works.

OpenBros is a 1:1 Android port of **Battle Brothers** built by adapting [OpenWSE2](https://github.com/dariusaTUFFjr/openwse2)'s
static x86→LLVM→ARM64 recompiler and Android launcher infrastructure to 32-bit PE32, OpenGL ES 3.2,
Android `WebView`, and AAudio.

---

## 1. Binary Input Contract (DRM-Free GOG Only)

- OpenBros never bundles copyrighted game assets and never bypasses DRM.
- `Pe32Image::parse()` and `tools/audit_bb_pe32.py` validate every input executable before discovery:
  1. Must be PE32 (`Machine == 0x014C`, `OptionalHeader.Magic == 0x010B`).
  2. Must **not** contain a `.bind` section or an entry point outside `.text`, and `.text` Shannon
     entropy must be below `7.5` (SteamStub 3.1 encrypted `.text` measures `8.000`).
  3. Supplying a SteamStub-wrapped binary produces a clear diagnostic instructing the user to
     supply the DRM-free GOG installation.
- Translation caches are keyed by SHA-256 of `(BattleBrothers.exe, msvcp140.dll, vcruntime140.dll)`
  plus target CPU features and lifter version.

---

## 2. Always-On 4 GiB Guest Arena (`UXTW` + Built-In 4 GB Patch)

OpenWSE2 mapped 64-bit Win64 guest addresses 1:1 onto host addresses (`reinterpret_cast<void*>(va)`).
On 32-bit Android ARM64 targets, OEM ROMs and ART zygote can occupy low-4 GiB addresses, and heavy
Battle Brothers mods (Legends, Reforged) require 3.0–3.5+ GiB of contiguous guest heap.

OpenBros solves both permanently from Day 1 (`engine/include/obs/recomp/guest_arena.h`):
- **Contiguous 4 GiB Virtual Reservation:** Reserve a `4 GiB` (`0x1'0000'0000` byte) `PROT_NONE`
  host virtual region (`arena_base`) at process startup (`MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE`).
- **Null-Page Guard:** Leave `[0x00000000, 0x00010000)` unmapped (`PROT_NONE`) so guest null/low
  dereferences fault cleanly.
- **Built-In 4 GB Patch Semantics:** Commit PE images at preferred bases (`0x00400000` for
  `BattleBrothers.exe`, non-overlapping high-base slots for `msvcp140.dll` and `vcruntime140.dll`),
  and allow `HeapAlloc`/`VirtualAlloc` to allocate across the entire usable 32-bit address space up
  to `0xFFFF0000` regardless of whether a user's exe carries the PE `LARGEADDRESSAWARE` bit.
- **Single-Instruction ARM64 Addressing:** Every lifted memory operand computes its host address via
  `arena_base + zext32(guest_va)`, which LLVM lowers to a single ARM64 `ADD Xd, Xbase, Waddr, UXTW`.
- **Unified Shim Pointer API:** Every Win32/UCRT/GL/Coherent/irrKlang shim accesses guest memory
  exclusively through `GuestArena::guest_ptr<T>(GuestAddr)` / `read<T>()` / `write<T>()`.

---

## 3. Multi-Image PE32 Recompilation (`exe` + `msvcp140` + `vcruntime140`)

Our M0 audit proved that Battle Brothers v1.5.2.3 is built with **MSVC v140 (Linker 14.0)** and
dynamically imports:
- `MSVCP140.dll`: **101** mangled C++ STL methods (`basic_streambuf<char/wchar_t>`, `basic_iostream`,
  `locale`, `ctype`, `_Locinfo`, `_Lockit`, `_Open_dir`/`_Read_dir`/`_Close_dir`).
- `VCRUNTIME140.dll`: **21** runtime helpers (`__CxxFrameHandler3`, `_CxxThrowException`,
  `_except_handler4_common`, `__RTDynamicCast`, `_setjmp3`, `longjmp`, `memcpy`/`memset`).
- UCRT (`api-ms-win-crt-*`): **98** C runtime functions (stdio, heap, math, string, time, convert).

Rather than hand-reimplementing MSVC v140's fragile 32-bit C++ STL object layouts and C++ EH tables:
1. **Recompile `BattleBrothers.exe`, `msvcp140.dll`, and `vcruntime140.dll` together** using the
   PE32 LLVM 18 + LLD pipeline (`ZYDIS_MACHINE_MODE_LONG_COMPAT_32`, `ZYDIS_STACK_WIDTH_32`).
2. **Natively shim UCRT (`api-ms-win-crt-*` / `ucrtbase.dll`)** and Win32 system DLLs using thin
   32-bit `cdecl`/`stdcall`/`thiscall`/`fastcall` stack-argument extraction helpers.
3. **x87 FPU + SSE2:** `CpuState` includes 8 `double st[8]` registers + `fcw`/`fsw`/`ftw`/`top`
   alongside `xmm[0..7]` and `mxcsr` (note: `_CIatan2` and `_CIfmod` use x87 `ST(0)`/`ST(1)` ABI).
4. **`FS:[0]` NT_TIB & Stack-Chained SEH (`teb32.h`):**
   - `fs:[0x00]` = `ExceptionList` (SEH linked list head)
   - `fs:[0x04]` = `StackBase`, `fs:[0x08]` = `StackLimit`
   - `fs:[0x18]` = `Self` (32-bit TEB VA), `fs:[0x20]` = PID, `fs:[0x24]` = TID
   - `fs:[0x2C]` = `ThreadLocalStoragePointer`, `fs:[0x30]` = `PEB`, `fs:[0x34]` = `LastErrorValue`
   - `RaiseException` and `RtlUnwind` walk the `fs:[0]` chain directly, allowing translated
     `vcruntime140.dll`'s `__CxxFrameHandler3` and `_except_handler4_common` to run verbatim.
5. **PDB-Less CFG Discovery:** Combine PE entry point, TLS callbacks, recursive direct `call rel32`,
   `.reloc` `IMAGE_REL_BASED_HIGHLOW` pointers into `.text`, 32-bit MSVC switch tables, DLL exports
   (for `msvcp140`/`vcruntime140`), and a dev-mode dynamic trap fallback for missed indirect targets.

---

## 4. Direct OpenGL 3.3 Compat → Native Android OpenGL ES 3.2

Our M0 audit of `data_001.dat` proved:
- **0 `.dds` files** exist in Battle Brothers (all 4,001 sprite atlases/UI textures are `.png`, plus
  37 `.jpg`).
- **All 17 shaders** (`background`, `fow`, `simple`, `solid`, `solid_pass0`, `solid_pass1`,
  `sprite`, `sprite_dof`, `ui`, `water`) are tiny GLSL `#version 130` programs using `attribute`,
  `varying`, `texture2D`, `textureLod`, `gl_FragColor`, integer vertex attributes (`a_texture0`,
  `a_flags`, `a_level`), and up to 8 `sampler2D` units (`u_texSamplers[8]`).
- Legacy GL calls (`glPushAttrib`, `glEnableClientState`, `glVertexPointer`, `glAlphaFunc`,
  `glTexEnvi`) come primarily from Coherent GT's embedded Renoir GL backend, which is bypassed when
  `CoherentUIGT.dll` routes to Android `WebView`.

- **Shim design:**
  - `wglCreateContext`/`wglMakeCurrent`/`SwapBuffers` back onto an EGL 1.5 / OpenGL ES 3.2 context on
    `RecompGameActivity`'s `SurfaceView`.
  - **Automatic Aspect-Ratio & Widescreen/Ultrawide Scaling:** `EnumDisplaySettingsA/W`,
    `GetDeviceCaps`, `GetClientRect`, and `GetWindowRect` automatically report the device's real
    landscape display aspect ratio (16:9, 19.5:9, 20:9, 21:9, foldables, tablets) — zero black bars
    or stretched pixels — while both the GLES 3.2 viewport and the overlaid Coherent `WebView`
    automatically adapt to the live surface dimensions and cutouts.
  - `glShaderSource` rewrites Battle Brothers' GLSL `#version 130` shaders once on load to
  `#version 320 es` (`precision highp float;`, `attribute`→`in`, `varying`→`in`/`out`,
  `texture2D`→`texture`, `gl_FragColor`→`out vec4 o_fragColor`, integer-literal float fixes such as
  `tc.x -= 1.0`, `v_flags == 0.0`), cached on disk via `glGetProgramBinary`.
- Any residual legacy client-state / `glColor4f` calls (if invoked by debug overlays) are emulated
  with a tiny dynamic VBO helper.

---

## 5. Coherent GT v1.11.0.0 → Android WebView Bridge

Battle Brothers imports only **34 symbols** from `CoherentUIGT.dll` (`InitializeUIGTSystem`,
`ViewListener`, `ResourceHandler`, `ILogHandler`, `IEventHandler`, `URLParse`), bypassing ~52.7 MiB
of desktop WebKit/ICU/Renoir DLLs.

- **Exact JS↔Squirrel Surface (`ui/screens.js`):**
  - JS → Guest (`engine.call`): `registerScreen`, `registrationFinished`, `openURL`, `callSQ`,
    `asyncCallSQ`
  - Guest → JS (`engine.on`): `callFromSQ`, `callFromSQNoArgs`, `preloadImage`, `setUIScale`
- **`coui://` Mod-Order Resource Loader:** Android `WebViewClient.shouldInterceptRequest` forwards
  `coui://` requests over JNI to the guest's registered `ResourceHandler`, preserving exact PhysFS
  and `data/*.zip` mod override order (`mod_hooks`, MSU, Legends, Reforged).
- **Transparent Overlay + DOM Hit-Test Pass-Through:** `WebView` sits transparently above the GLES
  `SurfaceView`. Because Android `WebView` does not pass through transparent-pixel touches by
  default, our injected bridge reports interactive DOM hit-test state (`elementFromPoint` / active
  modal screen state) so taps on empty battlefield/world-map regions pass cleanly through to the
  hex-map gesture handler.
- **jQuery 2.1.4 Touch→Mouse/Drag/Scroll/Right-Click Bridge:** `ui/main.html` relies on desktop
  mouse events (`jquery.event.drag-2.2`, `jquery.event.drop-2.2`, `aciScrollBar`, `mousewheel`,
  `mousedown`/`mouseup`/`contextmenu`). Our injected JS bridge translates:
  - Single-finger tap → `mousemove` + `mousedown` + `mouseup` + `click`
  - Drag on draggable inventory/brother elements → `mousedown` + `mousemove` + `mouseup` (`jquery.event.drag`)
  - Drag on scrollable containers → synthetic `wheel`/`mousewheel` for `aciScrollBar`
  - 2-finger tap / right-click toggle / long-press → `contextmenu` / right-button `mousedown`/`mouseup`
  - Hover tooltips → long-press (250 ms) `mouseenter`/`mousemove` without firing `click`
  - Optional toggleable virtual trackpad/cursor mode and toggleable mobile CSS readability tweaks.

---

## 6. Audio, Input Hub, Mod Manager & Compose Launcher

- **Audio (`irrKlang.dll` → `AAudioDevice` + Sound-Driven Combat Haptics):** 1 imported factory
  (`createIrrKlangDevice`) returning a guest-addressable `ISoundEngine` vtable backed by
  `stb_vorbis` (`.ogg`) + `dr_wav` (`.wav`) and a lock-free stereo float mixer feeding OpenWSE2's
  proven `AAudioDevice`. Adapts OpenWSE2's `combat_haptics.h` classifier inside the `irrKlang` shim
  to map Battle Brothers' 2,400+ combat `.wav` filenames (`sounds/combat/...`) to subtle toggleable
  Android `VibrationEffect` pulses.
- **Display, Performance & Diagnostics:** Safe-area cutout / foldable / multi-window support
  (`RecompGameActivity.kt`), `FramePacer` (60 FPS + 30 FPS turn-based battery-saver cap), Android
  ADPF (`perf_hint.cpp`), `smaps_summary.h` + mirrored `log.html` accessible diagnostics, and
  `session_replay.h` soak testing. *(No Vulkan driver loader / `:vkprobe` / PanVK — OpenBros targets
  native GLES 3.2 directly.)*
- **Input Hub & UX:**
  - Direct hex touch (tap, 1-finger pan, 2-finger pinch zoom, long-press hover tooltip)
  - Fast right-click (2-finger tap + HUD right-click toggle)
  - Customizable combat hotkey dock (`1–9`, Wait, End Turn, `Space`, `Tab`, `Alt`, `F`, `T`) via
    OpenWSE2's `VisualControlsEditor` (with Issue #16 non-ASCII custom label support)
  - UI scale slider wired directly into Battle Brothers' native `engine.trigger('setUIScale', ...)`
    + WebView zoom
  - Full native **keyboard + mouse** and **gamepad/controller** support copied directly from
    OpenWSE2's proven stack (`NativeKeyboardMapper.kt`, `CapturedPointerTracker.kt`,
    `GameController.kt`, `ControllerPage.kt`, `pad_cursor.h`, `input_hub.h`) — including full mouse hover,
    right-click, scroll wheel, custom `.cur` cursors, analog stick camera/cursor control,
    tile-by-tile steps in battles, and focus navigation in every menu, including those of mods.
  - Auto-open soft keyboard on `OnTextInputTypeChanged` / HTML `<input>` focus
- **Mod Manager, DLCs, Saves & Launcher:** SAF-backed `C:\BattleBrothers` mount (with `caching_vfs.h`
  read-through cache), non-destructive VFS hide-list Mod Manager (`data/*.zip` enable/disable, named
  profiles, deterministic load order, MSU keybind auto-detector), all official DLCs (`data_003`
  Lindwurm, `data_004` Beasts & Exploration, `data_006` Warriors of the North, `data_008` Blazing
  Deserts, `data_010` Of Flesh and Faith), controller-navigable 9-language Jetpack Compose launcher
  (`WseFocus.kt`, `AppLanguage.kt`, `UpdateChecker.kt`), `config.cfg` editor, and Ironman-safe
  atomic PC↔Android `SaveManager`.
- **Build & Prep Workflow:** A Windows/WSL script on the PC (`prepare_for_phone.ps1`) translates and
  hashes `BattleBrothers.exe`, `msvcp140.dll`, and `vcruntime140.dll`; the app checks and imports the
  result (`PreparedZipManifest.kt`). The app also has the translator (`PhoneTranslator.kt`) and makes the same files on the
  device. Each file ends with a hash of the code it was made from, so that preparing again only translates parts
  that changed (`module_reuse.cpp`). Android 10+ (API 29) on an ARM64
  processor of ARMv8.1 with LSE and LRCPC, about 2018 or later.
