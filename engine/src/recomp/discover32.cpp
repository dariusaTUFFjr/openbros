// PE32 (32-bit x86) function & CFG discovery implementation using Zydis 4.1.0.

#include "discover32.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <vector>

namespace obs::recomp {

bool ImageView32::read32(std::uint32_t va, std::uint32_t& out) const noexcept {
    if (!readable(va, 4U)) return false;
    std::memcpy(&out, ptr(va), 4U);
    return true;
}

bool ImageView32::read8(std::uint32_t va, std::uint8_t& out) const noexcept {
    if (!readable(va, 1U)) return false;
    out = *ptr(va);
    return true;
}

Discoverer32::Discoverer32(const ImageView32& view) : view_(view) {
    ZydisDecoderInit(&decoder_, ZYDIS_MACHINE_MODE_LONG_COMPAT_32, ZYDIS_STACK_WIDTH_32);
}

bool Discoverer32::decode(std::uint32_t va, DInsn32& out) const {
    if (!view_.in_text(va) || !view_.readable(va, 1U)) {
        return false;
    }
    std::size_t avail = 15U;
    while (avail > 0U && !view_.readable(va, avail)) {
        --avail;
    }
    out.va = va;
    return ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder_, view_.ptr(va), avail, &out.ins, out.ops));
}

std::string format_insn32(const DInsn32& d) {
    ZydisFormatter fmt{};
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
    char buf[128] = {};
    if (ZYAN_SUCCESS(ZydisFormatterFormatInstruction(&fmt, &d.ins, d.ops, d.ins.operand_count_visible,
                                                     buf, sizeof(buf), d.va, nullptr))) {
        return buf;
    }
    return ZydisMnemonicGetString(d.ins.mnemonic);
}

bool insn32_is_trap(const DInsn32& d) {
    switch (d.ins.mnemonic) {
        case ZYDIS_MNEMONIC_INT3:
        case ZYDIS_MNEMONIC_INT:
        case ZYDIS_MNEMONIC_UD0:
        case ZYDIS_MNEMONIC_UD1:
        case ZYDIS_MNEMONIC_UD2:
        case ZYDIS_MNEMONIC_HLT:
            return true;
        default:
            return false;
    }
}

const char* insn32_gated_ext(const DInsn32& d) {
    if (d.ins.encoding == ZYDIS_INSTRUCTION_ENCODING_VEX ||
        d.ins.encoding == ZYDIS_INSTRUCTION_ENCODING_EVEX ||
        d.ins.encoding == ZYDIS_INSTRUCTION_ENCODING_XOP ||
        d.ins.encoding == ZYDIS_INSTRUCTION_ENCODING_3DNOW) {
        return "VEX/EVEX/XOP";
    }
    if (d.ins.meta.isa_set == ZYDIS_ISA_SET_SSE42 || d.ins.meta.isa_set == ZYDIS_ISA_SET_SSE4A) {
        return "SSE4.2/4a";
    }
    if (d.ins.mnemonic == ZYDIS_MNEMONIC_XGETBV) {
        return "XSAVE";
    }
    return nullptr;
}

namespace {

std::uint32_t branch_target32(const DInsn32& d) {
    ZyanU64 t = 0;
    if (d.ins.operand_count_visible > 0 &&
        d.ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
        ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.ins, &d.ops[0], d.va, &t))) {
        return static_cast<std::uint32_t>(t);
    }
    return 0U;
}

