// Synthetic 32-bit string ops corpus (`rep movsb/movsd`, `rep stosb`, `repe cmpsb`, `repne scasb`).

#include <stdint.h>

static uint32_t my_strlen_scasb(const char* s) {
    uint32_t len = 0;
    __asm__ volatile(
        "cld\n\t"
        "xor %%eax, %%eax\n\t"
        "mov $-1, %%ecx\n\t"
        "repne scasb\n\t"
        "not %%ecx\n\t"
        "dec %%ecx\n\t"
        : "=c"(len), "+D"(s)
        :
        : "eax", "cc");
    return len;
}

static void my_memcpy_movsb(void* dst, const void* src, uint32_t n) {
    __asm__ volatile(
        "cld\n\t"
        "rep movsb\n\t"
        : "+D"(dst), "+S"(src), "+c"(n)
        :
        : "memory");
}

static void my_memset_stosb(void* dst, uint8_t val, uint32_t n) {
    __asm__ volatile(
        "cld\n\t"
        "rep stosb\n\t"
        : "+D"(dst), "+c"(n)
        : "a"(val)
        : "memory");
}

uint32_t __cdecl test_string_suite(void) {
    static const char kSrc[] = "BattleBrothers32";
    char buf[32];
    my_memset_stosb(buf, 0x55, sizeof(buf));
    uint32_t n = my_strlen_scasb(kSrc);  // 16
    my_memcpy_movsb(buf, kSrc, n + 1u);
    uint32_t hash = n * 1000u;
    for (uint32_t i = 0; i < n; ++i) {
        hash += (uint8_t)buf[i];
    }
    hash += (uint8_t)buf[n + 1u];  // 0x55 = 85 untouched byte after NUL
    return hash;
}
