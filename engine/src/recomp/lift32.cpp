// PE32 (32-bit x86) lifter core: register/flag/x87/arena helpers, 32-bit control flow, and
// Pe32Translator module builder (adapted from OpenWSE2 `lift_r1.cpp`).

#include "lift32.h"

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include <llvm/IR/Verifier.h>

#include "lift32_ctx.h"
#include "llvm_common.h"

namespace obs::recomp {

std::string fn32_symbol(std::uint32_t va) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "obs_fn_%08x", va);
    return buf;
}

namespace r1 {
namespace {

constexpr std::size_t kFlagOffset[kFlagCount] = {cpu_offset::cf, cpu_offset::pf, cpu_offset::af,
                                                 cpu_offset::zf, cpu_offset::sf, cpu_offset::of,
                                                 cpu_offset::df};

bool is_high_byte(ZydisRegister r) {
    return r == ZYDIS_REGISTER_AH || r == ZYDIS_REGISTER_CH || r == ZYDIS_REGISTER_DH ||
           r == ZYDIS_REGISTER_BH;
}

unsigned reg_bits(ZydisRegister r) {
    return static_cast<unsigned>(ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_COMPAT_32, r));
}

bool fn_uses_x87(const DFunction32& fn) {
    for (const auto& [va, d] : fn.insns) {
        (void)va;
        if (d.ins.meta.category == ZYDIS_CATEGORY_X87_ALU ||
            d.ins.meta.isa_set == ZYDIS_ISA_SET_X87) {
            return true;
        }
        const auto m = d.ins.mnemonic;
        if (m == ZYDIS_MNEMONIC_FWAIT || m == ZYDIS_MNEMONIC_FISTTP) {
            return true;
        }
    }
    return false;
}

}  // namespace

Ctx::Ctx(llvm::Module& m, llvm::Function* f, const DFunction32& fn_in, const ImageInfo32& image_in)
    : C(m.getContext()), M(m), B(m.getContext()), F(f), fn(fn_in), image(image_in) {
    state = F->getArg(0);
    uses_x87 = fn_uses_x87(fn_in);
}

int Ctx::gpr_index(ZydisRegister r) {
    const auto cls = ZydisRegisterGetClass(r);
    if (cls != ZYDIS_REGCLASS_GPR8 && cls != ZYDIS_REGCLASS_GPR16 && cls != ZYDIS_REGCLASS_GPR32) {
        return -1;
    }
    const ZydisRegister w = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_COMPAT_32, r);
    if (w < ZYDIS_REGISTER_EAX || w > ZYDIS_REGISTER_EDI) {
        return -1;
    }
    return static_cast<int>(w - ZYDIS_REGISTER_EAX);
}

int Ctx::xmm_index(ZydisRegister r) {
    if (r >= ZYDIS_REGISTER_XMM0 && r <= ZYDIS_REGISTER_XMM7) {
        return static_cast<int>(r - ZYDIS_REGISTER_XMM0);
    }
    return -1;
}

llvm::Value* Ctx::gpr32(int index) { return B.CreateLoad(B.getInt32Ty(), gpr_slot[index]); }

void Ctx::set_gpr32(int index, llvm::Value* v) {
    B.CreateStore(B.CreateZExtOrTrunc(v, B.getInt32Ty()), gpr_slot[index]);
}

llvm::Value* Ctx::gpr(ZydisRegister r) {
    const int idx = gpr_index(r);
    if (idx < 0) return nullptr;
    llvm::Value* v = gpr32(idx);
    if (is_high_byte(r)) {
        return B.CreateTrunc(B.CreateLShr(v, 8), B.getInt8Ty());
    }
    return B.CreateTrunc(v, ity(reg_bits(r)));
}

void Ctx::set_gpr(ZydisRegister r, llvm::Value* v) {
    const int idx = gpr_index(r);
    if (idx < 0 || v == nullptr) return;
    const unsigned w = is_high_byte(r) ? 8U : reg_bits(r);
    v = B.CreateZExtOrTrunc(v, ity(w));
    if (w == 32U) {
        set_gpr32(idx, v);
        return;
    }
    llvm::Value* old = gpr32(idx);
    const unsigned shift = is_high_byte(r) ? 8U : 0U;
    const std::uint32_t mask = (w == 8U ? 0xFFU : 0xFFFFU) << shift;
    llvm::Value* merged = B.CreateOr(B.CreateAnd(old, B.getInt32(~mask)),
                                     B.CreateShl(B.CreateZExt(v, B.getInt32Ty()), shift));
    set_gpr32(idx, merged);
}

llvm::Value* Ctx::xmm_vec(int index) { return B.CreateLoad(v2i64(), xmm_slot[index]); }
llvm::Value* Ctx::xmm(int index) { return B.CreateBitCast(xmm_vec(index), i128()); }

