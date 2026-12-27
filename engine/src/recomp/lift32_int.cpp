// PE32 integer family: data movement, ALU with exact flags, shifts/rotates, mul/div,
// SETcc/CMOVcc, bit ops, flags (pushfd/popfd/lahf/sahf), and LOCK atomics
// (adapted from OpenWSE2 `lift_r1_int.cpp` for 32-bit x86 + GuestArena).

#include "lift32_ctx.h"

namespace obs::recomp::r1 {
namespace {

using llvm::Value;

bool is_lock(const DInsn32& d) { return (d.ins.attributes & ZYDIS_ATTRIB_HAS_LOCK) != 0; }

llvm::MaybeAlign atomic_align(const DInsn32& d) {
    return llvm::MaybeAlign(d.ops[0].size >= 8 ? d.ops[0].size / 8U : 1U);
}

Value* cint(Value* like, std::uint64_t v) { return llvm::ConstantInt::get(like->getType(), v); }

Value* shift_count(Ctx& c, const DInsn32& d, Value* dst) {
    Value* cnt = d.ins.operand_count_visible > 1 ? c.read(d, 1) : c.B.getInt8(1);
    cnt = c.B.CreateZExtOrTrunc(cnt, dst->getType());
    return c.B.CreateAnd(cnt, cint(dst, 31));
}

void set_flag_if(Ctx& c, Flag f, Value* when, Value* v) {
    c.set_flag(f, c.B.CreateSelect(when, c.B.CreateTrunc(v, c.B.getInt1Ty()), c.flag(f)));
}

// `lock op [mem]` for operations without a matching atomicrmw flag story (neg, adc, sbb): replaces
// the operand with `next(old)` in a compare-exchange loop and returns the old value.
template <typename Next>
Value* locked_update(Ctx& c, const DInsn32& d, Next next) {
    auto& B = c.B;
    Value* p = c.host_ptr(c.address(d, d.ops[0]));
    llvm::Type* t = c.ity(d.ops[0].size);
    llvm::LoadInst* first = B.CreateLoad(t, p);
    first->setAlignment(llvm::Align(1));
    llvm::BasicBlock* from = B.GetInsertBlock();
    llvm::BasicBlock* loop = llvm::BasicBlock::Create(c.C, "lock_loop", c.F);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(c.C, "lock_done", c.F);
    B.CreateBr(loop);
    B.SetInsertPoint(loop);
    llvm::PHINode* old = B.CreatePHI(t, 2);
    old->addIncoming(first, from);
    llvm::AtomicCmpXchgInst* x = B.CreateAtomicCmpXchg(p, old, next(old), atomic_align(d),
                                                       llvm::AtomicOrdering::SequentiallyConsistent,
                                                       llvm::AtomicOrdering::SequentiallyConsistent);
    old->addIncoming(B.CreateExtractValue(x, 0), B.GetInsertBlock());
    B.CreateCondBr(B.CreateExtractValue(x, 1), done, loop);
    B.SetInsertPoint(done);
    return old;
}

Lifted alu(Ctx& c, const DInsn32& d) {
    const auto mn = d.ins.mnemonic;
    if (is_lock(d) && d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY &&
        (mn == ZYDIS_MNEMONIC_ADC || mn == ZYDIS_MNEMONIC_SBB)) {
        const bool add = mn == ZYDIS_MNEMONIC_ADC;
        llvm::Type* t = c.ity(d.ops[0].size);
        Value* src = c.B.CreateSExtOrTrunc(c.read(d, 1), t);
        Value* carry = c.flag(CF);
        Value* carry_wide = c.B.CreateZExt(carry, t);
        auto next = [&](Value* v) -> Value* {
            return add ? c.B.CreateAdd(c.B.CreateAdd(v, src), carry_wide)
                       : c.B.CreateSub(c.B.CreateSub(v, src), carry_wide);
        };
        Value* old = locked_update(c, d, next);
        if (add) c.set_add_flags(old, src, next(old), carry);
        else c.set_sub_flags(old, src, next(old), carry);
        return Lifted::yes;
    }
    Value* a = c.read(d, 0);
    Value* b = c.B.CreateSExtOrTrunc(c.read(d, 1), a->getType());
    Value* cin = (mn == ZYDIS_MNEMONIC_ADC || mn == ZYDIS_MNEMONIC_SBB) ? c.flag(CF) : nullptr;
    Value* r = nullptr;
    if (is_lock(d) && d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && cin == nullptr) {
        llvm::AtomicRMWInst::BinOp op = llvm::AtomicRMWInst::Add;
        switch (mn) {
            case ZYDIS_MNEMONIC_ADD: op = llvm::AtomicRMWInst::Add; break;
            case ZYDIS_MNEMONIC_SUB: op = llvm::AtomicRMWInst::Sub; break;
            case ZYDIS_MNEMONIC_AND: op = llvm::AtomicRMWInst::And; break;
            case ZYDIS_MNEMONIC_OR:  op = llvm::AtomicRMWInst::Or; break;
            case ZYDIS_MNEMONIC_XOR: op = llvm::AtomicRMWInst::Xor; break;
            default: c.why = "lock with unsupported ALU op"; return Lifted::unsupported;
        }
        Value* addr = c.host_ptr(c.address(d, d.ops[0]));
        a = c.B.CreateAtomicRMW(op, addr, b, atomic_align(d),
                                llvm::AtomicOrdering::SequentiallyConsistent);
        switch (mn) {
            case ZYDIS_MNEMONIC_ADD: r = c.B.CreateAdd(a, b); c.set_add_flags(a, b, r); break;
            case ZYDIS_MNEMONIC_SUB: r = c.B.CreateSub(a, b); c.set_sub_flags(a, b, r); break;
            case ZYDIS_MNEMONIC_AND: r = c.B.CreateAnd(a, b); c.set_logic_flags(r); break;
            case ZYDIS_MNEMONIC_OR:  r = c.B.CreateOr(a, b); c.set_logic_flags(r); break;
            default:                 r = c.B.CreateXor(a, b); c.set_logic_flags(r); break;
        }
        return Lifted::yes;
    }
    switch (mn) {
        case ZYDIS_MNEMONIC_ADD:
        case ZYDIS_MNEMONIC_ADC:
            r = c.B.CreateAdd(a, b);
            if (cin != nullptr) r = c.B.CreateAdd(r, c.B.CreateZExt(cin, a->getType()));
            c.set_add_flags(a, b, r, cin);
            break;
        case ZYDIS_MNEMONIC_SUB:
        case ZYDIS_MNEMONIC_SBB:
        case ZYDIS_MNEMONIC_CMP:
            r = c.B.CreateSub(a, b);
            if (cin != nullptr) r = c.B.CreateSub(r, c.B.CreateZExt(cin, a->getType()));
            c.set_sub_flags(a, b, r, cin);
            break;
        case ZYDIS_MNEMONIC_AND:
        case ZYDIS_MNEMONIC_TEST:
            r = c.B.CreateAnd(a, b);
            c.set_logic_flags(r);
            break;
        case ZYDIS_MNEMONIC_OR:
            r = c.B.CreateOr(a, b);
            c.set_logic_flags(r);
            break;
        default:
            r = c.B.CreateXor(a, b);
            c.set_logic_flags(r);
            break;
    }
    if (mn != ZYDIS_MNEMONIC_CMP && mn != ZYDIS_MNEMONIC_TEST) {
        c.write(d, 0, r);
    }
    return Lifted::yes;
}

Lifted shift(Ctx& c, const DInsn32& d) {
    const auto mn = d.ins.mnemonic;
    Value* a = c.read(d, 0);
    llvm::Type* t = a->getType();
    const unsigned n = t->getIntegerBitWidth();
    Value* cnt = shift_count(c, d, a);
    Value* nz = c.B.CreateICmpNE(cnt, cint(a, 0));
    Value* r = nullptr;
    Value* cf = nullptr;
    Value* of = nullptr;
    Value* one = cint(a, 1);

    if (n < 32 && (mn == ZYDIS_MNEMONIC_SHL || mn == ZYDIS_MNEMONIC_SHR || mn == ZYDIS_MNEMONIC_SAR)) {
        llvm::Type* w = c.B.getInt64Ty();
        Value* cw = c.B.CreateZExt(cnt, w);
        Value* aw = mn == ZYDIS_MNEMONIC_SAR ? c.B.CreateSExt(a, w) : c.B.CreateZExt(a, w);
        Value* cm1 = c.B.CreateSub(cw, c.B.getInt64(1));
        if (mn == ZYDIS_MNEMONIC_SHL) {
            Value* rw = c.B.CreateShl(aw, cw);
            r = c.B.CreateTrunc(rw, t);
            cf = c.B.CreateTrunc(c.B.CreateAnd(c.B.CreateLShr(rw, n), c.B.getInt64(1)), t);
            of = c.B.CreateXor(c.B.CreateLShr(r, n - 1), cf);
        } else if (mn == ZYDIS_MNEMONIC_SHR) {
            r = c.B.CreateTrunc(c.B.CreateLShr(aw, cw), t);
            cf = c.B.CreateTrunc(c.B.CreateAnd(c.B.CreateLShr(aw, cm1), c.B.getInt64(1)), t);
            of = c.B.CreateLShr(a, n - 1);
        } else {
            r = c.B.CreateTrunc(c.B.CreateAShr(aw, cw), t);
            cf = c.B.CreateTrunc(c.B.CreateAnd(c.B.CreateAShr(aw, cm1), c.B.getInt64(1)), t);
            of = cint(a, 0);
        }
        cf = c.B.CreateFreeze(cf);
    } else switch (mn) {
        case ZYDIS_MNEMONIC_SHL: {
            r = c.B.CreateShl(a, cnt);
            Value* outbit = c.B.CreateLShr(a, c.B.CreateSub(cint(a, n), cnt));
            cf = c.B.CreateAnd(outbit, one);
            of = c.B.CreateXor(c.B.CreateLShr(r, n - 1), cf);
            break;
        }
        case ZYDIS_MNEMONIC_SHR:
            r = c.B.CreateLShr(a, cnt);
            cf = c.B.CreateAnd(c.B.CreateLShr(a, c.B.CreateSub(cnt, one)), one);
            of = c.B.CreateLShr(a, n - 1);
            break;
        case ZYDIS_MNEMONIC_SAR:
            r = c.B.CreateAShr(a, cnt);
            cf = c.B.CreateAnd(c.B.CreateAShr(a, c.B.CreateSub(cnt, one)), one);
            of = cint(a, 0);
            break;
        case ZYDIS_MNEMONIC_ROL: {
            Value* m = c.B.CreateURem(cnt, cint(a, n));
            r = c.B.CreateIntrinsic(llvm::Intrinsic::fshl, {t}, {a, a, m});
            cf = c.B.CreateAnd(r, one);
            of = c.B.CreateXor(c.B.CreateLShr(r, n - 1), cf);
            set_flag_if(c, CF, nz, cf);
            set_flag_if(c, OF, nz, of);
            c.write(d, 0, r);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_ROR: {
            Value* m = c.B.CreateURem(cnt, cint(a, n));
            r = c.B.CreateIntrinsic(llvm::Intrinsic::fshr, {t}, {a, a, m});
            Value* msb = c.B.CreateLShr(r, n - 1);
            cf = c.B.CreateAnd(msb, one);
            of = c.B.CreateXor(msb, c.B.CreateAnd(c.B.CreateLShr(r, n - 2), one));
            set_flag_if(c, CF, nz, cf);
            set_flag_if(c, OF, nz, of);
            c.write(d, 0, r);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_RCL:
        case ZYDIS_MNEMONIC_RCR: {
            // Rotate through carry in (n + 1)-bit space using i64.
            llvm::Type* w = c.B.getInt64Ty();
            Value* m = c.B.CreateURem(c.B.CreateZExt(cnt, w), c.B.getInt64(n + 1));
            Value* nz_m = c.B.CreateICmpNE(m, c.B.getInt64(0));
            Value* aw = c.B.CreateZExt(a, w);
            Value* cin = c.B.CreateZExt(c.flag(CF), w);
            Value* full = c.B.CreateOr(aw, c.B.CreateShl(cin, n));  // bit n = CF, bits 0..n-1 = a
            Value* rot = nullptr;
            if (mn == ZYDIS_MNEMONIC_RCL) {
                Value* hi = c.B.CreateShl(full, m);
                Value* lo = c.B.CreateLShr(full, c.B.CreateSub(c.B.getInt64(n + 1), m));
                rot = c.B.CreateOr(hi, lo);
            } else {
                Value* lo = c.B.CreateLShr(full, m);
                Value* hi = c.B.CreateShl(full, c.B.CreateSub(c.B.getInt64(n + 1), m));
                rot = c.B.CreateOr(lo, hi);
            }
            Value* res = c.B.CreateSelect(nz_m, c.B.CreateTrunc(rot, t), a);
            Value* new_cf = c.B.CreateSelect(
                nz_m, c.B.CreateTrunc(c.B.CreateLShr(rot, n), c.B.getInt1Ty()), c.flag(CF));
            c.set_flag(CF, new_cf);
            // Defined for a count of 1: whether the sign changed (RCL: top bit and carry, RCR: the two top bits).
            Value* top = c.B.CreateTrunc(c.B.CreateLShr(res, n - 1), c.B.getInt1Ty());
            Value* of = mn == ZYDIS_MNEMONIC_RCL
                            ? c.B.CreateXor(top, new_cf)
                            : c.B.CreateXor(top, c.B.CreateTrunc(c.B.CreateLShr(res, n - 2), c.B.getInt1Ty()));
            c.set_flag(OF, c.B.CreateSelect(nz_m, of, c.flag(OF)));
            c.write(d, 0, res);
            return Lifted::yes;
        }
        default:
            c.why = std::string("shift ") + ZydisMnemonicGetString(mn);
            return Lifted::unsupported;
    }

    set_flag_if(c, CF, nz, cf);
    set_flag_if(c, OF, nz, of);
    Value* old_zf = c.flag(ZF);
    Value* old_sf = c.flag(SF);
    Value* old_pf = c.flag(PF);
    c.set_szp(r);
    c.set_flag(ZF, c.B.CreateSelect(nz, c.flag(ZF), old_zf));
    c.set_flag(SF, c.B.CreateSelect(nz, c.flag(SF), old_sf));
    c.set_flag(PF, c.B.CreateSelect(nz, c.flag(PF), old_pf));
    c.write(d, 0, r);
    return Lifted::yes;
}

Lifted double_shift(Ctx& c, const DInsn32& d) {
    Value* a = c.read(d, 0);
    Value* s = c.read(d, 1);
    llvm::Type* t = a->getType();
    const unsigned n = t->getIntegerBitWidth();
    Value* cnt = c.B.CreateAnd(c.B.CreateZExtOrTrunc(c.read(d, 2), t), cint(a, 31));
    Value* nz = c.B.CreateICmpNE(cnt, cint(a, 0));
    const bool left = d.ins.mnemonic == ZYDIS_MNEMONIC_SHLD;
    Value* r = left ? c.B.CreateIntrinsic(llvm::Intrinsic::fshl, {t}, {a, s, cnt})
                    : c.B.CreateIntrinsic(llvm::Intrinsic::fshr, {t}, {s, a, cnt});
    Value* one = cint(a, 1);
    Value* cf = left ? c.B.CreateAnd(c.B.CreateLShr(a, c.B.CreateSub(cint(a, n), cnt)), one)
                     : c.B.CreateAnd(c.B.CreateLShr(a, c.B.CreateSub(cnt, one)), one);
    if (n == 16U) cf = c.B.CreateFreeze(cf);  // for a count above 16 any value will do, but it must be one
    set_flag_if(c, CF, nz, cf);
    set_flag_if(c, OF, nz, c.B.CreateXor(c.B.CreateLShr(a, n - 1), c.B.CreateLShr(r, n - 1)));
    Value* zf = c.flag(ZF);
    Value* sf = c.flag(SF);
    Value* pf = c.flag(PF);
    c.set_szp(r);
    c.set_flag(ZF, c.B.CreateSelect(nz, c.flag(ZF), zf));
    c.set_flag(SF, c.B.CreateSelect(nz, c.flag(SF), sf));
    c.set_flag(PF, c.B.CreateSelect(nz, c.flag(PF), pf));
    c.write(d, 0, r);
    return Lifted::yes;
}

Lifted muldiv(Ctx& c, const DInsn32& d) {
    const auto mn = d.ins.mnemonic;
    Value* src = c.read(d, 0);
    const unsigned n = src->getType()->getIntegerBitWidth();
    llvm::Type* t = src->getType();
    llvm::Type* w = c.ity(2 * n);
    const bool sgn = (mn == ZYDIS_MNEMONIC_IMUL || mn == ZYDIS_MNEMONIC_IDIV);
    auto ext = [&](Value* v) { return sgn ? c.B.CreateSExt(v, w) : c.B.CreateZExt(v, w); };
    Value* lo = n == 8 ? c.gpr(ZYDIS_REGISTER_AL) : c.B.CreateTrunc(c.gpr32(0), t);
    Value* hi = n == 8 ? c.gpr(ZYDIS_REGISTER_AH) : c.B.CreateTrunc(c.gpr32(2), t);

    auto put = [&](Value* low, Value* high) {
        if (n == 8) {
            c.set_gpr(ZYDIS_REGISTER_AX,
                      c.B.CreateOr(c.B.CreateZExt(low, c.ity(16)),
                                   c.B.CreateShl(c.B.CreateZExt(high, c.ity(16)), 8)));
        } else {
            const ZydisRegister ra = n == 16 ? ZYDIS_REGISTER_AX : ZYDIS_REGISTER_EAX;
            const ZydisRegister rd = n == 16 ? ZYDIS_REGISTER_DX : ZYDIS_REGISTER_EDX;
            c.set_gpr(ra, low);
            c.set_gpr(rd, high);
        }
    };

    if (mn == ZYDIS_MNEMONIC_MUL || mn == ZYDIS_MNEMONIC_IMUL) {
        Value* p = c.B.CreateMul(ext(lo), ext(src));
        Value* plo = c.B.CreateTrunc(p, t);
        Value* phi = c.B.CreateTrunc(c.B.CreateLShr(p, n), t);
        put(plo, phi);
        Value* ovf = sgn ? c.B.CreateICmpNE(p, c.B.CreateSExt(plo, w))
                         : c.B.CreateICmpNE(phi, cint(src, 0));
        c.set_flag(CF, ovf);
        c.set_flag(OF, ovf);
        return Lifted::yes;
    }

    Value* dividend = c.B.CreateOr(c.B.CreateShl(c.B.CreateZExt(hi, w), n), c.B.CreateZExt(lo, w));
    Value* divisor = ext(src);
    Value* zero = c.B.CreateICmpEQ(src, cint(src, 0));
    if (sgn) {  // the one quotient that does not even fit the double width
        Value* smallest = llvm::ConstantInt::get(w, llvm::APInt::getSignedMinValue(2U * n));
        zero = c.B.CreateOr(zero, c.B.CreateAnd(c.B.CreateICmpEQ(dividend, smallest),
                                                c.B.CreateICmpEQ(divisor, llvm::ConstantInt::getSigned(w, -1))));
    }
    llvm::BasicBlock* de = llvm::BasicBlock::Create(c.C, "div_error", c.F);
    llvm::BasicBlock* ok = llvm::BasicBlock::Create(c.C, "div_ok", c.F);
    llvm::BasicBlock* ok2 = llvm::BasicBlock::Create(c.C, "div_fits", c.F);
    c.B.CreateCondBr(zero, de, ok);
    c.B.SetInsertPoint(de);
    c.emit_unsupported(d.va, "#DE divide by zero, or by -1");
    c.B.SetInsertPoint(ok);
    Value* q = sgn ? c.B.CreateSDiv(dividend, divisor) : c.B.CreateUDiv(dividend, divisor);
    Value* r = sgn ? c.B.CreateSRem(dividend, divisor) : c.B.CreateURem(dividend, divisor);
    Value* q_t = c.B.CreateTrunc(q, t);
    Value* fits = sgn ? c.B.CreateICmpEQ(c.B.CreateSExt(q_t, w), q)
                      : c.B.CreateICmpEQ(c.B.CreateZExt(q_t, w), q);
    llvm::BasicBlock* de2 = llvm::BasicBlock::Create(c.C, "div_overflow", c.F);
    c.B.CreateCondBr(fits, ok2, de2);
    c.B.SetInsertPoint(de2);
    c.emit_unsupported(d.va, "#DE quotient overflow");
    c.B.SetInsertPoint(ok2);
    put(q_t, c.B.CreateTrunc(r, t));
    return Lifted::yes;
}

Lifted bit_test(Ctx& c, const DInsn32& d) {
    const auto mn = d.ins.mnemonic;
    const unsigned n = d.ops[0].size;
    Value* off = c.read(d, 1);
    if (is_lock(d) && d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
        // A register offset addresses the whole bit string; an immediate one stays in the operand.
        Value* off32 = d.ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER
                           ? c.B.CreateSExt(off, c.B.getInt32Ty())
                           : c.B.CreateAnd(c.B.CreateZExtOrTrunc(off, c.B.getInt32Ty()), c.B.getInt32(n - 1U));
        Value* addr = c.B.CreateAdd(c.address(d, d.ops[0]), c.B.CreateAShr(off32, 3));
        Value* bit = c.B.CreateTrunc(c.B.CreateAnd(off32, c.B.getInt32(7)), c.B.getInt8Ty());
        Value* m = c.B.CreateShl(c.B.getInt8(1), bit);
        const auto op = mn == ZYDIS_MNEMONIC_BTS   ? llvm::AtomicRMWInst::Or
                        : mn == ZYDIS_MNEMONIC_BTR ? llvm::AtomicRMWInst::And
                                                   : llvm::AtomicRMWInst::Xor;
        Value* old = c.B.CreateAtomicRMW(op, c.host_ptr(addr),
                                         mn == ZYDIS_MNEMONIC_BTR ? c.B.CreateNot(m) : m, llvm::MaybeAlign(1),
                                         llvm::AtomicOrdering::SequentiallyConsistent);
        c.set_flag(CF, c.B.CreateTrunc(c.B.CreateLShr(old, bit), c.B.getInt1Ty()));
        return Lifted::yes;
    }
    if (d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && d.ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER) {
        Value* off32 = c.B.CreateSExt(off, c.B.getInt32Ty());
        Value* base = c.address(d, d.ops[0]);
        Value* byte_addr = c.B.CreateAdd(base, c.B.CreateAShr(off32, 3));
        Value* bit = c.B.CreateTrunc(c.B.CreateAnd(off32, c.B.getInt32(7)), c.B.getInt8Ty());
        Value* v = c.load(byte_addr, 8);
        c.set_flag(CF, c.B.CreateTrunc(c.B.CreateLShr(v, bit), c.B.getInt1Ty()));
        Value* m = c.B.CreateShl(c.B.getInt8(1), bit);
        Value* nv = mn == ZYDIS_MNEMONIC_BTS ? c.B.CreateOr(v, m)
                    : mn == ZYDIS_MNEMONIC_BTR ? c.B.CreateAnd(v, c.B.CreateNot(m))
                    : mn == ZYDIS_MNEMONIC_BTC ? c.B.CreateXor(v, m)
                                               : nullptr;
        if (nv != nullptr) c.store(byte_addr, nv);
        return Lifted::yes;
    }
    Value* a = c.read(d, 0);
    Value* bit = c.B.CreateURem(c.B.CreateZExtOrTrunc(off, a->getType()), cint(a, n));
    c.set_flag(CF, c.B.CreateTrunc(c.B.CreateLShr(a, bit), c.B.getInt1Ty()));
    Value* m = c.B.CreateShl(cint(a, 1), bit);
    if (mn == ZYDIS_MNEMONIC_BTS) c.write(d, 0, c.B.CreateOr(a, m));
    if (mn == ZYDIS_MNEMONIC_BTR) c.write(d, 0, c.B.CreateAnd(a, c.B.CreateNot(m)));
    if (mn == ZYDIS_MNEMONIC_BTC) c.write(d, 0, c.B.CreateXor(a, m));
    return Lifted::yes;
}

}  // namespace

Lifted lift_int(Ctx& c, const DInsn32& d) {
    const auto mn = d.ins.mnemonic;
    auto& B = c.B;
    switch (mn) {
        case ZYDIS_MNEMONIC_NOP:
        case ZYDIS_MNEMONIC_PAUSE:
        case ZYDIS_MNEMONIC_PREFETCH:
        case ZYDIS_MNEMONIC_PREFETCHT0:
        case ZYDIS_MNEMONIC_PREFETCHT1:
        case ZYDIS_MNEMONIC_PREFETCHT2:
        case ZYDIS_MNEMONIC_PREFETCHNTA:
        case ZYDIS_MNEMONIC_PREFETCHW:
        case ZYDIS_MNEMONIC_LFENCE:
        case ZYDIS_MNEMONIC_SFENCE:
            return Lifted::yes;
        case ZYDIS_MNEMONIC_MFENCE:
            B.CreateFence(llvm::AtomicOrdering::SequentiallyConsistent);
            return Lifted::yes;
        case ZYDIS_MNEMONIC_MOV:
            if ((d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && Ctx::gpr_index(d.ops[0].reg.value) < 0) ||
                (d.ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER && Ctx::gpr_index(d.ops[1].reg.value) < 0)) {
                c.why = "mov non-GPR";
                return Lifted::unsupported;
            }
            c.write(d, 0, B.CreateZExtOrTrunc(c.read(d, 1), c.ity(c.bits(d, 0))));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_MOVZX:
            c.write(d, 0, B.CreateZExt(c.read(d, 1), c.ity(c.bits(d, 0))));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_MOVSX:
            c.write(d, 0, B.CreateSExtOrTrunc(c.read(d, 1), c.ity(c.bits(d, 0))));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_LEA:
            c.write(d, 0, B.CreateTrunc(c.address(d, d.ops[1]), c.ity(c.bits(d, 0))));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_PUSH: {
            if (d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && Ctx::gpr_index(d.ops[0].reg.value) < 0) {
                c.why = "push segment/non-GPR";
                return Lifted::unsupported;
            }
            const unsigned sz = d.ops[0].size == 16 ? 16U : 32U;
            Value* v = B.CreateSExtOrTrunc(c.read(d, 0), c.ity(sz));
            Value* esp = B.CreateSub(c.gpr32(4), B.getInt32(sz / 8U));
            c.set_gpr32(4, esp);
            c.store(esp, v, Mem::stack);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_POP: {
            if (d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && Ctx::gpr_index(d.ops[0].reg.value) < 0) {
                c.why = "pop segment/non-GPR";
                return Lifted::unsupported;
            }
            const unsigned sz = d.ops[0].size == 16 ? 16U : 32U;
            Value* esp = c.gpr32(4);
            Value* v = c.load(esp, sz, Mem::stack);
            c.set_gpr32(4, B.CreateAdd(esp, B.getInt32(sz / 8U)));
            c.write(d, 0, v);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_PUSHFD: {
            Value* eflags = B.getInt32(0x202U);
            auto bit = [&](Flag f, unsigned pos) {
                eflags = B.CreateOr(eflags, B.CreateShl(B.CreateZExt(c.flag(f), B.getInt32Ty()), pos));
            };
            bit(CF, 0); bit(PF, 2); bit(AF, 4); bit(ZF, 6); bit(SF, 7); bit(DF, 10); bit(OF, 11);
            Value* esp = B.CreateSub(c.gpr32(4), B.getInt32(4));
            c.set_gpr32(4, esp);
            c.store(esp, eflags, Mem::stack);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_POPFD: {
            Value* esp = c.gpr32(4);
            Value* f = c.load(esp, 32, Mem::stack);
            c.set_gpr32(4, B.CreateAdd(esp, B.getInt32(4)));
            auto getb = [&](unsigned pos) {
                return B.CreateICmpNE(B.CreateAnd(f, B.getInt32(1U << pos)), B.getInt32(0));
            };
            c.set_flag(CF, getb(0)); c.set_flag(PF, getb(2)); c.set_flag(AF, getb(4));
            c.set_flag(ZF, getb(6)); c.set_flag(SF, getb(7)); c.set_flag(DF, getb(10));
            c.set_flag(OF, getb(11));
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_PUSHAD: {
            Value* old_esp = c.gpr32(4);
            Value* esp = old_esp;
            for (int r = 0; r < 8; ++r) {
                esp = B.CreateSub(esp, B.getInt32(4));
                c.store(esp, r == 4 ? old_esp : c.gpr32(r), Mem::stack);
            }
            c.set_gpr32(4, esp);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_POPAD: {
            Value* esp = c.gpr32(4);
            for (int r = 7; r >= 0; --r) {
                Value* v = c.load(esp, 32, Mem::stack);
                esp = B.CreateAdd(esp, B.getInt32(4));
                if (r != 4) c.set_gpr32(r, v);
            }
            c.set_gpr32(4, esp);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_LAHF: {
            Value* ah = B.getInt8(0x02U);
            auto bit = [&](Flag f, unsigned pos) {
                ah = B.CreateOr(ah, B.CreateShl(B.CreateZExt(c.flag(f), B.getInt8Ty()), pos));
            };
            bit(CF, 0); bit(PF, 2); bit(AF, 4); bit(ZF, 6); bit(SF, 7);
            c.set_gpr(ZYDIS_REGISTER_AH, ah);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_SAHF: {
            Value* ah = c.gpr(ZYDIS_REGISTER_AH);
            auto getb = [&](unsigned pos) {
                return B.CreateICmpNE(B.CreateAnd(ah, B.getInt8(static_cast<std::uint8_t>(1U << pos))),
                                      B.getInt8(0));
            };
            c.set_flag(CF, getb(0)); c.set_flag(PF, getb(2)); c.set_flag(AF, getb(4));
            c.set_flag(ZF, getb(6)); c.set_flag(SF, getb(7));
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_LEAVE: {
            c.set_gpr32(4, c.gpr32(5));
            Value* esp = c.gpr32(4);
            c.set_gpr32(5, c.load(esp, 32, Mem::stack));
            c.set_gpr32(4, B.CreateAdd(esp, B.getInt32(4)));
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_XCHG: {
            if (d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY || d.ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                const int m = d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY ? 0 : 1;
                const int r = 1 - m;
                Value* addr = c.host_ptr(c.address(d, d.ops[m]));
                Value* old = B.CreateAtomicRMW(llvm::AtomicRMWInst::Xchg, addr, c.read(d, r),
                                               atomic_align(d),
                                               llvm::AtomicOrdering::SequentiallyConsistent);
                c.write(d, r, old);
                return Lifted::yes;
            }
            Value* a = c.read(d, 0);
            Value* b = c.read(d, 1);
            c.write(d, 0, b);
            c.write(d, 1, a);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_XADD: {
            Value* src = c.read(d, 1);
            Value* old = nullptr;
            if (is_lock(d) && d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                old = B.CreateAtomicRMW(llvm::AtomicRMWInst::Add, c.host_ptr(c.address(d, d.ops[0])),
                                        src, atomic_align(d),
                                        llvm::AtomicOrdering::SequentiallyConsistent);
            } else {
                old = c.read(d, 0);
            }
            Value* sum = B.CreateAdd(old, src);
            c.set_add_flags(old, src, sum);
            const bool in_register = d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER;
            if (!in_register && !is_lock(d)) c.write(d, 0, sum);  // its address may use the other register
            c.write(d, 1, old);
            if (in_register) c.write(d, 0, sum);  // last: both may be the same one
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_CMPXCHG: {
            const unsigned n = c.bits(d, 0);
            Value* expected = B.CreateTrunc(c.gpr32(0), c.ity(n));
            Value* src = c.read(d, 1);
            Value* cur = nullptr;
            if (d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                llvm::AtomicCmpXchgInst* x = B.CreateAtomicCmpXchg(
                    c.host_ptr(c.address(d, d.ops[0])), expected, src, atomic_align(d),
                    llvm::AtomicOrdering::SequentiallyConsistent,
                    llvm::AtomicOrdering::SequentiallyConsistent);
                cur = B.CreateExtractValue(x, 0);
            } else {
                cur = c.read(d, 0);
                c.write(d, 0, B.CreateSelect(B.CreateICmpEQ(cur, expected), src, cur));
            }
            c.set_sub_flags(expected, cur, B.CreateSub(expected, cur));
            Value* eq = B.CreateICmpEQ(cur, expected);
            const ZydisRegister ra = n == 8 ? ZYDIS_REGISTER_AL
                                     : (n == 16 ? ZYDIS_REGISTER_AX : ZYDIS_REGISTER_EAX);
            Value* old_eax = c.gpr32(0);
            c.set_gpr(ra, cur);
            c.set_gpr32(0, B.CreateSelect(eq, old_eax, c.gpr32(0)));
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_CMPXCHG8B: {
            Value* expected = B.CreateOr(B.CreateZExt(c.gpr32(0), B.getInt64Ty()),
                                         B.CreateShl(B.CreateZExt(c.gpr32(2), B.getInt64Ty()), 32));
            Value* desired = B.CreateOr(B.CreateZExt(c.gpr32(3), B.getInt64Ty()),
                                        B.CreateShl(B.CreateZExt(c.gpr32(1), B.getInt64Ty()), 32));
            llvm::AtomicCmpXchgInst* x = B.CreateAtomicCmpXchg(
                c.host_ptr(c.address(d, d.ops[0])), expected, desired, llvm::MaybeAlign(8),
                llvm::AtomicOrdering::SequentiallyConsistent,
                llvm::AtomicOrdering::SequentiallyConsistent);
            Value* cur = B.CreateExtractValue(x, 0);
            Value* ok = B.CreateExtractValue(x, 1);
            c.set_flag(ZF, ok);
            c.set_gpr32(0, B.CreateSelect(ok, c.gpr32(0), B.CreateTrunc(cur, B.getInt32Ty())));
            c.set_gpr32(2, B.CreateSelect(ok, c.gpr32(2),
                                          B.CreateTrunc(B.CreateLShr(cur, 32), B.getInt32Ty())));
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_ADD:
        case ZYDIS_MNEMONIC_ADC:
        case ZYDIS_MNEMONIC_SUB:
        case ZYDIS_MNEMONIC_SBB:
        case ZYDIS_MNEMONIC_CMP:
        case ZYDIS_MNEMONIC_AND:
        case ZYDIS_MNEMONIC_OR:
        case ZYDIS_MNEMONIC_XOR:
        case ZYDIS_MNEMONIC_TEST:
            return alu(c, d);
        case ZYDIS_MNEMONIC_INC:
        case ZYDIS_MNEMONIC_DEC: {
            Value* a = c.read(d, 0);
            Value* one = cint(a, 1);
            Value* cf = c.flag(CF);
            Value* r = nullptr;
            if (is_lock(d) && d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                a = B.CreateAtomicRMW(
                    mn == ZYDIS_MNEMONIC_INC ? llvm::AtomicRMWInst::Add : llvm::AtomicRMWInst::Sub,
                    c.host_ptr(c.address(d, d.ops[0])), one, atomic_align(d),
                    llvm::AtomicOrdering::SequentiallyConsistent);
                r = mn == ZYDIS_MNEMONIC_INC ? B.CreateAdd(a, one) : B.CreateSub(a, one);
            } else {
                r = mn == ZYDIS_MNEMONIC_INC ? B.CreateAdd(a, one) : B.CreateSub(a, one);
                c.write(d, 0, r);
            }
            if (mn == ZYDIS_MNEMONIC_INC) c.set_add_flags(a, one, r);
            else c.set_sub_flags(a, one, r);
            c.set_flag(CF, cf);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_NEG: {
            const bool locked = is_lock(d) && d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY;
            Value* a = locked ? locked_update(c, d, [&](Value* v) { return B.CreateNeg(v); }) : c.read(d, 0);
            Value* zero = cint(a, 0);
            Value* r = B.CreateSub(zero, a);
            c.set_sub_flags(zero, a, r);
            if (!locked) c.write(d, 0, r);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_NOT:
            if (is_lock(d) && d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                B.CreateAtomicRMW(llvm::AtomicRMWInst::Xor, c.host_ptr(c.address(d, d.ops[0])),
                                  llvm::ConstantInt::getAllOnesValue(c.ity(d.ops[0].size)), atomic_align(d),
                                  llvm::AtomicOrdering::SequentiallyConsistent);
                return Lifted::yes;
            }
            c.write(d, 0, B.CreateNot(c.read(d, 0)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_SHL:
        case ZYDIS_MNEMONIC_SHR:
        case ZYDIS_MNEMONIC_SAR:
        case ZYDIS_MNEMONIC_ROL:
        case ZYDIS_MNEMONIC_ROR:
        case ZYDIS_MNEMONIC_RCL:
        case ZYDIS_MNEMONIC_RCR:
            return shift(c, d);
        case ZYDIS_MNEMONIC_SHLD:
        case ZYDIS_MNEMONIC_SHRD:
            return double_shift(c, d);
        case ZYDIS_MNEMONIC_IMUL:
            if (d.ins.operand_count_visible >= 2) {
                const unsigned n = c.bits(d, 0);
                Value* a = c.read(d, d.ins.operand_count_visible == 3 ? 1 : 0);
                Value* b = B.CreateSExtOrTrunc(c.read(d, d.ins.operand_count_visible == 3 ? 2 : 1),
                                               a->getType());
                llvm::Type* w = c.ity(2 * n);
                Value* p = B.CreateMul(B.CreateSExt(a, w), B.CreateSExt(b, w));
                Value* r = B.CreateTrunc(p, c.ity(n));
                Value* ovf = B.CreateICmpNE(p, B.CreateSExt(r, w));
                c.set_flag(CF, ovf);
                c.set_flag(OF, ovf);
                c.write(d, 0, r);
                return Lifted::yes;
            }
            return muldiv(c, d);
        case ZYDIS_MNEMONIC_MUL:
        case ZYDIS_MNEMONIC_DIV:
        case ZYDIS_MNEMONIC_IDIV:
            return muldiv(c, d);
        case ZYDIS_MNEMONIC_CBW:
            c.set_gpr(ZYDIS_REGISTER_AX, B.CreateSExt(c.gpr(ZYDIS_REGISTER_AL), c.ity(16)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_CWDE:
            c.set_gpr(ZYDIS_REGISTER_EAX, B.CreateSExt(c.gpr(ZYDIS_REGISTER_AX), c.ity(32)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_CWD:
            c.set_gpr(ZYDIS_REGISTER_DX,
                      B.CreateTrunc(B.CreateAShr(B.CreateSExt(c.gpr(ZYDIS_REGISTER_AX), c.ity(32)), 16),
                                    c.ity(16)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_CDQ:
            c.set_gpr(ZYDIS_REGISTER_EDX, B.CreateAShr(c.gpr(ZYDIS_REGISTER_EAX), 31));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_BSWAP:
            c.write(d, 0, B.CreateUnaryIntrinsic(llvm::Intrinsic::bswap, c.read(d, 0)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_BT:
        case ZYDIS_MNEMONIC_BTS:
        case ZYDIS_MNEMONIC_BTR:
        case ZYDIS_MNEMONIC_BTC:
            return bit_test(c, d);
        case ZYDIS_MNEMONIC_BSF:
        case ZYDIS_MNEMONIC_BSR: {
            Value* s = c.read(d, 1);
            Value* z = B.CreateICmpEQ(s, cint(s, 0));
            c.set_flag(ZF, z);
            const unsigned n = s->getType()->getIntegerBitWidth();
            Value* idx = mn == ZYDIS_MNEMONIC_BSF
                             ? B.CreateBinaryIntrinsic(llvm::Intrinsic::cttz, s, B.getTrue())
                             : B.CreateSub(cint(s, n - 1),
                                           B.CreateBinaryIntrinsic(llvm::Intrinsic::ctlz, s, B.getTrue()));
            c.write(d, 0, B.CreateSelect(z, c.read(d, 0), idx));
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_TZCNT:
        case ZYDIS_MNEMONIC_LZCNT:
        case ZYDIS_MNEMONIC_POPCNT: {
            Value* s = c.read(d, 1);
            Value* r = mn == ZYDIS_MNEMONIC_POPCNT
                           ? B.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, s)
                           : (mn == ZYDIS_MNEMONIC_TZCNT
                                  ? B.CreateBinaryIntrinsic(llvm::Intrinsic::cttz, s, B.getFalse())
                                  : B.CreateBinaryIntrinsic(llvm::Intrinsic::ctlz, s, B.getFalse()));
            const unsigned n = s->getType()->getIntegerBitWidth();
            if (mn == ZYDIS_MNEMONIC_POPCNT) {
                c.set_flag(ZF, B.CreateICmpEQ(s, cint(s, 0)));
                c.set_flag(CF, B.getFalse()); c.set_flag(OF, B.getFalse());
                c.set_flag(SF, B.getFalse()); c.set_flag(PF, B.getFalse());
                c.set_flag(AF, B.getFalse());
            } else {
                c.set_flag(CF, B.CreateICmpEQ(r, cint(s, n)));
                c.set_flag(ZF, B.CreateICmpEQ(r, cint(s, 0)));
            }
            c.write(d, 0, r);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_CLC: c.set_flag(CF, B.getFalse()); return Lifted::yes;
        case ZYDIS_MNEMONIC_STC: c.set_flag(CF, B.getTrue()); return Lifted::yes;
        case ZYDIS_MNEMONIC_CMC: c.set_flag(CF, B.CreateNot(c.flag(CF))); return Lifted::yes;
        case ZYDIS_MNEMONIC_CLD: c.set_flag(DF, B.getFalse()); return Lifted::yes;
        case ZYDIS_MNEMONIC_STD: c.set_flag(DF, B.getTrue()); return Lifted::yes;
        default:
            break;
    }

    const std::string name = ZydisMnemonicGetString(mn);
    if (name.rfind("set", 0) == 0) {
        if (Value* cond = c.condition(mn)) {
            c.write(d, 0, B.CreateZExt(cond, c.ity(8)));
            return Lifted::yes;
        }
    }
    if (name.rfind("cmov", 0) == 0) {
        if (Value* cond = c.condition(mn)) {
            c.write(d, 0, B.CreateSelect(cond, c.read(d, 1), c.read(d, 0)));
            return Lifted::yes;
        }
    }
    return Lifted::not_mine;
}

}  // namespace obs::recomp::r1
