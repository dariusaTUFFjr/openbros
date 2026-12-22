// Android NDK JNI bridge (`libopenbros_jni.so`) connecting `RecompGameActivity` /
// `OpenBrosNative.kt` / `CoherentWebViewBridge.kt` to OpenBros' full C++20 engine:
//   - Dedicated native game thread owning EGL/GLES 3.2 (`Gles32Backend` + `AspectScaler`),
//     ADPF (`PerformanceHintSession`), `FramePacer`, and `GuestSession` (4 GiB `GuestArena`,
//     3-image Battle Brothers PE32 loader, ARM64 `.so` batch loader, full IAT closure).
//   - Real-time low-latency Android `AAudioDevice` pumping `StereoMixer` (48 kHz stereo).
//   - O(1) `CouiAssetArchive` serving `coui://` WebView assets and `irrKlang` `.wav` SFX.
//   - Bidirectional `CoherentUIGT` JS <-> C++ JNI bridge + sound-driven combat haptics.
//   - Unified `InputHub`, `ModHideList`, `SaveInspector`, `ModControlsDetector`, `/proc/self/smaps`.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "obs/audio/aaudio_device.h"
#include "obs/audio/stereo_mixer.h"
#include "obs/graphics/gles32_backend.h"
#include "obs/platform/mod_controls_detector.h"
#include "obs/platform/perf_hint.h"
#include "obs/platform/performance.h"
#include "obs/platform/save_inspector.h"
#include "obs/platform/smaps_summary.h"
#include "obs/platform/vfs.h"
#include "obs/recomp/coherent_coui_loader.h"
#include "obs/recomp/guest_session.h"
#include "obs/recomp/input_hub.h"

#ifdef __ANDROID__
#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>

namespace {

struct JniBridgeRefs {
    JavaVM* vm = nullptr;
    jclass native_cls = nullptr;
    jmethodID mid_load_url = nullptr;
    jmethodID mid_trigger_event = nullptr;
    jmethodID mid_resolve_call = nullptr;
    jmethodID mid_haptic_pulse = nullptr;
    jmethodID mid_game_stopped = nullptr;
};

JniBridgeRefs& jni_refs() {
    static JniBridgeRefs r;
    return r;
}

template <typename Fn>
void with_jni_env(Fn&& fn) {
    auto& r = jni_refs();
    if (r.vm == nullptr || r.native_cls == nullptr) return;
    JNIEnv* env = nullptr;
    bool attached = false;
    const jint st = r.vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (r.vm->AttachCurrentThread(&env, nullptr) != JNI_OK || env == nullptr) return;
        attached = true;
    } else if (st != JNI_OK || env == nullptr) {
        return;
    }
    fn(env, r);
    if (attached) {
        r.vm->DetachCurrentThread();
    }
}

void notify_load_url(const std::string& url) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_load_url == nullptr) return;
        jstring jurl = env->NewStringUTF(url.c_str());
        env->CallStaticVoidMethod(r.native_cls, r.mid_load_url, jurl);
        env->DeleteLocalRef(jurl);
    });
}

void notify_trigger_event(const std::string& name, const std::string& args_json) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_trigger_event == nullptr) return;
        jstring jname = env->NewStringUTF(name.c_str());
        jstring jargs = env->NewStringUTF(args_json.c_str());
        env->CallStaticVoidMethod(r.native_cls, r.mid_trigger_event, jname, jargs);
        env->DeleteLocalRef(jname);
        env->DeleteLocalRef(jargs);
    });
}

void notify_resolve_call(int call_id, const std::string& result_json) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_resolve_call == nullptr) return;
        jstring jres = env->NewStringUTF(result_json.c_str());
        env->CallStaticVoidMethod(r.native_cls, r.mid_resolve_call, static_cast<jint>(call_id), jres);
        env->DeleteLocalRef(jres);
    });
}

