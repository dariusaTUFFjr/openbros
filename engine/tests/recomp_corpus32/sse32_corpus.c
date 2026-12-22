// Synthetic 32-bit SSE2 scalar & packed SIMD corpus compiled with `-msse2`.

#include <stdint.h>

float __cdecl sse_dot4(const float* a, const float* b) {
    float sum = 0.0f;
    for (int i = 0; i < 4; ++i) {
        sum += a[i] * b[i];
    }
    return sum;
}

double __cdecl sse_double_ops(double a, double b) {
    double s = a + b;
    double d = a - b;
    double p = s * d;
    if (p > 10.0) {
        return p * 0.5;
    }
    return p + 1.0;
}

uint32_t __cdecl test_sse_suite(void) {
    float a[4] = {1.5f, -2.0f, 3.25f, 4.0f};
    float b[4] = {2.0f, 5.0f, 4.0f, -1.5f};
    // dot = 3.0 - 10.0 + 13.0 - 6.0 = 0.0 -> add 12.5 => 12.5
    float dot = sse_dot4(a, b) + 12.5f;
    double d1 = sse_double_ops(6.0, 2.0);  // (8*4)=32 -> 16.0
    double d2 = sse_double_ops(3.0, 2.0);  // (5*1)=5  -> 6.0
    return (uint32_t)((int32_t)(dot * 10.0f) + (int32_t)(d1 * 10.0) + (int32_t)(d2 * 10.0));
    // 125 + 160 + 60 = 345
}