void Ctx::set_xmm(int index, llvm::Value* v) {
    llvm::Type* ty = v->getType();
    if (ty->isVectorTy()) {
        B.CreateStore(B.CreateBitCast(v, v2i64()), xmm_slot[index]);
        return;
    }
    if (ty->isIntegerTy(32)) {
        auto* v4 = llvm::FixedVectorType::get(B.getInt32Ty(), 4);
        llvm::Value* ins = B.CreateInsertElement(llvm::ConstantAggregateZero::get(v4), v, std::uint64_t{0});
        B.CreateStore(B.CreateBitCast(ins, v2i64()), xmm_slot[index]);
        return;
    }
    if (ty->isIntegerTy(64)) {
        llvm::Value* ins = B.CreateInsertElement(llvm::ConstantAggregateZero::get(v2i64()), v, std::uint64_t{0});
        B.CreateStore(ins, xmm_slot[index]);
        return;
    }
    B.CreateStore(B.CreateBitCast(B.CreateZExtOrTrunc(v, i128()), v2i64()), xmm_slot[index]);
}

llvm::Value* Ctx::fpu_top() { return B.CreateLoad(B.getInt8Ty(), fpu_top_slot); }
void Ctx::set_fpu_top(llvm::Value* v8) { B.CreateStore(B.CreateAnd(v8, B.getInt8(7)), fpu_top_slot); }
llvm::Value* Ctx::fpu_sw() { return B.CreateLoad(B.getInt16Ty(), fpu_sw_slot); }
void Ctx::set_fpu_sw(llvm::Value* v16) { B.CreateStore(v16, fpu_sw_slot); }
llvm::Value* Ctx::fpu_cw() { return B.CreateLoad(B.getInt16Ty(), fpu_cw_slot); }
void Ctx::set_fpu_cw(llvm::Value* v16) { B.CreateStore(v16, fpu_cw_slot); }

llvm::Value* Ctx::fpu_get(unsigned st_index) {
    llvm::Value* idx = B.CreateAnd(B.CreateAdd(fpu_top(), B.getInt8(static_cast<std::uint8_t>(st_index))), B.getInt8(7));
    llvm::Value* p = B.CreateInBoundsGEP(llvm::ArrayType::get(B.getDoubleTy(), 8), fpu_st_arr,
                                         {B.getInt32(0), B.CreateZExt(idx, B.getInt32Ty())});
    return B.CreateLoad(B.getDoubleTy(), p);
}

void Ctx::fpu_set(unsigned st_index, llvm::Value* dbl) {
    llvm::Value* idx = B.CreateAnd(B.CreateAdd(fpu_top(), B.getInt8(static_cast<std::uint8_t>(st_index))), B.getInt8(7));
    llvm::Value* p = B.CreateInBoundsGEP(llvm::ArrayType::get(B.getDoubleTy(), 8), fpu_st_arr,
                                         {B.getInt32(0), B.CreateZExt(idx, B.getInt32Ty())});
    B.CreateStore(dbl, p);
}

void Ctx::fpu_push(llvm::Value* dbl) {
    llvm::Value* next_top = B.CreateAnd(B.CreateSub(fpu_top(), B.getInt8(1)), B.getInt8(7));
    set_fpu_top(next_top);
    fpu_set(0U, dbl);
}

llvm::Value* Ctx::fpu_pop() {
    llvm::Value* v = fpu_get(0U);
    llvm::Value* next_top = B.CreateAnd(B.CreateAdd(fpu_top(), B.getInt8(1)), B.getInt8(7));
    set_fpu_top(next_top);
    return v;
}

llvm::Value* Ctx::flag(Flag f) { return B.CreateLoad(B.getInt1Ty(), flag_slot[f]); }
void Ctx::set_flag(Flag f, llvm::Value* v) { B.CreateStore(B.CreateTrunc(v, B.getInt1Ty()), flag_slot[f]); }

void Ctx::set_szp(llvm::Value* result) {
    llvm::Type* t = result->getType();
    llvm::Value* zero = llvm::ConstantInt::get(t, 0);
    set_flag(ZF, B.CreateICmpEQ(result, zero));
    set_flag(SF, B.CreateICmpSLT(result, zero));
    llvm::Value* low8 = B.CreateTrunc(result, B.getInt8Ty());
    llvm::Value* ones = B.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, low8);
    set_flag(PF, B.CreateICmpEQ(B.CreateAnd(ones, B.getInt8(1)), B.getInt8(0)));
}

void Ctx::set_add_flags(llvm::Value* a, llvm::Value* b, llvm::Value* r, llvm::Value* carry_in) {
    set_szp(r);
    llvm::Type* t = a->getType();
    llvm::Value* cf = carry_in == nullptr
                          ? B.CreateICmpULT(r, a)
                          : B.CreateSelect(carry_in, B.CreateICmpULE(r, a), B.CreateICmpULT(r, a));
    set_flag(CF, cf);
    llvm::Value* zero = llvm::ConstantInt::get(t, 0);
    llvm::Value* ovf = B.CreateICmpSLT(B.CreateAnd(B.CreateXor(a, r), B.CreateXor(b, r)), zero);
    set_flag(OF, ovf);
    llvm::Value* af_bits = B.CreateAnd(B.CreateXor(B.CreateXor(a, b), r), llvm::ConstantInt::get(t, 0x10));
    set_flag(AF, B.CreateICmpNE(af_bits, zero));
}

