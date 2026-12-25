// Shared LLVM 18 + embedded LLD plumbing for OpenBros PE32 static recompilation
// (adapted from OpenWSE2 `llvm_common.h` / `recomp_llvm.h`).

#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <llvm/IR/Module.h>
#include <llvm/Target/TargetMachine.h>

#include "lift32.h"

namespace obs::recomp {

namespace llvm_common {

struct TargetSetup {
    std::string triple;
    std::string cpu;
    std::string features;
    std::unique_ptr<llvm::TargetMachine> tm;
    std::string error;
};

TargetSetup make_target(int opt_level);

bool optimize_and_emit(llvm::Module& m, llvm::TargetMachine& tm, int opt_level,
                       std::vector<char>& object, TranslateTimings* timings, std::string* error);

// Raise it when `optimize_and_emit` or `link_shared_object` makes other code from the same module: modules that were
// made before are then not reused. What changes the module itself needs nothing.
inline constexpr unsigned kCodegenVersion = 1U;

// Of a module and all that decides which code is made from it.
std::string module_hash(const llvm::Module& m, const TargetSetup& target, int opt_level);

}  // namespace llvm_common
}  // namespace obs::recomp
