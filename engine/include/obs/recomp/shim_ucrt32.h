// 32-bit Universal CRT (`api-ms-win-crt-*` / `ucrtbase.dll`) native shim for OpenBros M2.
// Covers all 159 UCRT imports required by BattleBrothers.exe, msvcp140.dll, and vcruntime140.dll
// using GuestArena + GuestHeap + exact x86-32 calling conventions (cdecl, x87 ST(0) returns,
// `_libm_sse2_*_precise` XMM0/XMM1 ABI, and `_CIatan2`/`_CIfmod`/`_CIlog` x87 ABI).

#pragma once

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "obs/platform/save_writes.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::shim {

// Formats a guest `printf`-family format string reading 32-bit `va_list` arguments from `GuestArena`.
inline std::string format_guest_printf(const GuestArena& arena, const std::string& fmt,
                                       GuestAddr va_list_ptr) {
    std::string out;
    GuestAddr ap = va_list_ptr;
    auto next_u32 = [&]() -> std::uint32_t {
        const std::uint32_t v = arena.read<std::uint32_t>(ap);
        ap += 4U;
        return v;
    };
    auto next_u64 = [&]() -> std::uint64_t {
        const std::uint64_t v = arena.read<std::uint64_t>(ap);
        ap += 8U;
        return v;
    };
    auto next_dbl = [&]() -> double {
        const std::uint64_t raw = next_u64();
        double d = 0.0;
        std::memcpy(&d, &raw, 8U);
        return d;
    };

    for (std::size_t i = 0; i < fmt.size();) {
        if (fmt[i] != '%') {
            const std::size_t end = std::min(fmt.find('%', i), fmt.size());
            out.append(fmt, i, end - i);
            i = end;
            continue;
        }
        if (i + 1U < fmt.size() && fmt[i + 1U] == '%') {
            out.push_back('%');
            i += 2U;
            continue;
        }
        ++i;
        // Plain numbers: scripts turn very many of them into text.
        if (i < fmt.size() && (fmt[i] == 'd' || fmt[i] == 'i' || fmt[i] == 'u')) {
            char digits[12];
            const std::uint32_t v = next_u32();
            const auto end = fmt[i++] == 'u' ? std::to_chars(digits, digits + sizeof(digits), v)
                                             : std::to_chars(digits, digits + sizeof(digits), static_cast<std::int32_t>(v));
            out.append(digits, end.ptr);
            continue;
        }
        // `*` widths and precisions are read from the arguments and written into the host format.
        std::string spec = "%";
        while (i < fmt.size() && std::strchr("-+ #0", fmt[i]) != nullptr) spec.push_back(fmt[i++]);
        int width = 0;
        int prec = -1;
        if (i < fmt.size() && fmt[i] == '*') {
            width = static_cast<std::int32_t>(next_u32());
            ++i;
            if (width < 0) spec.push_back('-');
            width = std::abs(std::max(width, -65536));
        } else {
            while (i < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[i]))) {
                width = std::min(width * 10 + (fmt[i++] - '0'), 65536);
            }
        }
        if (i < fmt.size() && fmt[i] == '.') {
            ++i;
            prec = 0;
            if (i < fmt.size() && fmt[i] == '*') {
                prec = static_cast<std::int32_t>(next_u32());
                ++i;
            } else {
                while (i < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[i]))) {
                    prec = std::min(prec * 10 + (fmt[i++] - '0'), 65536);
                }
            }
        }
        width = std::min(width, 65536);
        prec = std::min(prec, 65536);
        if (width > 0) spec += std::to_string(width);
        if (prec >= 0) spec += "." + std::to_string(prec);
        // Length modifiers
        bool is_ll = false;
        bool is_l = false;
        const auto has = [&](const char* m) { return fmt.compare(i, std::strlen(m), m) == 0; };
        if (has("ll")) { is_ll = true; i += 2U; }
        else if (has("I64")) { is_ll = true; i += 3U; }
        else if (has("I32")) { i += 3U; }
        else if (has("hh")) { spec += "hh"; i += 2U; }
        else if (has("h")) { spec += "h"; ++i; }
        else if (i < fmt.size() && std::strchr("lwzjtLI", fmt[i]) != nullptr) {
            is_l = fmt[i] == 'l' || fmt[i] == 'w';
            is_ll = fmt[i] == 'j';
            ++i;
        }
        if (i >= fmt.size()) break;
        const char conv = fmt[i++];
        auto emit_fmt = [&](const std::string& host_spec, auto val) {
            char small[64];
            const int n = std::snprintf(small, sizeof(small), host_spec.c_str(), val);
            if (n <= 0) return;
            if (static_cast<std::size_t>(n) < sizeof(small)) {
                out.append(small, static_cast<std::size_t>(n));
                return;
            }
            std::string buf(static_cast<std::size_t>(n) + 1U, '\0');
            (void)std::snprintf(buf.data(), buf.size(), host_spec.c_str(), val);
            out.append(buf, 0U, static_cast<std::size_t>(n));
        };

        switch (conv) {
            case 'd': case 'i':
                if (is_ll) emit_fmt(spec + "ll" + conv, static_cast<long long>(next_u64()));
                else emit_fmt(spec + conv, static_cast<int>(next_u32()));
                break;
            case 'u': case 'x': case 'X': case 'o':
                if (is_ll) emit_fmt(spec + "ll" + conv, static_cast<unsigned long long>(next_u64()));
                else emit_fmt(spec + conv, static_cast<unsigned int>(next_u32()));
                break;
            case 'p': {
                const std::uint32_t pv = next_u32();
                char buf[16];
                const int n = std::snprintf(buf, sizeof(buf), "%08X", pv);
                if (n > 0) out.append(buf, static_cast<std::size_t>(n));
                break;
            }
            case 'c':
                emit_fmt("%" + (width > 0 ? std::to_string(width) : std::string()) + "c", static_cast<int>(next_u32()));
                break;
            case 's': case 'S': {
                const GuestAddr p = next_u32();
                std::string str = "(null)";
                if (p != 0U && (is_l || conv == 'S')) {
                    str.clear();
                    for (std::uint32_t k = 0; k < 65536U && (prec < 0 || k < static_cast<std::uint32_t>(prec)); ++k) {
                        const std::uint16_t ch = arena.read<std::uint16_t>(p + k * 2U);
                        if (ch == 0U) break;
                        str.push_back(ch < 128U ? static_cast<char>(ch) : '?');
                    }
                } else if (p != 0U) {
                    // The precision also bounds how far an unterminated string may be read.
                    str = arena.read_cstr(p, prec >= 0 ? static_cast<std::size_t>(prec) : 65536U);
                }
                if (prec >= 0 && str.size() > static_cast<std::size_t>(prec)) str.resize(static_cast<std::size_t>(prec));
                const std::size_t pad = static_cast<std::size_t>(width) > str.size() ? static_cast<std::size_t>(width) - str.size() : 0U;
                const bool left = spec.find('-') != std::string::npos;
                if (!left) out.append(pad, ' ');
                out += str;
                if (left) out.append(pad, ' ');
                break;
            }
            case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
                emit_fmt(spec + conv, next_dbl());
                break;
            default:
                out += spec + conv;
                break;
        }
    }
    return out;
}