void Ctx::set_sub_flags(llvm::Value* a, llvm::Value* b, llvm::Value* r, llvm::Value* borrow_in) {
    set_szp(r);
    llvm::Type* t = a->getType();
    llvm::Value* cf = borrow_in == nullptr
                          ? B.CreateICmpULT(a, b)
                          : B.CreateSelect(borrow_in, B.CreateICmpULE(a, b), B.CreateICmpULT(a, b));
    set_flag(CF, cf);
    llvm::Value* zero = llvm::ConstantInt::get(t, 0);
    llvm::Value* ovf = B.CreateICmpSLT(B.CreateAnd(B.CreateXor(a, b), B.CreateXor(a, r)), zero);
    set_flag(OF, ovf);
    llvm::Value* af_bits = B.CreateAnd(B.CreateXor(B.CreateXor(a, b), r), llvm::ConstantInt::get(t, 0x10));
    set_flag(AF, B.CreateICmpNE(af_bits, zero));
}

void Ctx::set_logic_flags(llvm::Value* r) {
    set_szp(r);
    set_flag(CF, B.getFalse());
    set_flag(OF, B.getFalse());
}

llvm::Value* Ctx::condition(ZydisMnemonic m) {
    std::string s = ZydisMnemonicGetString(m);
    for (const char* p : {"cmov", "set", "j"}) {
        const std::size_t n = std::strlen(p);
        if (s.rfind(p, 0) == 0) {
            s = s.substr(n);
            break;
        }
    }
    auto ne = [&](llvm::Value* v) { return B.CreateNot(v); };
    if (s == "o") return flag(OF);
    if (s == "no") return ne(flag(OF));
    if (s == "b") return flag(CF);
    if (s == "nb") return ne(flag(CF));
    if (s == "z") return flag(ZF);
    if (s == "nz") return ne(flag(ZF));
    if (s == "be") return B.CreateOr(flag(CF), flag(ZF));
    if (s == "nbe") return ne(B.CreateOr(flag(CF), flag(ZF)));
    if (s == "s") return flag(SF);
    if (s == "ns") return ne(flag(SF));
    if (s == "p") return flag(PF);
    if (s == "np") return ne(flag(PF));
    if (s == "l") return B.CreateICmpNE(flag(SF), flag(OF));
    if (s == "nl") return B.CreateICmpEQ(flag(SF), flag(OF));
    if (s == "le") return B.CreateOr(flag(ZF), B.CreateICmpNE(flag(SF), flag(OF)));
    if (s == "nle") return B.CreateAnd(ne(flag(ZF)), B.CreateICmpEQ(flag(SF), flag(OF)));
    return nullptr;
}

llvm::Value* Ctx::state_ptr(std::size_t offset) {
    return B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), state, offset);
}

llvm::Value* Ctx::address(const DInsn32&, const ZydisDecodedOperand& o) {
    llvm::Value* a =
        B.getInt32(o.mem.disp.has_displacement ? static_cast<std::uint32_t>(o.mem.disp.value) : 0U);
    if (o.mem.base != ZYDIS_REGISTER_NONE) {
        a = B.CreateAdd(a, B.CreateZExtOrTrunc(gpr(o.mem.base), B.getInt32Ty()));
    }
    if (o.mem.index != ZYDIS_REGISTER_NONE) {
        llvm::Value* idx = B.CreateZExtOrTrunc(gpr(o.mem.index), B.getInt32Ty());
        a = B.CreateAdd(a, B.CreateMul(idx, B.getInt32(o.mem.scale)));
    }
    if (o.mem.segment == ZYDIS_REGISTER_FS) {
        // 32-bit Win32 TEB is `fs:`: fast path reads `CpuState::teb` directly.
        llvm::Value* teb = B.CreateLoad(B.getInt32Ty(), state_ptr(cpu_offset::teb));
        llvm::BasicBlock* from = B.GetInsertBlock();
        llvm::BasicBlock* slow = llvm::BasicBlock::Create(C, "fs_hook", F);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(C, "fs_base", F);
        B.CreateCondBr(B.CreateICmpNE(teb, B.getInt32(0)), done, slow);
        B.SetInsertPoint(slow);
        flush();
        llvm::Value* hooked = call_hook(offsetof(RuntimeHooks, segment_base), {B.getInt32(4)},
                                        {B.getInt32Ty()}, B.getInt32Ty());
        reload();
        llvm::BasicBlock* slow_end = B.GetInsertBlock();
        B.CreateBr(done);
        B.SetInsertPoint(done);
        llvm::PHINode* base = B.CreatePHI(B.getInt32Ty(), 2);
        base->addIncoming(teb, from);
        base->addIncoming(hooked, slow_end);
        a = B.CreateAdd(a, base);
    } else if (o.mem.segment == ZYDIS_REGISTER_GS) {
        flush();
        llvm::Value* base = call_hook(offsetof(RuntimeHooks, segment_base), {B.getInt32(5)},
                                      {B.getInt32Ty()}, B.getInt32Ty());
        reload();
        a = B.CreateAdd(a, base);
    }
    return a;
}

