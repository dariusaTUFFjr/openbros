// PE32 (32-bit x86) function & CFG discovery for OpenBros M1 (adapted from OpenWSE2 `discover.h`).
//
// Uses Zydis in `ZYDIS_MACHINE_MODE_LONG_COMPAT_32` / `ZYDIS_STACK_WIDTH_32` mode.
// Because 32-bit PE32 has no `.pdata` table, function entries are collected deterministically from:
//   1. PE entry point and exported functions (for DLLs like msvcp140 / vcruntime140).
//   2. TLS callbacks (if present).
//   3. `.reloc` HIGHLOW fixups targeting `.text` (catches vtable methods, Squirrel closures, callbacks).
//   4. Recursive descent of direct `call rel32` targets to a fixed point.
//   5. 32-bit MSVC & Clang switch jump tables (`jmp dword ptr [table + idx*4]`, etc.).

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <Zydis.h>

#include "obs/recomp/pe32_image.h"

namespace obs::recomp {

struct DInsn32 {
    std::uint32_t va = 0U;
    ZydisDecodedInstruction ins{};
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};

    [[nodiscard]] std::uint32_t next() const noexcept { return va + ins.length; }
};

struct JumpTable32 {
    std::uint32_t jmp_va = 0U;
    std::uint32_t table_va = 0U;
    std::vector<std::uint32_t> targets;
};

struct DFunction32 {
    std::uint32_t entry = 0U;
    std::map<std::uint32_t, DInsn32> insns;
    std::set<std::uint32_t> block_starts;
    std::set<std::uint32_t> call_targets;
    std::set<std::uint32_t> tail_targets;
    std::vector<JumpTable32> jump_tables;
    std::vector<std::uint32_t> unresolved_indirect_jumps;
    std::vector<std::uint32_t> indirect_tail_jumps;
    std::string error;

    [[nodiscard]] const DInsn32* at(std::uint32_t va) const {
        const auto it = insns.find(va);
        return it == insns.end() ? nullptr : &it->second;
    }
};

class ImageView32 {
public:
    ImageView32(const std::uint8_t* image, std::uint32_t base, std::size_t size,
                std::uint32_t text_begin, std::uint32_t text_end)
        : image_(image), base_(base), size_(size), text_begin_(text_begin), text_end_(text_end) {}

    [[nodiscard]] bool in_text(std::uint32_t va) const noexcept {
        return va >= text_begin_ && va < text_end_;
    }

    [[nodiscard]] bool readable(std::uint32_t va, std::size_t n) const noexcept {
        return va >= base_ && (va - base_) <= size_ && n <= size_ - (va - base_);
    }

    [[nodiscard]] const std::uint8_t* ptr(std::uint32_t va) const noexcept {
        return image_ + (va - base_);
    }

    [[nodiscard]] std::uint32_t base() const noexcept { return base_; }
    [[nodiscard]] std::uint32_t text_begin() const noexcept { return text_begin_; }
    [[nodiscard]] std::uint32_t text_end() const noexcept { return text_end_; }

    bool read32(std::uint32_t va, std::uint32_t& out) const noexcept;
    bool read8(std::uint32_t va, std::uint8_t& out) const noexcept;

private:
    const std::uint8_t* image_;
    std::uint32_t base_;
    std::size_t size_;
    std::uint32_t text_begin_;
    std::uint32_t text_end_;
};

class Discoverer32 {
public:
    explicit Discoverer32(const ImageView32& view);

    bool decode(std::uint32_t va, DInsn32& out) const;

    DFunction32 discover(std::uint32_t entry, const std::set<std::uint32_t>& known_entries) const;

private:
    bool resolve_jump_table(const DFunction32& fn, const DInsn32& jmp, JumpTable32& out) const;

    const ImageView32& view_;
    ZydisDecoder decoder_{};
};

std::string format_insn32(const DInsn32& d);
bool insn32_is_trap(const DInsn32& d);
const char* insn32_gated_ext(const DInsn32& d);

// True if the function may read a CF/PF/AF/ZF/SF/OF value that was set before it was entered, or by a
// function it called. Compilers never do that, but data mistaken for code and `pushfd` in crash reports
// look like it. When no real function does, translated code need not store these flags at calls and
// returns (`ImageInfo32::private_flags`).
[[nodiscard]] bool flags_cross_calls(const DFunction32& fn);

// Collects all reachable PE32 function entries from entry point, exports, TLS callbacks,
// `.reloc` `.text` pointer seeds, and recursive direct calls.
// `interior` receives address-taken code inside those functions: thunk targets reached first through
// a tail jump, C++ catch / `__except` continuations, and where `longjmp` arrives. They need a dispatch entry of their own, but
// must not be passed as `known_entries` to `discover`, or loops through them become nested calls.
std::set<std::uint32_t> collect_function_entries32(const ImageView32& view, const Pe32Image& img,
                                                   std::uint32_t loaded_base,
                                                   std::set<std::uint32_t>* interior = nullptr);

std::pair<std::uint32_t, std::uint32_t> text_range32(const Pe32Image& img, std::uint32_t loaded_base);

}  // namespace obs::recomp