// Finds an upper bound N for `index_reg` in the basic block preceding `jmp`
// (`cmp idx, N; ja default` -> count = N + 1, or `cmp idx, N; jae default` -> count = N).
std::uint32_t find_switch_bound(const DFunction32& fn, const DInsn32& jmp, ZydisRegister idx_reg) {
    auto it = fn.insns.find(jmp.va);
    const ZydisRegister idx32 =
        ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_COMPAT_32, idx_reg);
    std::uint32_t walked = 0;
    ZydisMnemonic last_jcc = ZYDIS_MNEMONIC_INVALID;
    while (it != fn.insns.begin() && walked < 24U) {
        --it;
        ++walked;
        const DInsn32& p = it->second;
        if (p.ins.meta.category == ZYDIS_CATEGORY_COND_BR) {
            last_jcc = p.ins.mnemonic;
            continue;
        }
        if (p.ins.mnemonic == ZYDIS_MNEMONIC_CMP &&
            p.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
            ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_COMPAT_32, p.ops[0].reg.value) == idx32 &&
            p.ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            const std::uint64_t imm = p.ops[1].imm.value.u;
            if (imm < 4096U) {
                if (last_jcc == ZYDIS_MNEMONIC_JNBE || last_jcc == ZYDIS_MNEMONIC_JBE) {
                    return static_cast<std::uint32_t>(imm + 1U);
                }
                if (last_jcc == ZYDIS_MNEMONIC_JNB || last_jcc == ZYDIS_MNEMONIC_JB) {
                    return static_cast<std::uint32_t>(imm);
                }
            }
        }
        if (p.ins.mnemonic == ZYDIS_MNEMONIC_AND &&
            p.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
            ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_COMPAT_32, p.ops[0].reg.value) == idx32 &&
            p.ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
            const std::uint64_t mask = p.ops[1].imm.value.u;
            if (mask > 0U && mask < 1024U && ((mask + 1U) & mask) == 0U) {
                return static_cast<std::uint32_t>(mask + 1U);
            }
        }
    }
    return 0U;
}

}  // namespace

// Resolves 32-bit MSVC/Clang switch jump tables:
//   Pattern A: `jmp dword ptr [table_va + idx*4]`
//   Pattern B: `mov reg, dword ptr [table_va + idx*4]; jmp reg`
bool Discoverer32::resolve_jump_table(const DFunction32& fn, const DInsn32& jmp,
                                      JumpTable32& out) const {
    std::uint32_t table_va = 0U;
    ZydisRegister idx_reg = ZYDIS_REGISTER_NONE;

    if (jmp.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && jmp.ops[0].mem.scale == 4 &&
        jmp.ops[0].mem.index != ZYDIS_REGISTER_NONE && jmp.ops[0].mem.base == ZYDIS_REGISTER_NONE &&
        jmp.ops[0].mem.disp.has_displacement) {
        table_va = static_cast<std::uint32_t>(jmp.ops[0].mem.disp.value);
        idx_reg = jmp.ops[0].mem.index;
    } else if (jmp.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
        const ZydisRegister target_reg = jmp.ops[0].reg.value;
        auto it = fn.insns.find(jmp.va);
        for (int k = 0; k < 6 && it != fn.insns.begin(); ++k) {
            --it;
            const DInsn32& p = it->second;
            if (p.ins.mnemonic == ZYDIS_MNEMONIC_MOV &&
                p.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER &&
                p.ops[0].reg.value == target_reg &&
                p.ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                p.ops[1].mem.scale == 4 && p.ops[1].mem.index != ZYDIS_REGISTER_NONE &&
                p.ops[1].mem.base == ZYDIS_REGISTER_NONE && p.ops[1].mem.disp.has_displacement) {
                table_va = static_cast<std::uint32_t>(p.ops[1].mem.disp.value);
                idx_reg = p.ops[1].mem.index;
                break;
            }
        }
    }

    if (table_va == 0U || idx_reg == ZYDIS_REGISTER_NONE || !view_.readable(table_va, 4U)) {
        return false;
    }

    std::uint32_t bound = find_switch_bound(fn, jmp, idx_reg);
    // Fallback when bound lives in a predecessor block: read contiguous entries landing near `jmp.va`.
    const std::uint32_t max_entries = bound != 0U ? std::min<std::uint32_t>(bound, 2048U) : 256U;

    std::vector<std::uint32_t> targets;
    for (std::uint32_t i = 0; i < max_entries; ++i) {
        std::uint32_t t = 0U;
        if (!view_.read32(table_va + i * 4U, t)) break;
        if (!view_.in_text(t)) break;
        if (bound == 0U) {
            // Without an explicit compare bound, require targets within +-64 KiB of the switch jmp.
            const std::int64_t dist =
                static_cast<std::int64_t>(t) - static_cast<std::int64_t>(jmp.va);
            if (dist < -65536 || dist > 65536) break;
        }
        targets.push_back(t);
    }

    if (targets.size() < 2U) {
        return false;
    }

    out.jmp_va = jmp.va;
    out.table_va = table_va;
    out.targets = std::move(targets);
    return true;
}