// Always-on 4 GiB arena addressing: emits `arena_base + zext32(guest_va)` -> ARM64 `ADD Xd, Xbase, Waddr, UXTW`.
llvm::Value* Ctx::host_ptr(llvm::Value* guest_addr) {
    llvm::Value* a32 = B.CreateZExtOrTrunc(guest_addr, B.getInt32Ty());
    llvm::Value* a64 = B.CreateZExt(a32, B.getInt64Ty());
    llvm::Value* host_va = B.CreateAdd(arena_base, a64);
    return B.CreateIntToPtr(host_va, ptr());
}

llvm::Value* Ctx::load(llvm::Value* guest_addr, unsigned bits_in, Mem) {
    llvm::LoadInst* l = B.CreateLoad(ity(bits_in), host_ptr(guest_addr));
    l->setAlignment(llvm::Align(1));
    return l;
}

llvm::Value* Ctx::load_vec128(llvm::Value* guest_addr, Mem) {
    llvm::LoadInst* l = B.CreateLoad(v2i64(), host_ptr(guest_addr));
    l->setAlignment(llvm::Align(1));
    return l;
}

void Ctx::store(llvm::Value* guest_addr, llvm::Value* v, Mem) {
    llvm::StoreInst* s = B.CreateStore(v, host_ptr(guest_addr));
    s->setAlignment(llvm::Align(1));
}

llvm::Value* Ctx::read(const DInsn32& d, int i) {
    const ZydisDecodedOperand& o = d.ops[i];
    if (o.type == ZYDIS_OPERAND_TYPE_REGISTER) {
        return gpr(o.reg.value);
    }
    if (o.type == ZYDIS_OPERAND_TYPE_MEMORY) {
        return load(address(d, o), o.size);
    }
    if (o.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
        return llvm::ConstantInt::get(ity(o.size), o.imm.value.u);
    }
    return nullptr;
}

void Ctx::write(const DInsn32& d, int i, llvm::Value* v) {
    const ZydisDecodedOperand& o = d.ops[i];
    if (o.type == ZYDIS_OPERAND_TYPE_REGISTER) {
        set_gpr(o.reg.value, v);
    } else if (o.type == ZYDIS_OPERAND_TYPE_MEMORY) {
        store(address(d, o), B.CreateZExtOrTrunc(v, ity(o.size)));
    }
}

void Ctx::flush() {
    for (int i = 0; i < 8; ++i) {
        B.CreateStore(gpr32(i), state_ptr(cpu_offset::gpr + static_cast<std::size_t>(i) * 4U));
    }
    for (int i = 0; i < kFlagCount; ++i) {
        B.CreateStore(B.CreateZExt(flag(static_cast<Flag>(i)), B.getInt8Ty()),
                      state_ptr(kFlagOffset[i]));
    }
    for (int i = 0; i < 8; ++i) {
        llvm::StoreInst* s =
            B.CreateStore(xmm_vec(i), state_ptr(cpu_offset::xmm + static_cast<std::size_t>(i) * 16U));
        s->setAlignment(llvm::Align(16));
    }
    if (uses_x87) {
        for (int i = 0; i < 8; ++i) {
            llvm::Value* p = B.CreateInBoundsGEP(llvm::ArrayType::get(B.getDoubleTy(), 8),
                                                 fpu_st_arr, {B.getInt32(0), B.getInt32(i)});
            B.CreateStore(B.CreateLoad(B.getDoubleTy(), p),
                          state_ptr(cpu_offset::fpu_st + static_cast<std::size_t>(i) * 8U));
        }
        B.CreateStore(fpu_cw(), state_ptr(cpu_offset::fpu_cw));
        B.CreateStore(fpu_sw(), state_ptr(cpu_offset::fpu_sw));
        B.CreateStore(fpu_top(), state_ptr(cpu_offset::fpu_top));
    }
}

