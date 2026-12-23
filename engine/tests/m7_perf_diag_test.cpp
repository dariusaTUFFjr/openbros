// M7 unit tests: thermal-aware FramePacer, ADPF host shim, /proc/self/smaps parser,
// real GLES 3.2 compilation of CAS & FSR RCAS shaders, SessionLog record/replay,
// ScriptedInputDriver soak playback, and GlCallCapture.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <string>

#include "obs/graphics/gl_capture.h"
#include "obs/graphics/gles32_backend.h"
#include "obs/graphics/postfx_shaders.h"
#include "obs/platform/perf_hint.h"
#include "obs/platform/performance.h"
#include "obs/platform/smaps_summary.h"
#include "obs/recomp/input_hub.h"
#include "obs/recomp/scripted_input.h"
#include "obs/recomp/session_replay.h"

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

void test_smaps_summary() {
    const std::string fake_smaps =
        "70000000-74000000 rw-p 00000000 00:00 0 /dev/kgsl-3d0\n"
        "Rss:              204800 kB\n"
        "Swap:                  0 kB\n"
        "75000000-79000000 rw-p 00000000 00:00 0 [anon:scudo:primary]\n"
        "Rss:              102400 kB\n"
        "Swap:              51200 kB\n"
        "7a000000-7b000000 r-xp 00000000 00:00 0 /system/lib64/libc.so\n"
        "Rss:                4096 kB\n"
        "Swap:                  0 kB\n";
    std::istringstream iss(fake_smaps);
    const std::string summary = obs::platform::smaps_summary_from_stream(iss, 5U);
    CHECK(summary.find("smaps: /dev/kgsl-3d0 200+0") != std::string::npos);
    CHECK(summary.find("[anon:scudo:primary] 100+50") != std::string::npos);
    CHECK(summary.find("/system 4+0") != std::string::npos);
}

void test_postfx_gles32_shaders() {
    CHECK(std::fabs(obs::graphics::rcas_linear_sharpness(0.0f) - 1.0f) < 1e-6f);
    CHECK(std::fabs(obs::graphics::rcas_linear_sharpness(1.0f) - 0.5f) < 1e-6f);

#if defined(OBS_HAS_GLES32)
    obs::graphics::Gles32Backend gl;
    if (gl.init(64U, 64U)) {
        auto compile_link = [&](std::string_view fs_src) -> bool {
            const GLuint vs = glCreateShader(GL_VERTEX_SHADER);
            const char* vs_ptr = obs::graphics::kPostVertexGles32.data();
            const GLint vs_len = static_cast<GLint>(obs::graphics::kPostVertexGles32.size());
            glShaderSource(vs, 1, &vs_ptr, &vs_len);
            glCompileShader(vs);
            GLint vs_ok = 0;
            glGetShaderiv(vs, GL_COMPILE_STATUS, &vs_ok);

            const GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
            const char* fs_ptr = fs_src.data();
            const GLint fs_len = static_cast<GLint>(fs_src.size());
            glShaderSource(fs, 1, &fs_ptr, &fs_len);
            glCompileShader(fs);
            GLint fs_ok = 0;
            glGetShaderiv(fs, GL_COMPILE_STATUS, &fs_ok);

            const GLuint prog = glCreateProgram();
            glAttachShader(prog, vs);
            glAttachShader(prog, fs);
            glLinkProgram(prog);
            GLint link_ok = 0;
            glGetProgramiv(prog, GL_LINK_STATUS, &link_ok);

            glDeleteProgram(prog);
            glDeleteShader(vs);
            glDeleteShader(fs);
            return vs_ok == GL_TRUE && fs_ok == GL_TRUE && link_ok == GL_TRUE;
        };

        CHECK(compile_link(obs::graphics::kPostCopyGles32));
        CHECK(compile_link(obs::graphics::kCasGles32));
        CHECK(compile_link(obs::graphics::kFsrRcasGles32));
        CHECK(glGetError() == GL_NO_ERROR);
    }
#endif
}

