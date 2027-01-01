// LLVM 18 target setup, New Pass Manager optimization, ELF object emission, and embedded LLD
// shared-object linking (adapted from OpenWSE2 `lifter_llvm.cpp`).

#include "llvm_common.h"

#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#endif

#include <chrono>
#include <mutex>
#include <string>

#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringMap.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/CodeGen.h>
#include <llvm/Support/SHA1.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Host.h>

#include <lld/Common/Driver.h>

LLD_HAS_DRIVER(elf)

namespace obs::recomp {
namespace {

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void init_llvm_once() {
    static std::once_flag once;
    std::call_once(once, [] {
        llvm::InitializeAllTargetInfos();
        llvm::InitializeAllTargets();
        llvm::InitializeAllTargetMCs();
        llvm::InitializeAllAsmPrinters();
    });
}

std::mutex g_target_m;
bool g_target_set = false;
CodeTarget g_target;

bool chosen_target(CodeTarget& out) {
    std::lock_guard<std::mutex> lock(g_target_m);
    if (!g_target_set) {
        g_target_set = true;
        g_target = {};
        const std::string process = llvm::sys::getProcessTriple();
        if (process.rfind("aarch64", 0) == 0 && process.find("android") != std::string::npos) {
#if defined(__aarch64__) && defined(__linux__)
            const unsigned long hwcap = getauxval(AT_HWCAP);
            if ((hwcap & (1UL << 8)) != 0 && (hwcap & (1UL << 15)) != 0) {
                g_target = portable_android_target();
            }
#endif
        }
    }
    out = g_target;
    return !g_target.triple.empty();
}

class Sha1Stream final : public llvm::raw_ostream {
public:
    llvm::SHA1 sha;

private:
    std::uint64_t pos_ = 0;
    void write_impl(const char* p, std::size_t n) override {
        sha.update(llvm::ArrayRef<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(p), n));
        pos_ += n;
    }
    std::uint64_t current_pos() const override { return pos_; }
};

}  // namespace

CodeTarget portable_android_target() {
    return {"aarch64-unknown-linux-android", "generic", "+v8.2a,+rcpc"};
}

CodeTarget armv8_0_android_target() {
    return {"aarch64-unknown-linux-android", "generic", "+v8a"};
}

void set_code_target(const CodeTarget& target) {
    std::lock_guard<std::mutex> lock(g_target_m);
    g_target_set = true;
    g_target = target;
}