// Parses `text` with a guest `scanf`-family format string, storing through the 32-bit pointers in
// `va_list_ptr`. `secure` (`sscanf_s`) means %s, %c and %[ are followed by a buffer size.
inline std::int32_t scan_guest_scanf(GuestArena& arena, const std::string& text, const std::string& fmt,
                                     GuestAddr ap, bool secure) {
    auto next_u32 = [&]() {
        const std::uint32_t v = arena.read<std::uint32_t>(ap);
        ap += 4U;
        return v;
    };
    auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    std::size_t t = 0U;
    std::int32_t stored = 0;
    bool converted = false;
    for (std::size_t i = 0U; i < fmt.size();) {
        if (space(fmt[i])) {
            while (t < text.size() && space(text[t])) ++t;
            ++i;
            continue;
        }
        if (fmt[i] != '%' || (i + 1U < fmt.size() && fmt[i + 1U] == '%')) {
            if (fmt[i] == '%') {
                ++i;
                while (t < text.size() && space(text[t])) ++t;
            }
            if (t >= text.size()) return converted ? stored : -1;
            if (text[t] != fmt[i]) return stored;
            ++t;
            ++i;
            continue;
        }
        ++i;
        bool discard = false;
        if (i < fmt.size() && fmt[i] == '*') { discard = true; ++i; }
        std::size_t width = 0U;
        while (i < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[i]))) {
            width = std::min<std::size_t>(width * 10U + static_cast<std::size_t>(fmt[i++] - '0'), 65536U);
        }
        unsigned bytes = 4U;
        bool is_long = false;
        const auto has = [&](const char* m) { return fmt.compare(i, std::strlen(m), m) == 0; };
        if (has("hh")) { bytes = 1U; i += 2U; }
        else if (has("h")) { bytes = 2U; ++i; }
        else if (has("ll")) { bytes = 8U; is_long = true; i += 2U; }
        else if (has("I64")) { bytes = 8U; i += 3U; }
        else if (has("I32")) { i += 3U; }
        else if (has("l") || has("L")) { is_long = true; ++i; }
        else if (has("j")) { bytes = 8U; ++i; }
        else if (has("z") || has("t")) { ++i; }
        if (i >= fmt.size()) break;
        const char conv = fmt[i++];
        if (conv == 'n') {
            if (!discard) arena.write<std::uint32_t>(next_u32(), static_cast<std::uint32_t>(t));
            continue;
        }
        if (conv != 'c' && conv != '[') {
            while (t < text.size() && space(text[t])) ++t;
        }
        std::string set;
        bool negate = false;
        if (conv == '[') {
            if (i < fmt.size() && fmt[i] == '^') { negate = true; ++i; }
            const std::size_t first = i;
            while (i < fmt.size() && (fmt[i] != ']' || i == first)) {
                if (fmt[i] == '-' && i > first && i + 1U < fmt.size() && fmt[i + 1U] != ']') {
                    for (int ch = static_cast<unsigned char>(fmt[i - 1U]); ch <= static_cast<unsigned char>(fmt[i + 1U]); ++ch) {
                        set.push_back(static_cast<char>(ch));
                    }
                    i += 2U;
                } else {
                    set.push_back(fmt[i++]);
                }
            }
            if (i < fmt.size()) ++i;
        }
        if (t >= text.size()) return converted ? stored : -1;
        const std::size_t limit = width != 0U ? std::min(text.size(), t + width) : text.size();
        if (conv == 's' || conv == 'c' || conv == '[') {
            std::size_t e = t;
            if (conv == 'c') {
                const std::size_t want = width != 0U ? width : 1U;
                if (text.size() - t < want) return converted ? stored : -1;
                e = t + want;
            } else {
                while (e < limit && (conv == 's' ? !space(text[e]) : (set.find(text[e]) != std::string::npos) != negate)) ++e;
            }
            if (e == t) return stored;
            if (!discard) {
                const GuestAddr dst = next_u32();
                const std::size_t need = e - t + (conv == 'c' ? 0U : 1U);
                if (secure && next_u32() < need) return stored;
                if (void* p = arena.guest_ptr(dst)) std::memcpy(p, text.data() + t, e - t);
                if (conv != 'c') arena.write<char>(dst + static_cast<std::uint32_t>(e - t), '\0');
                ++stored;
            }
            converted = true;
            t = e;
            continue;
        }
        const std::string field = text.substr(t, limit - t);
        char* end = nullptr;
        if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o' || conv == 'p') {
            const int base = conv == 'i' ? 0 : (conv == 'x' || conv == 'X' || conv == 'p') ? 16 : conv == 'o' ? 8 : 10;
            const std::uint64_t v = (conv == 'd' || conv == 'i')
                                        ? static_cast<std::uint64_t>(std::strtoll(field.c_str(), &end, base))
                                        : static_cast<std::uint64_t>(std::strtoull(field.c_str(), &end, base));
            if (end == field.c_str()) return stored;
            if (!discard) {
                const GuestAddr dst = next_u32();
                if (bytes == 1U) arena.write<std::uint8_t>(dst, static_cast<std::uint8_t>(v));
                else if (bytes == 2U) arena.write<std::uint16_t>(dst, static_cast<std::uint16_t>(v));
                else if (bytes == 8U) arena.write<std::uint64_t>(dst, v);
                else arena.write<std::uint32_t>(dst, static_cast<std::uint32_t>(v));
                ++stored;
            }
        } else if (std::strchr("fFeEgGaA", conv) != nullptr) {
            const double v = std::strtod(field.c_str(), &end);
            if (end == field.c_str()) return stored;
            if (!discard) {
                if (is_long) arena.write<double>(next_u32(), v);
                else arena.write<float>(next_u32(), static_cast<float>(v));
                ++stored;
            }
        } else {
            return stored;
        }
        converted = true;
        t += static_cast<std::size_t>(end - field.c_str());
    }
    return stored;
}

class Ucrt32Shim {
public:
    Ucrt32Shim(Runtime& rt, GuestHeap& heap) : rt_(rt), arena_(rt.arena()), heap_(heap) {
        // Reserve guest static CRT storage: errno, commode, fmode, argc, argv, cmdline, iob[3], pctype[256], lconv.
        commode_va_ = heap_.alloc(4U, true);
        argc_va_ = heap_.alloc(4U, true);
        argv_va_ = heap_.alloc(4U, true);
        iob_va_ = heap_.alloc(3U * 32U, true);
        pctype_va_ = heap_.alloc(256U * 2U, true);
        lconv_va_ = heap_.alloc(128U, true);
        lc_locale_names_va_ = heap_.alloc(6U * 4U, true);  // wchar_t* [6] all null for "C" locale
        strerror_va_ = heap_.alloc(256U, true);
        cmdline_va_ = heap_.alloc_cstr("C:\\BattleBrothers\\win32\\BattleBrothers.exe");

        const GuestAddr argv_arr = heap_.alloc(8U, true);
        arena_.write<std::uint32_t>(argv_arr, cmdline_va_);
        arena_.write<std::uint32_t>(argc_va_, 1U);
        arena_.write<std::uint32_t>(argv_va_, argv_arr);

        // Populate standard C locale `_pctype` table (MSVC flags: 1=upper, 2=lower, 4=digit, 8=space, 16=punct, 32=cntrl, 64=blank, 128=hex).
        for (int ch = 0; ch < 256; ++ch) {
            std::uint16_t m = 0U;
            if (std::isupper(ch)) m |= 0x0001U;
            if (std::islower(ch)) m |= 0x0002U;
            if (std::isdigit(ch)) m |= 0x0004U;
            if (std::isspace(ch)) m |= 0x0008U;
            if (std::ispunct(ch)) m |= 0x0010U;
            if (std::iscntrl(ch)) m |= 0x0020U;
            if (ch == ' ' || ch == '\t') m |= 0x0040U;
            if (std::isxdigit(ch)) m |= 0x0080U;
            arena_.write<std::uint16_t>(pctype_va_ + static_cast<std::uint32_t>(ch) * 2U, m);
        }
        // Minimal C locale `lconv` (decimal_point = ".", thousands_sep = "", grouping = "").
        const GuestAddr dot = heap_.alloc_cstr(".");
        const GuestAddr empty = heap_.alloc_cstr("");
        arena_.write<std::uint32_t>(lconv_va_ + 0U, dot);
        for (std::uint32_t off = 4U; off < 40U; off += 4U) {
            arena_.write<std::uint32_t>(lconv_va_ + off, empty);
        }
    }