DFunction32 Discoverer32::discover(std::uint32_t entry,
                                   const std::set<std::uint32_t>& known_entries) const {
    DFunction32 fn;
    fn.entry = entry;
    if (!view_.in_text(entry)) {
        fn.error = "entry outside .text";
        return fn;
    }

    std::deque<std::uint32_t> work;
    std::set<std::uint32_t> visited;
    fn.block_starts.insert(entry);
    work.push_back(entry);

    while (!work.empty()) {
        std::uint32_t va = work.front();
        work.pop_front();

        while (visited.insert(va).second) {
            DInsn32 d{};
            if (!decode(va, d)) {
                fn.error = "decode failed at 0x" + std::to_string(va);
                break;
            }
            fn.insns.emplace(va, d);

            if (insn32_is_trap(d)) {
                break;
            }

            const auto cat = d.ins.meta.category;
            if (cat == ZYDIS_CATEGORY_RET) {
                break;
            }
            if (cat == ZYDIS_CATEGORY_CALL) {
                const std::uint32_t t = branch_target32(d);
                if (t != 0U && view_.in_text(t)) {
                    fn.call_targets.insert(t);
                }
                va = d.next();
                continue;
            }
            if (cat == ZYDIS_CATEGORY_COND_BR) {
                const std::uint32_t t = branch_target32(d);
                const std::uint32_t fall = d.next();
                if (t != 0U && view_.in_text(t)) {
                    fn.block_starts.insert(t);
                    work.push_back(t);
                }
                fn.block_starts.insert(fall);
                work.push_back(fall);
                break;
            }
            if (cat == ZYDIS_CATEGORY_UNCOND_BR) {
                const std::uint32_t t = branch_target32(d);
                if (t != 0U) {
                    if (t != entry && known_entries.count(t) != 0U) {
                        fn.tail_targets.insert(t);
                    } else if (view_.in_text(t)) {
                        fn.block_starts.insert(t);
                        work.push_back(t);
                    }
                } else {
                    JumpTable32 jt{};
                    if (resolve_jump_table(fn, d, jt)) {
                        for (const std::uint32_t tgt : jt.targets) {
                            fn.block_starts.insert(tgt);
                            work.push_back(tgt);
                        }
                        fn.jump_tables.push_back(std::move(jt));
                    } else {
                        fn.indirect_tail_jumps.push_back(d.va);
                    }
                }
                break;
            }
            va = d.next();
        }
    }

    return fn;
}

std::pair<std::uint32_t, std::uint32_t> text_range32(const Pe32Image& img, std::uint32_t loaded_base) {
    const Pe32Section* text = img.find_section(".text");
    if (text == nullptr) return {0U, 0U};
    const std::uint32_t lo = loaded_base + text->virtual_address;
    const std::uint32_t hi = lo + std::max(text->virtual_size, text->raw_size);
    return {lo, hi};
}

bool flags_cross_calls(const DFunction32& fn) {
    constexpr std::uint32_t kStatus = ZYDIS_CPUFLAG_CF | ZYDIS_CPUFLAG_PF | ZYDIS_CPUFLAG_AF |
                                      ZYDIS_CPUFLAG_ZF | ZYDIS_CPUFLAG_SF | ZYDIS_CPUFLAG_OF;
    std::map<std::uint32_t, std::uint32_t> live;  // flags still to be read, before each instruction
    const auto live_at = [&](std::uint32_t va) {
        const auto it = live.find(va);
        return it == live.end() ? 0U : it->second;
    };
    for (bool changed = true; changed;) {
        changed = false;
        for (auto it = fn.insns.rbegin(); it != fn.insns.rend(); ++it) {
            const DInsn32& d = it->second;
            const auto category = d.ins.meta.category;
            const bool jump = category == ZYDIS_CATEGORY_UNCOND_BR;
            std::uint32_t after = jump || category == ZYDIS_CATEGORY_RET ? 0U : live_at(d.next());
            if (category == ZYDIS_CATEGORY_CALL) {
                if (after != 0U) return true;
            } else if (jump || category == ZYDIS_CATEGORY_COND_BR) {
                ZyanU64 target = 0;
                if (d.ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                    ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.ins, &d.ops[0], d.va, &target))) {
                    after |= live_at(static_cast<std::uint32_t>(target));
                }
                for (const JumpTable32& jt : fn.jump_tables) {
                    if (jt.jmp_va != d.va) continue;
                    for (const std::uint32_t t : jt.targets) after |= live_at(t);
                }
            }
            std::uint32_t before = after;
            if (const ZydisAccessedFlags* f = d.ins.cpu_flags; f != nullptr) {
                // A shift by zero and a `rep` with ecx = 0 leave the flags as they were.
                const bool shift = category == ZYDIS_CATEGORY_SHIFT || category == ZYDIS_CATEGORY_ROTATE;
                const auto& count = d.ops[d.ins.operand_count_visible > 0U ? d.ins.operand_count_visible - 1U : 0U];
                const bool fixed_count = count.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && (count.imm.value.u & 31U) != 0U;
                const bool may_keep = (shift && !fixed_count) || category == ZYDIS_CATEGORY_STRINGOP;
                if (!may_keep) before &= ~(f->modified | f->set_0 | f->set_1);
                before |= f->tested & kStatus;
            }
            std::uint32_t& slot = live[d.va];
            if (slot != before) {
                slot = before;
                changed = true;
            }
        }
    }
    return live_at(fn.entry) != 0U;
}

