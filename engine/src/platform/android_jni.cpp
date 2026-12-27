// Android NDK JNI bridge (`libopenbros_jni.so`) connecting `RecompGameActivity` /
// `OpenBrosNative.kt` / `CoherentWebViewBridge.kt` to OpenBros' full C++20 engine:
//   - Dedicated native game thread owning EGL/GLES 3.2 (`Gles32Backend` + `AspectScaler`),
//     ADPF (`PerformanceHintSession`), `FramePacer`, and `GuestSession` (4 GiB `GuestArena`,
//     3-image Battle Brothers PE32 loader, ARM64 `.so` batch loader, full IAT closure).
//   - Real-time low-latency Android `AAudioDevice` pumping `StereoMixer` (48 kHz stereo).
//   - O(1) `CouiAssetArchive` serving `coui://` WebView assets and `irrKlang` `.wav` SFX.
//   - Bidirectional `CoherentUIGT` JS <-> C++ JNI bridge + sound-driven combat haptics.
//   - Unified `InputHub`, `ModHideList`, `ModControlsDetector`, `/proc/self/smaps`.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "obs/audio/aaudio_device.h"
#include "obs/audio/stereo_mixer.h"
#include "obs/graphics/gles32_backend.h"
#include "obs/platform/big_stack_thread.h"
#include "obs/platform/perf_hint.h"
#include "obs/platform/performance.h"
#include "obs/platform/sampler.h"
#include "obs/platform/script_sampler.h"
#include "obs/platform/vfs.h"
#include "obs/recomp/coherent_coui_loader.h"
#include "obs/recomp/guest_session.h"
#include "obs/recomp/input_hub.h"

#ifdef __ANDROID__
#include <sys/uio.h>
#include <unistd.h>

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
    jmethodID mid_notice = nullptr;
};

JniBridgeRefs& jni_refs() {
    static JniBridgeRefs r;
    return r;
}

// `NewStringUTF` aborts on 4-byte UTF-8 and on invalid bytes, which game text can contain: build
// the UTF-16 string here instead. Invalid bytes become U+FFFD.
jstring new_jstring(JNIEnv* env, const std::string& s) {
    std::vector<jchar> out;
    out.reserve(s.size() + 1U);
    for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        const std::size_t len = b < 0x80U ? 1U : (b >> 5U) == 6U ? 2U : (b >> 4U) == 14U ? 3U : (b >> 3U) == 30U ? 4U : 0U;
        std::uint32_t cp = len == 1U ? b : len == 2U ? (b & 0x1FU) : len == 3U ? (b & 0x0FU) : (b & 0x07U);
        bool ok = len != 0U && i + len <= s.size();
        for (std::size_t k = 1U; ok && k < len; ++k) {
            const auto c = static_cast<unsigned char>(s[i + k]);
            ok = (c & 0xC0U) == 0x80U;
            cp = (cp << 6U) | (c & 0x3FU);
        }
        if (!ok || cp > 0x10FFFFU) {
            out.push_back(0xFFFDU);
            ++i;
            continue;
        }
        if (cp > 0xFFFFU) {
            out.push_back(static_cast<jchar>(0xD800U + ((cp - 0x10000U) >> 10U)));
            out.push_back(static_cast<jchar>(0xDC00U + ((cp - 0x10000U) & 0x3FFU)));
        } else {
            out.push_back(static_cast<jchar>(cp));
        }
        i += len;
    }
    out.push_back(0U);
    return env->NewString(out.data(), static_cast<jsize>(out.size() - 1U));
}

// A pending Java exception makes the next JNI call abort the process.
void clear_exception(JNIEnv* env) {
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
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
        jstring jurl = new_jstring(env, url);
        env->CallStaticVoidMethod(r.native_cls, r.mid_load_url, jurl);
        clear_exception(env);
        env->DeleteLocalRef(jurl);
    });
}

void notify_trigger_event(const std::string& name, const std::string& args_json) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_trigger_event == nullptr) return;
        jstring jname = new_jstring(env, name);
        jstring jargs = new_jstring(env, args_json);
        env->CallStaticVoidMethod(r.native_cls, r.mid_trigger_event, jname, jargs);
        clear_exception(env);
        env->DeleteLocalRef(jname);
        env->DeleteLocalRef(jargs);
    });
}