    ~Ucrt32Shim() {
        for (auto& [_, f] : files_) {
            if (f != nullptr && f != stdin && f != stdout && f != stderr) {
                (void)save_writes->close(f, false);
            }
        }
    }

    // Optional path translator (Win32 path -> host path) wired by Win32Shim.
    std::shared_ptr<obs::platform::SaveWrites> save_writes = std::make_shared<obs::platform::SaveWrites>();
    std::function<void()> files_changed;  // after a file was opened for writing: it may be new
    std::function<std::string(const std::string&)> map_path;
    // Optional callback invoked when guest calls `exit`/`_exit`/`abort`.
    // `callers`: only for an error, see `callers()`.
    std::function<void(int code, const std::string& callers)> on_exit;
    // Optional callback invoked when guest calls `_beginthreadex`.
    std::function<std::uint32_t(GuestAddr start_va, GuestAddr arg_va, std::uint32_t* tid_out)> on_spawn_thread;

    bool bind(std::uint32_t slot_va, const std::string& name) {
        auto reg = [&](Runtime::ImportShim fn) {
            rt_.register_import(slot_va, std::move(fn));
            return true;
        };

        // The stream table is shared by every guest thread; the stream itself has the C library's lock.
        auto reg_file = [&](Runtime::ImportShim fn) {
            return reg([this, fn = std::move(fn)](CpuState& s, GuestArena& a) {
                std::lock_guard<std::recursive_mutex> lock(files_mu_);
                fn(s, a);
            });
        };

        auto read_xmm0_f64 = [](const CpuState& s) -> double {
            double d = 0.0;
            std::memcpy(&d, s.xmm[0], 8U);
            return d;
        };
        auto read_xmm1_f64 = [](const CpuState& s) -> double {
            double d = 0.0;
            std::memcpy(&d, s.xmm[1], 8U);
            return d;
        };
        auto write_xmm0_f64 = [](CpuState& s, double d) {
            std::memcpy(s.xmm[0], &d, 8U);
        };
        auto read_arg_f64 = [&](const CpuState& s, std::uint32_t byte_off) -> double {
            double d = 0.0;
            const std::uint64_t raw = arena_.read<std::uint64_t>(s.gpr[4] + 4U + byte_off);
            std::memcpy(&d, &raw, 8U);
            return d;
        };

        // --- Heap ---
        if (name == "malloc" || name == "_malloc_base") {
            return reg([this](CpuState& s, GuestArena&) {
                s.gpr[0] = heap_.alloc(rt_.stack_arg32(s, 0U), false);
                rt_.return_from_import(s);
            });
        }
        if (name == "calloc" || name == "_calloc_base") {
            return reg([this](CpuState& s, GuestArena&) {
                const std::size_t n = rt_.stack_arg32(s, 0U);
                const std::size_t sz = rt_.stack_arg32(s, 1U);
                s.gpr[0] = heap_.alloc(n * sz, true);
                rt_.return_from_import(s);
            });
        }
        if (name == "realloc" || name == "_realloc_base") {
            return reg([this](CpuState& s, GuestArena&) {
                s.gpr[0] = heap_.realloc(rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U));
                rt_.return_from_import(s);
            });
        }
        if (name == "free" || name == "_free_base") {
            return reg([this](CpuState& s, GuestArena&) {
                heap_.free(rt_.stack_arg32(s, 0U));
                rt_.return_from_import(s);
            });
        }
        if (name == "_callnewh" || name == "_set_new_mode" || name == "_set_new_handler") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = 0U; rt_.return_from_import(s); });
        }

        // --- Startup & Runtime ---
        if (name == "_initterm") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr first = rt_.stack_arg32(s, 0U);
                const GuestAddr last = rt_.stack_arg32(s, 1U);
                for (GuestAddr p = first; p < last && s.unwind_esp == 0U; p += 4U) {
                    const GuestAddr fn = a.read<std::uint32_t>(p);
                    if (fn != 0U) (void)rt_.call_guest(s, fn, {});
                }
                rt_.return_from_import(s);
            });
        }
        if (name == "_initterm_e") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr first = rt_.stack_arg32(s, 0U);
                const GuestAddr last = rt_.stack_arg32(s, 1U);
                std::uint32_t rc = 0U;
                for (GuestAddr p = first; p < last && rc == 0U && s.unwind_esp == 0U; p += 4U) {
                    const GuestAddr fn = a.read<std::uint32_t>(p);
                    if (fn != 0U) rc = rt_.call_guest(s, fn, {});
                }
                s.gpr[0] = rc;
                rt_.return_from_import(s);
            });
        }
        if (name == "_initialize_onexit_table" || name == "_register_onexit_function" ||
            name == "_execute_onexit_table" || name == "_crt_atexit" ||
            name == "_register_thread_local_exe_atexit_callback" ||
            name == "_configure_narrow_argv" || name == "_initialize_narrow_environment" ||
            name == "_set_app_type" || name == "_set_fmode" || name == "_controlfp_s" ||
            name == "_configthreadlocale" || name == "__setusermatherr" ||
            name == "_seh_filter_exe" || name == "_seh_filter_dll" ||
            name == "_lock_file" || name == "_unlock_file" ||
            name == "_lock_locales" || name == "_unlock_locales" ||
            name == "set_terminate") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = 0U; rt_.return_from_import(s); });
        }
        if (name == "_errno") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = crt_thread().errno_va; rt_.return_from_import(s); });
        }
        if (name == "__p___argc") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = argc_va_; rt_.return_from_import(s); });
        }
        if (name == "__p___argv") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = argv_va_; rt_.return_from_import(s); });
        }
        if (name == "__p__commode") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = commode_va_; rt_.return_from_import(s); });
        }
        if (name == "_get_narrow_winmain_command_line") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = cmdline_va_; rt_.return_from_import(s); });
        }
        if (name == "__acrt_iob_func") {
            return reg([this](CpuState& s, GuestArena&) {
                const std::uint32_t idx = rt_.stack_arg32(s, 0U);
                s.gpr[0] = iob_va_ + (idx < 3U ? idx : 1U) * 32U;
                rt_.return_from_import(s);
            });
        }
        if (name == "exit" || name == "_exit" || name == "_cexit" || name == "_c_exit" ||
            name == "abort" || name == "terminate" || name == "_wassert" ||
            name == "_invalid_parameter_noinfo" || name == "_invalid_parameter_noinfo_noreturn") {
            return reg([this, name](CpuState& s, GuestArena&) {
                const int code = (name == "abort" || name == "terminate") ? 3 : static_cast<int>(rt_.stack_arg32(s, 0U));
                if (on_exit) on_exit(code, code != 0 ? callers(s) : std::string());
                rt_.return_from_import(s);
            });
        }
        if (name == "strerror") {
            return reg([this](CpuState& s, GuestArena&) {
                const char* msg = std::strerror(static_cast<int>(rt_.stack_arg32(s, 0U)));
                const std::string txt = msg != nullptr ? msg : "error";
                const std::size_t n = std::min<std::size_t>(txt.size(), 255U);
                std::memcpy(arena_.guest_ptr(strerror_va_), txt.c_str(), n);
                arena_.write<char>(strerror_va_ + static_cast<std::uint32_t>(n), '\0');
                s.gpr[0] = strerror_va_;
                rt_.return_from_import(s);
            });
        }

        // --- SSE2 precise libm (XMM0 / XMM1 -> XMM0) ---
        auto reg_sse1 = [&](double (*fn)(double)) {
            return reg([this, fn, read_xmm0_f64, write_xmm0_f64](CpuState& s, GuestArena&) {
                write_xmm0_f64(s, fn(read_xmm0_f64(s)));
                rt_.return_from_import(s);
            });
        };
        if (name == "_libm_sse2_sin_precise")   return reg_sse1(&std::sin);
        if (name == "_libm_sse2_cos_precise")   return reg_sse1(&std::cos);
        if (name == "_libm_sse2_tan_precise")   return reg_sse1(&std::tan);
        if (name == "_libm_sse2_asin_precise")  return reg_sse1(&std::asin);
        if (name == "_libm_sse2_acos_precise")  return reg_sse1(&std::acos);
        if (name == "_libm_sse2_atan_precise")  return reg_sse1(&std::atan);
        if (name == "_libm_sse2_exp_precise")   return reg_sse1(&std::exp);
        if (name == "_libm_sse2_log_precise")   return reg_sse1(&std::log);
        if (name == "_libm_sse2_log10_precise") return reg_sse1(&std::log10);
        if (name == "_libm_sse2_sqrt_precise")  return reg_sse1(&std::sqrt);
        if (name == "_libm_sse2_pow_precise") {
            return reg([this, read_xmm0_f64, read_xmm1_f64, write_xmm0_f64](CpuState& s, GuestArena&) {
                write_xmm0_f64(s, std::pow(read_xmm0_f64(s), read_xmm1_f64(s)));
                rt_.return_from_import(s);
            });
        }

        // --- x87 intrinsic math (_CI*) ---
        if (name == "_CIatan2") {
            return reg([this](CpuState& s, GuestArena&) {
                const double x = fpu_pop(s);
                const double y = fpu_pop(s);
                fpu_push(s, std::atan2(y, x));
                rt_.return_from_import(s);
            });
        }
        if (name == "_CIfmod") {
            return reg([this](CpuState& s, GuestArena&) {
                const double y = fpu_pop(s);
                const double x = fpu_pop(s);
                fpu_push(s, std::fmod(x, y));
                rt_.return_from_import(s);
            });
        }
        if (name == "_CIlog") {
            return reg([this](CpuState& s, GuestArena&) {
                const double x = fpu_pop(s);
                fpu_push(s, std::log(x));
                rt_.return_from_import(s);
            });
        }

        // --- Standard cdecl math (returns in x87 ST(0)) ---
        if (name == "ceil") {
            return reg([this, read_arg_f64](CpuState& s, GuestArena&) {
                fpu_push(s, std::ceil(read_arg_f64(s, 0U)));
                rt_.return_from_import(s);
            });
        }
        if (name == "floor") {
            return reg([this, read_arg_f64](CpuState& s, GuestArena&) {
                fpu_push(s, std::floor(read_arg_f64(s, 0U)));
                rt_.return_from_import(s);
            });
        }
        if (name == "ldexp") {
            return reg([this, read_arg_f64](CpuState& s, GuestArena&) {
                const double x = read_arg_f64(s, 0U);
                const int exp = static_cast<int>(rt_.stack_arg32(s, 2U));
                fpu_push(s, std::ldexp(x, exp));
                rt_.return_from_import(s);
            });
        }
        if (name == "frexp") {
            return reg([this, read_arg_f64](CpuState& s, GuestArena& a) {
                const double x = read_arg_f64(s, 0U);
                const GuestAddr exp_ptr = rt_.stack_arg32(s, 2U);
                int exp = 0;
                fpu_push(s, std::frexp(x, &exp));
                if (exp_ptr != 0U) a.write<std::int32_t>(exp_ptr, exp);
                rt_.return_from_import(s);
            });
        }
        if (name == "log2f") {
            return reg([this](CpuState& s, GuestArena&) {
                const std::uint32_t raw = rt_.stack_arg32(s, 0U);
                float f = 0.0f;
                std::memcpy(&f, &raw, 4U);
                fpu_push(s, static_cast<double>(std::log2(f)));
                rt_.return_from_import(s);
            });
        }
        if (name == "_except1") {
            return reg([this](CpuState& s, GuestArena&) { fpu_push(s, 0.0); rt_.return_from_import(s); });
        }

        // --- Stdio / Printf ---
        if (name == "__stdio_common_vsprintf" || name == "__stdio_common_vsprintf_s" ||
            name == "__stdio_common_vsnprintf_s") {
            const std::uint32_t fmt_idx = name == "__stdio_common_vsnprintf_s" ? 5U : 4U;
            return reg([this, fmt_idx](CpuState& s, GuestArena& a) {
                // (uint64 options, char* buf, size_t buf_cnt, [size_t max_cnt for vsnprintf_s], const char* fmt, locale, va_list)
                const GuestAddr buf = rt_.stack_arg32(s, 2U);
                const std::uint32_t buf_cnt = rt_.stack_arg32(s, 3U);
                const GuestAddr fmt_va = rt_.stack_arg32(s, fmt_idx);
                const GuestAddr ap = rt_.stack_arg32(s, fmt_idx + 2U);
                const std::string text = format_guest_printf(a, a.read_cstr(fmt_va), ap);
                if (buf != 0U && buf_cnt > 0U) {
                    const std::size_t n = std::min<std::size_t>(text.size(), buf_cnt - 1U);
                    std::memcpy(a.guest_ptr(buf), text.c_str(), n);
                    a.write<char>(buf + static_cast<std::uint32_t>(n), '\0');
                }
                s.gpr[0] = static_cast<std::uint32_t>(text.size());
                rt_.return_from_import(s);
            });
        }
        if (name == "__stdio_common_vfprintf") {
            return reg_file([this](CpuState& s, GuestArena& a) {
                const GuestAddr stream = rt_.stack_arg32(s, 2U);
                const GuestAddr fmt_va = rt_.stack_arg32(s, 3U);
                const GuestAddr ap = rt_.stack_arg32(s, 5U);
                const std::string text = format_guest_printf(a, a.read_cstr(fmt_va), ap);
                std::FILE* fp = resolve_file(stream);
                if (fp != nullptr) {
                    std::fwrite(text.data(), 1U, text.size(), fp);
                }
                s.gpr[0] = static_cast<std::uint32_t>(text.size());
                rt_.return_from_import(s);
            });
        }
        if (name == "__stdio_common_vsscanf") {
            return reg_file([this](CpuState& s, GuestArena& a) {
                // (uint64 options, const char* buf, size_t buf_cnt, const char* fmt, locale, va_list)
                const std::uint32_t count = rt_.stack_arg32(s, 3U);
                const std::string text = a.read_cstr(rt_.stack_arg32(s, 2U), count == 0xFFFFFFFFU ? 1U << 20U : count);
                s.gpr[0] = static_cast<std::uint32_t>(
                    scan_guest_scanf(a, text, a.read_cstr(rt_.stack_arg32(s, 4U)), rt_.stack_arg32(s, 6U),
                                     (rt_.stack_arg32(s, 0U) & 1U) != 0U));
                rt_.return_from_import(s);
            });
        }
        if (name == "fopen_s") {
            return reg_file([this](CpuState& s, GuestArena& a) {
                const GuestAddr out_fp = rt_.stack_arg32(s, 0U);
                const std::string path = translate_path(a.read_cstr(rt_.stack_arg32(s, 1U)));
                const std::string mode = a.read_cstr(rt_.stack_arg32(s, 2U));
                std::FILE* fp = save_writes->open(path, mode);
                if (files_changed && mode.find_first_of("wa+") != std::string::npos) files_changed();
                if (fp != nullptr) {
                    if (path.find("log.html") != std::string::npos) std::setvbuf(fp, nullptr, _IONBF, 0);
                    const GuestAddr handle = alloc_file(fp);
                    if (out_fp != 0U) a.write<std::uint32_t>(out_fp, handle);
                    s.gpr[0] = 0U;
                } else {
                    if (out_fp != 0U) a.write<std::uint32_t>(out_fp, 0U);
                    s.gpr[0] = ENOENT;
                }
                rt_.return_from_import(s);
            });
        }
        if (name == "_fsopen" || name == "_wfsopen") {
            return reg_file([this, name](CpuState& s, GuestArena& a) {
                const std::string path = translate_path(
                    name == "_wfsopen" ? read_utf16_as_ascii(rt_.stack_arg32(s, 0U))
                                       : a.read_cstr(rt_.stack_arg32(s, 0U)));
                const std::string mode = name == "_wfsopen"
                                             ? read_utf16_as_ascii(rt_.stack_arg32(s, 1U))
                                             : a.read_cstr(rt_.stack_arg32(s, 1U));
                std::FILE* fp = save_writes->open(path, mode);
                if (files_changed && mode.find_first_of("wa+") != std::string::npos) files_changed();
                if (fp != nullptr && path.find("log.html") != std::string::npos) {
                    std::setvbuf(fp, nullptr, _IONBF, 0);
                }
                s.gpr[0] = fp != nullptr ? alloc_file(fp) : 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "fclose") {
            return reg_file([this](CpuState& s, GuestArena&) {
                const GuestAddr h = rt_.stack_arg32(s, 0U);
                auto it = files_.find(h);
                bool stored = true;
                if (it != files_.end()) {
                    if (it->second != stdin && it->second != stdout && it->second != stderr) {
                        stored = save_writes->close(it->second);
                        if (files_changed) files_changed();
                    }
                    files_.erase(it);
                }
                s.gpr[0] = stored ? 0U : ~0U;  // EOF
                rt_.return_from_import(s);
            });
        }
        if (name == "fread") {
            return reg_file([this](CpuState& s, GuestArena& a) {
                const GuestAddr dst = rt_.stack_arg32(s, 0U);
                const std::size_t sz = rt_.stack_arg32(s, 1U);
                const std::size_t cnt = rt_.stack_arg32(s, 2U);
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 3U));
                s.gpr[0] = (fp != nullptr && dst != 0U)
                               ? static_cast<std::uint32_t>(std::fread(a.guest_ptr(dst), sz, cnt, fp))
                               : 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "fwrite") {
            return reg_file([this](CpuState& s, GuestArena& a) {
                const GuestAddr src = rt_.stack_arg32(s, 0U);
                const std::size_t sz = rt_.stack_arg32(s, 1U);
                const std::size_t cnt = rt_.stack_arg32(s, 2U);
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 3U));
                s.gpr[0] = (fp != nullptr && src != 0U)
                               ? static_cast<std::uint32_t>(std::fwrite(a.guest_ptr(src), sz, cnt, fp))
                               : 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "fseek" || name == "_fseeki64") {
            return reg_file([this, name](CpuState& s, GuestArena& a) {
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 0U));
                long off = 0;
                int origin = 0;
                if (name == "_fseeki64") {
                    off = static_cast<long>(a.read<std::int64_t>(s.gpr[4] + 8U));
                    origin = static_cast<int>(rt_.stack_arg32(s, 3U));
                } else {
                    off = static_cast<long>(static_cast<std::int32_t>(rt_.stack_arg32(s, 1U)));
                    origin = static_cast<int>(rt_.stack_arg32(s, 2U));
                }
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::fseek(fp, off, origin)) : ~0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "ftell") {
            return reg_file([this](CpuState& s, GuestArena&) {
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 0U));
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::ftell(fp)) : ~0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "fflush") {
            return reg_file([this](CpuState& s, GuestArena&) {
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 0U));
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::fflush(fp)) : 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "feof") {
            return reg_file([this](CpuState& s, GuestArena&) {
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 0U));
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::feof(fp)) : 1U;
                rt_.return_from_import(s);
            });
        }
        if (name == "ferror") {
            return reg_file([this](CpuState& s, GuestArena&) {
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 0U));
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::ferror(fp)) : 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "fgetc" || name == "fgetwc") {
            return reg_file([this](CpuState& s, GuestArena&) {
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 0U));
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::fgetc(fp)) : ~0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "fputc" || name == "fputwc") {
            return reg_file([this](CpuState& s, GuestArena&) {
                const int ch = static_cast<int>(rt_.stack_arg32(s, 0U));
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 1U));
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::fputc(ch, fp)) : ~0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "fputs") {
            return reg_file([this](CpuState& s, GuestArena& a) {
                const std::string txt = a.read_cstr(rt_.stack_arg32(s, 0U));
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 1U));
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::fputs(txt.c_str(), fp)) : ~0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "ungetc" || name == "ungetwc") {
            return reg_file([this](CpuState& s, GuestArena&) {
                const int ch = static_cast<int>(rt_.stack_arg32(s, 0U));
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 1U));
                s.gpr[0] = fp != nullptr ? static_cast<std::uint32_t>(std::ungetc(ch, fp)) : ~0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "fgetpos") {
            return reg_file([this](CpuState& s, GuestArena& a) {
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 0U));
                const GuestAddr out_pos = rt_.stack_arg32(s, 1U);
                if (fp != nullptr && out_pos != 0U) {
                    a.write<std::int64_t>(out_pos, static_cast<std::int64_t>(std::ftell(fp)));
                    s.gpr[0] = 0U;
                } else {
                    s.gpr[0] = 1U;
                }
                rt_.return_from_import(s);
            });
        }
        if (name == "fsetpos") {
            return reg_file([this](CpuState& s, GuestArena& a) {
                std::FILE* fp = resolve_file(rt_.stack_arg32(s, 0U));
                const GuestAddr pos_ptr = rt_.stack_arg32(s, 1U);
                if (fp != nullptr && pos_ptr != 0U) {
                    s.gpr[0] = static_cast<std::uint32_t>(
                        std::fseek(fp, static_cast<long>(a.read<std::int64_t>(pos_ptr)), SEEK_SET));
                } else {
                    s.gpr[0] = 1U;
                }
                rt_.return_from_import(s);
            });
        }
        if (name == "setvbuf" || name == "_get_stream_buffer_pointers") {
            return reg_file([this](CpuState& s, GuestArena&) { s.gpr[0] = 0U; rt_.return_from_import(s); });
        }

        // --- Strings & Convert ---
        if (name == "strcpy_s") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr dst = rt_.stack_arg32(s, 0U);
                const std::uint32_t cap = rt_.stack_arg32(s, 1U);
                const std::string src = a.read_cstr(rt_.stack_arg32(s, 2U));
                if (dst != 0U && cap > 0U) {
                    const std::size_t n = std::min<std::size_t>(src.size(), cap - 1U);
                    std::memcpy(a.guest_ptr(dst), src.c_str(), n);
                    a.write<char>(dst + static_cast<std::uint32_t>(n), '\0');
                }
                s.gpr[0] = 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "strcat_s") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr dst = rt_.stack_arg32(s, 0U);
                const std::uint32_t cap = rt_.stack_arg32(s, 1U);
                const std::string cur = a.read_cstr(dst);
                const std::string add = a.read_cstr(rt_.stack_arg32(s, 2U));
                const std::string full = cur + add;
                if (dst != 0U && cap > 0U) {
                    const std::size_t n = std::min<std::size_t>(full.size(), cap - 1U);
                    std::memcpy(a.guest_ptr(dst), full.c_str(), n);
                    a.write<char>(dst + static_cast<std::uint32_t>(n), '\0');
                }
                s.gpr[0] = 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "strncpy") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr dst = rt_.stack_arg32(s, 0U);
                const GuestAddr src = rt_.stack_arg32(s, 1U);
                const std::size_t n = rt_.stack_arg32(s, 2U);
                if (dst != 0U && src != 0U) {
                    std::strncpy(a.guest_ptr<char>(dst), a.guest_ptr<const char>(src), n);
                }
                s.gpr[0] = dst;
                rt_.return_from_import(s);
            });
        }
        if (name == "strncmp") {
            return reg([this](CpuState& s, GuestArena& a) {
                const auto* p1 = a.guest_ptr<const char>(rt_.stack_arg32(s, 0U));
                const auto* p2 = a.guest_ptr<const char>(rt_.stack_arg32(s, 1U));
                const std::size_t n = rt_.stack_arg32(s, 2U);
                s.gpr[0] = (p1 && p2) ? static_cast<std::uint32_t>(std::strncmp(p1, p2, n)) : 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "strcspn") {
            return reg([this](CpuState& s, GuestArena& a) {
                const auto* p1 = a.guest_ptr<const char>(rt_.stack_arg32(s, 0U));
                const auto* p2 = a.guest_ptr<const char>(rt_.stack_arg32(s, 1U));
                s.gpr[0] = (p1 && p2) ? static_cast<std::uint32_t>(std::strcspn(p1, p2)) : 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "_strdup") {
            return reg([this](CpuState& s, GuestArena& a) {
                s.gpr[0] = heap_.alloc_cstr(a.read_cstr(rt_.stack_arg32(s, 0U)));
                rt_.return_from_import(s);
            });
        }
        if (name == "_wcsdup" || name == "wcscpy_s" || name == "wcsnlen" || name == "__strncnt") {
            return reg([this, name](CpuState& s, GuestArena& a) {
                if (name == "__strncnt") {
                    const auto* p = a.guest_ptr<const char>(rt_.stack_arg32(s, 0U));
                    const std::size_t maxn = rt_.stack_arg32(s, 1U);
                    std::size_t n = 0;
                    while (p && n < maxn && p[n] != '\0') ++n;
                    s.gpr[0] = static_cast<std::uint32_t>(n);
                } else if (name == "wcsnlen") {
                    const GuestAddr p = rt_.stack_arg32(s, 0U);
                    const std::size_t maxn = rt_.stack_arg32(s, 1U);
                    std::size_t n = 0;
                    while (p != 0U && n < maxn && a.read<std::uint16_t>(p + static_cast<std::uint32_t>(n) * 2U) != 0U) ++n;
                    s.gpr[0] = static_cast<std::uint32_t>(n);
                } else if (name == "wcscpy_s") {
                    const GuestAddr dst = rt_.stack_arg32(s, 0U);
                    const std::uint32_t cap = rt_.stack_arg32(s, 1U);
                    const GuestAddr src = rt_.stack_arg32(s, 2U);
                    std::uint32_t i = 0;
                    while (dst != 0U && src != 0U && i + 1U < cap) {
                        const std::uint16_t ch = a.read<std::uint16_t>(src + i * 2U);
                        a.write<std::uint16_t>(dst + i * 2U, ch);
                        if (ch == 0U) break;
                        ++i;
                    }
                    if (dst != 0U && cap > 0U && i + 1U == cap) a.write<std::uint16_t>(dst + i * 2U, 0U);
                    s.gpr[0] = 0U;
                } else {
                    const GuestAddr src = rt_.stack_arg32(s, 0U);
                    std::u16string ws;
                    for (std::uint32_t i = 0; src != 0U && i < 65536U; ++i) {
                        const std::uint16_t ch = a.read<std::uint16_t>(src + i * 2U);
                        if (ch == 0U) break;
                        ws.push_back(static_cast<char16_t>(ch));
                    }
                    s.gpr[0] = heap_.alloc_wstr(ws);
                }
                rt_.return_from_import(s);
            });
        }
        if (name == "strtok") {
            return reg([this](CpuState& s, GuestArena& a) {
                GuestAddr& cursor = crt_thread().strtok_cursor;
                GuestAddr p = rt_.stack_arg32(s, 0U);
                const std::string delims = a.read_cstr(rt_.stack_arg32(s, 1U));
                if (p == 0U) p = cursor;
                if (p == 0U) { s.gpr[0] = 0U; rt_.return_from_import(s); return; }
                while (true) {
                    const char ch = a.read<char>(p);
                    if (ch == '\0') { cursor = 0U; s.gpr[0] = 0U; rt_.return_from_import(s); return; }
                    if (delims.find(ch) == std::string::npos) break;
                    ++p;
                }
                const GuestAddr start = p;
                while (true) {
                    const char ch = a.read<char>(p);
                    if (ch == '\0') { cursor = 0U; break; }
                    if (delims.find(ch) != std::string::npos) {
                        a.write<char>(p, '\0');
                        cursor = p + 1U;
                        break;
                    }
                    ++p;
                }
                s.gpr[0] = start;
                rt_.return_from_import(s);
            });
        }
        if (name == "atoi" || name == "atol") {
            return reg([this](CpuState& s, GuestArena& a) {
                s.gpr[0] = to_long32(a.read_cstr(rt_.stack_arg32(s, 0U)).c_str(), nullptr, 10);
                rt_.return_from_import(s);
            });
        }
        if (name == "strtol" || name == "strtoul") {
            return reg([this, name](CpuState& s, GuestArena& a) {
                const GuestAddr str_va = rt_.stack_arg32(s, 0U);
                const GuestAddr end_ptr = rt_.stack_arg32(s, 1U);
                const int base = static_cast<int>(rt_.stack_arg32(s, 2U));
                const char* p = a.guest_ptr<const char>(str_va);
                char* end = nullptr;
                if (name == "strtol") {
                    s.gpr[0] = p ? to_long32(p, &end, base) : 0U;
                } else {
                    s.gpr[0] = p ? to_ulong32(p, &end, base) : 0U;
                }
                if (end_ptr != 0U && p != nullptr && end != nullptr) {
                    a.write<std::uint32_t>(end_ptr, str_va + static_cast<std::uint32_t>(end - p));
                }
                rt_.return_from_import(s);
            });
        }
        if (name == "strtod") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr str_va = rt_.stack_arg32(s, 0U);
                const GuestAddr end_ptr = rt_.stack_arg32(s, 1U);
                const char* p = a.guest_ptr<const char>(str_va);
                char* end = nullptr;
                const double val = p ? std::strtod(p, &end) : 0.0;
                if (end_ptr != 0U && p != nullptr && end != nullptr) {
                    a.write<std::uint32_t>(end_ptr, str_va + static_cast<std::uint32_t>(end - p));
                }
                fpu_push(s, val);
                rt_.return_from_import(s);
            });
        }

        // --- Ctype / Locale ---
        auto reg_ctype = [&](int (*fn)(int)) {
            return reg([this, fn](CpuState& s, GuestArena&) {
                s.gpr[0] = static_cast<std::uint32_t>(fn(static_cast<unsigned char>(rt_.stack_arg32(s, 0U))));
                rt_.return_from_import(s);
            });
        };
        if (name == "isalnum")  return reg_ctype(&std::isalnum);
        if (name == "isalpha")  return reg_ctype(&std::isalpha);
        if (name == "iscntrl")  return reg_ctype(&std::iscntrl);
        if (name == "isdigit")  return reg_ctype(&std::isdigit);
        if (name == "islower")  return reg_ctype(&std::islower);
        if (name == "isprint")  return reg_ctype(&std::isprint);
        if (name == "ispunct")  return reg_ctype(&std::ispunct);
        if (name == "isspace")  return reg_ctype(&std::isspace);
        if (name == "isupper")  return reg_ctype(&std::isupper);
        if (name == "isxdigit") return reg_ctype(&std::isxdigit);
        if (name == "tolower")  return reg_ctype(&std::tolower);
        if (name == "toupper")  return reg_ctype(&std::toupper);
        if (name == "__pctype_func") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = pctype_va_; rt_.return_from_import(s); });
        }
        if (name == "localeconv") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = lconv_va_; rt_.return_from_import(s); });
        }
        if (name == "___mb_cur_max_func") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = 1U; rt_.return_from_import(s); });
        }
        if (name == "___lc_locale_name_func") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = lc_locale_names_va_; rt_.return_from_import(s); });
        }
        if (name == "___lc_codepage_func" || name == "___lc_collate_cp_func" ||
            name == "_ismbblead" || name == "iswctype") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = 0U; rt_.return_from_import(s); });
        }
        if (name == "btowc") {
            return reg([this](CpuState& s, GuestArena&) {
                const int c = static_cast<int>(rt_.stack_arg32(s, 0U));
                s.gpr[0] = (c >= 0 && c < 128) ? static_cast<std::uint32_t>(c) : 0xFFFFU;
                rt_.return_from_import(s);
            });
        }
        if (name == "setlocale") {
            return reg([this](CpuState& s, GuestArena&) {
                s.gpr[0] = heap_.alloc_cstr("C");
                rt_.return_from_import(s);
            });
        }

        // --- Utility / Random / Time / Env ---
        if (name == "abs") {
            return reg([this](CpuState& s, GuestArena&) {
                s.gpr[0] = static_cast<std::uint32_t>(std::abs(static_cast<std::int32_t>(rt_.stack_arg32(s, 0U))));
                rt_.return_from_import(s);
            });
        }
        if (name == "srand") {
            return reg([this](CpuState& s, GuestArena&) {
                crt_thread().rand_state = rt_.stack_arg32(s, 0U);
                rt_.return_from_import(s);
            });
        }
        if (name == "rand") {
            return reg([this](CpuState& s, GuestArena&) {
                std::uint32_t& state = crt_thread().rand_state;
                state = state * 214013U + 2531011U;
                s.gpr[0] = (state >> 16U) & 0x7FFFU;
                rt_.return_from_import(s);
            });
        }
        if (name == "rand_s") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr out = rt_.stack_arg32(s, 0U);
                std::lock_guard<std::mutex> lock(crt_mu_);
                if (out != 0U) a.write<std::uint32_t>(out, rng_());
                s.gpr[0] = 0U;
                rt_.return_from_import(s);
            });
        }
        if (name == "bsearch") {
            return reg([this](CpuState& s, GuestArena&) {
                const GuestAddr key = rt_.stack_arg32(s, 0U);
                const GuestAddr base = rt_.stack_arg32(s, 1U);
                const std::uint32_t num = rt_.stack_arg32(s, 2U);
                const std::uint32_t size = rt_.stack_arg32(s, 3U);
                const GuestAddr cmp = rt_.stack_arg32(s, 4U);
                std::uint32_t lo = 0U, hi = num;
                GuestAddr found = 0U;
                while (lo < hi) {
                    const std::uint32_t mid = lo + (hi - lo) / 2U;
                    const GuestAddr elem = base + mid * size;
                    const std::int32_t c = static_cast<std::int32_t>(rt_.call_guest(s, cmp, {key, elem}));
                    if (s.unwind_esp != 0U) break;
                    if (c == 0) { found = elem; break; }
                    if (c < 0) hi = mid; else lo = mid + 1U;
                }
                s.gpr[0] = found;
                rt_.return_from_import(s);
            });
        }
        if (name == "getenv") {
            return reg([this](CpuState& s, GuestArena&) { s.gpr[0] = 0U; rt_.return_from_import(s); });
        }
        if (name == "_time64") {
            return reg([this](CpuState& s, GuestArena& a) {
                const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
                const GuestAddr out = rt_.stack_arg32(s, 0U);
                if (out != 0U) a.write<std::int64_t>(out, now);
                s.gpr[0] = static_cast<std::uint32_t>(now & 0xFFFFFFFFULL);
                s.gpr[2] = static_cast<std::uint32_t>((static_cast<std::uint64_t>(now) >> 32U) & 0xFFFFFFFFULL);
                rt_.return_from_import(s);
            });
        }
        if (name == "_localtime64") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr tptr = rt_.stack_arg32(s, 0U);
                const std::time_t tv = tptr != 0U ? static_cast<std::time_t>(a.read<std::int64_t>(tptr)) : std::time(nullptr);
                std::tm tm_out{};