void Ctx::reload() {
    for (int i = 0; i < 8; ++i) {
        set_gpr32(i, B.CreateLoad(B.getInt32Ty(),
                                  state_ptr(cpu_offset::gpr + static_cast<std::size_t>(i) * 4U)));
    }
    for (int i = 0; i < kFlagCount; ++i) {
        llvm::Value* b = B.CreateLoad(B.getInt8Ty(), state_ptr(kFlagOffset[i]));
        set_flag(static_cast<Flag>(i), B.CreateICmpNE(b, B.getInt8(0)));
    }
    for (int i = 0; i < 8; ++i) {
        llvm::LoadInst* l = B.CreateLoad(v2i64(), state_ptr(cpu_offset::xmm + static_cast<std::size_t>(i) * 16U));
        l->setAlignment(llvm::Align(16));
        B.CreateStore(l, xmm_slot[i]);
    }
    if (uses_x87) {
        for (int i = 0; i < 8; ++i) {
            llvm::Value* d = B.CreateLoad(B.getDoubleTy(),
                                          state_ptr(cpu_offset::fpu_st + static_cast<std::size_t>(i) * 8U));
            llvm::Value* p = B.CreateInBoundsGEP(llvm::ArrayType::get(B.getDoubleTy(), 8),
                                                 fpu_st_arr, {B.getInt32(0), B.getInt32(i)});
            B.CreateStore(d, p);
        }
        set_fpu_cw(B.CreateLoad(B.getInt16Ty(), state_ptr(cpu_offset::fpu_cw)));
        set_fpu_sw(B.CreateLoad(B.getInt16Ty(), state_ptr(cpu_offset::fpu_sw)));
        set_fpu_top(B.CreateLoad(B.getInt8Ty(), state_ptr(cpu_offset::fpu_top)));
    }
}

llvm::CallInst* Ctx::call_hook(std::size_t offset, llvm::ArrayRef<llvm::Value*> extra,
                               llvm::ArrayRef<llvm::Type*> extra_types, llvm::Type* ret) {
    llvm::Value* hooks = B.CreateLoad(ptr(), state_ptr(cpu_offset::hooks));
    llvm::Value* fn_ptr = B.CreateLoad(ptr(), B.CreateConstInBoundsGEP1_64(B.getInt8Ty(), hooks, offset));
    std::vector<llvm::Type*> params{ptr()};
    params.insert(params.end(), extra_types.begin(), extra_types.end());
    std::vector<llvm::Value*> args{state};
    args.insert(args.end(), extra.begin(), extra.end());
    auto* fty = llvm::FunctionType::get(ret != nullptr ? ret : B.getVoidTy(), params, false);
    return B.CreateCall(fty, fn_ptr, args);
}

void Ctx::emit_unsupported(std::uint32_t va, const std::string& what) {
    flush();
    llvm::Value* str = B.CreateGlobalStringPtr(what);
    call_hook(offsetof(RuntimeHooks, unsupported), {B.getInt32(va), str}, {B.getInt32Ty(), ptr()});
    B.CreateRetVoid();
}

}  // namespace r1

// =========================================================================================
// Pe32Translator
// =========================================================================================

struct Pe32Translator::Impl {
    ImageInfo32 image;
    std::unique_ptr<llvm::LLVMContext> ctx;
    std::unique_ptr<llvm::Module> mod;
    std::string init_error;
    std::map<std::uint32_t, llvm::Function*> declared;
    std::vector<std::uint32_t> defined_vas;
    LiftReport32 report;
    double total_lift_ms = 0.0;

    llvm::FunctionType* guest_fn_ty() const {
        auto* ptr_ty = llvm::PointerType::getUnqual(*ctx);
        return llvm::FunctionType::get(llvm::Type::getVoidTy(*ctx), {ptr_ty}, false);
    }

    void reset_module() {
        mod.reset();  // Must destroy Module before replacing its owning LLVMContext!
        ctx = std::make_unique<llvm::LLVMContext>();
        mod = std::make_unique<llvm::Module>("obs_recomp32", *ctx);
        declared.clear();
        defined_vas.clear();
    }

    llvm::Function* get_or_declare(std::uint32_t va) {
        auto it = declared.find(va);
        if (it != declared.end()) return it->second;
        auto* f = llvm::Function::Create(guest_fn_ty(), llvm::Function::ExternalLinkage,
                                         fn32_symbol(va), *mod);
        declared[va] = f;
        return f;
    }

