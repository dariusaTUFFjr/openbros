// PE32 string family: movs/stos/lods/cmps/scas (8/16/32-bit), with or without rep/repe/repne,
// honoring DF (adapted from OpenWSE2 `lift_r1_string.cpp`).

#include "lift32_ctx.h"

#include <algorithm>

namespace obs::recomp::r1 {
namespace {

using llvm::Value;

enum class StringOp { movs, stos, lods, cmps, scas };

struct StringSpec {
    StringOp op;
    unsigned bits;
};

bool classify_string_op(const DInsn32& d, StringSpec& out) {
    if (d.ins.meta.category != ZYDIS_CATEGORY_STRINGOP ||
        d.ins.encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY) {
        return false;
    }
    switch (d.ins.mnemonic) {
        case ZYDIS_MNEMONIC_MOVSB: out = {StringOp::movs, 8}; return true;
        case ZYDIS_MNEMONIC_MOVSW: out = {StringOp::movs, 16}; return true;
        case ZYDIS_MNEMONIC_MOVSD: out = {StringOp::movs, 32}; return true;
        case ZYDIS_MNEMONIC_STOSB: out = {StringOp::stos, 8}; return true;
        case ZYDIS_MNEMONIC_STOSW: out = {StringOp::stos, 16}; return true;
        case ZYDIS_MNEMONIC_STOSD: out = {StringOp::stos, 32}; return true;
        case ZYDIS_MNEMONIC_LODSB: out = {StringOp::lods, 8}; return true;
        case ZYDIS_MNEMONIC_LODSW: out = {StringOp::lods, 16}; return true;
        case ZYDIS_MNEMONIC_LODSD: out = {StringOp::lods, 32}; return true;
        case ZYDIS_MNEMONIC_CMPSB: out = {StringOp::cmps, 8}; return true;
        case ZYDIS_MNEMONIC_CMPSW: out = {StringOp::cmps, 16}; return true;
        case ZYDIS_MNEMONIC_CMPSD: out = {StringOp::cmps, 32}; return true;
        case ZYDIS_MNEMONIC_SCASB: out = {StringOp::scas, 8}; return true;
        case ZYDIS_MNEMONIC_SCASW: out = {StringOp::scas, 16}; return true;
        case ZYDIS_MNEMONIC_SCASD: out = {StringOp::scas, 32}; return true;
        default: return false;
    }
}

ZydisRegister eax_for_bits(unsigned bits) {
    switch (bits) {
        case 8: return ZYDIS_REGISTER_AL;
        case 16: return ZYDIS_REGISTER_AX;
        default: return ZYDIS_REGISTER_EAX;
    }
}

void emit_step(Ctx& c, StringSpec spec, Value* delta) {
    auto& B = c.B;
    const ZydisRegister reg_ax = eax_for_bits(spec.bits);
    switch (spec.op) {
        case StringOp::movs: {
            Value* src = c.gpr32(6);  // esi
            Value* dst = c.gpr32(7);  // edi
            c.store(dst, c.load(src, spec.bits));
            c.set_gpr32(6, B.CreateAdd(src, delta));
            c.set_gpr32(7, B.CreateAdd(dst, delta));
            return;
        }
        case StringOp::stos: {
            Value* dst = c.gpr32(7);
            c.store(dst, c.gpr(reg_ax));
            c.set_gpr32(7, B.CreateAdd(dst, delta));
            return;
        }
        case StringOp::lods: {
            Value* src = c.gpr32(6);
            c.set_gpr(reg_ax, c.load(src, spec.bits));
            c.set_gpr32(6, B.CreateAdd(src, delta));
            return;
        }
        case StringOp::cmps: {
            Value* src = c.gpr32(6);
            Value* dst = c.gpr32(7);
            Value* a = c.load(src, spec.bits);
            Value* b = c.load(dst, spec.bits);
            c.set_sub_flags(a, b, B.CreateSub(a, b));
            c.set_gpr32(6, B.CreateAdd(src, delta));
            c.set_gpr32(7, B.CreateAdd(dst, delta));
            return;
        }
        case StringOp::scas: {
            Value* dst = c.gpr32(7);
            Value* a = c.gpr(reg_ax);
            Value* b = c.load(dst, spec.bits);
            c.set_sub_flags(a, b, B.CreateSub(a, b));
            c.set_gpr32(7, B.CreateAdd(dst, delta));
            return;
        }
    }
}

}  // namespace

Lifted lift_string(Ctx& c, const DInsn32& d) {
    StringSpec spec{};
    if (!classify_string_op(d, spec)) {
        return Lifted::not_mine;
    }
    auto& B = c.B;
    Value* step_pos = B.getInt32(spec.bits / 8U);
    Value* delta = B.CreateSelect(c.flag(DF), B.CreateNeg(step_pos), step_pos);

    const bool has_rep = (d.ins.attributes & ZYDIS_ATTRIB_HAS_REP) != 0;
    const bool has_repe = (d.ins.attributes & ZYDIS_ATTRIB_HAS_REPE) != 0;
    const bool has_repne = (d.ins.attributes & ZYDIS_ATTRIB_HAS_REPNE) != 0;
    if (!has_rep && !has_repe && !has_repne) {
        emit_step(c, spec, delta);
        return Lifted::yes;
    }

    Value* cnt0 = c.gpr32(1);  // ecx
    llvm::BasicBlock* loop_bb = llvm::BasicBlock::Create(c.C, "rep_loop", c.F);
    llvm::BasicBlock* done_bb = llvm::BasicBlock::Create(c.C, "rep_done", c.F);
    B.CreateCondBr(B.CreateICmpNE(cnt0, B.getInt32(0)), loop_bb, done_bb);

    B.SetInsertPoint(loop_bb);
    emit_step(c, spec, delta);
    Value* cnt_next = B.CreateSub(c.gpr32(1), B.getInt32(1));
    c.set_gpr32(1, cnt_next);
    Value* keep = B.CreateICmpNE(cnt_next, B.getInt32(0));
    if (spec.op == StringOp::cmps || spec.op == StringOp::scas) {
        keep = has_repne ? B.CreateAnd(keep, B.CreateNot(c.flag(ZF)))
                         : B.CreateAnd(keep, c.flag(ZF));
    }
    B.CreateCondBr(keep, loop_bb, done_bb);

    B.SetInsertPoint(done_bb);
    return Lifted::yes;
}

}  // namespace obs::recomp::r1