#if defined(_WIN32)
                localtime_s(&tm_out, &tv);
#else
                localtime_r(&tv, &tm_out);
#endif
                const std::int32_t fields[9] = {tm_out.tm_sec, tm_out.tm_min, tm_out.tm_hour, tm_out.tm_mday,
                                                tm_out.tm_mon, tm_out.tm_year, tm_out.tm_wday, tm_out.tm_yday,
                                                tm_out.tm_isdst};
                const GuestAddr result = crt_thread().localtime_va;
                for (std::uint32_t i = 0; i < 9U; ++i) a.write<std::int32_t>(result + i * 4U, fields[i]);
                s.gpr[0] = result;
                rt_.return_from_import(s);
            });
        }
        if (name == "_mktime64") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr p = rt_.stack_arg32(s, 0U);
                std::tm t{};
                if (p != 0U) {
                    t.tm_sec = a.read<std::int32_t>(p + 0); t.tm_min = a.read<std::int32_t>(p + 4);
                    t.tm_hour = a.read<std::int32_t>(p + 8); t.tm_mday = a.read<std::int32_t>(p + 12);
                    t.tm_mon = a.read<std::int32_t>(p + 16); t.tm_year = a.read<std::int32_t>(p + 20);
                    t.tm_isdst = a.read<std::int32_t>(p + 32);
                }
                const std::int64_t res = static_cast<std::int64_t>(std::mktime(&t));
                s.gpr[0] = static_cast<std::uint32_t>(res & 0xFFFFFFFFULL);
                s.gpr[2] = static_cast<std::uint32_t>((static_cast<std::uint64_t>(res) >> 32U) & 0xFFFFFFFFULL);
                rt_.return_from_import(s);
            });
        }
        if (name == "_beginthreadex") {
            return reg([this](CpuState& s, GuestArena&) {
                const GuestAddr start_va = rt_.stack_arg32(s, 2U);
                const GuestAddr arg_va = rt_.stack_arg32(s, 3U);
                const GuestAddr tid_ptr = rt_.stack_arg32(s, 5U);
                std::uint32_t tid = 0U;
                std::uint32_t handle = 0U;
                if (on_spawn_thread && start_va != 0U) {
                    handle = on_spawn_thread(start_va, arg_va, &tid);
                }
                if (tid_ptr != 0U) arena_.write<std::uint32_t>(tid_ptr, tid);
                s.gpr[0] = handle;
                rt_.return_from_import(s);
            });
        }
        if (name == "strftime") {
            return reg([this](CpuState& s, GuestArena& a) {
                const GuestAddr dst = rt_.stack_arg32(s, 0U);
                const std::size_t cap = rt_.stack_arg32(s, 1U);
                const std::string fmt = a.read_cstr(rt_.stack_arg32(s, 2U));
                const GuestAddr tm_va = rt_.stack_arg32(s, 3U);
                std::tm t{};
                if (tm_va != 0U) {
                    t.tm_sec = a.read<std::int32_t>(tm_va + 0U);
                    t.tm_min = a.read<std::int32_t>(tm_va + 4U);
                    t.tm_hour = a.read<std::int32_t>(tm_va + 8U);
                    t.tm_mday = a.read<std::int32_t>(tm_va + 12U);
                    t.tm_mon = a.read<std::int32_t>(tm_va + 16U);
                    t.tm_year = a.read<std::int32_t>(tm_va + 20U);
                    t.tm_wday = a.read<std::int32_t>(tm_va + 24U);
                    t.tm_yday = a.read<std::int32_t>(tm_va + 28U);
                    t.tm_isdst = a.read<std::int32_t>(tm_va + 32U);
                }
                std::size_t n = 0U;
                if (dst != 0U && cap > 0U) {
                    n = std::strftime(a.guest_ptr<char>(dst), cap, fmt.c_str(), &t);
                }
                s.gpr[0] = static_cast<std::uint32_t>(n);
                rt_.return_from_import(s);
            });
        }
        if (name == "_Strftime" || name == "_Wcsftime" ||
            name == "_Getdays" || name == "_Getmonths" || name == "_Gettnames" ||
            name == "_W_Getdays" || name == "_W_Getmonths" || name == "_W_Gettnames" ||
            name == "_endthreadex" ||
            name == "_wchdir" || name == "_wgetcwd" || name == "_wremove" ||
            name == "_wrename" || name == "_wrmdir") {
            return reg([this](CpuState& s, GuestArena&) {
                s.gpr[0] = 0U;
                rt_.return_from_import(s);
            });
        }

        return false;
    }