void test_session_replay_and_scripted_input(const std::filesystem::path& tmp_root) {
    const auto rpl_path = (tmp_root / "session.obsrpl").string();
    obs::recomp::shim::SessionLog log;
    CHECK(log.start_record(rpl_path));

    std::int64_t q1 = 123456789LL;
    std::int64_t q2 = 223456789LL;
    std::uint32_t t1 = 4200U;
    std::uint32_t tgt1 = 4216U;
    log.on_qpc(q1);
    log.on_tick32(t1);
    log.on_time_get_time(tgt1);
    log.record_frame_mark(1U);
    log.record_input({obs::recomp::shim::SessionEventTag::input_key, 'W', 1, 0.0f, 0.0f});
    log.on_qpc(q2);
    log.stop();

    CHECK(log.start_replay(rpl_path));
    CHECK(log.replay_frame_count() == 1U);
    std::int64_t rq1 = 0, rq2 = 0;
    std::uint32_t rt1 = 0, rtgt1 = 0;
    log.on_qpc(rq1);
    log.on_tick32(rt1);
    log.on_time_get_time(rtgt1);
    log.on_qpc(rq2);
    CHECK(rq1 == 123456789LL && rq2 == 223456789LL);
    CHECK(rt1 == 4200U && rtgt1 == 4216U);
    const auto evs = log.pop_replay_frame();
    CHECK(evs.size() == 1U && evs[0].a == 'W' && evs[0].b == 1);
    log.stop();

    // Scripted soak driver feeding InputHub deterministically.
    obs::recomp::shim::InputHub hub;
    obs::recomp::shim::ScriptedInputDriver drv;
    const std::string script =
        "# Tactical battle soak test\n"
        "move 640 360\n"
        "click 640 360\n"
        "wait 2\n"
        "key_tap SPACE\n"
        "wheel 120\n"
        "stop\n";
    CHECK(drv.load_script(script));
    CHECK(drv.step_count() == 6U);
    CHECK(drv.tick_frame(hub));  // move + click + wait(1/2)
    CHECK(hub.pending_count() >= 3U);
    CHECK(drv.tick_frame(hub));  // wait(2/2)
    CHECK(!drv.tick_frame(hub)); // key_tap + wheel + stop
    CHECK(drv.stopped());
}

void test_gl_call_capture() {
    obs::graphics::GlCallCapture cap(4U);
    cap.set_enabled(true);
    cap.record(obs::graphics::GlCaptureKind::frame_begin);
    cap.record(obs::graphics::GlCaptureKind::use_program, 7U);
    cap.record(obs::graphics::GlCaptureKind::viewport, 0U, 0U, 2400U, 1080U);
    cap.record(obs::graphics::GlCaptureKind::draw_elements, 4U, 36U);
    cap.record(obs::graphics::GlCaptureKind::swap_buffers);
    // Bounded ring buffer of capacity 4 drops the oldest entry (`frame_begin`).
    const auto snap = cap.snapshot();
    CHECK(snap.size() == 4U);
    CHECK(snap.front().kind == obs::graphics::GlCaptureKind::use_program);
    CHECK(snap.back().kind == obs::graphics::GlCaptureKind::swap_buffers);
    const std::string json = cap.to_json();
    CHECK(json.find("\"draw_elements\"") != std::string::npos);
    CHECK(json.find("2400") != std::string::npos);
}

}  // namespace

int main() {
    const auto tmp = std::filesystem::temp_directory_path() / "openbros_m7_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);

    test_thermal_frame_pacer_and_adpf();
    test_smaps_summary();
    test_postfx_gles32_shaders();
    test_session_replay_and_scripted_input(tmp);
    test_gl_call_capture();

    std::filesystem::remove_all(tmp, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "m7_perf_diag_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m7_perf_diag_test: ALL PASSED\n");
    return 0;
}
