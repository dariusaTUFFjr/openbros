// Internal context shared by the PE32 instruction-family lifters:
//   - lift32_int.cpp    (32-bit integer, ALU, flags, shifts, mul/div, bit ops, atomics)
//   - lift32_x87.cpp    (x87 FPU stack st[0..7], comparisons, conversions, status/control word)
//   - lift32_sse.cpp    (SSE/SSE2/SSE3/SSSE3/SSE4.1 scalar & packed vector ops)
//   - lift32_string.cpp (movs/stos/lods/cmps/scas with rep/repe/repne)

#pragma once

#include <cstdint>
#include <string>

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Module.h>

#include "discover32.h"
#include "lift32.h"
#include "obs/recomp/cpu_state.h"

namespace obs::recomp::r1 {

enum class Lifted { yes, not_mine, unsupported };
enum class Mem { automatic, stack, shared };
enum Flag : int { CF = 0, PF, AF, ZF, SF, OF, DF, kFlagCount };

class Ctx {
public:
    Ctx(llvm::Module& m, llvm::Function* f, const DFunction32& fn, const ImageInfo32& image);

    llvm::LLVMContext& C;
    llvm::Module& M;
    llvm::IRBuilder<> B;
    llvm::Function* F;
    const DFunction32& fn;
    const ImageInfo32& image;
    llvm::Value* state = nullptr;
    llvm::Value* arena_base = nullptr;  // loaded once in entry block from CpuState::arena_base
    std::string why;

    // --- types ---------------------------------------------------------------------------
    llvm::IntegerType* ity(unsigned bits) { return B.getIntNTy(bits); }
    llvm::Type* i128() { return B.getInt128Ty(); }
    llvm::FixedVectorType* v2i64() { return llvm::FixedVectorType::get(B.getInt64Ty(), 2); }
    llvm::Type* ptr() { return llvm::PointerType::getUnqual(C); }

    // --- 32-bit GPRs & XMMs --------------------------------------------------------------
    llvm::Value* gpr(ZydisRegister r);
    void set_gpr(ZydisRegister r, llvm::Value* v);
    llvm::Value* gpr32(int index);
    void set_gpr32(int index, llvm::Value* v);
    static int gpr_index(ZydisRegister r);  // 0..7 (eax..edi), or -1

    llvm::Value* xmm_vec(int index);
    llvm::Value* xmm(int index);
    void set_xmm(int index, llvm::Value* v);
    static int xmm_index(ZydisRegister r);  // 0..7, or -1

    // --- x87 FPU stack (st[0..7], top, sw, cw) -------------------------------------------
    llvm::Value* fpu_top();
    void set_fpu_top(llvm::Value* v8);
    llvm::Value* fpu_sw();
    void set_fpu_sw(llvm::Value* v16);
    llvm::Value* fpu_cw();
    void set_fpu_cw(llvm::Value* v16);
    llvm::Value* fpu_get(unsigned st_index);
    void fpu_set(unsigned st_index, llvm::Value* dbl);
    void fpu_push(llvm::Value* dbl);
    llvm::Value* fpu_pop();

    // --- flags ---------------------------------------------------------------------------
    llvm::Value* flag(Flag f);
    void set_flag(Flag f, llvm::Value* v);
    void set_szp(llvm::Value* result);
    void set_add_flags(llvm::Value* a, llvm::Value* b, llvm::Value* r, llvm::Value* carry_in = nullptr);
    void set_sub_flags(llvm::Value* a, llvm::Value* b, llvm::Value* r, llvm::Value* borrow_in = nullptr);
    void set_logic_flags(llvm::Value* r);
    llvm::Value* condition(ZydisMnemonic m);

    // --- 32-bit arena-based operands & memory --------------------------------------------
    llvm::Value* address(const DInsn32& d, const ZydisDecodedOperand& o);  // returns i32 guest VA
    llvm::Value* host_ptr(llvm::Value* guest_addr);                        // arena_base + zext32(va)
    llvm::Value* load(llvm::Value* guest_addr, unsigned bits, Mem kind = Mem::automatic);
    llvm::Value* load_vec128(llvm::Value* guest_addr, Mem kind = Mem::automatic);
    void store(llvm::Value* guest_addr, llvm::Value* v, Mem kind = Mem::automatic);
    // Set by `address()` when the operand is esp-relative (or ebp-relative in a function with an
    // ebp frame) and consumed by the next access: private stack accesses need no ordering.
    bool last_address_stack = false;
    bool ebp_is_frame = false;
    bool single_thread = false;  // see `ImageInfo32::single_thread`

    llvm::Value* read(const DInsn32& d, int i);
    void write(const DInsn32& d, int i, llvm::Value* v);
    unsigned bits(const DInsn32& d, int i) const { return d.ops[i].size; }

    // --- state and hooks -----------------------------------------------------------------
    llvm::Value* state_ptr(std::size_t offset);
    void flush();
    void reload(bool after_call = true);
    // Call once the function is complete. A register that it never changes itself holds what the state holds,
    // from the entry on and after every call: takes out the writes of such registers to the state.
    void drop_unchanged_stores();
    llvm::CallInst* call_hook(std::size_t offset, llvm::ArrayRef<llvm::Value*> extra,
                              llvm::ArrayRef<llvm::Type*> extra_types, llvm::Type* ret = nullptr);
    void emit_unsupported(std::uint32_t va, const std::string& what);

    // Entry-block allocas (promoted to SSA registers by LLVM SROA/Mem2Reg).
    llvm::AllocaInst* gpr_slot[8] = {};
    llvm::AllocaInst* flag_slot[kFlagCount] = {};
    llvm::AllocaInst* xmm_slot[8] = {};
    llvm::AllocaInst* entry_esp_slot = nullptr;  // esp when this translated function was entered
    llvm::AllocaInst* fpu_st_arr = nullptr;  // [8 x double]
    llvm::AllocaInst* fpu_top_slot = nullptr;
    llvm::AllocaInst* fpu_sw_slot = nullptr;
    llvm::AllocaInst* fpu_cw_slot = nullptr;
    bool uses_x87 = false;

private:
    std::vector<llvm::StoreInst*> kept_;     // `flush`: slot -> state
    std::set<const llvm::User*> restored_;  // `reload`: state -> slot
};

Lifted lift_int(Ctx& c, const DInsn32& d);
Lifted lift_x87(Ctx& c, const DInsn32& d);
Lifted lift_sse(Ctx& c, const DInsn32& d);
Lifted lift_string(Ctx& c, const DInsn32& d);

}  // namespace obs::recomp::r1