void notify_haptic_pulse(const obs::recomp::shim::CombatHapticPulse& pulse) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_haptic_pulse == nullptr) return;
        env->CallStaticVoidMethod(r.native_cls, r.mid_haptic_pulse,
                                  static_cast<jint>(pulse.duration_ms),
                                  static_cast<jint>(pulse.amplitude));
    });
}

void notify_game_stopped(const std::string& reason) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_game_stopped == nullptr) return;
        jstring jmsg = env->NewStringUTF(reason.c_str());
        env->CallStaticVoidMethod(r.native_cls, r.mid_game_stopped, jmsg);
        env->DeleteLocalRef(jmsg);
    });
}

struct AndroidRuntimeState {
    std::mutex mu;
    ANativeWindow* window = nullptr;
    obs::graphics::Gles32Backend gles;
    obs::recomp::shim::InputHub input;
    obs::audio::StereoMixer mixer{48000U};
    obs::audio::AAudioDevice audio_dev{true};
    obs::platform::FramePacer pacer;
    obs::platform::ModHideList hide_list;
    obs::recomp::CouiAssetArchive coui_archive;
    std::unique_ptr<obs::recomp::GuestSession> session;
    std::atomic<bool> audio_running{false};
    std::thread audio_thread;
    std::thread game_thread;
    std::atomic<bool> surface_ready{false};
};

AndroidRuntimeState& state() {
    static AndroidRuntimeState s;
    return s;
}

std::string jstr_to_utf8(JNIEnv* env, jstring s) {
    if (s == nullptr) return {};
    const char* p = env->GetStringUTFChars(s, nullptr);
    if (p == nullptr) return {};
    std::string out(p);
    env->ReleaseStringUTFChars(s, p);
    return out;
}

void cache_jni_refs(JNIEnv* env, jclass cls) {
    auto& r = jni_refs();
    if (r.vm == nullptr) {
        (void)env->GetJavaVM(&r.vm);
    }
    if (r.native_cls == nullptr && cls != nullptr) {
        r.native_cls = static_cast<jclass>(env->NewGlobalRef(cls));
        r.mid_load_url = env->GetStaticMethodID(r.native_cls, "dispatchLoadUrl", "(Ljava/lang/String;)V");
        r.mid_trigger_event = env->GetStaticMethodID(
            r.native_cls, "dispatchTriggerEvent", "(Ljava/lang/String;Ljava/lang/String;)V");
        r.mid_resolve_call = env->GetStaticMethodID(
            r.native_cls, "dispatchResolveCall", "(ILjava/lang/String;)V");
        r.mid_haptic_pulse = env->GetStaticMethodID(r.native_cls, "dispatchHapticPulse", "(II)V");
        r.mid_game_stopped = env->GetStaticMethodID(r.native_cls, "dispatchGameStopped", "(Ljava/lang/String;)V");
    }
}

void stop_session_locked(AndroidRuntimeState& st) {
    if (st.session) {
        st.session->request_stop();
    }
    st.audio_running.store(false, std::memory_order_release);
}

