#!/bin/bash
# Local WSL host & M1 PE32 LLVM 18 verification gate.
#   wsl -e bash tools/wsl_gate.sh
set -euo pipefail
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${OPENBROS_WSL_BUILD:-/root/openbros/build-recomp}"
JOBS="${OPENBROS_WSL_JOBS:-2}"

CXX_BIN="clang++"
if ! command -v "$CXX_BIN" >/dev/null 2>&1; then
    CXX_BIN="clang++-18"
fi
CC_BIN="clang"
if ! command -v "$CC_BIN" >/dev/null 2>&1; then
    CC_BIN="clang-18"
fi

echo "== configure ($CXX_BIN + LLVM 18 + PE32 corpus) =="
CC="$CC_BIN" CXX="$CXX_BIN" cmake -S "$SRC" -B "$OUT" \
    -DOPENBROS_BUILD_TESTS=ON \
    -DOPENBROS_BUILD_HEADER_CHECKS=ON \
    -DOPENBROS_ENABLE_LLVM=ON \
    -DOPENBROS_REQUIRE_RECOMP_CORPUS=ON \
    -DOPENBROS_REQUIRE_GLES_ZLIB=ON \
    -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm \
    -DLLD_DIR=/usr/lib/llvm-18/lib/cmake/lld \
    "-DCMAKE_CXX_FLAGS=-Wno-#warnings"

echo "== build =="
cmake --build "$OUT" -j"$JOBS"

echo "== ctest =="
ctest --test-dir "$OUT" --output-on-failure --no-tests=error

echo "== M0 & M7 Python tool self-tests =="
python3 "$SRC/tools/audit_bb_pe32.py" --self-test
python3 "$SRC/tools/audit_bb_data.py" --self-test
python3 "$SRC/tools/symbolize_perf.py" --self-test

if command -v node >/dev/null 2>&1; then
    python3 "$SRC/tools/check_page_scripts.py"
else
    echo "SKIPPED: check_page_scripts.py needs Node.js"
fi

echo "== ALL OPENBROS HOST + M1-M7 GATES PASSED (the Android app is built and tested only by GitHub Actions) =="
