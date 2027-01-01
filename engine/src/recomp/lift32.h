// PE32 (32-bit x86) -> LLVM 18 IR -> ELF object translator (adapted from OpenWSE2 `lift_r1.h`).
//
// Every translated function has the uniform ABI `void obs_fn_<va>(obs::recomp::CpuState*)` and
// routes all guest memory operations through `CpuState::arena_base` (`ADD Xd, Xbase, Waddr, UXTW`).

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "discover32.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp {

struct TranslateTimings {
    double lift_ms = 0.0;
    double optimize_ms = 0.0;
    double codegen_ms = 0.0;
    std::size_t object_bytes = 0;
};

struct CodeTarget {
    std::string triple;
    std::string cpu;
    std::string features;
};

CodeTarget portable_android_target();  // ARMv8.2 with LRCPC
CodeTarget armv8_0_android_target();   // any ARM64 processor; its modules export `obs_runs_on_armv8_0`
void set_code_target(const CodeTarget& target);

// Links ELF objects into an import-free shared object using embedded LLD (`ld.lld -shared -z defs`).
bool link_shared_object(const std::vector<std::string>& objects, const std::string& output,
                        std::string* log = nullptr);

// Raise when the generated code changes, so that cached modules are rebuilt.
inline constexpr std::uint32_t kTranslatorVersion = kCurrentTranslator;

struct ImageInfo32 {
    std::uint32_t base = 0U;
    std::uint64_t content_hash = 0U;  // `content_hash64` of the source file
    std::uint32_t iat_begin = 0U;
    std::uint32_t iat_end = 0U;
    bool fast_nan = false;  // false for bit-exact differential tests; true optional for release
    bool private_flags = false;  // no function reads flags across a call: see `flags_cross_calls`
    // [begin, end) of functions that only one thread runs at a time: their memory needs no ordering of its
    // own, the lock or the call that hands their data to another thread has it.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> single_thread;
    // Functions that the runtime may replace: calls to them go through a link cell even inside their module.
    std::vector<std::uint32_t> replaceable;
};

struct LiftReport32 {
    std::size_t attempted = 0U;
    std::size_t lifted = 0U;
    std::size_t traps = 0U;
    std::map<std::string, std::size_t> unsupported;
    std::map<std::string, std::size_t> gated;
};

class Pe32Translator {
public:
    explicit Pe32Translator(const ImageInfo32& image);
    ~Pe32Translator();
    Pe32Translator(const Pe32Translator&) = delete;
    Pe32Translator& operator=(const Pe32Translator&) = delete;

    [[nodiscard]] const std::string& init_error() const noexcept;

    void declare(const std::vector<std::uint32_t>& entries);
    void set_batch(std::uint32_t index, std::uint32_t count) noexcept;  // recorded in `obs_batch_info`
    bool lift(const DFunction32& fn, std::string* why = nullptr);

    bool emit_object(int opt_level, std::vector<char>& object, TranslateTimings* timings = nullptr,
                     std::string* error = nullptr);
    // Of the code that was lifted and how `emit_object` would go on: the same hash means the same module.
    [[nodiscard]] std::string code_hash(int opt_level);

    [[nodiscard]] const LiftReport32& report() const noexcept;
    void discard();
    [[nodiscard]] double total_lift_ms() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::string fn32_symbol(std::uint32_t va);

}  // namespace obs::recomp
