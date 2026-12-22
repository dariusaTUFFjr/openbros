// Instruction patterns that ordinary compiled code reaches rarely but MSVC code in the game uses.
// Every check sets one bit; a correct translation returns all 15 bits.

#include <stdint.h>

static uint32_t __cdecl plus_nine(uint32_t v) { return v + 9u; }

// `call [esp+N]`: the target must be read before the return address is pushed.
__attribute__((noinline)) static uint32_t call_through_stack(uint32_t (__cdecl* fn)(uint32_t), uint32_t v) {
    uint32_t r;
    __asm__ volatile("subl $12, %%esp\n\tmovl %1, 8(%%esp)\n\tmovl %2, (%%esp)\n\t"
                     "call *8(%%esp)\n\taddl $12, %%esp"
                     : "=a"(r) : "c"(fn), "d"(v) : "memory", "cc");
    return r;
}

// A callee drops several frames and continues inside an outer function, like a C++ `catch` block or
// `longjmp`. `1:` is only reachable through the address pushed here.
__attribute__((naked, noinline)) static void nl_inner(void) {
    __asm__("movl 8(%esp), %ecx\n\tmovl 4(%esp), %ebp\n\tleal -28(%ebp), %esp\n\tjmp *%ecx");
}
__attribute__((naked, noinline)) static void nl_middle(void) {
    __asm__("pushl %%ebx\n\tmovl $0x55, %%ebx\n\tpushl 12(%%esp)\n\tpushl 12(%%esp)\n\tcall %P0\n\t"
            "addl $8, %%esp\n\tpopl %%ebx\n\tret" :: "i"(nl_inner));
}
__attribute__((naked, noinline)) static uint32_t nl_outer(void) {
    __asm__("pushl %%ebp\n\tmovl %%esp, %%ebp\n\tpushl %%ebx\n\tpushl %%esi\n\tpushl %%edi\n\tsubl $16, %%esp\n\t"
            "movl $0x1200, -16(%%ebp)\n\tpushl $1f\n\tpushl %%ebp\n\tcall %P0\n\tmovl $0, %%eax\n\tjmp 2f\n\t"
            "1:\n\tmovl -16(%%ebp), %%eax\n\taddl $0x34, %%eax\n\t"
            "2:\n\tleal -12(%%ebp), %%esp\n\tpopl %%edi\n\tpopl %%esi\n\tpopl %%ebx\n\tpopl %%ebp\n\tret"
            :: "i"(nl_middle));
}
__attribute__((noinline)) static uint32_t nl_twice(void) {
    uint32_t a = nl_outer();
    return a + nl_outer();
}

__attribute__((noinline)) static int32_t round_with(double v, uint16_t control) {
    uint16_t old;
    int32_t out;
    __asm__ volatile("fnstcw %0" : "=m"(old));
    __asm__ volatile("fldcw %1\n\tfldl %2\n\tfistpl %0\n\tfldcw %3" : "=m"(out) : "m"(control), "m"(v), "m"(old));
    return out;
}

__attribute__((noinline)) static double pick(uint32_t zero_flag, double a, double b) {
    double r;
    __asm__ volatile("fldl %2\n\tfldl %3\n\tcmpl $0, %1\n\tfcmove %%st(1), %%st\n\tfstp %%st(1)\n\tfstpl %0"
                     : "=m"(r) : "r"(zero_flag), "m"(b), "m"(a) : "cc");
    return r;
}

// MSVC's member-call thunk: it pops its own return address and `this`, puts the return address where
// the target was, and jumps there with esp above its value at entry. Not a non-local exit.
__attribute__((naked, noinline)) static void member_target(void) {
    __asm__("leal 7(%ecx), %eax\n\tret");
}
__attribute__((naked, noinline)) static void member_thunk(void) {
    __asm__("popl %eax\n\tpopl %ecx\n\txchgl %eax, (%esp)\n\tjmp *%eax");
}
__attribute__((noinline)) static uint32_t call_member(uint32_t self) {
    uint32_t r;
    __asm__ volatile("pushl %1\n\tpushl %2\n\tcall %P3"
                     : "=a"(r) : "r"(member_target), "r"(self), "i"(member_thunk) : "ecx", "edx", "memory", "cc");
    return r;
}

uint32_t __cdecl test_edge_suite(void) {
    uint32_t ok = 0;
    if (call_through_stack(plus_nine, 33u) == 42u) ok |= 1u;
    if (nl_twice() == 0x2468u) ok |= 2u;
    if (call_member(35u) == 42u && call_member(1u) == 8u) ok |= 16384u;

    // x87 rounding modes in the control word: nearest-even, down, up, towards zero.
    if (round_with(2.5, 0x027F) == 2 && round_with(-2.5, 0x027F) == -2) ok |= 4u;
    if (round_with(2.7, 0x067F) == 2 && round_with(-2.2, 0x067F) == -3) ok |= 8u;
    if (round_with(2.2, 0x0A7F) == 3 && round_with(-2.7, 0x0A7F) == -2) ok |= 16u;
    if (round_with(2.7, 0x0E7F) == 2 && round_with(-2.7, 0x0E7F) == -2) ok |= 32u;
    if (round_with(1e12, 0x027F) == INT32_MIN && round_with(-1e12, 0x027F) == INT32_MIN) ok |= 64u;

    if (pick(0u, 1.5, 7.25) == 7.25 && pick(1u, 1.5, 7.25) == 1.5) ok |= 128u;

    {   // 80-bit memory round trip
        volatile double in = -1234.5678, out = 0.0;
        uint8_t m80[16] = {0};
        __asm__ volatile("fldl %2\n\tfstpt %0\n\tfldt %0\n\tfstpl %1" : "+m"(m80), "=m"(out) : "m"(in));
        if (out == in && (m80[9] & 0x80u) != 0u) ok |= 256u;
    }
    {   // locked read-modify-write
        volatile uint32_t m = 10u;
        uint32_t r = 5u;
        __asm__ volatile("lock xaddl %0, %1" : "+r"(r), "+m"(m) :: "cc");
        if (r == 10u && m == 15u) ok |= 512u;
        __asm__ volatile("stc\n\tlock adcl $1, %0" : "+m"(m) :: "cc");
        if (m == 17u) ok |= 1024u;
        __asm__ volatile("lock negl %0\n\tlock notl %0" : "+m"(m) :: "cc");
        if (m == 16u) ok |= 2048u;
        uint8_t was;
        __asm__ volatile("lock btsl $3, %0\n\tsetc %1" : "+m"(m), "=q"(was) :: "cc");
        if (was == 0u && m == 24u) ok |= 4096u;
        __asm__ volatile("lock btrl $4, %0\n\tsetc %1" : "+m"(m), "=q"(was) :: "cc");
        if (was == 1u && m == 8u) ok |= 8192u;
    }
    return ok;
}
