#!/bin/bash
# Builds LLVM and LLD for Android, which the translator in the app is made of: about half an hour and 6 GB.
#   ANDROID_NDK=<folder> tools/build_android_llvm.sh <folder for the result>
set -euo pipefail
mkdir -p "$1"
LLVM_HOME="$(cd "$1" && pwd)"  # cmake runs elsewhere
LLVM_COMMIT=c13b7485b87909fcf739f62cfa382b55407433c0  # llvmorg-18.1.3, the version that Ubuntu 24.04 has
JOBS="$(nproc)"
: "${ANDROID_NDK:?Set ANDROID_NDK to the folder of the NDK}"

ANDROID=(-G Ninja
    -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake"
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static)

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
git init -q "$work/src"
git -C "$work/src" fetch -q --depth 1 https://github.com/llvm/llvm-project.git "$LLVM_COMMIT"
git -C "$work/src" -c advice.detachedHead=false checkout -q FETCH_HEAD
# Runs during the build, so it is made for this computer.
cmake -S "$work/src/llvm" -B "$work/host" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DLLVM_TARGETS_TO_BUILD=AArch64 -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF \
    -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_TERMINFO=OFF
cmake --build "$work/host" -j"$JOBS" --target llvm-tblgen
# The undefined symbols are those of an example plugin, which is always built.
cmake -S "$work/src/llvm" -B "$work/android" "${ANDROID[@]}" -DCMAKE_BUILD_TYPE=Release \
    -DANDROID_ALLOW_UNDEFINED_SYMBOLS=TRUE \
    -DCMAKE_INSTALL_PREFIX="$LLVM_HOME" -DLLVM_TABLEGEN="$work/host/bin/llvm-tblgen" \
    -DLLVM_ENABLE_PROJECTS=lld -DLLVM_TARGETS_TO_BUILD=AArch64 \
    -DLLVM_HOST_TRIPLE=aarch64-unknown-linux-android29 -DLLVM_DEFAULT_TARGET_TRIPLE=aarch64-unknown-linux-android29 \
    -DLLVM_BUILD_TOOLS=OFF -DLLVM_BUILD_UTILS=OFF -DLLD_BUILD_TOOLS=OFF -DLLVM_INCLUDE_TESTS=OFF \
    -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_DOCS=OFF \
    -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_TERMINFO=OFF \
    -DLLVM_ENABLE_LIBEDIT=OFF -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_ENABLE_PIC=ON \
    "-DCMAKE_CXX_FLAGS=-ffunction-sections -fdata-sections"
cmake --build "$work/android" -j"$JOBS" --target install -- -k 0
cp "$work/src/llvm/LICENSE.TXT" "$LLVM_HOME/"