private:
    std::string translate_path(const std::string& p) const {
        return map_path ? map_path(p) : p;
    }

    std::string read_utf16_as_ascii(GuestAddr va) const {
        std::string out;
        for (std::uint32_t i = 0; va != 0U && i < 4096U; ++i) {
            const std::uint16_t ch = arena_.read<std::uint16_t>(va + i * 2U);
            if (ch == 0U) break;
            out.push_back(ch < 128U ? static_cast<char>(ch) : '?');
        }
        return out;
    }

    GuestAddr alloc_file(std::FILE* fp) {
        const GuestAddr h = heap_.alloc(32U, true);
        files_[h] = fp;
        return h;
    }

    std::FILE* resolve_file(GuestAddr h) const {
        if (h == iob_va_) return stdin;
        if (h == iob_va_ + 32U) return stdout;
        if (h == iob_va_ + 64U) return stderr;
        auto it = files_.find(h);
        return it != files_.end() ? it->second : nullptr;
    }

    Runtime& rt_;
    GuestArena& arena_;
    GuestHeap& heap_;
    std::recursive_mutex files_mu_;
    GuestAddr commode_va_ = 0U;
    GuestAddr argc_va_ = 0U;
    GuestAddr argv_va_ = 0U;
    GuestAddr cmdline_va_ = 0U;
    GuestAddr iob_va_ = 0U;
    GuestAddr pctype_va_ = 0U;
    GuestAddr lconv_va_ = 0U;
    GuestAddr lc_locale_names_va_ = 0U;
    GuestAddr strerror_va_ = 0U;
    std::mt19937 rng_{std::random_device{}()};

    // Where the game called from, innermost first, for bug reports: the words on the stack that follow a call.
    [[nodiscard]] std::string callers(const CpuState& s) const {
        std::string out;
        int found = 0;
        for (std::uint32_t i = 0U; i < 2048U && found < 24; ++i) {
            const GuestAddr at = s.gpr[4] + i * 4U;
            if ((i == 0U || (at & 0xFFFU) == 0U) && !arena_.is_committed(at, 4U)) break;
            const auto v = arena_.read<std::uint32_t>(at);
            if (v < 0x00401000U || v >= 0x70000000U || rt_.find(v) != nullptr || !arena_.is_committed(v - 6U, 6U)) continue;
            const auto byte = [&](std::uint32_t back) { return arena_.read<std::uint8_t>(v - back); };
            const auto calls = [&](std::uint32_t back) { return byte(back) == 0xFFU && ((byte(back - 1U) >> 3U) & 7U) == 2U; };
            if (byte(5U) != 0xE8U && !calls(6U) && !calls(3U) && !calls(2U)) continue;
            char text[16];
            std::snprintf(text, sizeof(text), "%s%x", found == 0 ? "" : " ", v);
            out += text;
            ++found;
        }
        return out;
    }

    // What Windows keeps for each thread.
    struct CrtThread {
        std::uint32_t rand_state = 1U;
        GuestAddr strtok_cursor = 0U;
        GuestAddr errno_va = 0U;
        GuestAddr localtime_va = 0U;
    };
    std::mutex crt_mu_;
    std::unordered_map<std::thread::id, CrtThread> crt_threads_;

    CrtThread& crt_thread() {
        std::lock_guard<std::mutex> lock(crt_mu_);
        CrtThread& t = crt_threads_[std::this_thread::get_id()];  // stays where it is
        if (t.errno_va == 0U) {
            t.errno_va = heap_.alloc(4U, true);
            t.localtime_va = heap_.alloc(64U, true);
        }
        return t;
    }

    // `long` has 32 bits on Windows: larger numbers stop at its ends.
    std::uint32_t to_long32(const char* text, char** end, int base) {
        const long long v = std::strtoll(text, end, base);
        const long long fits = std::clamp<long long>(v, INT32_MIN, INT32_MAX);
        if (fits != v) arena_.write<std::int32_t>(crt_thread().errno_va, 34);  // ERANGE
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(fits));
    }

    std::uint32_t to_ulong32(const char* text, char** end, int base) {
        const unsigned long long v = std::strtoull(text, end, base);
        // "-5" is 2^64 - 5 here, and 2^32 - 5 there.
        if (v <= UINT32_MAX || 0ULL - v <= UINT32_MAX) return static_cast<std::uint32_t>(v);
        arena_.write<std::int32_t>(crt_thread().errno_va, 34);
        return UINT32_MAX;
    }
    std::unordered_map<GuestAddr, std::FILE*> files_;
};

}  // namespace obs::recomp::shim
