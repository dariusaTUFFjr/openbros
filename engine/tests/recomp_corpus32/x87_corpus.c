// Synthetic 32-bit x87 FPU corpus compiled with `-mno-sse -mno-sse2 -mfpmath=387`.
// Exercises fld/fstp/fadd/fsub/fmul/fdiv/fild/fistp/fchs/fabs/fsqrt/fxch/fcom/fnstsw/fcomip.

#include <stdint.h>

double __cdecl x87_poly(double x, double a, double b, double c) {
    double r = a * x * x + b * x + c;
    if (r < 0.0) {
        r = -r;
    }
    return r / (x + 2.5);
}

int32_t __cdecl x87_compare_and_round(double x, double y) {
    double diff = x - y;
    int32_t score = 0;
    if (x > y) score += 100;
    else if (x < y) score -= 100;
    else score += 7;
    int32_t iv = (int32_t)(diff * 10.0);
    return score + iv;
}

uint32_t __cdecl test_x87_suite(void) {
    double p = x87_poly(3.0, 2.0, -5.0, 4.0);  // (18 - 15 + 4) / 5.5 = 7 / 5.5 = 1.272727...
    int32_t p_milli = (int32_t)(p * 1000.0);   // 1272
    int32_t c1 = x87_compare_and_round(5.5, 2.0);   // 100 + 35 = 135
    int32_t c2 = x87_compare_and_round(-1.5, 2.0);  // -100 + (-35) = -135
    int32_t c3 = x87_compare_and_round(4.25, 4.25); // 7 + 0 = 7
    return (uint32_t)(p_milli + c1 - c2 + c3);      // 1272 + 135 + 135 + 7 = 1549
}
