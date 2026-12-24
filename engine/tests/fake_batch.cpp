// Stands in for a module of translated code in m8_android_runtime_test. What it claims to be is in a text file
// beside it, `<module>.txt`: ABI, image base, image hash, index, count.

#include <dlfcn.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "obs/recomp/runtime.h"

#define OBS_TEST_EXPORT extern "C" __attribute__((visibility("default")))

namespace {
void do_nothing(obs::recomp::CpuState*) {}
}  // namespace

OBS_TEST_EXPORT obs::recomp::BatchInfo obs_batch_info;
obs::recomp::BatchInfo obs_batch_info{};
OBS_TEST_EXPORT obs::recomp::FnRow obs_fn_table[1];
obs::recomp::FnRow obs_fn_table[1]{};
OBS_TEST_EXPORT std::uint64_t obs_fn_table_count;
std::uint64_t obs_fn_table_count = 1U;

__attribute__((constructor)) static void read_claims() {
    Dl_info self{};
    if (::dladdr(static_cast<void*>(&obs_batch_info), &self) == 0) return;
    std::FILE* f = std::fopen((std::string(self.dli_fname) + ".txt").c_str(), "r");
    if (f == nullptr) return;
    unsigned long long hash = 0U;
    unsigned abi = 0U, base = 0U, index = 0U, count = 0U;
    if (std::fscanf(f, "%u %u %llu %u %u", &abi, &base, &hash, &index, &count) == 5) {
        obs_batch_info.abi = abi;
        obs_batch_info.image_base = base;
        obs_batch_info.image_hash = hash;
        obs_batch_info.index = index;
        obs_batch_info.count = count;
        obs_fn_table[0].va = base + 0x1000U;
        obs_fn_table[0].fn = do_nothing;
    }
    std::fclose(f);
}