    bool lift_one(const DFunction32& fn, std::string* why_out) {
        ++report.attempted;
        llvm::Function* F = get_or_declare(fn.entry);
        if (!F->empty()) {
            return true;
        }
        r1::Ctx c(*mod, F, fn, image);
        auto& B = c.B;

        llvm::BasicBlock* entry_bb = llvm::BasicBlock::Create(c.C, "entry", F);
        B.SetInsertPoint(entry_bb);
        for (int i = 0; i < 8; ++i) {
            c.gpr_slot[i] = B.CreateAlloca(B.getInt32Ty());
        }
        for (int i = 0; i < r1::kFlagCount; ++i) {
            c.flag_slot[i] = B.CreateAlloca(B.getInt1Ty());
        }
        for (int i = 0; i < 8; ++i) {
            c.xmm_slot[i] = B.CreateAlloca(c.v2i64());
            c.xmm_slot[i]->setAlignment(llvm::Align(16));
        }
        if (c.uses_x87) {
            c.fpu_st_arr = B.CreateAlloca(llvm::ArrayType::get(B.getDoubleTy(), 8));
            c.fpu_top_slot = B.CreateAlloca(B.getInt8Ty());
            c.fpu_sw_slot = B.CreateAlloca(B.getInt16Ty());
            c.fpu_cw_slot = B.CreateAlloca(B.getInt16Ty());
        }
        c.arena_base = B.CreateLoad(B.getInt64Ty(), c.state_ptr(cpu_offset::arena_base));
        c.reload();

        if (!fn.error.empty()) {
            c.emit_unsupported(fn.entry, fn.error);
            if (why_out != nullptr) *why_out = fn.error;
            ++report.unsupported[fn.error];
            defined_vas.push_back(fn.entry);
            return false;
        }

        // Create basic blocks for every block leader.
        std::map<std::uint32_t, llvm::BasicBlock*> blocks;
        for (const std::uint32_t leader : fn.block_starts) {
            char bname[32];
            std::snprintf(bname, sizeof(bname), "bb_%08x", leader);
            blocks[leader] = llvm::BasicBlock::Create(c.C, bname, F);
        }
        B.CreateBr(blocks[fn.entry]);

        // Index jump tables by jmp VA.
        std::map<std::uint32_t, const JumpTable32*> jt_by_va;
        for (const auto& jt : fn.jump_tables) {
            jt_by_va[jt.jmp_va] = &jt;
        }

        auto is_iat_slot = [&](const DInsn32& d, std::uint32_t& slot_va) -> bool {
            if (d.ins.operand_count_visible < 1 || d.ops[0].type != ZYDIS_OPERAND_TYPE_MEMORY) {
                return false;
            }
            const auto& m = d.ops[0].mem;
            if (m.base != ZYDIS_REGISTER_NONE || m.index != ZYDIS_REGISTER_NONE || !m.disp.has_displacement) {
                return false;
            }
            const std::uint32_t va = static_cast<std::uint32_t>(m.disp.value);
            if (image.iat_begin < image.iat_end && va >= image.iat_begin && va < image.iat_end) {
                slot_va = va;
                return true;
            }
            return false;
        };

        auto emit_dispatch = [&](llvm::Value* target_va) {
            c.flush();
            c.call_hook(offsetof(RuntimeHooks, dispatch), {target_va}, {B.getInt32Ty()});
            c.reload();
        };

        bool ok = true;
        std::string first_err;

        for (auto it = blocks.begin(); it != blocks.end(); ++it) {
            std::uint32_t va = it->first;
            B.SetInsertPoint(it->second);

            while (true) {
                const DInsn32* dp = fn.at(va);
                if (dp == nullptr) {
                    c.emit_unsupported(va, "missing instruction in CFG");
                    ok = false;
                    if (first_err.empty()) first_err = "missing instruction in CFG";
                    break;
                }
                const DInsn32& d = *dp;

                if (insn32_is_trap(d)) {
                    ++report.traps;
                    c.emit_unsupported(d.va, std::string("trap ") + ZydisMnemonicGetString(d.ins.mnemonic));
                    break;
                }
                if (const char* ext = insn32_gated_ext(d)) {
                    ++report.gated[ext];
                    c.emit_unsupported(d.va, std::string("gated ") + ext);
                    break;
                }

                // Special CPU / system instructions.
                if (d.ins.mnemonic == ZYDIS_MNEMONIC_CPUID) {
                    c.flush();
                    c.call_hook(offsetof(RuntimeHooks, cpuid), {}, {});
                    c.reload();
                } else if (d.ins.mnemonic == ZYDIS_MNEMONIC_RDTSC) {
                    c.set_gpr32(0, B.getInt32(0));
                    c.set_gpr32(2, B.getInt32(0));
                } else if (d.ins.meta.category == ZYDIS_CATEGORY_RET) {
                    llvm::Value* esp = c.gpr32(4);
                    llvm::Value* ret_va = c.load(esp, 32U, r1::Mem::stack);
                    std::uint32_t pop_extra = 0U;
                    if (d.ins.operand_count_visible >= 1 && d.ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                        pop_extra = static_cast<std::uint32_t>(d.ops[0].imm.value.u);
                    }
                    c.set_gpr32(4, B.CreateAdd(esp, B.getInt32(4U + pop_extra)));
                    B.CreateStore(ret_va, c.state_ptr(cpu_offset::eip));
                    c.flush();
                    B.CreateRetVoid();
                    break;
                } else if (d.ins.meta.category == ZYDIS_CATEGORY_CALL) {
                    // Push 32-bit return address.
                    llvm::Value* new_esp = B.CreateSub(c.gpr32(4), B.getInt32(4U));
                    c.set_gpr32(4, new_esp);
                    c.store(new_esp, B.getInt32(d.next()), r1::Mem::stack);

                    std::uint32_t iat_slot = 0U;
                    if (d.ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                        ZyanU64 t = 0;
                        ZydisCalcAbsoluteAddress(&d.ins, &d.ops[0], d.va, &t);
                        const std::uint32_t target = static_cast<std::uint32_t>(t);
                        auto dit = declared.find(target);
                        if (dit != declared.end()) {
                            c.flush();
                            B.CreateCall(dit->second, {c.state});
                            c.reload();
                        } else {
                            emit_dispatch(B.getInt32(target));
                        }
                    } else if (is_iat_slot(d, iat_slot)) {
                        c.flush();
                        c.call_hook(offsetof(RuntimeHooks, import_call), {B.getInt32(iat_slot)},
                                    {B.getInt32Ty()});
                        c.reload();
                    } else {
                        llvm::Value* target = c.read(d, 0);
                        if (target == nullptr) {
                            c.emit_unsupported(d.va, "indirect call non-GPR/far");
                            ok = false;
                            if (first_err.empty()) first_err = "indirect call non-GPR/far";
                            break;
                        }
                        emit_dispatch(B.CreateZExtOrTrunc(target, B.getInt32Ty()));
                    }
                } else if (d.ins.meta.category == ZYDIS_CATEGORY_COND_BR) {
                    ZyanU64 t = 0;
                    ZydisCalcAbsoluteAddress(&d.ins, &d.ops[0], d.va, &t);
                    const std::uint32_t tgt = static_cast<std::uint32_t>(t);
                    llvm::Value* cond = nullptr;
                    if (d.ins.mnemonic == ZYDIS_MNEMONIC_JECXZ) {
                        cond = B.CreateICmpEQ(c.gpr32(1), B.getInt32(0));
                    } else if (d.ins.mnemonic == ZYDIS_MNEMONIC_LOOP ||
                               d.ins.mnemonic == ZYDIS_MNEMONIC_LOOPE ||
                               d.ins.mnemonic == ZYDIS_MNEMONIC_LOOPNE) {
                        llvm::Value* next_ecx = B.CreateSub(c.gpr32(1), B.getInt32(1));
                        c.set_gpr32(1, next_ecx);
                        cond = B.CreateICmpNE(next_ecx, B.getInt32(0));
                        if (d.ins.mnemonic == ZYDIS_MNEMONIC_LOOPE) {
                            cond = B.CreateAnd(cond, c.flag(r1::ZF));
                        } else if (d.ins.mnemonic == ZYDIS_MNEMONIC_LOOPNE) {
                            cond = B.CreateAnd(cond, B.CreateNot(c.flag(r1::ZF)));
                        }
                    } else {
                        cond = c.condition(d.ins.mnemonic);
                    }
                    auto bit_t = blocks.find(tgt);
                    auto bit_f = blocks.find(d.next());
                    if (cond != nullptr && bit_t != blocks.end() && bit_f != blocks.end()) {
                        B.CreateCondBr(cond, bit_t->second, bit_f->second);
                    } else {
                        c.emit_unsupported(d.va, std::string("cond_br ") + ZydisMnemonicGetString(d.ins.mnemonic));
                        ok = false;
                        if (first_err.empty()) first_err = ZydisMnemonicGetString(d.ins.mnemonic);
                    }
                    break;
                } else if (d.ins.meta.category == ZYDIS_CATEGORY_UNCOND_BR) {
                    std::uint32_t iat_slot = 0U;
                    if (d.ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                        ZyanU64 t = 0;
                        ZydisCalcAbsoluteAddress(&d.ins, &d.ops[0], d.va, &t);
                        const std::uint32_t tgt = static_cast<std::uint32_t>(t);
                        auto bit = blocks.find(tgt);
                        if (bit != blocks.end()) {
                            B.CreateBr(bit->second);
                        } else {
                            auto dit = declared.find(tgt);
                            if (dit != declared.end()) {
                                c.flush();
                                B.CreateCall(dit->second, {c.state});
                            } else {
                                c.flush();
                                c.call_hook(offsetof(RuntimeHooks, dispatch), {B.getInt32(tgt)},
                                            {B.getInt32Ty()});
                            }
                            B.CreateRetVoid();
                        }
                    } else if (is_iat_slot(d, iat_slot)) {
                        c.flush();
                        c.call_hook(offsetof(RuntimeHooks, import_call), {B.getInt32(iat_slot)},
                                    {B.getInt32Ty()});
                        B.CreateRetVoid();
                    } else if (auto jtit = jt_by_va.find(d.va); jtit != jt_by_va.end()) {
                        llvm::Value* target = B.CreateZExtOrTrunc(c.read(d, 0), B.getInt32Ty());
                        llvm::BasicBlock* def_bb = llvm::BasicBlock::Create(c.C, "sw_default", F);
                        std::set<std::uint32_t> unique_targets(jtit->second->targets.begin(),
                                                               jtit->second->targets.end());
                        llvm::SwitchInst* sw = B.CreateSwitch(target, def_bb,
                                                              static_cast<unsigned>(unique_targets.size()));
                        for (const std::uint32_t tgt : unique_targets) {
                            auto bit = blocks.find(tgt);
                            if (bit != blocks.end()) {
                                sw->addCase(B.getInt32(tgt), bit->second);
                            }
                        }
                        B.SetInsertPoint(def_bb);
                        emit_dispatch(target);
                        B.CreateRetVoid();
                    } else {
                        llvm::Value* raw_target = c.read(d, 0);
                        if (raw_target == nullptr) {
                            c.emit_unsupported(d.va, "indirect jmp non-GPR/far");
                            ok = false;
                            if (first_err.empty()) first_err = "indirect jmp non-GPR/far";
                            break;
                        }
                        llvm::Value* target = B.CreateZExtOrTrunc(raw_target, B.getInt32Ty());
                        c.flush();
                        c.call_hook(offsetof(RuntimeHooks, dispatch), {target}, {B.getInt32Ty()});
                        B.CreateRetVoid();
                    }
                    break;
                } else {
                    r1::Lifted r = r1::lift_string(c, d);
                    if (r == r1::Lifted::not_mine) r = r1::lift_x87(c, d);
                    if (r == r1::Lifted::not_mine) r = r1::lift_int(c, d);
                    if (r == r1::Lifted::not_mine) r = r1::lift_sse(c, d);
                    if (r != r1::Lifted::yes) {
                        const std::string reason =
                            c.why.empty() ? std::string(ZydisMnemonicGetString(d.ins.mnemonic)) : c.why;
                        c.emit_unsupported(d.va, reason);
                        ok = false;
                        if (first_err.empty()) first_err = reason;
                        break;
                    }
                }

                // Fall through to next instruction; if it's a block leader, branch to it.
                const std::uint32_t next_va = d.next();
                auto next_bb = blocks.find(next_va);
                if (next_bb != blocks.end()) {
                    B.CreateBr(next_bb->second);
                    break;
                }
                va = next_va;
            }
        }

        if (ok) {
            ++report.lifted;
        } else {
            ++report.unsupported[first_err];
            if (why_out != nullptr) *why_out = first_err;
        }
        defined_vas.push_back(fn.entry);
        return ok;
    }

