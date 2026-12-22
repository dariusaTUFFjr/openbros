// Synthetic 32-bit Windows DLL (`corpus32_dll.dll`, preferred base 0x10000000).
// Loaded rebased (e.g. 0x10100000) in `recomp32_llvm_test` to exercise multi-image `.reloc`
// rebasing and cross-image `cdecl`/`stdcall` IAT calls (mirroring msvcp140 / vcruntime140).

#include <stdint.h>

static uint32_t g_dll_accum = 0x13579BDFu;

__declspec(dllexport) uint32_t __cdecl dll_mix_cdecl(uint32_t a, uint32_t b) {
    uint32_t x = (a * 2654435761u) ^ (b + g_dll_accum);
    g_dll_accum = (g_dll_accum + x) ^ (x >> 7);
    return x;
}

__declspec(dllexport) int32_t __stdcall dll_scale_stdcall(int32_t x, int32_t mul, int32_t add) {
    return x * mul + add;
}

int __stdcall dll_entry(void* h, uint32_t reason, void* reserved) {
    (void)h;
    (void)reason;
    (void)reserved;
    return 1;
}