namespace llvm_common {

TargetSetup make_target(int opt_level) {
    init_llvm_once();
    TargetSetup t;
    CodeTarget chosen;
    const bool fixed = chosen_target(chosen);
    t.triple = fixed ? chosen.triple : llvm::sys::getProcessTriple();
    std::string err;
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(t.triple, err);
    if (target == nullptr) {
        t.error = "no LLVM target for " + t.triple + ": " + err;
        return t;
    }
    llvm::CodeGenOptLevel level = llvm::CodeGenOptLevel::Default;
    if (opt_level <= 0) {
        level = llvm::CodeGenOptLevel::None;
    } else if (opt_level == 1) {
        level = llvm::CodeGenOptLevel::Less;
    } else if (opt_level >= 3) {
        level = llvm::CodeGenOptLevel::Aggressive;
    }

    llvm::TargetOptions options;
    const bool x86_host = t.triple.rfind("x86_64", 0) == 0;
    std::string cpu = x86_host ? "x86-64-v2" : "generic";
    std::string features;
    if (fixed) {
        cpu = chosen.cpu;
        features = chosen.features;
    } else if (t.triple.rfind("aarch64", 0) == 0) {
        cpu = llvm::sys::getHostCPUName().str();
        llvm::StringMap<bool> host;
        if (llvm::sys::getHostCPUFeatures(host)) {
            for (const auto& f : host) {
                features += (features.empty() ? "" : ",");
                features += (f.getValue() ? "+" : "-");
                features += f.getKey().str();
            }
        }
    }
    t.cpu = cpu;
    t.features = features;
    t.tm.reset(target->createTargetMachine(t.triple, cpu, features, options, llvm::Reloc::PIC_,
                                           llvm::CodeModel::Small, level));
    if (!t.tm) {
        t.error = "createTargetMachine failed for " + t.triple;
    }
    return t;
}

bool optimize_and_emit(llvm::Module& m, llvm::TargetMachine& tm, int opt_level,
                       std::vector<char>& object, TranslateTimings* timings, std::string* error) {
    m.setTargetTriple(tm.getTargetTriple().str());
    m.setDataLayout(tm.createDataLayout());

    std::string verify_err;
    llvm::raw_string_ostream verify_os(verify_err);
    if (llvm::verifyModule(m, &verify_os)) {
        verify_os.flush();
        if (error != nullptr) {
            *error = "LLVM IR verification failed: " + verify_err;
        }
        return false;
    }

    const auto t_opt0 = std::chrono::steady_clock::now();
    if (opt_level > 0) {
        llvm::LoopAnalysisManager lam;
        llvm::FunctionAnalysisManager fam;
        llvm::CGSCCAnalysisManager cgam;
        llvm::ModuleAnalysisManager mam;
        llvm::PassBuilder pb(&tm);
        pb.registerModuleAnalyses(mam);
        pb.registerCGSCCAnalyses(cgam);
        pb.registerFunctionAnalyses(fam);
        pb.registerLoopAnalyses(lam);
        pb.crossRegisterProxies(lam, fam, cgam, mam);
        const llvm::OptimizationLevel lvl =
            opt_level == 1 ? llvm::OptimizationLevel::O1
                           : (opt_level == 2 ? llvm::OptimizationLevel::O2
                                             : llvm::OptimizationLevel::O3);
        llvm::ModulePassManager mpm = pb.buildPerModuleDefaultPipeline(lvl);
        mpm.run(m, mam);
    }
    const double opt_ms = ms_since(t_opt0);

    const auto t_cg0 = std::chrono::steady_clock::now();
    llvm::SmallVector<char, 0> buf;
    llvm::raw_svector_ostream os(buf);
    llvm::legacy::PassManager pm;
    if (tm.addPassesToEmitFile(pm, os, nullptr, llvm::CodeGenFileType::ObjectFile)) {
        if (error != nullptr) {
            *error = "TargetMachine cannot emit ELF object files";
        }
        return false;
    }
    pm.run(m);
    const double cg_ms = ms_since(t_cg0);

    object.assign(buf.begin(), buf.end());
    if (timings != nullptr) {
        timings->optimize_ms = opt_ms;
        timings->codegen_ms = cg_ms;
        timings->object_bytes = object.size();
    }
    return true;
}

std::string module_hash(const llvm::Module& m, const TargetSetup& target, int opt_level) {
    Sha1Stream s;
    s << "codegen " << kCodegenVersion << " llvm " << LLVM_VERSION_STRING << " O" << opt_level << ' ' << target.triple
      << ' ' << target.cpu << ' ' << target.features << '\n';
    m.print(s, nullptr);
    s.flush();
    const auto digest = s.sha.final();
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(32);
    for (std::size_t i = 0; i < 16; ++i) {
        out += kHex[digest[i] >> 4];
        out += kHex[digest[i] & 0xF];
    }
    return out;
}

}  // namespace llvm_common

bool link_shared_object(const std::vector<std::string>& objects, const std::string& output,
                        std::string* log) {
    static std::mutex lld_mutex;
    std::lock_guard<std::mutex> lock(lld_mutex);
    std::vector<const char*> args = {"ld.lld", "-shared", "--hash-style=gnu", "-z", "noexecstack",
                                     "-z", "now", "-z", "defs", "-o", output.c_str()};
    for (const std::string& o : objects) {
        args.push_back(o.c_str());
    }
    std::string out_text;
    std::string err_text;
    llvm::raw_string_ostream out_os(out_text);
    llvm::raw_string_ostream err_os(err_text);
    const lld::Result r = lld::lldMain(args, out_os, err_os, {{lld::Gnu, &lld::elf::link}});
    out_os.flush();
    err_os.flush();
    if (log != nullptr) {
        *log = out_text + err_text;
        if (!r.canRunAgain) {
            *log += " (lld: cannot run again in this process)";
        }
    }
    return r.retCode == 0;
}

}  // namespace obs::recomp
