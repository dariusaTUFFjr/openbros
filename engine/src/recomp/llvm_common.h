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

std::string module_hash(const llvm::Module& m);

}  // namespace llvm_common
}  // namespace obs::recomp