void notify_resolve_call(int call_id, const std::string& result_json) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_resolve_call == nullptr) return;
        jstring jres = new_jstring(env, result_json);
        env->CallStaticVoidMethod(r.native_cls, r.mid_resolve_call, static_cast<jint>(call_id), jres);
        clear_exception(env);
        env->DeleteLocalRef(jres);
    });
}

void notify_haptic_pulse(const obs::recomp::shim::CombatHapticPulse& pulse) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_haptic_pulse == nullptr) return;
        env->CallStaticVoidMethod(r.native_cls, r.mid_haptic_pulse,
                                  static_cast<jint>(pulse.duration_ms),
                                  static_cast<jint>(pulse.amplitude));
        clear_exception(env);
    });
}

void notify_notice(obs::recomp::Notice notice, const std::string& detail) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_notice == nullptr) return;
        jstring jdetail = new_jstring(env, detail);
        env->CallStaticVoidMethod(r.native_cls, r.mid_notice, static_cast<jint>(notice), jdetail);
        clear_exception(env);
        env->DeleteLocalRef(jdetail);
    });
}

void notify_game_stopped(const std::string& reason) {
    with_jni_env([&](JNIEnv* env, JniBridgeRefs& r) {
        if (r.mid_game_stopped == nullptr) return;
        jstring jmsg = new_jstring(env, reason);
        env->CallStaticVoidMethod(r.native_cls, r.mid_game_stopped, jmsg);
        clear_exception(env);
        env->DeleteLocalRef(jmsg);
    });
}

struct AndroidRuntimeState {
    std::mutex lifecycle_mu;  // starting and stopping a session; taken before `mu`
    std::mutex mu;
    // The window the game should draw to (null while the app is off screen) and the size it has.
    // The UI thread changes them; the game thread takes them over between two frames.
    ANativeWindow* window = nullptr;
    std::uint32_t width = 1920U;
    std::uint32_t height = 1080U;
    bool window_changed = false;
    float touch_slop_px = 0.0f;  // screen pixels that a finger may slip in a tap, as Android has it
    std::condition_variable window_cv;
    std::atomic<bool> stop{false};
    bool game_running = false;  // from the start of the game thread to its end
    std::atomic<int> session_token{0};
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
    obs::platform::BigStackThread game_thread;
};

AndroidRuntimeState& state() {
    static AndroidRuntimeState s;
    return s;
}

std::string jstr_to_utf8(JNIEnv* env, jstring s) {
    if (s == nullptr) return {};
    // Not `GetStringUTFChars`: its "modified UTF-8" splits characters beyond U+FFFF.
    const jsize n = env->GetStringLength(s);
    std::vector<jchar> u(static_cast<std::size_t>(n) + 1U);
    env->GetStringRegion(s, 0, n, u.data());
    std::string out;
    for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
        std::uint32_t cp = u[i];
        if (cp >= 0xD800U && cp < 0xDC00U && u[i + 1U] >= 0xDC00U && u[i + 1U] < 0xE000U) {
            cp = 0x10000U + ((cp - 0xD800U) << 10U) + (u[++i] - 0xDC00U);
        }
        auto put = [&out](std::uint32_t b) { out.push_back(static_cast<char>(b)); };
        if (cp < 0x80U) {
            put(cp);
        } else if (cp < 0x800U) {
            put(0xC0U | (cp >> 6U));
            put(0x80U | (cp & 0x3FU));
        } else if (cp < 0x10000U) {
            put(0xE0U | (cp >> 12U));
            put(0x80U | ((cp >> 6U) & 0x3FU));
            put(0x80U | (cp & 0x3FU));
        } else {
            put(0xF0U | (cp >> 18U));
            put(0x80U | ((cp >> 12U) & 0x3FU));
            put(0x80U | ((cp >> 6U) & 0x3FU));
            put(0x80U | (cp & 0x3FU));
        }
    }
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
        r.mid_notice = env->GetStaticMethodID(r.native_cls, "dispatchNotice", "(ILjava/lang/String;)V");
    }
}

