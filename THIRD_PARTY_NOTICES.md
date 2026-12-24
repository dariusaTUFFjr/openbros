# Third-Party Notices

OpenBros builds on open-source libraries and reuses game-agnostic infrastructure from OpenWSE2.
No copyrighted Battle Brothers binaries, scripts, textures, audio, or UI assets are distributed
in this repository.

- **OpenWSE2** (`https://github.com/dariusaTUFFjr/openwse2`) — MIT License. Donor codebase for
  static x86→LLVM→ARM64 recompilation runtime concepts, SAF VFS, AAudio output, Compose launcher,
  `SaveManager`, and `VisualControlsEditor`.
- **LLVM & LLD (LLVM 18)** — Apache-2.0 WITH LLVM-exception. Translates the game from x86 to
  ARM64 and links the result, on the PC and in the app. Its licence goes into the app as `licences/LLVM-LICENSE.txt`.
- **Zydis** — MIT License, original author Florian Bernd. Reads the game's x86
  code, on the PC and in the app.
- **AndroidX, Jetpack Compose and WebKit** (The Android Open Source Project), **Kotlin and
  kotlinx.coroutines** (JetBrains s.r.o. and contributors), **JetBrains annotations**, **Guava
  ListenableFuture** (Google) — Apache-2.0. The text is in `licences/Apache-2.0.txt`.
- **LLVM libc++** — Apache-2.0 WITH LLVM-exception. Linked into the app's native library.
- **AMD FidelityFX CAS & FSR 1.0 (RCAS)** — MIT License, Copyright (c) Advanced Micro Devices, Inc.
  The post-processing shaders in `engine/include/obs/graphics/postfx_shaders.h` are adapted from it.

## MIT License

For OpenWSE2, Zydis and the AMD shaders, each with its own copyright notice as given above or in its
source files:

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial
portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN
NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
