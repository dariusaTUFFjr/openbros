// Synthetic 32-bit PE32 integer, switch-table, calling-convention, and cross-DLL IAT corpus.

#include <stdint.h>

// Required by MSVC i686 `-nodefaultlib` objects whenever float/double is used.
int _fltused = 0;

extern uint32_t __cdecl dll_mix_cdecl(uint32_t a, uint32_t b);
extern int32_t __stdcall dll_scale_stdcall(int32_t x, int32_t mul, int32_t add);
extern uint32_t __cdecl test_x87_suite(void);
extern uint32_t __cdecl test_sse_suite(void);
extern uint32_t __cdecl test_string_suite(void);
extern uint32_t __cdecl test_edge_suite(void);

// Dense switch table (>= 10 cases so Clang emits a 32-bit jump table in .rdata/.text).
__attribute__((noinline))
static int32_t switch_dispatch(uint32_t op, int32_t a, int32_t b) {
    switch (op) {
        case 0: return a + b;
        case 1: return a - b;
        case 2: return a * b;
        case 3: return b != 0 ? a / b : -1;
        case 4: return b != 0 ? a % b : -2;
        case 5: return a ^ b;
        case 6: return (a << (b & 7)) | ((int32_t)((uint32_t)a >> (32 - (b & 7))));
        case 7: return (a < b) ? (a * 3) : (b * 5);
        case 8: return (a & 0xFF00) >> 4;
        case 9: return (a | b) + 17;
        case 10: return ~(a ^ (b << 2));
        default: return 0x777;
    }
}

__attribute__((noinline))
static int32_t __fastcall fast_fib(int32_t n, int32_t acc) {
    if (n <= 1) return acc + n;
    return fast_fib(n - 1, acc) + fast_fib(n - 2, 0);
}

__attribute__((noinline))
static uint32_t test_int_suite(void) {
    int32_t sum = 0;
    for (uint32_t op = 0; op <= 11; ++op) {
        sum += switch_dispatch(op, 12345 + (int32_t)op * 7, 13 + (int32_t)(op & 3));
    }
    sum += fast_fib(10, 5);  // fib(10)=55 + 5 = 60
    return (uint32_t)sum;
}

typedef struct CorpusReport {
    uint32_t int_result;
    uint32_t x87_result;
    uint32_t sse_result;
    uint32_t str_result;
    uint32_t dll_cdecl_result;
    int32_t dll_stdcall_result;
    uint32_t edge_result;
} CorpusReport;

// Main PE32 entry called by `recomp32_llvm_test`: writes all 7 sub-suite results into `*out`.
void __cdecl corpus_entry(CorpusReport* out) {
    out->int_result = test_int_suite();
    out->x87_result = test_x87_suite();
    out->sse_result = test_sse_suite();
    out->str_result = test_string_suite();
    out->dll_cdecl_result = dll_mix_cdecl(0x11223344u, 0x55667788u);
    out->dll_stdcall_result = dll_scale_stdcall(17, -4, 100);  // 32
    out->edge_result = test_edge_suite();
}