    void emit_dispatch_table() {
        auto* i32 = llvm::Type::getInt32Ty(*ctx);
        auto* i64 = llvm::Type::getInt64Ty(*ctx);
        auto* ptr_ty = llvm::PointerType::getUnqual(*ctx);
        // Matches `obs::recomp::FnRow { uint32_t va; uint32_t pad; GuestFn fn; }`.
        auto* row_ty = llvm::StructType::get(*ctx, {i32, i32, ptr_ty});
        std::vector<llvm::Constant*> rows;
        rows.reserve(defined_vas.size());
        for (const std::uint32_t va : defined_vas) {
            rows.push_back(llvm::ConstantStruct::get(
                row_ty, {llvm::ConstantInt::get(i32, va), llvm::ConstantInt::get(i32, 0),
                         declared[va]}));
        }
        auto* arr_ty = llvm::ArrayType::get(row_ty, rows.size());
        new llvm::GlobalVariable(*mod, arr_ty, true, llvm::GlobalValue::ExternalLinkage,
                                 llvm::ConstantArray::get(arr_ty, rows), "obs_fn_table");
        new llvm::GlobalVariable(*mod, i64, true, llvm::GlobalValue::ExternalLinkage,
                                 llvm::ConstantInt::get(i64, rows.size()), "obs_fn_table_count");
    }
};

