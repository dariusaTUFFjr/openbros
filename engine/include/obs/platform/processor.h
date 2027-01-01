// Which translated code this phone's processor can run.

#pragma once

#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#endif

namespace obs::platform {

inline constexpr const char* kPreparedForNewerProcessor =
    "The game was prepared for a newer processor than this phone has. "
    "Prepare it on the phone: Prepare Here in Game Files.";

// The atomics of ARMv8.1 (LSE) and the loads of ARMv8.3 (LRCPC), in processors from about 2018 on. Code that
// was translated for them would just crash on older ones.
inline bool processor_has_lse_and_rcpc() {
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
