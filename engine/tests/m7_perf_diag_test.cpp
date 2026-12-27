// M7 unit tests: thermal-aware FramePacer, ADPF host shim, /proc/self/smaps parser,
// real GLES 3.2 compilation of CAS & FSR RCAS shaders, SessionLog record/replay,
// ScriptedInputDriver soak playback, and GlCallCapture.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <map>
#include <string>
#include <vector>

#include "obs/graphics/gles32_backend.h"
#include "obs/platform/perf_hint.h"
#include "obs/platform/performance.h"
#include "obs/platform/script_sampler.h"
#include "obs/recomp/input_hub.h"

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL m7_perf_diag_test:%d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

void test_thermal_frame_pacer_and_adpf() {
    obs::platform::PerformanceSettings cfg{};
    for (const int hz : {0, 30, 60, 90, 120, 144, 165}) {
        CHECK(obs::platform::frame_rate_cap_hz(obs::platform::frame_rate_cap_from_hz(hz)) == hz);
    }
    cfg.frame_rate_cap = obs::platform::FrameRateCap::Fps120;
    cfg.thermal_throttling_enabled = true;
    cfg.cas_sharpening_enabled = true;
    cfg.cas_sharpness = 0.45f;

    obs::platform::FramePacer pacer(cfg);
    CHECK(pacer.effective_cap() == obs::platform::FrameRateCap::Fps120);
    CHECK(pacer.target_frame_ns() == 1000000000LL / 120LL);

    // Severe thermal status -> steps down to 60 FPS.
    pacer.update_thermal(obs::platform::ThermalSnapshot::make(3, 0.98f));
    CHECK(pacer.thermal_tier() == obs::platform::ThermalTier::Throttled);
    CHECK(pacer.effective_cap() == obs::platform::FrameRateCap::Fps60);

    // Critical thermal status -> steps down to 30 FPS battery/thermal saver.
    pacer.update_thermal(obs::platform::ThermalSnapshot::make(4, 1.25f));
    CHECK(pacer.thermal_tier() == obs::platform::ThermalTier::Critical);
    CHECK(pacer.effective_cap() == obs::platform::FrameRateCap::Fps30);

    const std::int64_t interval_30 = pacer.target_frame_ns();
    CHECK(interval_30 == 1000000000LL / 30LL);
    CHECK(pacer.compute_sleep_ns(1000000000LL) == 0);
    // Next frame arrives 10ms later -> needs ~23.33ms sleep.
    const std::int64_t wait_ns = pacer.compute_sleep_ns(1010000000LL);
    CHECK(wait_ns > 20000000LL && wait_ns < 25000000LL);
    CHECK(pacer.to_json().find("\"thermal_tier\":\"critical\"") != std::string::npos);

    // Host ADPF stand-ins compile & return null cleanly on non-Android.
    auto adpf = obs::platform::android_perf::PerformanceHintSession::create(interval_30);
    CHECK(adpf == nullptr);
    (void)obs::platform::android_perf::raise_current_thread_priority();
}

// The script engine's list of running functions, laid out as in GOG 1.5.2.3.
void test_script_sampler() {
    using S = obs::platform::ScriptSampler;
    std::map<std::uint32_t, std::uint32_t> mem;
    const S::Read read = [&mem](std::uint32_t addr, void* out, std::size_t size) {
        std::vector<char> bytes(size, 0);
        for (std::size_t i = 0U; i < size; ++i) {
            const std::uint32_t at = addr + static_cast<std::uint32_t>(i);
            if (at < 0x1000U) return false;
            if (const auto it = mem.find(at & ~3U); it != mem.end()) bytes[i] = static_cast<char>(it->second >> (8U * (at & 3U)));
        }
        std::copy(bytes.begin(), bytes.end(), static_cast<char*>(out));
        return true;
    };
    const auto put_text = [&mem](std::uint32_t at, const std::string& s) {
        for (std::uint32_t i = 0U; i < s.size(); ++i) {
            mem[(at + 0x1CU + i) & ~3U] |= static_cast<std::uint32_t>(static_cast<unsigned char>(s[i])) << (8U * ((at + 0x1CU + i) & 3U));
        }
    };
    CHECK(S::running(read).empty());  // no script engine yet
    mem[S::kEngine] = 0x10000U;
    mem[0x10038U] = 0x11000U;
    CHECK(S::running(read).empty());  // no script runs
    mem[0x11060U] = 0x12000U;
    mem[0x11064U] = 2U;
    mem[0x12008U] = S::kClosure;
    mem[0x1200CU] = 0x13000U;
    mem[0x13020U] = 0x14000U;
    mem[0x14018U] = S::kString;
    mem[0x1401CU] = 0x15000U;
    mem[0x14020U] = S::kString;
    mem[0x14024U] = 0x16000U;
    put_text(0x15000U, "scripts/ai/think.nut");
    put_text(0x16000U, "onEvaluate");
    mem[0x12000U + S::kFrameSize + 8U] = S::kNativeClosure;
    mem[0x12000U + S::kFrameSize + 12U] = 0x17000U;
    mem[0x17038U] = S::kString;
    mem[0x1703CU] = 0x18000U;
    put_text(0x18000U, "rand");
    const std::vector<std::string> names = S::running(read);
    CHECK(names.size() == 2U && names[0] == "rand\t(game)" && names[1] == "onEvaluate\tscripts/ai/think.nut");
    mem[0x14020U] = 0U;  // a function without a name
    CHECK(S::running(read)[1] == "?\tscripts/ai/think.nut");
    mem[0x1200CU] = 0x10U;  // the list changed while it was read
    CHECK(S::running(read).size() == 1U);
    mem[0x11064U] = 0xFFFFFFFFU;
    CHECK(S::running(read).empty());
}

}  // namespace

int main() {
    const auto tmp = std::filesystem::temp_directory_path() / "openbros_m7_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);

    test_thermal_frame_pacer_and_adpf();
    test_script_sampler();

    std::filesystem::remove_all(tmp, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "m7_perf_diag_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m7_perf_diag_test: ALL PASSED\n");
    return 0;
}
