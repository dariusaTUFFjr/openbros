// Whether this phone can run translated code at all.

#pragma once

#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#endif

namespace obs::platform {

inline constexpr const char* kProcessorTooOld =
    "This phone's processor is too old for OpenBros. It needs one from about 2018 or later.";

// Translated code uses the memory instructions of ARMv8.1 and 8.3; without them it would just crash.
inline bool processor_is_new_enough() {
#if defined(__aarch64__) && defined(__linux__)
    constexpr unsigned long kAtomics = 1UL << 8U;
    constexpr unsigned long kLoadAcquirePc = 1UL << 15U;
    const unsigned long has = ::getauxval(AT_HWCAP);
    return (has & kAtomics) != 0U && (has & kLoadAcquirePc) != 0U;
#else
    return true;
#endif
}

}  // namespace obs::platform
