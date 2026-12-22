# M0 Binary, Asset & OpenWSE2 Verification Audit

**Scope:** early audit of Battle Brothers v1.5.2.3. The project now targets the DRM-free GOG v1.5.1.8 build recorded in `gog_m0_manifest.json`; figures differ between the two.
**Donor Codebase:** [`openwse2`](https://github.com/dariusaTUFFjr/openwse2) (@ `2dd98a8`)

---

## 1. Critical Findings vs. Initial Plan

| Topic | Initial Plan Assumption | Verified Reality | Action Taken |
| --- | --- | --- | --- |
| **DRM / `.text` Encryption** | "Honest blind spot" to check in M0 | The Steam build is protected with SteamStub (`.bind` section, encrypted `.text`), so it cannot be translated | Only the unprotected build is supported: locked target to genuine DRM-free GOG `BattleBrothers.exe`; built deterministic `.bind`/entropy rejection into `Pe32Image` and `audit_bb_pe32.py`. |
| **MSVC CRT & C++ STL** | MSVC 2010 (`msvcr100.dll` / `msvcp100.dll`) | **MSVC v140 (Linker 14.0)**: `MSVCP140.dll` (**101 C++ STL imports**), `VCRUNTIME140.dll` (21 imports), UCRT `api-ms-win-crt-*` (98 imports) | Locked multi-image recomp (`BattleBrothers.exe` + `msvcp140.dll` + `vcruntime140.dll`) + native UCRT/Win32 shims. |
| **4 GB / `LAA` Flag** | Modders must patch `LAA` | v1.5.2.3 already has `LARGEADDRESSAWARE=True` (`Characteristics=0x0122`) | Always-on 4 GiB `GuestArena` (`arena_base` + `UXTW`) enforces 3.5+ GiB headroom even for unpatched/older builds. |
| **Coherent GT Footprint** | `19.23 MiB` (3 DLLs) | **`~52.7 MiB` across 9 DLLs** (`CoherentUIGT.dll` v1.11.0.0, `CoherentGTCore`, `CoherentGTJS`, `RenoirCore.WindowsDesktop`, `WTF`, 4 ICU DLLs); exe imports only **34 symbols** from `CoherentUIGT.dll` | Shimming `CoherentUIGT.dll` eliminates ~95% of desktop UI binary bloat and bypasses Renoir GL backend calls. |
| **Coherent JS Bridge** | Assumed general `engine.call/trigger/on` | **All** UI↔Squirrel traffic goes through **`ui/screens.js`**: **5** `engine.call` (`registerScreen`, `registrationFinished`, `openURL`, `callSQ`, `asyncCallSQ`) + **4** `engine.on` (`callFromSQ`, `callFromSQNoArgs`, `preloadImage`, `setUIScale`) | Tiny, deterministic bridge surface; wire launcher UI zoom slider straight into `setUIScale`. |
| **WebView Touch / Drag** | Assumed WebView handles drag/scroll natively | `ui/main.html` uses **jQuery 2.1.4 + `jquery.event.drag-2.2` + `aciScrollBar` + `mousewheel`** (78 `mousedown`, 80 `mouseup`, 176 `drag`, 30 `mousewheel`, 7 `contextmenu`; `cursor: none`) | Plan explicit injected JS touch→mouse/drag/scroll/right-click bridge + DOM hit-test pass-through + virtual trackpad toggle. |
| **OpenGL & Textures** | Assumed `.dds` BC1/BC3 + Mesa Zink needed first | **0 `.dds` files** (4,001 `.png`, 37 `.jpg`); **all 17 shaders** in `data_001.dat/shaders/` are tiny GLSL `#version 130` | Direct OpenGL 3.3 Compat → native Android GLES 3.2 shim; no Mesa/Zink overhead. |
| **Shell Folder API** | `SHGetFolderPathW` | `BattleBrothers.exe` imports **`SHGetFolderPathA`** (ANSI) | Shim both `A` and `W` variants with 32-bit `stdcall` thunks. |
| **Static Exports** | Not mentioned | `BattleBrothers.exe` exports **88 symbols** including statically-linked **`PHYSFS_*`** | Useful hook/diagnostic surface for verifying VFS & mod mount order. |
| **OpenWSE2 Direct Pointers** | Assumed ~90% direct shim reuse | OpenWSE2 shims cast `va` directly (`reinterpret_cast<void*>(va)`) | Introduce `GuestArena::guest_ptr<T>()` abstraction from commit 1 so every shim is 4 GiB-arena safe. |

---

## 2. Complete IAT Summary (`BattleBrothers.exe` v1.5.2.3 — 456 Imports / 25 DLLs)

- `MSVCP140.dll`: 101 *(recompiled as guest DLL)*
- `VCRUNTIME140.dll`: 21 *(recompiled as guest DLL)*
- `api-ms-win-crt-*` (10 UCRT API sets): 98 *(natively shimmed)*
- `KERNEL32.dll`: 82
- `OPENGL32.dll`: 48 (incl. `wglGetProcAddress`, `wglCreateContext`, `wglMakeCurrent`, `wglShareLists`)
- `USER32.dll`: 43
- `CoherentUIGT.dll`: 34 *(v1.11.0.0 — shimmed to Android `WebView`)*
- `ADVAPI32.dll`: 5
- `GDI32.dll`: 5
- `steam_api.dll`: 4 (`SteamAPI_Init`, `SteamAPI_Shutdown`, `SteamApps`, `SteamUserStats`)
- `WINMM.dll`: 4
- `dbghelp.dll`: 4
- `VERSION.dll`: 3
- `SHELL32.dll`: 2 (`ShellExecuteA`, `SHGetFolderPathA`)
- `irrKlang.dll`: 1 (`?createIrrKlangDevice@irrklang@@YAPAVISoundEngine@1@W4E_SOUND_OUTPUT_DRIVER@1@HPBD1@Z`)
- `SHLWAPI.dll`: 1 (`PathFileExistsA`)

---

## 3. Verified Shader Inventory (`data_001.dat/shaders/` — 17 Files)

1. `background.vs` / `background.fs` (`texture2D`, `textureLod`)
2. `fow.vs` / `fow.fs` (2 samplers: animated fog cloud + mask alpha)
3. `simple.vs` / `simple.fs` (vertex color × `u_ambientColor`)
4. `solid.vs` / `solid_pass0.fs` / `solid_pass1.fs` (2D rotation + 9-tap outline alpha blur)
5. `sprite.vs` / `sprite.fs` (integer `a_texture0`/`a_flags`, 8-sampler `u_texSamplers[8]` branch, saturation + tint)
6. `sprite_dof.vs` / `sprite_dof.fs` (integer `a_texture0`/`a_level`, `textureLod(..., 2)` depth-of-field blur)
7. `ui.vs` / `ui.fs` (textured quad × `u_ambientColor`)
8. `water.vs` / `water.fs` (3-tap animated UV water)

---

## 4. Next M0 Verification Action (Once DRM-Free GOG Binary Is Downloaded)

```bash
python3 tools/audit_bb_pe32.py "<path-to-gog>\win32\BattleBrothers.exe" --json docs/gog_m0_manifest.json
```

Verify `encrypted_text: false` and `has_bind_section: false`, then extract the x87 opcode histogram
and `CoherentUIGT.dll` / `irrKlang.dll` vtable call sites before starting M1.