std::set<std::uint32_t> collect_function_entries32(const ImageView32& view, const Pe32Image& img,
                                                   std::uint32_t loaded_base,
                                                   std::set<std::uint32_t>* interior) {
    std::set<std::uint32_t> entries;
    auto add_seed = [&](std::uint32_t va) {
        if (view.in_text(va)) {
            entries.insert(va);
        }
    };

    // Pass 1: Guaranteed code seeds (entry point, DLL/EXE exports, TLS callbacks).
    if (img.entry_rva != 0U) {
        add_seed(loaded_base + img.entry_rva);
    }
    for (const auto& exp : img.exports) {
        if (exp.rva != 0U) {
            add_seed(loaded_base + exp.rva);
        }
    }
    const auto tls_dir = img.dirs[9];
    if (tls_dir.rva != 0U && tls_dir.size >= 16U) {
        std::uint32_t cb_array_va = 0U;
        if (view.read32(loaded_base + tls_dir.rva + 12U, cb_array_va) && cb_array_va != 0U) {
            for (std::uint32_t i = 0; i < 64U; ++i) {
                std::uint32_t cb_va = 0U;
                if (!view.read32(cb_array_va + i * 4U, cb_va) || cb_va == 0U) break;
                add_seed(cb_va);
            }
        }
    }

    Discoverer32 disc(view);
    std::set<std::uint32_t> scanned;
    std::set<std::uint32_t> known_insns;
    std::set<std::uint32_t> table_targets;  // switch cases: their addresses are only used by the table
    std::vector<std::pair<std::uint32_t, std::uint32_t>> data_ranges;  // inline jump tables in .text

    // `longjmp` goes on behind the call of `_setjmp3`, which no address in the file names.
    std::set<std::uint32_t> setjmp_slots;
    std::set<std::uint32_t> after_setjmp;
    for (const auto& import : img.imports) {
        if (import.name == "_setjmp3" || import.name == "_setjmp") setjmp_slots.insert(loaded_base + import.iat_rva);
    }
    const auto uses_setjmp_slot = [&](const DInsn32& d) {
        if (d.ins.operand_count_visible < 1U || d.ops[0].type != ZYDIS_OPERAND_TYPE_MEMORY) return false;
        const auto& m = d.ops[0].mem;
        return m.base == ZYDIS_REGISTER_NONE && m.index == ZYDIS_REGISTER_NONE && m.disp.has_displacement &&
               setjmp_slots.count(static_cast<std::uint32_t>(m.disp.value)) != 0U;
    };
    // Directly, or through the linker's `jmp [slot]`.
    const auto calls_setjmp = [&](const DInsn32& d) {
        if (d.ins.meta.category != ZYDIS_CATEGORY_CALL) return false;
        if (uses_setjmp_slot(d)) return true;
        if (d.ops[0].type != ZYDIS_OPERAND_TYPE_IMMEDIATE) return false;
        const std::uint32_t target = d.next() + static_cast<std::uint32_t>(d.ops[0].imm.value.s);
        DInsn32 thunk{};
        return view.in_text(target) && disc.decode(target, thunk) && thunk.ins.mnemonic == ZYDIS_MNEMONIC_JMP &&
               uses_setjmp_slot(thunk);
    };

    auto expand_queue = [&](std::deque<std::uint32_t>& q) {
        while (!q.empty()) {
            const std::uint32_t fn_va = q.front();
            q.pop_front();
            if (!scanned.insert(fn_va).second) continue;
            const DFunction32 fn = disc.discover(fn_va, entries);
            for (const auto& [iva, d] : fn.insns) {
                known_insns.insert(iva);
                if (!setjmp_slots.empty() && calls_setjmp(d)) after_setjmp.insert(d.next());
            }
            for (const auto& jt : fn.jump_tables) {
                table_targets.insert(jt.targets.begin(), jt.targets.end());
                if (jt.table_va != 0U && !jt.targets.empty()) {
                    data_ranges.emplace_back(
                        jt.table_va,
                        jt.table_va + static_cast<std::uint32_t>(jt.targets.size()) * 4U);
                }
            }
            for (const std::uint32_t callee : fn.call_targets) {
                if (entries.insert(callee).second) {
                    q.push_back(callee);
                }
            }
        }
    };

    std::deque<std::uint32_t> queue(entries.begin(), entries.end());
    expand_queue(queue);

    // Pass 2: `.reloc` HIGHLOW fixups targeting `.text` (catches vtable methods, Squirrel closures,
    // callbacks), skipping inline jump-table data ranges and interior addresses of discovered functions.
    auto in_data_range = [&](std::uint32_t va) {
        for (const auto& [lo, hi] : data_ranges) {
            if (va >= lo && va < hi) return true;
        }
        return false;
    };
    auto looks_like_data_decode = [](const DFunction32& fn) {
        if (!fn.error.empty()) return true;
        for (const auto& [_, d] : fn.insns) {
            switch (d.ins.mnemonic) {
                case ZYDIS_MNEMONIC_IN:
                case ZYDIS_MNEMONIC_OUT:
                case ZYDIS_MNEMONIC_INSB:
                case ZYDIS_MNEMONIC_INSW:
                case ZYDIS_MNEMONIC_INSD:
                case ZYDIS_MNEMONIC_OUTSB:
                case ZYDIS_MNEMONIC_OUTSW:
                case ZYDIS_MNEMONIC_OUTSD:
                case ZYDIS_MNEMONIC_STI:
                case ZYDIS_MNEMONIC_CLI:
                case ZYDIS_MNEMONIC_SALC:
                case ZYDIS_MNEMONIC_DAA:
                case ZYDIS_MNEMONIC_DAS:
                case ZYDIS_MNEMONIC_AAA:
                case ZYDIS_MNEMONIC_AAS:
                case ZYDIS_MNEMONIC_AAM:
                case ZYDIS_MNEMONIC_AAD:
                case ZYDIS_MNEMONIC_ARPL:
                case ZYDIS_MNEMONIC_BOUND:
                case ZYDIS_MNEMONIC_INTO:
                case ZYDIS_MNEMONIC_LDS:
                case ZYDIS_MNEMONIC_LES:
                    return true;
                default:
                    break;
            }
        }
        return false;
    };

    for (const std::uint32_t rel_rva : img.reloc_text_targets) {
        const std::uint32_t va = loaded_base + rel_rva;
        if (!view.in_text(va) || entries.count(va) != 0U || known_insns.count(va) != 0U ||
            in_data_range(va)) {
            continue;
        }
        DInsn32 probe{};
        if (!disc.decode(va, probe) || insn32_is_trap(probe)) {
            continue;
        }
        const DFunction32 trial = disc.discover(va, entries);
        if (looks_like_data_decode(trial)) {
            continue;
        }
        entries.insert(va);
        queue.push_back(va);
        expand_queue(queue);
    }
    if (interior != nullptr) {
        *interior = after_setjmp;
        for (const std::uint32_t rel_rva : img.reloc_text_targets) {
            const std::uint32_t va = loaded_base + rel_rva;
            if (known_insns.count(va) != 0U && entries.count(va) == 0U && table_targets.count(va) == 0U &&
                !in_data_range(va)) {
                interior->insert(va);
            }
        }
    }
    return entries;
}

}  // namespace obs::recomp