Pe32Translator::Pe32Translator(const ImageInfo32& image) : impl_(std::make_unique<Impl>()) {
    impl_->image = image;
    const auto t = llvm_common::make_target(2);
    impl_->init_error = t.error;
    impl_->reset_module();
}

Pe32Translator::~Pe32Translator() = default;
const std::string& Pe32Translator::init_error() const noexcept { return impl_->init_error; }
const LiftReport32& Pe32Translator::report() const noexcept { return impl_->report; }
double Pe32Translator::total_lift_ms() const noexcept { return impl_->total_lift_ms; }

void Pe32Translator::declare(const std::vector<std::uint32_t>& entries) {
    for (const std::uint32_t va : entries) {
        (void)impl_->get_or_declare(va);
    }
}

bool Pe32Translator::lift(const DFunction32& fn, std::string* why) {
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = impl_->lift_one(fn, why);
    impl_->total_lift_ms +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return ok;
}

void Pe32Translator::discard() { impl_->reset_module(); }

bool Pe32Translator::emit_object(int opt_level, std::vector<char>& object,
                                 TranslateTimings* timings, std::string* error,
                                 std::string* ir_hash) {
    const auto t = llvm_common::make_target(opt_level);
    if (!t.tm) {
        if (error != nullptr) *error = t.error;
        return false;
    }
    impl_->emit_dispatch_table();
    if (ir_hash != nullptr) {
        *ir_hash = llvm_common::module_hash(*impl_->mod);
    }
    if (timings != nullptr) {
        *timings = TranslateTimings{};
        timings->lift_ms = impl_->total_lift_ms;
    }
    const bool ok =
        llvm_common::optimize_and_emit(*impl_->mod, *t.tm, opt_level, object, timings, error);
    impl_->reset_module();
    return ok;
}

}  // namespace obs::recomp
