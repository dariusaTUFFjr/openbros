#!/bin/bash
# Builds the translator for Android and puts it where the app's build picks it up. Without it the app still
# builds, but can only import code that was prepared on a PC. Needs Linux, the NDK, CMake, Ninja, and LLVM from
# `build_android_llvm.sh`.
#   ANDROID_NDK=<folder> tools/build_android_translator.sh <folder with LLVM>
set -euo pipefail
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LLVM_HOME="$1"
JOBS="$(nproc)"
: "${ANDROID_NDK:?Set ANDROID_NDK to the folder of the NDK}"

ANDROID=(-G Ninja
    -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake"
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static)

echo "== the translator =="
OUT="$SRC/build-android-translator"
cmake -S "$SRC" -B "$OUT" "${ANDROID[@]}" -DCMAKE_BUILD_TYPE=Release \
    -DOPENBROS_ENABLE_LLVM=ON -DOPENBROS_BUILD_TESTS=OFF \
    -DLLVM_DIR="$LLVM_HOME/lib/cmake/llvm" -DLLD_DIR="$LLVM_HOME/lib/cmake/lld"
cmake --build "$OUT" -j"$JOBS" --target obs_translate
LIBS="$SRC/android/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$LIBS"
cp "$OUT/libobs_translate.so" "$LIBS/"
cp "$LLVM_HOME/LICENSE.TXT" "$SRC/licences/LLVM-LICENSE.txt"  # goes into the app with the others
ls -l "$LIBS/libobs_translate.so"