// Ends the running session, if any, and waits for its threads. Holds `lifecycle_mu`.
void stop_session(AndroidRuntimeState& st) {
    // A save that is being written is finished first. Not for long: the game may be waiting for a window.
    for (int i = 0; i < 150; ++i) {
        {
            std::lock_guard<std::mutex> lock(st.mu);
            if (!st.session || !st.session->saving()) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    st.stop.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(st.mu);
        if (st.session) st.session->request_stop();
    }
    st.window_cv.notify_all();
    if (st.game_thread.joinable()) st.game_thread.join();
    st.audio_running.store(false, std::memory_order_release);
    if (st.audio_thread.joinable()) st.audio_thread.join();
    std::lock_guard<std::mutex> lock(st.mu);
    if (st.window != nullptr) ANativeWindow_release(st.window);
    st.window = nullptr;
    st.window_changed = false;
    st.mixer.stop_all();
    st.input.reset();
}

// Game thread, between two frames: follow the window, and wait while there is none.
void service_window(AndroidRuntimeState& st) {
    std::unique_lock<std::mutex> lock(st.mu);
    while (st.window_changed) {
        st.window_changed = false;
        if (!st.gles.set_native_window(st.window)) {
            __android_log_print(ANDROID_LOG_WARN, "OpenBros", "Could not switch the drawing surface");
        }
        st.window_cv.notify_all();  // the old window is no longer used
        st.window_cv.wait(lock, [&st] {
            return st.window != nullptr || st.window_changed || st.stop.load(std::memory_order_acquire);
        });
        if (st.stop.load(std::memory_order_acquire)) return;
    }
    const auto& m = st.gles.metrics();
    if (st.width != m.physical_width || st.height != m.physical_height) {
        (void)st.gles.fit_screen(st.width, st.height);
        // It clamps tiny sizes: remember what it chose, or this would repeat every frame.
        st.width = st.gles.metrics().physical_width;
        st.height = st.gles.metrics().physical_height;
    }
}

void audio_loop(AndroidRuntimeState& st) {
    constexpr std::size_t kQueued = 2048U;  // about 43 ms
    std::vector<float> buf;
    auto next_retry = std::chrono::steady_clock::now();
    while (st.audio_running.load(std::memory_order_acquire)) {
        if (st.audio_dev.follow_pause()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        const std::size_t frames = st.audio_dev.frames_wanted(kQueued);
        if (frames > 0U) {
            buf.resize(frames * 2U);
            st.mixer.render(buf.data(), frames);
            (void)st.audio_dev.submit_frames(buf);
        } else if (const auto now = std::chrono::steady_clock::now(); now >= next_retry) {
            (void)st.audio_dev.recover();  // no-op unless the output device went away
            next_retry = now + std::chrono::seconds(1);
        }
        // Nothing plays: enough to keep the queue filled.
        std::this_thread::sleep_for(std::chrono::milliseconds(st.mixer.active_voice_count() == 0U ? 20 : 8));
    }
    st.audio_dev.close();
}

void game_loop(AndroidRuntimeState& st, const obs::recomp::GuestSessionConfig& scfg) {
    std::string err;
    bool gl_ok = false;
    {
        // The user may have left already: start when the window is back.
        std::unique_lock<std::mutex> lock(st.mu);
        st.window_changed = false;
        st.window_cv.notify_all();
        st.window_cv.wait(lock, [&st] { return st.window != nullptr || st.stop.load(std::memory_order_acquire); });
        if (st.stop.load(std::memory_order_acquire)) return;
        st.window_changed = false;
        gl_ok = st.window != nullptr && st.gles.init(st.width, st.height, 1.0f, st.window, &err);
    }
    if (!gl_ok) {
        __android_log_print(ANDROID_LOG_ERROR, "OpenBros", "GLES 3.2 init failed: %s", err.c_str());
        notify_game_stopped("GLES 3.2 init failed: " + err);
        return;
    }

    std::int64_t target_ns = 0;
    {
        std::lock_guard<std::mutex> lock(st.mu);
        target_ns = st.pacer.target_frame_ns();
    }
    auto adpf = obs::platform::android_perf::PerformanceHintSession::create(target_ns > 0 ? target_ns : 16666667LL);
    if (!adpf) (void)obs::platform::android_perf::raise_current_thread_priority();

    auto last_frame_tp = std::chrono::steady_clock::now();
    obs::recomp::GuestSessionCallbacks cbs{};
    cbs.on_load_url = [](const std::string& url) { notify_load_url(url); };
    cbs.on_trigger_event = [](const std::string& name, const std::string& args) { notify_trigger_event(name, args); };
    cbs.on_resolve_call = [](int id, const std::string& res) { notify_resolve_call(id, res); };
    cbs.page_runs = [&st] {
        std::lock_guard<std::mutex> lock(st.mu);
        return st.window != nullptr;
    };
    cbs.on_haptic_pulse = [](const obs::recomp::shim::CombatHapticPulse& p) { notify_haptic_pulse(p); };
    cbs.on_after_swap_buffers = [&st, &adpf, &last_frame_tp, target_ns](std::size_t) mutable {
        const auto now = std::chrono::steady_clock::now();
        const std::int64_t work_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(st.gles.frame_done() - last_frame_tp).count();
        if (adpf && work_ns > 0) adpf->report_actual(work_ns);
        const std::int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
        std::int64_t sleep_ns = 0;
        std::int64_t wanted_ns = 0;
        {
            std::lock_guard<std::mutex> lock(st.mu);
            sleep_ns = st.pacer.compute_sleep_ns(now_ns);
            wanted_ns = st.pacer.target_frame_ns();
        }
        if (wanted_ns != target_ns) {  // the frame rate was changed in the game's menu
            target_ns = wanted_ns;
            if (adpf) adpf->update_target(target_ns > 0 ? target_ns : 16666667LL);
        }
        if (sleep_ns > 500000LL) std::this_thread::sleep_for(std::chrono::nanoseconds(sleep_ns));
        service_window(st);
        if (st.gles.context_lost()) {
            std::lock_guard<std::mutex> lock(st.mu);
            if (st.session) st.session->request_stop("Android took the game's pictures out of the graphics memory. Start it again.");
        }
        last_frame_tp = std::chrono::steady_clock::now();
    };
    cbs.on_notice = [](obs::recomp::Notice n, const std::string& detail) { notify_notice(n, detail); };
    // Whoever stopped it knows, and may already show the next game.
    cbs.on_stop = [&st](const std::string& reason) {
        if (!st.stop.load(std::memory_order_acquire)) notify_game_stopped(reason);
    };
    // The main thread waits for the workers' part of each frame, so they need the fast cores as well.
    cbs.on_guest_thread = [&adpf](bool running) {
        obs::platform::ThreadSampler::on_thread(running);
        if (running) (void)obs::platform::android_perf::keep_current_thread_on_fast_cores();
        if (adpf && !running) {
            adpf->remove_current_thread();
        } else if (running && !(adpf && adpf->add_current_thread())) {
            (void)obs::platform::android_perf::raise_current_thread_priority();
        }
    };

    auto sess = std::make_unique<obs::recomp::GuestSession>();
    std::string prep_err;
    bool prepared = false;
    try {
        prepared = sess->prepare(scfg, st.gles, st.input, st.mixer, st.hide_list, cbs, &prep_err);
    } catch (const std::bad_alloc&) {
        prep_err = "The phone has not enough free memory. Close other apps and try again.";
    } catch (const std::exception& e) {
        prep_err = std::string("The game files could not be read: ") + e.what();
    }
    if (!prepared) {
        __android_log_print(ANDROID_LOG_WARN, "OpenBros", "GuestSession not ready: %s", prep_err.c_str());
        if (!st.stop.load(std::memory_order_acquire)) notify_game_stopped(prep_err);
    } else {
        obs::recomp::GuestSession* running = sess.get();
        {
            std::lock_guard<std::mutex> lock(st.mu);
            st.session = std::move(sess);
            // Also covers a stop that arrived while `prepare` was still running.
            if (st.stop.load(std::memory_order_acquire)) running->request_stop();
            if (const auto& m = st.gles.metrics(); st.width != m.physical_width || st.height != m.physical_height) {
                st.gles.resize(st.width, st.height);
                running->set_start_size(m.logical_width, m.logical_height);
            }
        }
        service_window(st);  // the player may have left while it was prepared
        __android_log_print(ANDROID_LOG_INFO, "OpenBros", "Starting Battle Brothers ARM64 runtime (%zu functions)",
                            running->function_count());
        std::string stop_reason;
        const auto sampler = obs::platform::ThreadSampler::start_if_wanted(scfg.user_docs_dir + "/../profile");
        // Read through the kernel, which answers with an error where the game has freed its memory.
        auto scripts = obs::platform::ScriptSampler::start_if_wanted(
            scfg.user_docs_dir + "/../profile",
            [base = running->guest_base(), pid = ::getpid()](std::uint32_t addr, void* out, std::size_t size) {
                iovec to{out, size};
                iovec from{reinterpret_cast<void*>(base + addr), size};
                return ::process_vm_readv(pid, &to, 1U, &from, 1U, 0U) == static_cast<ssize_t>(size);
            });
        (void)running->run(&stop_reason);
        scripts.reset();
        std::unique_ptr<obs::recomp::GuestSession> done;
        {
            std::lock_guard<std::mutex> lock(st.mu);
            done = std::move(st.session);
        }
        done.reset();  // outside the lock: it joins the game's worker threads
    }
    std::lock_guard<std::mutex> lock(st.mu);
    st.gles.shutdown();
    st.window_changed = false;
    st.window_cv.notify_all();
}

}  // namespace

extern "C" {

// Starts a session and returns its number (0 = failed), which `nativeStopSession` takes.
JNIEXPORT jint JNICALL
Java_org_openbros_android_OpenBrosNative_nativeStartSession(
    JNIEnv* env, jclass cls, jobject surface, jint width, jint height,
    jint fps_cap, jstring j_install_dir, jstring j_user_docs_dir, jstring j_recomp_cache_dir,
    jstring j_picture_cache_dir, jboolean backup_saves, jboolean native_code) {
    cache_jni_refs(env, cls);
    auto& st = state();
    std::lock_guard<std::mutex> lifecycle(st.lifecycle_mu);
    stop_session(st);

    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    if (win == nullptr) return 0;

    obs::recomp::GuestSessionConfig scfg{};
    scfg.install_dir = jstr_to_utf8(env, j_install_dir);
    scfg.user_docs_dir = jstr_to_utf8(env, j_user_docs_dir);
    scfg.recomp_cache_dir = jstr_to_utf8(env, j_recomp_cache_dir);
    scfg.picture_cache_dir = jstr_to_utf8(env, j_picture_cache_dir);
    scfg.backup_saves = backup_saves == JNI_TRUE;
    scfg.native_code = native_code == JNI_TRUE;
    {
        std::lock_guard<std::mutex> lock(st.mu);
        st.window = win;
        st.width = static_cast<std::uint32_t>(width > 0 ? width : 1920);
        st.height = static_cast<std::uint32_t>(height > 0 ? height : 1080);
        obs::platform::PerformanceSettings pcfg{};
        pcfg.frame_rate_cap = obs::platform::frame_rate_cap_from_hz(fps_cap);
        st.pacer.set_settings(pcfg);
        (void)st.coui_archive.mount(scfg.install_dir, &st.hide_list);
    }
    st.stop.store(false, std::memory_order_release);

    st.audio_running.store(true, std::memory_order_release);
    (void)st.audio_dev.open(obs::audio::AudioDeviceSpec{48000U, 2U, 512U});
    st.audio_thread = std::thread([&st]() { audio_loop(st); });
    {
        std::lock_guard<std::mutex> lock(st.mu);
        st.game_running = true;
    }
    st.game_thread = obs::platform::BigStackThread([&st, scfg]() {
        // Attached once for its whole life: `with_jni_env` would otherwise do it on every call.
        JNIEnv* thread_env = nullptr;
        const bool attached = jni_refs().vm->AttachCurrentThread(&thread_env, nullptr) == JNI_OK;
        game_loop(st, scfg);
        {
            std::lock_guard<std::mutex> lock(st.mu);
            st.game_running = false;
        }
        st.window_cv.notify_all();
        if (attached) jni_refs().vm->DetachCurrentThread();
    }, 64U * 1024U * 1024U);
    return st.session_token.fetch_add(1) + 1;
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeStopSession(JNIEnv*, jclass, jint token) {
    auto& st = state();
    std::lock_guard<std::mutex> lifecycle(st.lifecycle_mu);
    if (st.session_token.load() == token) stop_session(st);
}

// The window came back, or changed size. The game keeps running with it.
JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeSurfaceChanged(
    JNIEnv* env, jclass, jobject surface, jint width, jint height) {
    auto& st = state();
    if (width <= 0 || height <= 0) return;
    ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
    if (win == nullptr) return;
    std::lock_guard<std::mutex> lock(st.mu);
    st.width = static_cast<std::uint32_t>(width);
    st.height = static_cast<std::uint32_t>(height);
    if (win == st.window) {
        ANativeWindow_release(win);
    } else {
        if (st.window != nullptr) ANativeWindow_release(st.window);
        st.window = win;
        st.window_changed = true;
    }
    st.window_cv.notify_all();
}

// The window goes away (the user left the app). Waits briefly for the game to let go of it; the
// game then sleeps until `nativeSurfaceChanged` or `nativeStopSession`.
JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeSurfaceDestroyed(JNIEnv* env, jclass, jobject surface) {
    auto& st = state();
    ANativeWindow* const gone = surface != nullptr ? ANativeWindow_fromSurface(env, surface) : nullptr;
    ANativeWindow* old = nullptr;
    {
        std::unique_lock<std::mutex> lock(st.mu);
        if (gone != nullptr) ANativeWindow_release(gone);
        if (gone != nullptr && gone != st.window) return;  // of a screen that the next one has already replaced
        old = st.window;
        st.window = nullptr;
        st.window_changed = true;
        st.window_cv.wait_for(lock, std::chrono::milliseconds(500), [&st] { return !st.window_changed || !st.game_running; });
    }
    // Still referenced by EGL if the wait timed out, so this never frees a window in use.
    if (old != nullptr) ANativeWindow_release(old);
}

// Before a session starts or its window changes: how many game pixels the screen is high at most.
JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeSetViewHeight(JNIEnv*, jclass, jint pixels) {
    obs::graphics::AspectScaler::set_view_height(static_cast<std::uint32_t>(pixels > 0 ? pixels : 0));
}

// Width in game pixels: that of the running game, which keeps it, or else the one for this window size.
JNIEXPORT jint JNICALL
Java_org_openbros_android_OpenBrosNative_nativeLogicalWidth(JNIEnv*, jclass, jint width, jint height) {
    {
        auto& st = state();
        std::lock_guard<std::mutex> lock(st.mu);
        if (st.session) return static_cast<jint>(st.gles.metrics().logical_width);
    }
    obs::graphics::AspectScaler scaler;
    return static_cast<jint>(scaler.configure(static_cast<std::uint32_t>(width > 0 ? width : 1),
                                              static_cast<std::uint32_t>(height > 0 ? height : 1)).logical_width);
}

JNIEXPORT jbyteArray JNICALL
Java_org_openbros_android_OpenBrosNative_nativeReadCouiAsset(
    JNIEnv* env, jclass, jstring j_virtual_path) {
    const std::string vpath = jstr_to_utf8(env, j_virtual_path);
    std::vector<std::uint8_t> bytes;
    if (vpath.rfind("procedural/", 0U) == 0U) {
        std::shared_ptr<obs::recomp::shim::ResourceRequest> request;
        {
            auto& st = state();
            std::lock_guard<std::mutex> lock(st.mu);
            if (st.session) request = st.session->request_resource("coui://" + vpath);
        }
        if (!request || !request->wait(std::chrono::seconds(10), bytes)) {
            __android_log_print(ANDROID_LOG_WARN, "OpenBros", "No picture for %s", vpath.c_str());
            return nullptr;
        }
    } else if (!state().coui_archive.read_asset(vpath, bytes)) {
        return nullptr;
    }
    if (bytes.size() > (32U << 20U)) {  // more than Java may have room for
        __android_log_print(ANDROID_LOG_WARN, "OpenBros", "Too large for the page: %s", vpath.c_str());
        return nullptr;
    }
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(bytes.size()));
    clear_exception(env);  // out of memory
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
    JNIEnv*, jclass, jint fps_cap, jint hover_hold_ms, jfloat master_volume, jint touch_slop_px) {
    auto& st = state();
    {
        std::lock_guard<std::mutex> lock(st.mu);
        obs::platform::PerformanceSettings pcfg{};
        pcfg.frame_rate_cap = obs::platform::frame_rate_cap_from_hz(fps_cap);
        st.pacer.set_settings(pcfg);
        st.touch_slop_px = static_cast<float>(touch_slop_px);
    }
    auto hcfg = st.input.hex_config();
    hcfg.hover_hold_ms = static_cast<std::uint32_t>(hover_hold_ms > 0 ? hover_hold_ms : 250);
    st.input.set_hex_config(hcfg);
    st.mixer.set_output_gain(master_volume);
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
        if (action == 0) st.input.set_drag_threshold(st.touch_slop_px / st.gles.metrics().scale_x);
    }
    const auto t = static_cast<std::uint64_t>(time_ms > 0 ? time_ms : 0);
    if (action == 0) st.input.on_touch_down(pointer_id, gx, gy, t);
    else if (action == 2) st.input.on_touch_move(pointer_id, gx, gy, t);
    else if (action == 3) st.input.on_touch_cancel(t);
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
Java_org_openbros_android_OpenBrosNative_nativeOnPointerOverPage(
    JNIEnv*, jclass, jfloat phys_x, jfloat phys_y) {
    auto& st = state();
    float gx = phys_x;
    float gy = phys_y;
    {
        std::lock_guard<std::mutex> lock(st.mu);
        st.gles.scaler().physical_to_guest(phys_x, phys_y, gx, gy);
    }
    st.input.push_pointer_off_world(static_cast<std::int32_t>(gx), static_cast<std::int32_t>(gy));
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
    constexpr std::uint32_t kKeys[3] = {0x01U, 0x02U, 0x04U};
    if (down != JNI_TRUE && button >= 0 && button < 3 && !st.input.is_vk_down(kKeys[button])) return;  // released already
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

JNIEXPORT jlong JNICALL
Java_org_openbros_android_OpenBrosNative_nativePadFrame(
    JNIEnv*, jclass, jfloat left_x, jfloat left_y, jfloat right_x, jfloat right_y, jfloat seconds, jboolean battle) {
    auto& pad = state().input.pad;
    pad.sticks(left_x, left_y, right_x, right_y, seconds, battle == JNI_TRUE);
    const auto at = pad.position();
    const auto x = static_cast<std::uint64_t>(at.x * 1e6f);
    const auto y = static_cast<std::uint64_t>(at.y * 1e6f);
    return static_cast<jlong>((x << 32U) | y);
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativePadStep(JNIEnv*, jclass, jint dx, jint dy) {
    state().input.pad.step(dx, dy);
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativePadCenter(JNIEnv*, jclass) {
    state().input.pad.center();
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativePadClick(JNIEnv*, jclass, jint button) {
    state().input.push_pad_click(button);
}

JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativePadLeave(JNIEnv*, jclass) {
    state().input.pad.leave();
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

// `PowerManager`'s thermal status, 0 to 6.
JNIEXPORT void JNICALL
Java_org_openbros_android_OpenBrosNative_nativeSetThermalStatus(JNIEnv*, jclass, jint status) {
    auto& st = state();
    obs::platform::ThermalSnapshot snap{};
    snap.status = obs::platform::sanitize_thermal_status(status);
    std::lock_guard<std::mutex> lock(st.mu);
    st.pacer.update_thermal(snap);
}

}  // extern "C"

#endif  // __ANDROID__
