# Third-Party Notices

OpenBros builds on open-source libraries and reuses game-agnostic infrastructure from OpenWSE2.
No copyrighted Battle Brothers binaries, scripts, textures, audio, or UI assets are distributed
in this repository.

- **OpenWSE2** (`https://github.com/dariusaTUFFjr/openwse2`) — MIT License. Donor codebase for
  static x86→LLVM→ARM64 recompilation runtime concepts, SAF VFS, AAudio output, Compose launcher,
  `SaveManager`, and `VisualControlsEditor`.
- **LLVM & LLD (LLVM 18)** — Apache-2.0 WITH LLVM-exception. Used for offline and on-device
  x86→ARM64 static translation and ELF linking.
- **Zydis** — MIT License. Used for x86 PE32 instruction decoding and CFG discovery.
- **stb_vorbis / dr_wav** — Public Domain / MIT-0 (planned M5 audio decoders for `.ogg` and `.wav`).
- **AndroidX / Jetpack Compose / WebKit** — Apache-2.0.
- **AMD FidelityFX CAS & FSR 1.0 (RCAS)** — MIT License, Copyright (c) Advanced Micro Devices, Inc.
  The post-processing shaders in `engine/include/obs/graphics/postfx_shaders.h` are adapted from it.