void join_threads(AndroidRuntimeState& st) {
    if (st.game_thread.joinable()) st.game_thread.join();
    if (st.audio_thread.joinable()) st.audio_thread.join();
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_org_openbros_android_OpenBrosNative_nativeInitSurface(
    JNIEnv* env, jclass cls, jobject surface, jint width, jint height,
    jfloat ui_scale, jint fps_cap, jstring j_install_dir,
    jstring j_user_docs_dir, jstring j_recomp_cache_dir) {
    cache_jni_refs(env, cls);
    auto& st = state();

    // Stop any previous session cleanly before acquiring the new ANativeWindow.
    {
        std::lock_guard<std::mutex> lock(st.mu);
        stop_session_locked(st);
    }
    join_threads(st);

    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    if (win == nullptr) return JNI_FALSE;

    const std::string install_dir = jstr_to_utf8(env, j_install_dir);
    const std::string user_docs_dir = jstr_to_utf8(env, j_user_docs_dir);
    const std::string recomp_cache_dir = jstr_to_utf8(env, j_recomp_cache_dir);

    {
        std::lock_guard<std::mutex> lock(st.mu);
        if (st.window != nullptr) {
            ANativeWindow_release(st.window);
        }
        st.window = win;
        obs::platform::PerformanceSettings pcfg{};
        pcfg.frame_rate_cap = obs::platform::frame_rate_cap_from_hz(fps_cap);
        pcfg.ui_scale = ui_scale;
        st.pacer.set_settings(pcfg);
        (void)st.coui_archive.mount(install_dir, &st.hide_list);
    }

    // Start low-latency AAudio output pumping StereoMixer at 48 kHz stereo.
    obs::audio::AudioDeviceSpec aspec{48000U, 2U, 512U};
    if (st.audio_dev.open(aspec)) {
        st.audio_running.store(true, std::memory_order_release);
        st.audio_thread = std::thread([&st]() {
            std::vector<float> buf(512U * 2U, 0.0f);
            while (st.audio_running.load(std::memory_order_acquire)) {
                st.mixer.render(buf.data(), 512U);
                (void)st.audio_dev.submit_frames(buf);
                std::this_thread::sleep_for(std::chrono::milliseconds(8));
            }
            st.audio_dev.close();
        });
    }

    const std::uint32_t phys_w = static_cast<std::uint32_t>(width > 0 ? width : 1920);
    const std::uint32_t phys_h = static_cast<std::uint32_t>(height > 0 ? height : 1080);

    // Launch dedicated native game thread owning the EGL/GLES 3.2 context + GuestSession.
    st.game_thread = std::thread([&st, win, phys_w, phys_h, install_dir, user_docs_dir, recomp_cache_dir]() {
        std::string err;
        const bool gl_ok = st.gles.init(phys_w, phys_h, 1.0f, win, &err);
        if (!gl_ok) {
            __android_log_print(ANDROID_LOG_ERROR, "OpenBros", "GLES 3.2 init failed: %s", err.c_str());
            notify_game_stopped("GLES 3.2 init failed: " + err);
            return;
        }
        st.surface_ready.store(true, std::memory_order_release);

        const std::int64_t target_ns = st.pacer.target_frame_ns();
        auto adpf = obs::platform::android_perf::PerformanceHintSession::create(
            target_ns > 0 ? target_ns : 16666667LL);
        if (!adpf) {
            (void)obs::platform::android_perf::raise_current_thread_priority();
        }

        auto sess = std::make_unique<obs::recomp::GuestSession>();
        obs::recomp::GuestSessionConfig scfg{};
        scfg.install_dir = install_dir;
        scfg.user_docs_dir = user_docs_dir;
        scfg.recomp_cache_dir = recomp_cache_dir;

        auto last_frame_tp = std::chrono::steady_clock::now();
        obs::recomp::GuestSessionCallbacks cbs{};
        cbs.on_load_url = [](const std::string& url) { notify_load_url(url); };
        cbs.on_trigger_event = [](const std::string& name, const std::string& args) {
            notify_trigger_event(name, args);
        };
        cbs.on_resolve_call = [](int id, const std::string& res) { notify_resolve_call(id, res); };
        cbs.on_haptic_pulse = [](const obs::recomp::shim::CombatHapticPulse& p) { notify_haptic_pulse(p); };
        cbs.on_after_swap_buffers = [&st, &adpf, &last_frame_tp](std::size_t) {
            const auto now = std::chrono::steady_clock::now();
            const std::int64_t work_ns =
                std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_frame_tp).count();
            if (adpf) adpf->report_actual(work_ns);
            const std::int64_t now_ns =
                std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
            const std::int64_t sleep_ns = st.pacer.compute_sleep_ns(now_ns);
            if (sleep_ns > 500000LL) {
                std::this_thread::sleep_for(std::chrono::nanoseconds(sleep_ns));
            }
            last_frame_tp = std::chrono::steady_clock::now();
        };
        cbs.on_stop = [](const std::string& reason) { notify_game_stopped(reason); };

        std::string prep_err;
        const bool prepared = sess->prepare(scfg, st.gles, st.input, st.mixer, st.hide_list, cbs, &prep_err);
        if (!prepared) {
            __android_log_print(ANDROID_LOG_WARN, "OpenBros", "GuestSession not ready: %s", prep_err.c_str());
            notify_game_stopped(prep_err);
            st.gles.shutdown();
            st.surface_ready.store(false, std::memory_order_release);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(st.mu);
            st.session = std::move(sess);
        }

        __android_log_print(ANDROID_LOG_INFO, "OpenBros",
                            "Starting Battle Brothers ARM64 runtime (%zu functions)",
                            st.session->function_count());
        std::string stop_reason;
        (void)st.session->run(&stop_reason);

        {
            std::lock_guard<std::mutex> lock(st.mu);
            st.session.reset();
        }
        st.gles.shutdown();
        st.surface_ready.store(false, std::memory_order_release);
    });

    return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeResizeSurface(
    JNIEnv*, jclass, jint width, jint height) {
    auto& st = state();
    if (width <= 0 || height <= 0) return;
    std::lock_guard<std::mutex> lock(st.mu);
    st.gles.resize(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height));
    const auto& m = st.gles.metrics();
    st.input.push_resize(m.logical_width, m.logical_height);
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeDestroySurface(JNIEnv*, jclass) {
    auto& st = state();
    {
        std::lock_guard<std::mutex> lock(st.mu);
        stop_session_locked(st);
    }
    join_threads(st);
    std::lock_guard<std::mutex> lock(st.mu);
    if (st.window != nullptr) {
        ANativeWindow_release(st.window);
        st.window = nullptr;
    }
}

JNIEXPORT jbyteArray JNICALL
Java_org_openbros_android_OpenBrosNative_nativeReadCouiAsset(
    JNIEnv* env, jclass, jstring j_virtual_path) {
    const std::string vpath = jstr_to_utf8(env, j_virtual_path);
    std::vector<std::uint8_t> bytes;
    if (!state().coui_archive.read_asset(vpath, bytes)) {
        return nullptr;
    }
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(bytes.size()));
    if (arr != nullptr && !bytes.empty()) {
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(bytes.size()),
                                reinterpret_cast<const jbyte*>(bytes.data()));
    }
    return arr;
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeOnCoherentCall(
    JNIEnv* env, jclass, jint call_id, jstring j_name, jstring j_args_json) {
    auto& st = state();
    std::lock_guard<std::mutex> lock(st.mu);
    if (st.session) {
        st.session->enqueue_js_call(static_cast<int>(call_id),
                                    jstr_to_utf8(env, j_name),
                                    jstr_to_utf8(env, j_args_json));
    }
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeSetAudioPaused(
    JNIEnv*, jclass, jboolean paused) {
    state().audio_dev.set_paused(paused == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeUpdateRuntimeSettings(
    JNIEnv*, jclass, jint fps_cap, jint hover_hold_ms, jboolean right_click_mode,
    jfloat master_volume) {
    auto& st = state();
    {
        std::lock_guard<std::mutex> lock(st.mu);
        obs::platform::PerformanceSettings pcfg{};
        pcfg.frame_rate_cap = obs::platform::frame_rate_cap_from_hz(fps_cap);
        st.pacer.set_settings(pcfg);
    }
    auto hcfg = st.input.hex_config();
    hcfg.hover_hold_ms = static_cast<std::uint32_t>(hover_hold_ms > 0 ? hover_hold_ms : 250);
    hcfg.right_click_mode = (right_click_mode == JNI_TRUE);
    st.input.set_hex_config(hcfg);
    st.mixer.set_master_volume(master_volume);
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeOnTouchEvent(
    JNIEnv*, jclass, jint action, jint pointer_id, jfloat phys_x, jfloat phys_y, jlong time_ms) {
    auto& st = state();
    float gx = phys_x;
    float gy = phys_y;
    {
        std::lock_guard<std::mutex> lock(st.mu);
        st.gles.scaler().physical_to_guest(phys_x, phys_y, gx, gy);
    }
    const auto t = static_cast<std::uint64_t>(time_ms > 0 ? time_ms : 0);
    if (action == 0) st.input.on_touch_down(pointer_id, gx, gy, t);
    else if (action == 2) st.input.on_touch_move(pointer_id, gx, gy, t);
    else st.input.on_touch_up(pointer_id, gx, gy, t);
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeOnKeyEvent(
    JNIEnv*, jclass, jint win32_vk, jboolean down) {
    state().input.push_key(static_cast<std::uint32_t>(win32_vk), down == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeOnCharEvent(
    JNIEnv*, jclass, jint codepoint) {
    state().input.push_char(static_cast<std::uint32_t>(codepoint));
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeOnMouseMove(
    JNIEnv*, jclass, jfloat phys_x, jfloat phys_y) {
    auto& st = state();
    float gx = phys_x;
    float gy = phys_y;
    {
        std::lock_guard<std::mutex> lock(st.mu);
        st.gles.scaler().physical_to_guest(phys_x, phys_y, gx, gy);
    }
    st.input.push_mouse_move(static_cast<std::int32_t>(gx), static_cast<std::int32_t>(gy));
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeOnMouseButton(
    JNIEnv*, jclass, jint button, jboolean down, jfloat phys_x, jfloat phys_y) {
    auto& st = state();
    float gx = phys_x;
    float gy = phys_y;
    {
        std::lock_guard<std::mutex> lock(st.mu);
        st.gles.scaler().physical_to_guest(phys_x, phys_y, gx, gy);
    }
    st.input.push_mouse_button(
        button, down == JNI_TRUE, static_cast<std::int32_t>(gx), static_cast<std::int32_t>(gy));
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeOnMouseWheel(
    JNIEnv*, jclass, jint delta, jfloat phys_x, jfloat phys_y) {
    auto& st = state();
    float gx = phys_x;
    float gy = phys_y;
    {
        std::lock_guard<std::mutex> lock(st.mu);
        st.gles.scaler().physical_to_guest(phys_x, phys_y, gx, gy);
    }
    st.input.push_mouse_wheel(
        delta, static_cast<std::int32_t>(gx), static_cast<std::int32_t>(gy));
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeSetHiddenMods(
    JNIEnv* env, jclass, jobjectArray hidden_arr) {
    std::vector<std::string> hidden;
    if (hidden_arr != nullptr) {
        const jsize n = env->GetArrayLength(hidden_arr);
        hidden.reserve(static_cast<std::size_t>(n));
        for (jsize i = 0; i < n; ++i) {
            auto s = static_cast<jstring>(env->GetObjectArrayElement(hidden_arr, i));
            hidden.push_back(jstr_to_utf8(env, s));
            if (s != nullptr) env->DeleteLocalRef(s);
        }
    }
    state().hide_list.replace_all(hidden);
}

JNIEXPORT jstring JNICALL
Java_org_openbros_android_OpenBrosNative_nativeInspectSave(JNIEnv* env, jclass, jstring j_path) {
    const std::string path = jstr_to_utf8(env, j_path);
    const std::string json = obs::platform::SaveInspector::inspect_file(path).to_json();
    return env->NewStringUTF(json.c_str());
}

JNIEXPORT jstring JNICALL
Java_org_openbros_android_OpenBrosNative_nativeScanModControls(
    JNIEnv* env, jclass, jstring j_install_dir) {
    const std::string dir = jstr_to_utf8(env, j_install_dir);
    obs::platform::HostVfs vfs(dir);
    const std::string json = obs::platform::ModControlsDetector::scan_data_dir(vfs).to_json();
    return env->NewStringUTF(json.c_str());
}

JNIEXPORT jstring JNICALL
Java_org_openbros_android_OpenBrosNative_nativeGetSmapsSummary(JNIEnv* env, jclass) {
    const std::string summary = obs::platform::smaps_summary_line(10U);
    return env->NewStringUTF(summary.c_str());
}

}  // extern "C"

#endif  // __ANDROID__
