// PE32 x87 FPU instruction lifter covering all x87 ops observed in BattleBrothers.exe,
// msvcp140.dll, and vcruntime140.dll (IEEE-754 double precision, matching Win32 53-bit x87 CW).

#include "lift32_ctx.h"

namespace obs::recomp::r1 {
namespace {

using llvm::Value;

int st_reg_index(ZydisRegister r) {
    if (r >= ZYDIS_REGISTER_ST0 && r <= ZYDIS_REGISTER_ST7) {
        return static_cast<int>(r - ZYDIS_REGISTER_ST0);
    }
    return -1;
}

Value* load_fp_mem(Ctx& c, const DInsn32& d, const ZydisDecodedOperand& o) {
    auto& B = c.B;
    Value* addr = c.address(d, o);
    if (o.size == 32U) {
        Value* raw = c.load(addr, 32U);
        return B.CreateFPExt(B.CreateBitCast(raw, B.getFloatTy()), B.getDoubleTy());
    }
    if (o.size == 64U) {
        Value* raw = c.load(addr, 64U);
        return B.CreateBitCast(raw, B.getDoubleTy());
    }
    if (o.size == 80U) {
        // 80-bit extended precision, rounded to a double: the 64 bits of the mantissa, times a power of two.
        Value* mant = c.load(addr, 64U);
        Value* exp_s = c.load(B.CreateAdd(addr, B.getInt32(8U)), 16U);
        Value* sign = B.CreateShl(B.CreateZExt(B.CreateLShr(exp_s, 15U), B.getInt64Ty()), 63U);
        Value* exp15 = B.CreateZExt(B.CreateAnd(exp_s, B.getInt16(0x7FFFU)), B.getInt32Ty());
        Value* power = B.CreateSub(exp15, B.getInt32(16383 + 63));
        power = B.CreateBinaryIntrinsic(llvm::Intrinsic::smax, power, B.getInt32(-1200));  // zero from there on
        power = B.CreateBinaryIntrinsic(llvm::Intrinsic::smin, power, B.getInt32(1100));   // infinity
        // In two steps, because one factor alone could be out of range.
        const auto two_to = [&B](Value* n) {
            Value* biased = B.CreateZExt(B.CreateAdd(n, B.getInt32(1023)), B.getInt64Ty());
            return B.CreateBitCast(B.CreateShl(biased, 52U), B.getDoubleTy());
        };
        Value* half = B.CreateAShr(power, 1U);
        Value* finite = B.CreateFMul(B.CreateFMul(B.CreateUIToFP(mant, B.getDoubleTy()), two_to(half)),
                                     two_to(B.CreateSub(power, half)));
        // Infinity and NaN: the upper bits are kept, and a NaN stays one.
        Value* frac = B.CreateAnd(mant, B.getInt64((1ULL << 63U) - 1ULL));
        Value* quiet = B.CreateSelect(B.CreateICmpNE(frac, B.getInt64(0)), B.getInt64(1ULL << 51U), B.getInt64(0));
        Value* special = B.CreateOr(B.CreateOr(B.getInt64(0x7FFULL << 52U), quiet), B.CreateLShr(frac, 11U));
        Value* bits = B.CreateSelect(B.CreateICmpEQ(exp15, B.getInt32(0x7FFF)), special,
                                     B.CreateBitCast(finite, B.getInt64Ty()));
        return B.CreateBitCast(B.CreateOr(sign, bits), B.getDoubleTy());
    }
    return nullptr;
}

bool store_fp_mem(Ctx& c, const DInsn32& d, const ZydisDecodedOperand& o, Value* dbl) {
    auto& B = c.B;
    Value* addr = c.address(d, o);
    if (o.size == 32U) {
        Value* flt = B.CreateFPTrunc(dbl, B.getFloatTy());
        c.store(addr, B.CreateBitCast(flt, B.getInt32Ty()));
        return true;
    }
    if (o.size == 64U) {
        c.store(addr, B.CreateBitCast(dbl, B.getInt64Ty()));
        return true;
    }
    if (o.size == 80U) {
        Value* raw = B.CreateBitCast(dbl, B.getInt64Ty());
        Value* sign = B.CreateTrunc(B.CreateShl(B.CreateLShr(raw, 63U), 15U), B.getInt16Ty());
        Value* exp11 = B.CreateAnd(B.CreateLShr(raw, 52U), B.getInt64(0x7FFU));
        Value* frac = B.CreateAnd(raw, B.getInt64((1ULL << 52U) - 1ULL));
        Value* normal_m = B.CreateOr(B.CreateShl(frac, 11U), B.getInt64(1ULL << 63U));
        Value* normal_e = B.CreateSelect(B.CreateICmpEQ(exp11, B.getInt64(0x7FFU)), B.getInt64(0x7FFFU),
                                         B.CreateAdd(exp11, B.getInt64(16383U - 1023U)));
        // Subnormal doubles are normal in the extended format; zero stays zero.
        Value* lz = B.CreateBinaryIntrinsic(llvm::Intrinsic::ctlz, frac, B.getFalse());
        Value* is_zero = B.CreateICmpEQ(frac, B.getInt64(0));
        Value* sub_m = B.CreateShl(frac, B.CreateAnd(lz, B.getInt64(63U)));
        Value* sub_e = B.CreateSelect(is_zero, B.getInt64(0), B.CreateSub(B.getInt64(15372U), lz));
        Value* tiny = B.CreateICmpEQ(exp11, B.getInt64(0));
        c.store(addr, B.CreateSelect(tiny, sub_m, normal_m));
        c.store(B.CreateAdd(addr, B.getInt32(8U)),
                B.CreateOr(sign, B.CreateTrunc(B.CreateSelect(tiny, sub_e, normal_e), B.getInt16Ty())));
        return true;
    }
    return false;
}

Value* load_int_mem_as_dbl(Ctx& c, const DInsn32& d, const ZydisDecodedOperand& o) {
    Value* raw = c.load(c.address(d, o), o.size);
    return c.B.CreateSIToFP(raw, c.B.getDoubleTy());
}

// Rounds to an integral value using the control word's RC field (bits 11..10).
Value* round_by_cw(Ctx& c, Value* dbl) {
    auto& B = c.B;
    Value* rc = B.CreateAnd(B.CreateLShr(c.fpu_cw(), 10U), B.getInt16(3U));
    auto un = [&](llvm::Intrinsic::ID id) { return B.CreateUnaryIntrinsic(id, dbl); };
    Value* r = un(llvm::Intrinsic::rint);  // nearest-even: the host default mode
    r = B.CreateSelect(B.CreateICmpEQ(rc, B.getInt16(1U)), un(llvm::Intrinsic::floor), r);
    r = B.CreateSelect(B.CreateICmpEQ(rc, B.getInt16(2U)), un(llvm::Intrinsic::ceil), r);
    return B.CreateSelect(B.CreateICmpEQ(rc, B.getInt16(3U)), un(llvm::Intrinsic::trunc), r);
}

void store_dbl_as_int_mem(Ctx& c, const DInsn32& d, const ZydisDecodedOperand& o, Value* dbl, bool trunc) {
    auto& B = c.B;
    Value* v = trunc ? B.CreateUnaryIntrinsic(llvm::Intrinsic::trunc, dbl) : round_by_cw(c, dbl);
    // NaN and out-of-range values store the "integer indefinite" (only the sign bit set).
    llvm::Type* dt = B.getDoubleTy();
    const double limit = o.size == 16U ? 32768.0 : o.size == 32U ? 2147483648.0 : 9223372036854775808.0;
    Value* fits = B.CreateAnd(B.CreateFCmpOGE(v, llvm::ConstantFP::get(dt, -limit)),
                              B.CreateFCmpOLT(v, llvm::ConstantFP::get(dt, limit)));
    Value* safe = B.CreateSelect(fits, v, llvm::ConstantFP::get(dt, 0.0));
    Value* iv = B.CreateSelect(fits, B.CreateFPToSI(safe, c.ity(o.size)),
                               llvm::ConstantInt::get(c.ity(o.size), 1ULL << (o.size - 1U)));
    c.store(c.address(d, o), iv);
}

void set_x87_cc(Ctx& c, Value* a, Value* b) {
    auto& B = c.B;
    // x87 Status Word condition bits: C0=bit 8, C2=bit 10, C3=bit 14.
    Value* uno = B.CreateFCmpUNO(a, b);
    Value* lt = B.CreateFCmpOLT(a, b);
    Value* eq = B.CreateFCmpOEQ(a, b);
    Value* c0 = B.CreateOr(lt, uno);
    Value* c2 = uno;
    Value* c3 = B.CreateOr(eq, uno);
    Value* cleared = B.CreateAnd(c.fpu_sw(), B.getInt16(static_cast<std::uint16_t>(~0x4500U)));
    Value* bits = B.CreateOr(B.CreateSelect(c0, B.getInt16(0x0100U), B.getInt16(0)),
                  B.CreateOr(B.CreateSelect(c2, B.getInt16(0x0400U), B.getInt16(0)),
                             B.CreateSelect(c3, B.getInt16(0x4000U), B.getInt16(0))));
    c.set_fpu_sw(B.CreateOr(cleared, bits));
}

void set_eflags_fcomi(Ctx& c, Value* a, Value* b) {
    auto& B = c.B;
    Value* uno = B.CreateFCmpUNO(a, b);
    Value* lt = B.CreateFCmpOLT(a, b);
    Value* eq = B.CreateFCmpOEQ(a, b);
    c.set_flag(CF, B.CreateOr(lt, uno));
    c.set_flag(PF, uno);
    c.set_flag(ZF, B.CreateOr(eq, uno));
    c.set_flag(OF, B.getFalse());
    c.set_flag(SF, B.getFalse());
    c.set_flag(AF, B.getFalse());
}

Value* fpu_const(Ctx& c, double val) { return llvm::ConstantFP::get(c.B.getDoubleTy(), val); }

}  // namespace

Lifted lift_x87(Ctx& c, const DInsn32& d) {
    const auto mn = d.ins.mnemonic;
    if (d.ins.meta.category != ZYDIS_CATEGORY_X87_ALU &&
        d.ins.meta.category != ZYDIS_CATEGORY_FCMOV &&
        d.ins.meta.isa_set != ZYDIS_ISA_SET_X87 &&
        mn != ZYDIS_MNEMONIC_FWAIT && mn != ZYDIS_MNEMONIC_FISTTP) {
        return Lifted::not_mine;
    }

    auto& B = c.B;
    switch (mn) {
        case ZYDIS_MNEMONIC_FWAIT:
        case ZYDIS_MNEMONIC_FNOP:
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FNCLEX:
            c.set_fpu_sw(B.CreateAnd(c.fpu_sw(), B.getInt16(0x7F00U)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FNINIT:
            c.set_fpu_cw(B.getInt16(0x037FU));
            c.set_fpu_sw(B.getInt16(0U));
            c.set_fpu_top(B.getInt8(0U));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FNSTCW:
            c.write(d, 0, c.fpu_cw());
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FLDCW:
            c.set_fpu_cw(B.CreateZExtOrTrunc(c.read(d, 0), B.getInt16Ty()));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FNSTSW: {
            // Embed current TOP into bits 13..11 of status word.
            Value* sw = B.CreateAnd(c.fpu_sw(), B.getInt16(static_cast<std::uint16_t>(~0x3800U)));
            Value* top_bits = B.CreateShl(B.CreateZExt(c.fpu_top(), B.getInt16Ty()), 11U);
            c.write(d, 0, B.CreateOr(sw, top_bits));
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_FFREE:
            return Lifted::yes;

        // Constants
        case ZYDIS_MNEMONIC_FLDZ:   c.fpu_push(fpu_const(c, 0.0)); return Lifted::yes;
        case ZYDIS_MNEMONIC_FLD1:   c.fpu_push(fpu_const(c, 1.0)); return Lifted::yes;
        case ZYDIS_MNEMONIC_FLDPI:  c.fpu_push(fpu_const(c, 3.14159265358979323846)); return Lifted::yes;
        case ZYDIS_MNEMONIC_FLDL2E: c.fpu_push(fpu_const(c, 1.44269504088896340736)); return Lifted::yes;
        case ZYDIS_MNEMONIC_FLDL2T: c.fpu_push(fpu_const(c, 3.32192809488736234787)); return Lifted::yes;
        case ZYDIS_MNEMONIC_FLDLG2: c.fpu_push(fpu_const(c, 0.30102999566398119521)); return Lifted::yes;
        case ZYDIS_MNEMONIC_FLDLN2: c.fpu_push(fpu_const(c, 0.69314718055994530942)); return Lifted::yes;

        // Loads / Stores
        case ZYDIS_MNEMONIC_FLD: {
            if (d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                const int idx = st_reg_index(d.ops[0].reg.value);
                if (idx < 0) return Lifted::unsupported;
                Value* v = c.fpu_get(static_cast<unsigned>(idx));
                c.fpu_push(v);
                return Lifted::yes;
            }
            Value* v = load_fp_mem(c, d, d.ops[0]);
            if (v == nullptr) { c.why = "fld unsupported size"; return Lifted::unsupported; }
            c.fpu_push(v);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_FILD:
            c.fpu_push(load_int_mem_as_dbl(c, d, d.ops[0]));
            return Lifted::yes;

        case ZYDIS_MNEMONIC_FST:
        case ZYDIS_MNEMONIC_FSTP: {
            const bool pop = (mn == ZYDIS_MNEMONIC_FSTP);
            Value* v = c.fpu_get(0U);
            if (d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                const int idx = st_reg_index(d.ops[0].reg.value);
                if (idx < 0) return Lifted::unsupported;
                c.fpu_set(static_cast<unsigned>(idx), v);
            } else {
                if (!store_fp_mem(c, d, d.ops[0], v)) {
                    c.why = "fst/fstp unsupported size";
                    return Lifted::unsupported;
                }
            }
            if (pop) (void)c.fpu_pop();
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_FIST:
        case ZYDIS_MNEMONIC_FISTP:
        case ZYDIS_MNEMONIC_FISTTP: {
            Value* v = c.fpu_get(0U);
            store_dbl_as_int_mem(c, d, d.ops[0], v, mn == ZYDIS_MNEMONIC_FISTTP);
            if (mn != ZYDIS_MNEMONIC_FIST) (void)c.fpu_pop();
            return Lifted::yes;
        }

        // Unary ops
        case ZYDIS_MNEMONIC_FCHS:
            c.fpu_set(0U, B.CreateFNeg(c.fpu_get(0U)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FABS:
            c.fpu_set(0U, B.CreateUnaryIntrinsic(llvm::Intrinsic::fabs, c.fpu_get(0U)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FSQRT:
            c.fpu_set(0U, B.CreateUnaryIntrinsic(llvm::Intrinsic::sqrt, c.fpu_get(0U)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FRNDINT:
            c.fpu_set(0U, round_by_cw(c, c.fpu_get(0U)));
            return Lifted::yes;
        case ZYDIS_MNEMONIC_FXCH: {
            int idx = 1;
            if (d.ins.operand_count_visible >= 1 && d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                idx = st_reg_index(d.ops[0].reg.value);
                if (idx < 0) idx = 1;
            }
            Value* a = c.fpu_get(0U);
            Value* b = c.fpu_get(static_cast<unsigned>(idx));
            c.fpu_set(0U, b);
            c.fpu_set(static_cast<unsigned>(idx), a);
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_FTST:
            set_x87_cc(c, c.fpu_get(0U), fpu_const(c, 0.0));
            return Lifted::yes;

        // Binary arithmetic (mem or ST(i))
        case ZYDIS_MNEMONIC_FADD:
        case ZYDIS_MNEMONIC_FADDP:
        case ZYDIS_MNEMONIC_FIADD:
        case ZYDIS_MNEMONIC_FSUB:
        case ZYDIS_MNEMONIC_FSUBP:
        case ZYDIS_MNEMONIC_FISUB:
        case ZYDIS_MNEMONIC_FSUBR:
        case ZYDIS_MNEMONIC_FSUBRP:
        case ZYDIS_MNEMONIC_FISUBR:
        case ZYDIS_MNEMONIC_FMUL:
        case ZYDIS_MNEMONIC_FMULP:
        case ZYDIS_MNEMONIC_FIMUL:
        case ZYDIS_MNEMONIC_FDIV:
        case ZYDIS_MNEMONIC_FDIVP:
        case ZYDIS_MNEMONIC_FIDIV:
        case ZYDIS_MNEMONIC_FDIVR:
        case ZYDIS_MNEMONIC_FDIVRP:
        case ZYDIS_MNEMONIC_FIDIVR: {
            const bool pop = (mn == ZYDIS_MNEMONIC_FADDP || mn == ZYDIS_MNEMONIC_FSUBP ||
                              mn == ZYDIS_MNEMONIC_FSUBRP || mn == ZYDIS_MNEMONIC_FMULP ||
                              mn == ZYDIS_MNEMONIC_FDIVP || mn == ZYDIS_MNEMONIC_FDIVRP);
            const bool is_int = (mn == ZYDIS_MNEMONIC_FIADD || mn == ZYDIS_MNEMONIC_FISUB ||
                                 mn == ZYDIS_MNEMONIC_FISUBR || mn == ZYDIS_MNEMONIC_FIMUL ||
                                 mn == ZYDIS_MNEMONIC_FIDIV || mn == ZYDIS_MNEMONIC_FIDIVR);
            const bool rev = (mn == ZYDIS_MNEMONIC_FSUBR || mn == ZYDIS_MNEMONIC_FSUBRP ||
                              mn == ZYDIS_MNEMONIC_FISUBR || mn == ZYDIS_MNEMONIC_FDIVR ||
                              mn == ZYDIS_MNEMONIC_FDIVRP || mn == ZYDIS_MNEMONIC_FIDIVR);
            unsigned dst_idx = 0U;
            Value* lhs = nullptr;
            Value* rhs = nullptr;
            if (d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                dst_idx = 0U;
                lhs = c.fpu_get(0U);
                rhs = is_int ? load_int_mem_as_dbl(c, d, d.ops[0]) : load_fp_mem(c, d, d.ops[0]);
            } else {
                const int d0 = st_reg_index(d.ops[0].reg.value);
                const int d1 = (d.ins.operand_count >= 2 && d.ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER)
                                   ? st_reg_index(d.ops[1].reg.value)
                                   : 0;
                if (d0 < 0 || d1 < 0) return Lifted::unsupported;
                dst_idx = static_cast<unsigned>(d0);
                lhs = c.fpu_get(static_cast<unsigned>(d0));
                rhs = c.fpu_get(static_cast<unsigned>(d1));
            }
            if (rhs == nullptr) return Lifted::unsupported;
            Value* a = rev ? rhs : lhs;
            Value* b = rev ? lhs : rhs;
            Value* res = nullptr;
            if (mn == ZYDIS_MNEMONIC_FADD || mn == ZYDIS_MNEMONIC_FADDP || mn == ZYDIS_MNEMONIC_FIADD) {
                res = B.CreateFAdd(a, b);
            } else if (mn == ZYDIS_MNEMONIC_FSUB || mn == ZYDIS_MNEMONIC_FSUBP ||
                       mn == ZYDIS_MNEMONIC_FISUB || mn == ZYDIS_MNEMONIC_FSUBR ||
                       mn == ZYDIS_MNEMONIC_FSUBRP || mn == ZYDIS_MNEMONIC_FISUBR) {
                res = B.CreateFSub(a, b);
            } else if (mn == ZYDIS_MNEMONIC_FMUL || mn == ZYDIS_MNEMONIC_FMULP ||
                       mn == ZYDIS_MNEMONIC_FIMUL) {
                res = B.CreateFMul(a, b);
            } else {
                res = B.CreateFDiv(a, b);
            }
            c.fpu_set(dst_idx, res);
            if (pop) (void)c.fpu_pop();
            return Lifted::yes;
        }

        // Comparisons
        case ZYDIS_MNEMONIC_FCOM:
        case ZYDIS_MNEMONIC_FCOMP:
        case ZYDIS_MNEMONIC_FCOMPP:
        case ZYDIS_MNEMONIC_FUCOM:
        case ZYDIS_MNEMONIC_FUCOMP:
        case ZYDIS_MNEMONIC_FUCOMPP:
        case ZYDIS_MNEMONIC_FICOM:
        case ZYDIS_MNEMONIC_FICOMP: {
            Value* a = c.fpu_get(0U);
            Value* b = nullptr;
            if (d.ins.operand_count_visible >= 1 && d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                b = (mn == ZYDIS_MNEMONIC_FICOM || mn == ZYDIS_MNEMONIC_FICOMP)
                        ? load_int_mem_as_dbl(c, d, d.ops[0])
                        : load_fp_mem(c, d, d.ops[0]);
            } else {
                int idx = 1;
                // `fucomp` is the one that also names ST0, first.
                const auto& other = d.ops[d.ins.operand_count_visible >= 2 ? 1 : 0];
                if (d.ins.operand_count_visible >= 1 && other.type == ZYDIS_OPERAND_TYPE_REGISTER) {
                    const int i0 = st_reg_index(other.reg.value);
                    if (i0 >= 0) idx = i0;
                }
                b = c.fpu_get(static_cast<unsigned>(idx));
            }
            if (b == nullptr) return Lifted::unsupported;
            set_x87_cc(c, a, b);
            if (mn == ZYDIS_MNEMONIC_FCOMP || mn == ZYDIS_MNEMONIC_FUCOMP || mn == ZYDIS_MNEMONIC_FICOMP) {
                (void)c.fpu_pop();
            } else if (mn == ZYDIS_MNEMONIC_FCOMPP || mn == ZYDIS_MNEMONIC_FUCOMPP) {
                (void)c.fpu_pop();
                (void)c.fpu_pop();
            }
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_FCOMI:
        case ZYDIS_MNEMONIC_FCOMIP:
        case ZYDIS_MNEMONIC_FUCOMI:
        case ZYDIS_MNEMONIC_FUCOMIP: {
            const int idx = (d.ins.operand_count_visible >= 2) ? st_reg_index(d.ops[1].reg.value)
                                                               : st_reg_index(d.ops[0].reg.value);
            if (idx < 0) return Lifted::unsupported;
            set_eflags_fcomi(c, c.fpu_get(0U), c.fpu_get(static_cast<unsigned>(idx)));
            if (mn == ZYDIS_MNEMONIC_FCOMIP || mn == ZYDIS_MNEMONIC_FUCOMIP) {
                (void)c.fpu_pop();
            }
            return Lifted::yes;
        }
        case ZYDIS_MNEMONIC_FCMOVB:
        case ZYDIS_MNEMONIC_FCMOVE:
        case ZYDIS_MNEMONIC_FCMOVBE:
        case ZYDIS_MNEMONIC_FCMOVU:
        case ZYDIS_MNEMONIC_FCMOVNB:
        case ZYDIS_MNEMONIC_FCMOVNE:
        case ZYDIS_MNEMONIC_FCMOVNBE:
        case ZYDIS_MNEMONIC_FCMOVNU: {
            const int idx = st_reg_index(d.ops[1].reg.value);
            if (idx < 0) return Lifted::unsupported;
            Value* cond = nullptr;
            switch (mn) {
                case ZYDIS_MNEMONIC_FCMOVB:   cond = c.flag(CF); break;
                case ZYDIS_MNEMONIC_FCMOVE:   cond = c.flag(ZF); break;
                case ZYDIS_MNEMONIC_FCMOVBE:  cond = B.CreateOr(c.flag(CF), c.flag(ZF)); break;
                case ZYDIS_MNEMONIC_FCMOVU:   cond = c.flag(PF); break;
                case ZYDIS_MNEMONIC_FCMOVNB:  cond = B.CreateNot(c.flag(CF)); break;
                case ZYDIS_MNEMONIC_FCMOVNE:  cond = B.CreateNot(c.flag(ZF)); break;
                case ZYDIS_MNEMONIC_FCMOVNBE: cond = B.CreateNot(B.CreateOr(c.flag(CF), c.flag(ZF))); break;
                case ZYDIS_MNEMONIC_FCMOVNU:  cond = B.CreateNot(c.flag(PF)); break;
                default: break;
            }
            c.fpu_set(0U, B.CreateSelect(cond, c.fpu_get(static_cast<unsigned>(idx)), c.fpu_get(0U)));
            return Lifted::yes;
        }
        default:
            c.why = std::string("x87 ") + ZydisMnemonicGetString(mn);
            return Lifted::unsupported;
    }
}

}  // namespace obs::recomp::r1
