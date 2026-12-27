// 32-bit Win32 OS shims for OpenBros M2 (`KERNEL32`, `USER32`, `GDI32`, `ADVAPI32`, `SHELL32`,
// `SHLWAPI`, `WINMM`, `VERSION`, `dbghelp`, offline `steam_api`, plus M2 headless milestone hooks
// for `OPENGL32`, `CoherentUIGT`, and `irrKlang`).
//
// All Win32 APIs use exact x86-32 `stdcall` stack cleanup counts and access guest memory
// exclusively via `GuestArena` (`arena_base` + `UXTW`).

#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#include "obs/platform/archive_reader.h"
#include "obs/platform/big_stack_thread.h"
#include "obs/platform/dir_cache.h"
#include "obs/platform/save_writes.h"
#include "obs/platform/vfs.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_critical_section.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/input_hub.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/seh32.h"
#include "obs/recomp/teb32.h"

namespace obs::recomp::shim {

struct Win32Config {
    std::string install_host_dir;   // Host path backing `C:\BattleBrothers`
    std::string user_docs_host_dir; // Host path backing `C:\Users\Player\Documents`
    std::uint32_t display_width = 1920U;
    std::uint32_t display_height = 1080U;
    std::uint32_t main_image_base = 0x00400000U;
    bool trace_imports = false;
};

class Win32Shim {
public:
    Win32Shim(Runtime& rt, GuestHeap& heap, teb32::ProcessEnv32& proc_env, Win32Config cfg)
        : rt_(rt), arena_(rt.arena()), heap_(heap), proc_(proc_env), cfg_(std::move(cfg)) {
        cur_dir_ = "C:\\BattleBrothers\\win32";
        if (!cfg_.user_docs_host_dir.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(cfg_.user_docs_host_dir + "/Battle Brothers/savegames", ec);
        }
        build_install_index();
        start_time_ = std::chrono::steady_clock::now();
    }

    ~Win32Shim() {
        stop_and_join();
        for (auto& [_, f] : open_files_) {
            if (f.fp != nullptr) (void)saves().close(f.fp, false);  // a save that the game did not finish
        }
    }

    // Wakes every guest thread blocked in a wait, so that it notices `Runtime::stopping()`.
    void wake_all() {
        shutting_down_.store(true);
        {
            std::lock_guard<std::mutex> lock(sync_mu_);
            for (auto& [_, ev] : events_) {
                std::lock_guard<std::mutex> el(ev->mu);
                ev->cv.notify_all();
            }
            for (auto& [_, m] : mutexes_) {
                std::lock_guard<std::mutex> ml(m->mu);
                m->cv.notify_all();
            }
        }
        wake_multi_waits();
    }

    // Ends all guest worker threads. They run translated code on arena memory, so this must finish
    // before the arena, the shims or the code modules go away.
    void stop_and_join() {
        rt_.request_stop();
        wake_all();
        std::vector<platform::BigStackThread> threads;
        {
            std::lock_guard<std::mutex> lock(sync_mu_);
            threads.swap(worker_threads_);
        }
        for (auto& t : threads) {
            if (t.joinable()) t.join();
        }
    }

    // The file ends where its next byte would go.
    [[nodiscard]] static bool cut_here(std::FILE* fp) {
        const long at = std::ftell(fp);
#if defined(_WIN32)
        return at >= 0 && ::_chsize_s(::_fileno(fp), at) == 0;
#else
        return at >= 0 && ::ftruncate(::fileno(fp), at) == 0;
#endif
    }

    // Spawns a real host thread running a 32-bit `__stdcall` guest thread proc
    // (`unsigned __stdcall proc(void* arg)`), with its own 512 KiB guest stack, TEB, and PE `.tls`.
    std::uint32_t spawn_guest_thread(GuestAddr start_va, GuestAddr arg_va, std::uint32_t* tid_out = nullptr) {
        if (rt_.find(start_va) == nullptr || rt_.stopping()) return 0U;
        const GuestAddr stack_base = arena_.alloc_region(512U * 1024U);
        if (stack_base == 0U) return 0U;
        const GuestAddr stack_top = stack_base + 512U * 1024U - 0x1000U;
        teb32::ThreadEnv32 tenv{};
        if (!proc_.create_thread(stack_top, stack_base, tenv) || !proc_.init_thread_pe_tls(tenv.teb_va)) {
            return 0U;
        }
        if (tid_out != nullptr) *tid_out = tenv.tid;
        const std::uint32_t h = next_handle_.fetch_add(1U);
        auto done_ev = std::make_shared<EventObj>();
        done_ev->manual_reset = true;
        {
            std::lock_guard<std::mutex> lock(sync_mu_);
            if (shutting_down_.load()) return 0U;  // `stop_and_join` has already collected the threads
            events_[h] = done_ev;
            try {
                worker_threads_.emplace_back([this, start_va, arg_va, stack_top, teb_va = tenv.teb_va, done_ev]() {
                CpuState tcpu{};
                tcpu.arena_base = arena_.base_address();
                tcpu.hooks = rt_.hooks();
                tcpu.teb = teb_va;
                tcpu.gpr[4] = stack_top;
                tcpu.gpr[4] -= 4U; arena_.write<std::uint32_t>(tcpu.gpr[4], arg_va);
                tcpu.gpr[4] -= 4U; arena_.write<std::uint32_t>(tcpu.gpr[4], 0x0040DEADU);
                if (on_guest_thread) on_guest_thread(true);
                (void)rt_.run_guest(tcpu, start_va, 0x0040DEADU);
                if (on_guest_thread) on_guest_thread(false);
                give_up_mutexes();
                signal(*done_ev);
                });
            } catch (const std::system_error&) {  // no room for one more: the game is told so
                events_.erase(h);
                return 0U;
            }
        }
        return h;
    }

    // Called on each guest worker thread as it starts (true) and ends (false).
    std::function<void(bool running)> on_guest_thread;
    // Optional milestone callback fired when `wglCreateContext` is reached (M2 headless exit gate).
    std::function<void()> on_wgl_create_context;
    // Optional SwapBuffers hook wired to `obs::graphics::Gles32Backend::swap_buffers()` in M3+.
    std::function<bool()> on_swap_buffers;
    // Called after each presented frame on the game's main thread, for shims that call back into it.
    std::function<void(const CpuState&)> on_frame;
    // Optional OpenGL proc resolver fallback for `GetProcAddress(opengl32, name)`.
    std::function<std::uint32_t(const std::string&)> on_gl_get_proc;
    // Optional unified input hub (`PeekMessageW`, `GetAsyncKeyState`, `GetCursorPos`).
    InputHub* input_hub = nullptr;
    // Optional non-destructive mod hide-list filtering disabled `data/*.zip` archives from PhysFS.
    std::shared_ptr<obs::platform::SaveWrites> save_writes = std::make_shared<obs::platform::SaveWrites>();
    const obs::platform::ModHideList* mod_hide_list = nullptr;
    // Track loaded module bases (`name_lower -> base_va`) for GetModuleHandleA/W & GetProcAddress.
    std::unordered_map<std::string, std::uint32_t> module_bases;
    std::unordered_map<std::string, std::uint32_t> dynamic_exports;
    std::vector<std::string> opened_files_log;  // the first ones
    std::size_t opened_files = 0U;
    std::size_t wgl_create_count = 0U;
    std::size_t create_window_count = 0U;

    // Updates logical display dimensions dynamically on device resize / aspect-ratio change.
    void set_logical_display(std::uint32_t width, std::uint32_t height) noexcept {
        cfg_.display_width = width;
        cfg_.display_height = height;
    }

    // Translates a Win32 path (relative or `C:\...`) to a host filesystem path (case-insensitive on Linux).
    // `absent`: set when the path is known not to exist, so that the caller need not look again.
    // The game made or removed a file.
    void files_changed() { dir_cache_.changed(); }

    std::string map_win32_path(const std::string& raw, bool* absent = nullptr) {
        if (absent != nullptr) *absent = false;
        std::string p = raw;
        for (char& c : p) {
            if (c == '\\') c = '/';
        }
        // Strip leading `//?/` extended path prefix if present.
        if (p.rfind("//?/", 0) == 0) p = p.substr(4U);

        // Make relative paths absolute against `cur_dir_`.
        const bool has_drive = p.size() >= 2U && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':';
        if (!has_drive) {
            std::string base = cur_dir_;
            for (char& c : base) if (c == '\\') c = '/';
            if (!p.empty() && p[0] == '/') p = "C:" + p;
            else p = base + "/" + p;
        }

        // Collapse `.` and `..` segments cleanly.
        std::vector<std::string> parts;
        std::string drive = p.size() >= 2U ? p.substr(0, 2) : "C:";
        std::size_t pos = p.size() >= 2U && p[1] == ':' ? 2U : 0U;
        while (pos < p.size()) {
            while (pos < p.size() && p[pos] == '/') ++pos;
            const std::size_t next = p.find('/', pos);
            const std::string seg = p.substr(pos, next == std::string::npos ? std::string::npos : next - pos);
            pos = next == std::string::npos ? p.size() : next + 1U;
            if (seg.empty() || seg == ".") continue;
            if (seg == "..") {
                if (!parts.empty()) parts.pop_back();
            } else {
                parts.push_back(seg);
            }
        }

        auto lower_str = [](std::string s) {
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        };

        std::string host_root;
        std::size_t start_idx = 0U;
        if (!parts.empty() && lower_str(parts[0]) == "battlebrothers") {
            host_root = cfg_.install_host_dir;
            start_idx = 1U;
        } else if (parts.size() >= 3U && lower_str(parts[0]) == "users" &&
                   lower_str(parts[2]) == "documents") {
            host_root = cfg_.user_docs_host_dir;
            start_idx = 3U;
        } else {
            // Fallback: treat relative to install dir.
            host_root = cfg_.install_host_dir;
            start_idx = 0U;
        }

        // O(1) in-RAM lookup for read-only `install_host_dir` (eliminates thousands of slow
        // filesystem/9p probes when PhysFS checks loose `data/scripts/*` paths before `.dat` archives).
        if (host_root == cfg_.install_host_dir && install_indexed_) {
            std::string rel_key;
            for (std::size_t i = start_idx; i < parts.size(); ++i) {
                if (!rel_key.empty()) rel_key.push_back('/');
                rel_key += lower_str(parts[i]);
            }
            if (rel_key.empty()) return cfg_.install_host_dir;
            auto it = install_index_.find(rel_key);
            if (it != install_index_.end()) {
                return it->second.host_path;
            }
            // Known absent inside read-only install tree -> return synthetic non-existent marker.
            if (absent != nullptr) *absent = true;
            return std::string("\x01missing/") + rel_key;
        }

        // Resolve each component case-insensitively on POSIX hosts.
        std::string cur = host_root;
        bool found = true;
        for (std::size_t i = start_idx; i < parts.size(); ++i) {
            const std::string name = found ? dir_cache_.find(cur, parts[i]) : std::string();
            found = !name.empty();
            cur += "/" + (found ? name : parts[i]);
        }
        if (absent != nullptr) *absent = !found;
        return cur;
    }

    bool bind(std::uint32_t slot_va, const std::string& dll_raw, const std::string& name) {
        std::string dll = dll_raw;
        for (char& c : dll) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        auto reg_std = [&](std::uint32_t argc, std::function<std::uint32_t(CpuState&)> fn) {
            rt_.register_import(slot_va, [this, argc, fn = std::move(fn), name](CpuState& s, GuestArena&) {
                if (cfg_.trace_imports) {
                    std::fprintf(stderr, "[imp] %s\n", name.c_str());
                }
                s.gpr[0] = fn(s);
                rt_.return_from_import(s, argc * 4U);
            });
            return true;
        };
        // Shims that use the file and search tables, which all guest threads share.
        auto reg_file = [&](std::uint32_t argc, std::function<std::uint32_t(CpuState&)> fn) {
            return reg_std(argc, [this, fn = std::move(fn)](CpuState& s) {
                std::lock_guard<std::recursive_mutex> lock(files_mu_);
                return fn(s);
            });
        };
        auto reg_void_std = [&](std::uint32_t argc, std::function<void(CpuState&)> fn) {
            rt_.register_import(slot_va, [this, argc, fn = std::move(fn), name](CpuState& s, GuestArena&) {
                if (cfg_.trace_imports) {
                    std::fprintf(stderr, "[imp] %s\n", name.c_str());
                }
                fn(s);
                rt_.return_from_import(s, argc * 4U);
            });
            return true;
        };

        // For the two shims that are called most: one argument, and no second `std::function` inside the first.
        auto reg_lock = [&](auto fn) {
            rt_.register_import(slot_va, [this, fn](CpuState& s, GuestArena&) {
                fn(s);
                rt_.return_from_import(s, 4U);
            });
            return true;
        };

        // --- KERNEL32.dll ---
        if (dll == "kernel32.dll") {
            if (name == "GetLastError") return reg_std(0, [this](CpuState& s) { return proc_.get_last_error(s.teb); });
            if (name == "SetLastError") return reg_void_std(1, [this](CpuState& s) { proc_.set_last_error(s.teb, rt_.stack_arg32(s, 0U)); });
            if (name == "GetCurrentProcessId") return reg_std(0, [](CpuState&) { return 0x1000U; });
            if (name == "GetCurrentThreadId") return reg_std(0, [this](CpuState& s) {
                return s.teb != 0U ? arena_.read<std::uint32_t>(s.teb + teb32::tebo::client_tid) : 1U;
            });
            if (name == "GetCurrentProcess") return reg_std(0, [](CpuState&) { return 0xFFFFFFFFU; });
            if (name == "GetCurrentThread") return reg_std(0, [](CpuState&) { return 0xFFFFFFFEU; });
            if (name == "IsDebuggerPresent") return reg_std(0, [](CpuState&) { return 0U; });
            if (name == "IsProcessorFeaturePresent") return reg_std(1, [this](CpuState& s) {
                const std::uint32_t f = rt_.stack_arg32(s, 0U);
                // Advertise SSE (6), SSE2 (10), SSE3 (13), CMPXCHG8B (4), RDTSC (8), FastFail (23)
                return (f == 4U || f == 6U || f == 8U || f == 10U || f == 13U || f == 23U) ? 1U : 0U;
            });
            if (name == "EncodePointer" || name == "DecodePointer") {
                return reg_std(1, [this](CpuState& s) { return rt_.stack_arg32(s, 0U) ^ 0xA5A55A5AU; });
            }
            if (name == "TlsAlloc") return reg_std(0, [this](CpuState&) { return proc_.tls_alloc(); });
            if (name == "TlsFree") return reg_std(1, [this](CpuState& s) { return proc_.tls_free(rt_.stack_arg32(s, 0U)) ? 1U : 0U; });
            if (name == "TlsGetValue") return reg_std(1, [this](CpuState& s) {
                proc_.set_last_error(s.teb, 0U);
                return proc_.tls_get(s.teb, rt_.stack_arg32(s, 0U));
            });
            if (name == "TlsSetValue") return reg_std(2, [this](CpuState& s) {
                return proc_.tls_set(s.teb, rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U)) ? 1U : 0U;
            });
            if (name == "QueryPerformanceFrequency") return reg_std(1, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 0U);
                if (out != 0U) arena_.write<std::int64_t>(out, 10000000LL);
                return 1U;
            });
            if (name == "QueryPerformanceCounter") return reg_std(1, [this](CpuState& s) {
                const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now() - start_time_).count();
                const GuestAddr out = rt_.stack_arg32(s, 0U);
                if (out != 0U) arena_.write<std::int64_t>(out, ns / 100LL);
                return 1U;
            });
            if (name == "GetTickCount") return reg_std(0, [this](CpuState&) {
                return static_cast<std::uint32_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start_time_).count());
            });
            if (name == "GetSystemTimeAsFileTime") return reg_void_std(1, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 0U);
                if (out != 0U) arena_.write<std::uint64_t>(out, 134000000000000000ULL);
            });
            if (name == "FileTimeToSystemTime" || name == "SystemTimeToTzSpecificLocalTime") {
                return reg_std(name == "FileTimeToSystemTime" ? 2U : 3U, [this, name](CpuState& s) {
                    const GuestAddr out = rt_.stack_arg32(s, name == "FileTimeToSystemTime" ? 1U : 2U);
                    if (out != 0U) {
                        std::memset(arena_.guest_ptr(out), 0, 16U);
                        arena_.write<std::uint16_t>(out + 0, 2026U);
                        arena_.write<std::uint16_t>(out + 2, 12U);
                        arena_.write<std::uint16_t>(out + 6, 21U);
                    }
                    return 1U;
                });
            }
            if (name == "GetTimeZoneInformation") return reg_std(1, [this](CpuState& s) {
                const GuestAddr out = rt_.stack_arg32(s, 0U);
                if (out != 0U) std::memset(arena_.guest_ptr(out), 0, 172U);
                return 0U;
            });
            if (name == "Sleep") return reg_void_std(1, [this](CpuState& s) {
                const std::uint32_t ms = rt_.stack_arg32(s, 0U);
                const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
                if (ms == 0U) {
                    // The game's main loop waits for its worker thread with `while (busy) Sleep(0)`. Back-to-back
                    // calls nap instead, which leaves the fast core to that worker.
                    static thread_local std::chrono::steady_clock::time_point last{};
                    if (until - last < std::chrono::microseconds(20)) {
                        std::this_thread::sleep_for(std::chrono::microseconds(50));
                    } else {
                        std::this_thread::yield();
                    }
                    last = std::chrono::steady_clock::now();
                    return;
                }
                // In slices, so that a long sleep does not hold up the end of the session.
                for (auto now = std::chrono::steady_clock::now(); now < until && !rt_.stopping();
                     now = std::chrono::steady_clock::now()) {
                    std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(until - now, std::chrono::milliseconds(50)));
                }
            });
            // Real thread-safe sync primitives (`CRITICAL_SECTION`, `Event`, `WaitForSingleObject`).
            if (name == "InitializeSListHead") return reg_void_std(1, [](CpuState&) {});
            if (name == "InitializeCriticalSection" || name == "DeleteCriticalSection") {
                return reg_void_std(1, [this](CpuState& s) { critical_section(s).reset(); });
            }
            if (name == "EnterCriticalSection") {
                return reg_lock([this](CpuState& s) {
                    critical_section(s).enter([this] { return rt_.stopping(); });
                });
            }
            if (name == "LeaveCriticalSection") {
                return reg_lock([this](CpuState& s) { critical_section(s).leave(); });
            }
            if (name == "InitializeCriticalSectionAndSpinCount") {
                return reg_std(2, [this](CpuState& s) {
                    critical_section(s).reset();
                    return 1U;
                });
            }
            if (name == "TryEnterCriticalSection") {
                return reg_std(1, [this](CpuState& s) {
                    return critical_section(s).try_enter() ? 1U : 0U;
                });
            }
            if (name == "InterlockedFlushSList") return reg_std(1, [](CpuState&) { return 0U; });
            if (name == "InterlockedPushEntrySList") return reg_std(2, [](CpuState&) { return 0U; });
            if (name == "CreateEventA" || name == "CreateEventW") {
                return reg_std(4, [this](CpuState& s) {
                    auto ev = std::make_shared<EventObj>();
                    ev->manual_reset = rt_.stack_arg32(s, 1U) != 0U;
                    ev->signaled = rt_.stack_arg32(s, 2U) != 0U;
                    const std::uint32_t h = next_handle_.fetch_add(1U);
                    std::lock_guard<std::mutex> lock(sync_mu_);
                    events_[h] = std::move(ev);
                    return h;
                });
            }
            if (name == "CreateMutexA") {
                return reg_std(3, [this](CpuState& s) {
                    auto m = std::make_shared<MutexObj>();
                    if (rt_.stack_arg32(s, 1U) != 0U) {
                        m->owner = std::this_thread::get_id();
                        m->depth = 1U;
                    }
                    const std::uint32_t h = next_handle_.fetch_add(1U);
                    std::lock_guard<std::mutex> lock(sync_mu_);
                    mutexes_[h] = std::move(m);
                    return h;
                });
            }
            if (name == "SetEvent") {
                return reg_std(1, [this](CpuState& s) {
                    if (auto ev = find_event(rt_.stack_arg32(s, 0U))) signal(*ev);
                    return 1U;
                });
            }
            if (name == "ResetEvent") {
                return reg_std(1, [this](CpuState& s) {
                    if (auto ev = find_event(rt_.stack_arg32(s, 0U))) {
                        std::lock_guard<std::mutex> el(ev->mu);
                        ev->signaled = false;
                    }
                    return 1U;
                });
            }
            if (name == "ReleaseMutex") {
                return reg_std(1, [this](CpuState& s) {
                    const auto m = find_mutex(rt_.stack_arg32(s, 0U));
                    if (m == nullptr) return 1U;
                    bool in_multi_wait = false;
                    {
                        std::lock_guard<std::mutex> lock(m->mu);
                        if (m->depth == 0U || m->owner != std::this_thread::get_id()) return 0U;
                        if (--m->depth != 0U) return 1U;
                        in_multi_wait = m->multi_waits != 0U;
                    }
                    m->cv.notify_one();
                    if (in_multi_wait) wake_multi_waits();
                    return 1U;
                });
            }
            if (name == "WaitForSingleObject" || name == "WaitForSingleObjectEx") {
                return reg_std(name == "WaitForSingleObject" ? 2U : 3U, [this](CpuState& s) {
                    const std::uint32_t h = rt_.stack_arg32(s, 0U);
                    const std::uint32_t ms = rt_.stack_arg32(s, 1U);
                    if (const auto m = find_mutex(h)) {
                        std::unique_lock<std::mutex> lock(m->mu);
                        const auto mine = [&] { return m->take() || shutting_down_.load(); };
                        if (ms == 0xFFFFFFFFU) {
                            m->cv.wait(lock, mine);
                        } else if (!m->cv.wait_for(lock, std::chrono::milliseconds(ms), mine)) {
                            return 0x00000102U;  // WAIT_TIMEOUT
                        }
                        return 0U;
                    }
                    if (auto ev = find_event(h)) {
                        std::unique_lock<std::mutex> el(ev->mu);
                        const std::uint32_t pulses = ev->pulses;
                        auto pred = [&]() { return ev->signaled || ev->pulses != pulses || shutting_down_.load(); };
                        bool ok = true;
                        if (ms == 0xFFFFFFFFU) {
                            ev->cv.wait(el, pred);
                        } else {
                            ok = ev->cv.wait_for(el, std::chrono::milliseconds(ms), pred);
                        }
                        if (!ok) return 0x00000102U;  // WAIT_TIMEOUT
                        if (!ev->manual_reset) ev->signaled = false;
                    }
                    return 0U;  // WAIT_OBJECT_0
                });
            }
            if (name == "WaitForMultipleObjects") {
                return reg_std(4, [this](CpuState& s) {
                    const std::uint32_t count = std::min<std::uint32_t>(rt_.stack_arg32(s, 0U), 64U);
                    const GuestAddr handles_va = rt_.stack_arg32(s, 1U);
                    const std::uint32_t ms = rt_.stack_arg32(s, 3U);
                    struct Waited {
                        std::shared_ptr<EventObj> ev;
                        std::shared_ptr<MutexObj> mutex;
                        std::uint32_t pulses = 0U;

                        void count(std::uint32_t change) const {
                            if (ev) {
                                std::lock_guard<std::mutex> el(ev->mu);
                                ev->multi_waits += change;
                            }
                            if (mutex) {
                                std::lock_guard<std::mutex> ml(mutex->mu);
                                mutex->multi_waits += change;
                            }
                        }
                    };
                    struct AllWaited : std::vector<Waited> {
                        using std::vector<Waited>::vector;
                        ~AllWaited() {
                            for (const Waited& w : *this) w.count(~0U);  // one less
                        }
                    };
                    AllWaited all(handles_va != 0U ? count : 0U);
                    for (std::uint32_t i = 0; i < all.size(); ++i) {
                        const auto h = arena_.read<std::uint32_t>(handles_va + i * 4U);
                        all[i] = {find_event(h), find_mutex(h), 0U};
                        all[i].count(1U);  // from here on, a signal wakes this thread
                        if (!all[i].ev) continue;
                        std::lock_guard<std::mutex> el(all[i].ev->mu);
                        all[i].pulses = all[i].ev->pulses;
                    }
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
                    while (!shutting_down_.load()) {
                        // Read before the events: a signal that comes after this ends the wait below.
                        std::uint64_t seen = 0U;
                        {
                            std::lock_guard<std::mutex> lock(multi_mu_);
                            seen = multi_signals_;
                        }
                        for (std::uint32_t i = 0; i < all.size(); ++i) {
                            if (all[i].mutex) {
                                std::lock_guard<std::mutex> ml(all[i].mutex->mu);
                                if (all[i].mutex->take()) return i;
                            }
                            EventObj* const ev = all[i].ev.get();
                            if (ev == nullptr) continue;
                            std::lock_guard<std::mutex> el(ev->mu);
                            if (ev->signaled || ev->pulses != all[i].pulses) {
                                if (!ev->manual_reset) ev->signaled = false;
                                return i;  // WAIT_OBJECT_0 + i
                            }
                        }
                        std::unique_lock<std::mutex> lock(multi_mu_);
                        const auto signalled = [&] { return multi_signals_ != seen || shutting_down_.load(); };
                        if (ms == 0xFFFFFFFFU) {
                            multi_cv_.wait(lock, signalled);
                        } else if (!multi_cv_.wait_until(lock, deadline, signalled)) {
                            return 0x00000102U;  // WAIT_TIMEOUT
                        }
                    }
                    return 0U;
                });
            }
            if (name == "CloseHandle") return reg_file(1, [this](CpuState& s) {
                const std::uint32_t h = rt_.stack_arg32(s, 0U);
                {
                    std::lock_guard<std::mutex> lock(sync_mu_);
                    events_.erase(h);
                    mutexes_.erase(h);
                }
                auto it = open_files_.find(h);
                if (it != open_files_.end()) {
                    const bool stored = it->second.fp == nullptr || saves().close(it->second.fp);
                    const bool save = it->second.fp != nullptr && obs::platform::SaveWrites::is_save(it->second.host_path);
                    open_files_.erase(it);
                    if (save) files_changed();  // it is there under its own name now
                    if (!stored) {
                        proc_.set_last_error(s.teb, kDiskFull);
                        return 0U;
                    }
                }
                return 1U;
            });

            // Filesystem (backed by real host files so PhysFS mounts `data_001.dat` and DLCs!)
            if (name == "CreateFileA" || name == "CreateFileW") {
                return reg_file(7, [this, name](CpuState& s) {
                    const std::string raw = name == "CreateFileW"
                                                ? read_wstr(rt_.stack_arg32(s, 0U))
                                                : arena_.read_cstr(rt_.stack_arg32(s, 0U));
                    const std::uint32_t access = rt_.stack_arg32(s, 1U);
                    const std::uint32_t disp = rt_.stack_arg32(s, 4U);
                    const bool want_write = (access & 0x40000000U) != 0U;
                    bool absent = false;
                    const std::string host = map_win32_path(raw, &absent);
                    if (absent && (!want_write || host[0] == '\x01')) {
                        proc_.set_last_error(s.teb, 2U);  // ERROR_FILE_NOT_FOUND
                        return 0xFFFFFFFFU;
                    }
                    if (mod_hide_list != nullptr &&
                        (mod_hide_list->is_hidden_path(raw) || mod_hide_list->is_hidden_path(host))) {
                        proc_.set_last_error(s.teb, 2U);  // ERROR_FILE_NOT_FOUND
                        return 0xFFFFFFFFU;
                    }
                    if (!want_write) {
                        if (auto reader = open_archive(host)) {
                            const std::uint32_t h = next_handle_++;
                            open_files_[h] = {nullptr, host, std::move(reader)};
                            log_opened(host);
                            proc_.set_last_error(s.teb, 0U);
                            return h;
                        }
                    }
                    archives_.erase(host);  // handles that are open keep the old one
                    // 1 CREATE_NEW, 2 CREATE_ALWAYS, 3 OPEN_EXISTING, 4 OPEN_ALWAYS, 5 TRUNCATE_EXISTING
                    std::error_code ec;
                    const bool there = want_write && std::filesystem::exists(host, ec);
                    if (want_write && (there ? disp == 1U : disp == 3U || disp == 5U)) {
                        proc_.set_last_error(s.teb, there ? 80U : 2U);  // ERROR_FILE_EXISTS, ERROR_FILE_NOT_FOUND
                        return 0xFFFFFFFFU;
                    }
                    const char* const mode = !want_write ? "rb" : there && (disp == 3U || disp == 4U) ? "r+b" : "w+b";
                    std::FILE* fp = saves().open(host, mode);
                    const bool full = fp == nullptr && errno == ENOSPC;
                    if (want_write) files_changed();
                    if (fp != nullptr && want_write) {
                        std::setvbuf(fp, nullptr, _IONBF, 0);
                    }
                    if (cfg_.trace_imports) {
                        std::fprintf(stderr, "  -> CreateFile('%s' -> '%s', mode=%s) = %s\n",
                                     raw.c_str(), host.c_str(), mode, fp ? "OK" : "FAIL");
                    }
                    if (fp == nullptr) {
                        proc_.set_last_error(s.teb, full ? kDiskFull : 2U);  // or ERROR_FILE_NOT_FOUND
                        return 0xFFFFFFFFU;
                    }
                    const std::uint32_t h = next_handle_++;
                    open_files_[h] = {fp, host, nullptr};
                    log_opened(host);
                    proc_.set_last_error(s.teb, 0U);
                    return h;
                });
            }
            if (name == "ReadFile") {
                return reg_file(5, [this](CpuState& s) {
                    const std::uint32_t h = rt_.stack_arg32(s, 0U);
                    const GuestAddr buf = rt_.stack_arg32(s, 1U);
                    const std::uint32_t n = rt_.stack_arg32(s, 2U);
                    const GuestAddr out_n = rt_.stack_arg32(s, 3U);
                    OpenFile* const file = find_file(h);
                    if (file == nullptr || buf == 0U) return 0U;
                    const std::size_t got = file->read(arena_.guest_ptr(buf), n);
                    if (out_n != 0U) arena_.write<std::uint32_t>(out_n, static_cast<std::uint32_t>(got));
                    return 1U;
                });
            }
            if (name == "WriteFile") {
                return reg_file(5, [this](CpuState& s) {
                    const std::uint32_t h = rt_.stack_arg32(s, 0U);
                    const GuestAddr buf = rt_.stack_arg32(s, 1U);
                    const std::uint32_t n = rt_.stack_arg32(s, 2U);
                    const GuestAddr out_n = rt_.stack_arg32(s, 3U);
                    OpenFile* const file = find_file(h);
                    if (file == nullptr || file->fp == nullptr || buf == 0U) return 0U;
                    const std::size_t put = std::fwrite(arena_.guest_ptr(buf), 1U, n, file->fp);
                    if (out_n != 0U) arena_.write<std::uint32_t>(out_n, static_cast<std::uint32_t>(put));
                    if (put < n) {
                        saves().failed(file->fp);
                        proc_.set_last_error(s.teb, kDiskFull);
                        return 0U;
                    }
                    return 1U;
                });
            }
            if (name == "SetFilePointer") {
                return reg_file(4, [this](CpuState& s) {
                    const std::uint32_t h = rt_.stack_arg32(s, 0U);
                    const std::int32_t dist_lo = static_cast<std::int32_t>(rt_.stack_arg32(s, 1U));
                    const GuestAddr dist_hi_ptr = rt_.stack_arg32(s, 2U);
                    const std::uint32_t method = rt_.stack_arg32(s, 3U);
                    OpenFile* const file = find_file(h);
                    if (file == nullptr) return 0xFFFFFFFFU;
                    std::int64_t dist = dist_lo;
                    if (dist_hi_ptr != 0U) {
                        const std::int32_t hi = arena_.read<std::int32_t>(dist_hi_ptr);
                        dist = (static_cast<std::int64_t>(hi) << 32) | static_cast<std::uint32_t>(dist_lo);
                    }
                    const int origin = method == 1U ? SEEK_CUR : (method == 2U ? SEEK_END : SEEK_SET);
                    if (!file->seek(dist, origin)) return 0xFFFFFFFFU;
                    const std::int64_t pos = file->position();
                    if (dist_hi_ptr != 0U) {
                        arena_.write<std::int32_t>(dist_hi_ptr, static_cast<std::int32_t>((static_cast<std::uint64_t>(pos) >> 32U) & 0xFFFFFFFFULL));
                    }
                    return static_cast<std::uint32_t>(pos & 0xFFFFFFFFULL);
                });
            }
            if (name == "SetFilePointerEx") {  // the 64-bit distance takes two stack slots
                return reg_file(5, [this](CpuState& s) {
                    const std::uint32_t h = rt_.stack_arg32(s, 0U);
                    const std::int64_t dist = arena_.read<std::int64_t>(s.gpr[4] + 8U);
                    const GuestAddr new_pos = rt_.stack_arg32(s, 3U);
                    const std::uint32_t method = rt_.stack_arg32(s, 4U);
                    OpenFile* const file = find_file(h);
                    if (file == nullptr) return 0U;
                    const int origin = method == 1U ? SEEK_CUR : (method == 2U ? SEEK_END : SEEK_SET);
                    if (!file->seek(dist, origin)) return 0U;
                    if (new_pos != 0U) arena_.write<std::int64_t>(new_pos, file->position());
                    return 1U;
                });
            }
            if (name == "GetFileSize") {
                return reg_file(2, [this](CpuState& s) {
                    const std::uint32_t h = rt_.stack_arg32(s, 0U);
                    const GuestAddr hi_ptr = rt_.stack_arg32(s, 1U);
                    OpenFile* const file = find_file(h);
                    if (file == nullptr) return 0xFFFFFFFFU;
                    const std::int64_t end = file->size();
                    if (hi_ptr != 0U) arena_.write<std::uint32_t>(hi_ptr, static_cast<std::uint32_t>((static_cast<std::uint64_t>(end) >> 32U) & 0xFFFFFFFFULL));
                    return static_cast<std::uint32_t>(end & 0xFFFFFFFFULL);
                });
            }
            if (name == "FlushFileBuffers" || name == "SetEndOfFile") {
                return reg_file(1, [this, cut = name == "SetEndOfFile"](CpuState& s) {
                    auto it = open_files_.find(rt_.stack_arg32(s, 0U));
                    if (it == open_files_.end() || it->second.fp == nullptr) return 1U;
                    if (std::fflush(it->second.fp) == 0 && (!cut || cut_here(it->second.fp))) return 1U;
                    saves().failed(it->second.fp);
                    proc_.set_last_error(s.teb, kDiskFull);
                    return 0U;
                });
            }
            if (name == "GetFileAttributesA") {
                return reg_file(1, [this](CpuState& s) {
                    const std::string raw = arena_.read_cstr(rt_.stack_arg32(s, 0U));
                    bool absent = false;
                    const std::string host = map_win32_path(raw, &absent);
                    if (absent) {
                        proc_.set_last_error(s.teb, 2U);
                        return 0xFFFFFFFFU;
                    }
                    if (mod_hide_list != nullptr &&
                        (mod_hide_list->is_hidden_path(raw) || mod_hide_list->is_hidden_path(host))) {
                        proc_.set_last_error(s.teb, 2U);
                        return 0xFFFFFFFFU;
                    }
                    std::error_code ec;
                    const auto status = std::filesystem::status(host, ec);
                    if (!std::filesystem::exists(status)) {
                        proc_.set_last_error(s.teb, 2U);
                        return 0xFFFFFFFFU;
                    }
                    return std::filesystem::is_directory(status) ? 0x10U : 0x20U;
                });
            }
            if (name == "GetFileAttributesExW") {
                return reg_file(3, [this](CpuState& s) {
                    const std::string raw = read_wstr(rt_.stack_arg32(s, 0U));
                    bool absent = false;
                    const std::string host = map_win32_path(raw, &absent);
                    const GuestAddr out = rt_.stack_arg32(s, 2U);
                    if (absent) {
                        proc_.set_last_error(s.teb, 2U);
                        return 0U;
                    }
                    if (mod_hide_list != nullptr &&
                        (mod_hide_list->is_hidden_path(raw) || mod_hide_list->is_hidden_path(host))) {
                        proc_.set_last_error(s.teb, 2U);
                        return 0U;
                    }
                    std::error_code ec;
                    if (!std::filesystem::exists(host, ec) || out == 0U) return 0U;
                    std::memset(arena_.guest_ptr(out), 0, 36U);
                    const bool is_dir = std::filesystem::is_directory(host, ec);
                    arena_.write<std::uint32_t>(out + 0, is_dir ? 0x10U : 0x20U);
                    if (!is_dir) {
                        const auto sz = std::filesystem::file_size(host, ec);
                        arena_.write<std::uint32_t>(out + 28, static_cast<std::uint32_t>(sz >> 32U));
                        arena_.write<std::uint32_t>(out + 32, static_cast<std::uint32_t>(sz & 0xFFFFFFFFU));
                    }
                    return 1U;
                });
            }
            if (name == "FindFirstFileA") {
                return reg_file(2, [this](CpuState& s) {
                    const std::string pattern = arena_.read_cstr(rt_.stack_arg32(s, 0U));
                    const GuestAddr fd_va = rt_.stack_arg32(s, 1U);
                    return find_first_impl(s, pattern, fd_va, /*wide=*/false);
                });
            }
            if (name == "FindFirstFileExW") {
                return reg_file(6, [this](CpuState& s) {
                    const std::string pattern = read_wstr(rt_.stack_arg32(s, 0U));
                    const GuestAddr fd_va = rt_.stack_arg32(s, 2U);
                    return find_first_impl(s, pattern, fd_va, /*wide=*/true);
                });
            }
            if (name == "FindNextFileA" || name == "FindNextFileW") {
                return reg_file(2, [this, name](CpuState& s) {
                    const std::uint32_t h = rt_.stack_arg32(s, 0U);
                    const GuestAddr fd_va = rt_.stack_arg32(s, 1U);
                    auto it = find_handles_.find(h);
                    if (it == find_handles_.end() || it->second.idx >= it->second.entries.size()) {
                        proc_.set_last_error(s.teb, 18U);  // ERROR_NO_MORE_FILES
                        return 0U;
                    }
                    write_find_data(fd_va, it->second.entries[it->second.idx++], name == "FindNextFileW");
                    return 1U;
                });
            }
            if (name == "FindClose") {
                return reg_file(1, [this](CpuState& s) {
                    find_handles_.erase(rt_.stack_arg32(s, 0U));
                    return 1U;
                });
            }
            if (name == "CreateDirectoryA" || name == "CreateDirectoryW") {
                return reg_std(2, [this, name](CpuState& s) {
                    const std::string p = map_win32_path(name == "CreateDirectoryW"
                                                             ? read_wstr(rt_.stack_arg32(s, 0U))
                                                             : arena_.read_cstr(rt_.stack_arg32(s, 0U)));
                    std::error_code ec;
                    std::filesystem::create_directories(p, ec);
                    files_changed();
                    return ec ? 0U : 1U;
                });
            }
            if (name == "DeleteFileA" || name == "RemoveDirectoryA") {
                return reg_std(1, [this, name](CpuState& s) {
                    const std::string p = map_win32_path(arena_.read_cstr(rt_.stack_arg32(s, 0U)));
                    std::error_code ec;
                    if (name == "DeleteFileA") save_writes->keep_before_delete(p);
                    const bool removed = std::filesystem::remove(p, ec);
                    files_changed();
                    return removed ? 1U : 0U;
                });
            }
            if (name == "GetCurrentDirectoryA") {
                return reg_std(2, [this](CpuState& s) {
                    const std::uint32_t cap = rt_.stack_arg32(s, 0U);
                    const GuestAddr buf = rt_.stack_arg32(s, 1U);
                    if (buf != 0U && cap > cur_dir_.size()) {
                        std::memcpy(arena_.guest_ptr(buf), cur_dir_.c_str(), cur_dir_.size() + 1U);
                        return static_cast<std::uint32_t>(cur_dir_.size());
                    }
                    return static_cast<std::uint32_t>(cur_dir_.size() + 1U);
                });
            }
            if (name == "GetDriveTypeA") return reg_std(1, [](CpuState&) { return 3U; });  // DRIVE_FIXED
            if (name == "GetVolumeInformationA") return reg_std(8, [](CpuState&) { return 1U; });
            if (name == "GetFileTime") return reg_std(4, [](CpuState&) { return 1U; });
            if (name == "GetFileInformationByHandle") return reg_std(2, [](CpuState&) { return 1U; });
            if (name == "GetTempPathW") return reg_std(2, [this](CpuState& s) {
                const GuestAddr buf = rt_.stack_arg32(s, 1U);
                return write_wstr(buf, rt_.stack_arg32(s, 0U), "C:\\Users\\Player\\Documents\\");
            });
            if (name == "GetDiskFreeSpaceExW") return reg_std(4, [this](CpuState& s) {
                std::error_code ec;
                const auto space = std::filesystem::space(cfg_.user_docs_host_dir, ec);
                const std::uint64_t free_b = ec ? 16ULL << 30U : static_cast<std::uint64_t>(space.available);
                for (std::uint32_t i = 1; i <= 3; ++i) {
                    const GuestAddr p = rt_.stack_arg32(s, i);
                    if (p != 0U) arena_.write<std::uint64_t>(p, free_b);
                }
                return 1U;
            });

            // Modules & Dynamic lookup
            if (name == "GetModuleHandleA" || name == "GetModuleHandleW") {
                return reg_std(1, [this, name](CpuState& s) {
                    const GuestAddr p = rt_.stack_arg32(s, 0U);
                    if (p == 0U) return cfg_.main_image_base;
                    std::string mod = name == "GetModuleHandleW" ? read_wstr(p) : arena_.read_cstr(p);
                    for (char& c : mod) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    auto it = module_bases.find(mod);
                    return it != module_bases.end() ? it->second : 0x70000000U;
                });
            }
            if (name == "GetModuleFileNameA" || name == "GetModuleFileNameW") {
                return reg_std(3, [this, name](CpuState& s) {
                    const GuestAddr buf = rt_.stack_arg32(s, 1U);
                    const std::uint32_t cap = rt_.stack_arg32(s, 2U);
                    const std::string path = "C:\\BattleBrothers\\win32\\BattleBrothers.exe";
                    if (name == "GetModuleFileNameW") return write_wstr(buf, cap, path);
                    if (buf != 0U && cap > 0U) {
                        const std::size_t n = std::min<std::size_t>(path.size(), cap - 1U);
                        std::memcpy(arena_.guest_ptr(buf), path.c_str(), n);
                        arena_.write<char>(buf + static_cast<std::uint32_t>(n), '\0');
                        return static_cast<std::uint32_t>(n);
                    }
                    return 0U;
                });
            }
            if (name == "LoadLibraryA" || name == "LoadLibraryW" ||
                name == "LoadLibraryExA" || name == "LoadLibraryExW") {
                const bool wide = (name == "LoadLibraryW" || name == "LoadLibraryExW");
                const std::uint32_t argc = (name == "LoadLibraryExA" || name == "LoadLibraryExW") ? 3U : 1U;
                return reg_std(argc, [this, wide](CpuState& s) {
                    const GuestAddr p = rt_.stack_arg32(s, 0U);
                    if (p == 0U) return 0U;
                    std::string mod = wide ? read_wstr(p) : arena_.read_cstr(p);
                    for (char& c : mod) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    // Strip directory prefix if any.
                    const auto sl = mod.find_last_of("\\/");
                    if (sl != std::string::npos) mod = mod.substr(sl + 1U);
                    if (auto it = module_bases.find(mod); it != module_bases.end()) return it->second;
                    // Return 0 for absent optional vendor DLLs (e.g. nvapi.dll, atiadlxx.dll).
                    if (mod.find("nvapi") != std::string::npos || mod.find("atiadl") != std::string::npos ||
                        mod.find("amd") != std::string::npos || mod.find("xinput") != std::string::npos) {
                        proc_.set_last_error(s.teb, 126U);  // ERROR_MOD_NOT_FOUND
                        return 0U;
                    }
                    if (mod.find("opengl32") != std::string::npos) return 0x70010000U;
                    return 0x70000000U;
                });
            }
            if (name == "FreeLibrary") return reg_std(1, [](CpuState&) { return 1U; });
            if (name == "GetProcAddress") {
                return reg_std(2, [this](CpuState& s) {
                    const std::uint32_t hmod = rt_.stack_arg32(s, 0U);
                    const GuestAddr proc_va = rt_.stack_arg32(s, 1U);
                    if (proc_va < 0x10000U) return 0U;
                    const std::string fn = arena_.read_cstr(proc_va);
                    if (auto it = dynamic_exports.find(fn); it != dynamic_exports.end()) return it->second;
                    if (hmod == 0x70010000U && on_gl_get_proc) return on_gl_get_proc(fn);
                    return 0U;
                });
            }

            // Strings / Codepage / System info / SEH
            if (name == "MultiByteToWideChar") {
                return reg_std(6, [this](CpuState& s) {
                    const GuestAddr src = rt_.stack_arg32(s, 2U);
                    const std::int32_t src_len = static_cast<std::int32_t>(rt_.stack_arg32(s, 3U));
                    const GuestAddr dst = rt_.stack_arg32(s, 4U);
                    const std::int32_t dst_cap = static_cast<std::int32_t>(rt_.stack_arg32(s, 5U));
                    const std::string text = src_len < 0 ? (arena_.read_cstr(src) + '\0')
                                                         : std::string(arena_.guest_ptr<const char>(src), static_cast<std::size_t>(src_len));
                    if (dst == 0U || dst_cap == 0) return static_cast<std::uint32_t>(text.size());
                    const std::size_t n = std::min<std::size_t>(text.size(), static_cast<std::size_t>(dst_cap));
                    for (std::size_t i = 0; i < n; ++i) {
                        arena_.write<std::uint16_t>(dst + static_cast<std::uint32_t>(i) * 2U,
                                                    static_cast<unsigned char>(text[i]));
                    }
                    return static_cast<std::uint32_t>(n);
                });
            }
            if (name == "WideCharToMultiByte") {
                return reg_std(8, [this](CpuState& s) {
                    const GuestAddr src = rt_.stack_arg32(s, 2U);
                    const std::int32_t src_len = static_cast<std::int32_t>(rt_.stack_arg32(s, 3U));
                    const GuestAddr dst = rt_.stack_arg32(s, 4U);
                    const std::int32_t dst_cap = static_cast<std::int32_t>(rt_.stack_arg32(s, 5U));
                    std::string out;
                    if (src_len < 0) {
                        out = read_wstr(src);
                        out.push_back('\0');
                    } else {
                        for (std::int32_t i = 0; i < src_len; ++i) {
                            const std::uint16_t ch = arena_.read<std::uint16_t>(src + static_cast<std::uint32_t>(i) * 2U);
                            out.push_back(ch < 128U ? static_cast<char>(ch) : '?');
                        }
                    }
                    if (dst == 0U || dst_cap == 0) return static_cast<std::uint32_t>(out.size());
                    const std::size_t n = std::min<std::size_t>(out.size(), static_cast<std::size_t>(dst_cap));
                    std::memcpy(arena_.guest_ptr(dst), out.data(), n);
                    return static_cast<std::uint32_t>(n);
                });
            }
            if (name == "GetSystemInfo" || name == "GetNativeSystemInfo") {
                return reg_void_std(1, [this](CpuState& s) {
                    const GuestAddr p = rt_.stack_arg32(s, 0U);
                    if (p != 0U) {
                        std::memset(arena_.guest_ptr(p), 0, 36U);
                        arena_.write<std::uint32_t>(p + 4, 4096U);       // dwPageSize
                        arena_.write<std::uint32_t>(p + 8, 0x00010000U); // lpMinimumApplicationAddress
                        arena_.write<std::uint32_t>(p + 12, 0xFFFEFFFFU);
                        arena_.write<std::uint32_t>(p + 20, 4U);         // dwNumberOfProcessors
                        arena_.write<std::uint32_t>(p + 28, 65536U);     // dwAllocationGranularity
                    }
                });
            }
            if (name == "GetVersionExA") {
                return reg_std(1, [this](CpuState& s) {
                    const GuestAddr p = rt_.stack_arg32(s, 0U);
                    if (p != 0U) {
                        arena_.write<std::uint32_t>(p + 4, 6U);    // Major 6.2 (Win8/10)
                        arena_.write<std::uint32_t>(p + 8, 2U);
                        arena_.write<std::uint32_t>(p + 12, 9200U);
                        arena_.write<std::uint32_t>(p + 16, 2U);
                    }
                    return 1U;
                });
            }
            if (name == "GetStartupInfoW") {
                return reg_void_std(1, [this](CpuState& s) {
                    const GuestAddr p = rt_.stack_arg32(s, 0U);
                    if (p != 0U) {
                        std::memset(arena_.guest_ptr(p), 0, 68U);
                        arena_.write<std::uint32_t>(p, 68U);
                    }
                });
            }
            if (name == "RaiseException") {
                rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) { seh32::raise_exception32(rt_, s); });
                return true;
            }
            if (name == "RtlUnwind") {
                return reg_void_std(4, [this](CpuState& s) {
                    seh32::rtl_unwind32(rt_, s, rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                        rt_.stack_arg32(s, 2U), rt_.stack_arg32(s, 3U));
                });
            }
            if (name == "OutputDebugStringA") {
                return reg_void_std(1, [this](CpuState& s) {
                    std::fprintf(stderr, "[OutputDebugStringA] %s\n", arena_.read_cstr(rt_.stack_arg32(s, 0U)).c_str());
                });
            }
            if (name == "VirtualProtect") {
                return reg_std(4, [this](CpuState& s) {
                    const GuestAddr old_p = rt_.stack_arg32(s, 3U);
                    if (old_p != 0U) arena_.write<std::uint32_t>(old_p, 0x04U);
                    return 1U;
                });
            }
            if (name == "VirtualQuery") {
                return reg_std(3, [this](CpuState& s) {
                    const GuestAddr addr = rt_.stack_arg32(s, 0U);
                    const GuestAddr out = rt_.stack_arg32(s, 1U);
                    if (out != 0U) {
                        std::memset(arena_.guest_ptr(out), 0, 28U);
                        arena_.write<std::uint32_t>(out + 0, addr & ~0xFFFU);
                        arena_.write<std::uint32_t>(out + 12, 0x10000U);
                        arena_.write<std::uint32_t>(out + 16, 0x1000U);  // MEM_COMMIT
                        arena_.write<std::uint32_t>(out + 20, 0x04U);    // PAGE_READWRITE
                    }
                    return 28U;
                });
            }
            // Remaining safe KERNEL32 stubs with exact stdcall arg counts.
            if (name == "AreFileApisANSI") return reg_std(0, [](CpuState&) { return 1U; });
            if (name == "SetErrorMode" || name == "SetUnhandledExceptionFilter" || name == "UnhandledExceptionFilter" ||
                name == "LocalFree" || name == "SuspendThread" || name == "ResumeThread") {
                return reg_std(1, [](CpuState&) { return 0U; });
            }
            if (name == "IsBadReadPtr" || name == "SetThreadAffinityMask" || name == "GetCPInfo" ||
                name == "GetExitCodeThread" || name == "GetThreadContext" || name == "SetFileAttributesW" ||
                name == "Process32First" || name == "Process32Next" ||
                name == "TerminateProcess") {
                return reg_std(2, [](CpuState&) { return 0U; });
            }
            if (name == "CreateToolhelp32Snapshot") {
                return reg_std(2, [](CpuState&) { return 0xFFFFFFFFU; });  // INVALID_HANDLE_VALUE
            }
            if (name == "GetEnvironmentVariableA" || name == "CopyFileW" || name == "CreateHardLinkW" ||
                name == "QueueUserWorkItem") {
                return reg_std(3, [](CpuState&) { return 0U; });
            }
            if (name == "GetLocaleInfoW" || name == "GetStringTypeW" || name == "RtlCaptureStackBackTrace") {
                return reg_std(4, [](CpuState&) { return 0U; });
            }
            if (name == "ReadProcessMemory") return reg_std(5, [](CpuState&) { return 0U; });
            if (name == "CompareStringW" || name == "LCMapStringW") return reg_std(6, [](CpuState&) { return 2U; });
            if (name == "FormatMessageA" || name == "FormatMessageW" || name == "DuplicateHandle") {
                return reg_std(7, [](CpuState&) { return 0U; });
            }
        }

        // --- ADVAPI32 / SHELL32 / SHLWAPI / VERSION / WINMM / DBGHELP / STEAM ---
        if (dll == "advapi32.dll") {
            if (name == "SystemFunction036") {  // RtlGenRandom(buf, len)
                return reg_file(2, [this](CpuState& s) {
                    const GuestAddr buf = rt_.stack_arg32(s, 0U);
                    const std::uint32_t len = rt_.stack_arg32(s, 1U);
                    if (buf != 0U) {
                        for (std::uint32_t i = 0; i < len; ++i) {
                            arena_.write<std::uint8_t>(buf + i, static_cast<std::uint8_t>(rng_() & 0xFFU));
                        }
                    }
                    return 1U;
                });
            }
            if (name == "GetUserNameA") return reg_std(2, [this](CpuState& s) {
                const GuestAddr buf = rt_.stack_arg32(s, 0U);
                const GuestAddr len = rt_.stack_arg32(s, 1U);
                const char user[] = "Player";
                if (buf != 0U) std::memcpy(arena_.guest_ptr(buf), user, sizeof(user));
                if (len != 0U) arena_.write<std::uint32_t>(len, sizeof(user));
                return 1U;
            });
            if (name == "RegCloseKey") return reg_std(1, [](CpuState&) { return 0U; });
            if (name == "OpenProcessToken") return reg_std(3, [](CpuState&) { return 0U; });
            if (name == "RegOpenKeyExW") return reg_std(5, [](CpuState&) { return 2U; });
            if (name == "RegQueryValueExW") return reg_std(6, [](CpuState&) { return 2U; });
        }
        if (dll == "shell32.dll") {
            if (name == "SHGetFolderPathA") {
                return reg_std(5, [this](CpuState& s) {
                    const GuestAddr out = rt_.stack_arg32(s, 4U);
                    const std::string docs = "C:\\Users\\Player\\Documents";
                    if (out != 0U) std::memcpy(arena_.guest_ptr(out), docs.c_str(), docs.size() + 1U);
                    return 0U;  // S_OK
                });
            }
            if (name == "ShellExecuteA") return reg_std(6, [](CpuState&) { return 33U; });
        }
        if (dll == "shlwapi.dll" && name == "PathFileExistsA") {
            return reg_std(1, [this](CpuState& s) {
                const std::string raw = arena_.read_cstr(rt_.stack_arg32(s, 0U));
                const std::string host = map_win32_path(raw);
                std::error_code ec;
                const bool ex = std::filesystem::exists(host, ec);
                if (cfg_.trace_imports) {
                    std::fprintf(stderr, "  -> PathFileExistsA('%s' -> '%s') = %d\n", raw.c_str(), host.c_str(), ex ? 1 : 0);
                }
                return ex ? 1U : 0U;
            });
        }
        if (dll == "version.dll") {
            if (name == "GetFileVersionInfoSizeA") return reg_std(2, [](CpuState&) { return 0U; });
            if (name == "GetFileVersionInfoA" || name == "VerQueryValueA") return reg_std(4, [](CpuState&) { return 0U; });
        }
        if (dll == "winmm.dll") {
            if (name == "timeBeginPeriod" || name == "timeEndPeriod") return reg_std(1, [](CpuState&) { return 0U; });
            if (name == "timeGetDevCaps") return reg_std(2, [this](CpuState& s) {
                const GuestAddr p = rt_.stack_arg32(s, 0U);
                if (p != 0U) { arena_.write<std::uint32_t>(p, 1U); arena_.write<std::uint32_t>(p + 4, 1000U); }
                return 0U;
            });
            if (name == "joyGetDevCapsW") return reg_std(3, [](CpuState&) { return 165U; });  // JOYERR_PARMS (no joystick)
        }
        if (dll == "dbghelp.dll") {
            if (name == "SymCleanup") return reg_std(1, [](CpuState&) { return 1U; });
            if (name == "SymInitialize") return reg_std(3, [](CpuState&) { return 1U; });
            if (name == "SymGetSymFromAddr64" || name == "SymGetLineFromAddr64") return reg_std(4, [](CpuState&) { return 0U; });
        }
        if (dll == "steam_api.dll") {
            // cdecl offline Steamworks stub (returns 0; never spoofs DRM or ownership).
            rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
                s.gpr[0] = 0U;
                rt_.return_from_import(s, 0U);
            });
            return true;
        }
        if (dll == "galaxy.dll") {
            // Offline GOG Galaxy SDK stub (`CreateInstance`, `GetInstance`, `ResetInstance`).
            // Returns a valid offline `IGalaxy*` singleton whose `GetUser()` and `GetStats()` return
            // offline no-op objects and `GetListenerRegistrar()` returns nullptr.
            rt_.register_import(slot_va, [this, name](CpuState& s, GuestArena&) {
                if (name.find("ResetInstance") != std::string::npos) {
                    s.gpr[0] = 0U;
                } else {
                    s.gpr[0] = ensure_offline_galaxy();
                }
                rt_.return_from_import(s, 0U);
            });
            return true;
        }

        // --- USER32.dll & GDI32.dll (Headless window + automatic aspect-ratio display metrics) ---
        if (dll == "user32.dll") {
            if (name == "RegisterClassW") {
                return reg_std(1, [this](CpuState& s) {
                    const GuestAddr wc = rt_.stack_arg32(s, 0U);
                    if (wc != 0U) {
                        wnd_proc_ = arena_.read<std::uint32_t>(wc + 4U);  // WNDCLASSW::lpfnWndProc
                        const GuestAddr class_name = arena_.read<std::uint32_t>(wc + 36U);
                        wnd_class_ = class_name != 0U ? read_wstr(class_name) : std::string();
                    }
                    return 0xC001U;
                });
            }
            if (name == "UnregisterClassW") return reg_std(2, [](CpuState&) { return 1U; });
            if (name == "CreateWindowExA" || name == "CreateWindowExW") {
                return reg_std(12, [this, wide = name.back() == 'W'](CpuState& s) {
                    ++create_window_count;
                    // The graphics library also makes hidden "STATIC" windows, which live longer than the game's own:
                    // their end must not reach it.
                    const GuestAddr cls = rt_.stack_arg32(s, 1U);
                    const bool by_name = cls >= 0x10000U;  // otherwise what `RegisterClassW` returned
                    if (by_name && (wide ? read_wstr(cls) : arena_.read_cstr(cls)) != wnd_class_) {
                        return kHwnd + static_cast<std::uint32_t>(create_window_count) * 2U;
                    }
                    // WM_CREATE carries a CREATESTRUCT: the window class keeps `lpCreateParams` as its
                    // object pointer and ignores every later message without it.
                    CpuState at = s;
                    at.gpr[4] -= 64U;
                    const GuestAddr cs = at.gpr[4];
                    static constexpr std::uint32_t kArg[12] = {11U, 10U, 9U, 8U, 7U, 6U, 5U, 4U, 3U, 2U, 1U, 0U};
                    for (std::uint32_t i = 0; i < 12U; ++i) {
                        arena_.write<std::uint32_t>(cs + i * 4U, rt_.stack_arg32(s, kArg[i]));
                    }
                    (void)call_wnd_proc(at, wnd_proc_, kHwnd, 0x0001U, 0U, cs);
                    if (at.unwind_esp != 0U) s = at;
                    window_open_ = true;
                    return kHwnd;
                });
            }
            if (name == "GetClientRect" || name == "GetWindowRect") {
                return reg_std(2, [this](CpuState& s) {
                    const GuestAddr rc = rt_.stack_arg32(s, 1U);
                    if (rc != 0U) {
                        arena_.write<std::int32_t>(rc + 0, 0);
                        arena_.write<std::int32_t>(rc + 4, 0);
                        arena_.write<std::int32_t>(rc + 8, static_cast<std::int32_t>(cfg_.display_width));
                        arena_.write<std::int32_t>(rc + 12, static_cast<std::int32_t>(cfg_.display_height));
                    }
                    return 1U;
                });
            }
            if (name == "EnumDisplaySettingsA" || name == "EnumDisplaySettingsW") {
                return reg_std(3, [this, name](CpuState& s) {
                    const std::uint32_t mode = rt_.stack_arg32(s, 1U);
                    const GuestAddr dm = rt_.stack_arg32(s, 2U);
                    if (mode != 0xFFFFFFFFU && mode != 0U) return 0U;  // ENUM_CURRENT_SETTINGS or mode 0
                    if (dm != 0U) {
                        const std::uint32_t base_off = name == "EnumDisplaySettingsW" ? 104U : 104U;
                        // DEVMODEW dmPelsWidth @ 172, dmPelsHeight @ 176, dmBitsPerPel @ 168, dmDisplayFrequency @ 184
                        // DEVMODEA dmBitsPerPel @ 104, dmPelsWidth @ 108, dmPelsHeight @ 112, dmDisplayFrequency @ 120
                        const std::uint32_t bpp_off = name == "EnumDisplaySettingsW" ? 168U : base_off;
                        arena_.write<std::uint32_t>(dm + bpp_off, 32U);
                        arena_.write<std::uint32_t>(dm + bpp_off + 4U, cfg_.display_width);
                        arena_.write<std::uint32_t>(dm + bpp_off + 8U, cfg_.display_height);
                        arena_.write<std::uint32_t>(dm + bpp_off + 16U, 60U);
                    }
                    return 1U;
                });
            }
            if (name == "GetDC") return reg_std(1, [](CpuState&) { return 0x00020001U; });
            if (name == "ReleaseDC") return reg_std(2, [](CpuState&) { return 1U; });
            if (name == "GetForegroundWindow") return reg_std(0, [](CpuState&) { return 0x00010001U; });
            if (name == "GetCapture" || name == "ReleaseCapture") return reg_std(0, [](CpuState&) { return 0U; });
            if (name == "ShowWindow" || name == "SetWindowTextW" ||
                name == "MapVirtualKeyW" || name == "GetWindowThreadProcessId" || name == "ScreenToClient" ||
                name == "LoadCursorW" || name == "ChangeDisplaySettingsW") {
                return reg_std(2, [](CpuState&) { return 0U; });
            }
            if (name == "SetForegroundWindow" || name == "SetFocus" ||
                name == "SetCapture" || name == "SetCursor" ||
                name == "DestroyIcon" || name == "FlashWindowEx" ||
                name == "TrackMouseEvent" || name == "TranslateMessage") {
                return reg_std(1, [](CpuState&) { return 0U; });
            }
            // Without a system cursor the game would draw one itself, which a touch screen does not need.
            if (name == "LoadCursorFromFileA") return reg_std(1, [](CpuState&) { return 0x00030001U; });
            if (name == "DispatchMessageW") {
                return reg_std(1, [this](CpuState& s) {
                    const GuestAddr m = rt_.stack_arg32(s, 0U);
                    if (m == 0U) return 0U;
                    return call_wnd_proc(s, wnd_proc_, arena_.read<std::uint32_t>(m), arena_.read<std::uint32_t>(m + 4U),
                                         arena_.read<std::uint32_t>(m + 8U), arena_.read<std::uint32_t>(m + 12U));
                });
            }
            if (name == "DestroyWindow") {
                return reg_std(1, [this](CpuState& s) {
                    if (rt_.stack_arg32(s, 0U) != kHwnd || !std::exchange(window_open_, false)) return 1U;
                    (void)call_wnd_proc(s, wnd_proc_, kHwnd, 0x0002U, 0U, 0U);  // WM_DESTROY
                    return 1U;
                });
            }
            if (name == "SendMessageW") {
                return reg_std(4, [this](CpuState& s) {
                    return call_wnd_proc(s, wnd_proc_, rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U),
                                         rt_.stack_arg32(s, 2U), rt_.stack_arg32(s, 3U));
                });
            }
            if (name == "CallWindowProcW") {
                return reg_std(5, [this](CpuState& s) {
                    return call_wnd_proc(s, rt_.stack_arg32(s, 0U), rt_.stack_arg32(s, 1U), rt_.stack_arg32(s, 2U),
                                         rt_.stack_arg32(s, 3U), rt_.stack_arg32(s, 4U));
                });
            }
            if (name == "GetWindowLongW") {
                return reg_std(2, [this](CpuState& s) { return window_long(rt_.stack_arg32(s, 1U)); });
            }
            if (name == "SetWindowLongW") {
                return reg_std(3, [this](CpuState& s) {
                    const std::uint32_t index = rt_.stack_arg32(s, 1U);
                    const std::uint32_t old = window_long(index);
                    window_longs_[index] = rt_.stack_arg32(s, 2U);
                    if (index == kGwlWndProc) wnd_proc_ = rt_.stack_arg32(s, 2U);
                    return old;
                });
            }
            if (name == "GetAsyncKeyState") {
                return reg_std(1, [this](CpuState& s) {
                    const std::uint32_t vk = rt_.stack_arg32(s, 0U);
                    return (input_hub != nullptr && input_hub->is_vk_down(vk)) ? 0x8000U : 0U;
                });
            }
            if (name == "AdjustWindowRect" || name == "SetClassLongA") return reg_std(3, [](CpuState&) { return 1U; });
            if (name == "DefWindowProcW") return reg_std(4, [](CpuState&) { return 0U; });
            if (name == "MessageBoxA") {
                return reg_std(4, [this](CpuState& s) {
                    std::fprintf(stderr, "[MessageBoxA] title='%s' text='%s'\n",
                                 arena_.read_cstr(rt_.stack_arg32(s, 2U)).c_str(),
                                 arena_.read_cstr(rt_.stack_arg32(s, 1U)).c_str());
                    return 1U;
                });
            }
            if (name == "PeekMessageW") {
                return reg_std(5, [this](CpuState& s) {
                    if (input_hub == nullptr) return 0U;
                    const GuestAddr msg_va = rt_.stack_arg32(s, 0U);
                    const bool remove = (rt_.stack_arg32(s, 4U) & 1U) != 0U;
                    // Same clock as Android touch events (CLOCK_MONOTONIC): turns a held finger into hover.
                    input_hub->tick_hover(static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count()));
                    Win32Msg m{};
                    if (!input_hub->peek_message(m, remove)) return 0U;
                    if (msg_va != 0U) {
                        arena_.write<std::uint32_t>(msg_va + 0U, m.hwnd);
                        arena_.write<std::uint32_t>(msg_va + 4U, m.message);
                        arena_.write<std::uint32_t>(msg_va + 8U, m.wparam);
                        arena_.write<std::uint32_t>(msg_va + 12U, m.lparam);
                        arena_.write<std::uint32_t>(msg_va + 16U, m.time_ms);
                        arena_.write<std::int32_t>(msg_va + 20U, m.pt_x);
                        arena_.write<std::int32_t>(msg_va + 24U, m.pt_y);
                    }
                    return 1U;
                });
            }
            if (name == "SetWindowPos" || name == "CreateIcon") return reg_std(7, [](CpuState&) { return 1U; });
        }
        if (dll == "gdi32.dll") {
            if (name == "SwapBuffers") return reg_std(1, [this](CpuState& s) {
                const bool ok = !on_swap_buffers || on_swap_buffers();
                if (on_frame) on_frame(s);
                return ok ? 1U : 0U;
            });
            if (name == "ChoosePixelFormat") return reg_std(2, [](CpuState&) { return 1U; });
            if (name == "GetDeviceCaps") return reg_std(2, [this](CpuState& s) {
                const std::uint32_t idx = rt_.stack_arg32(s, 1U);
                if (idx == 8U) return cfg_.display_width;
                if (idx == 10U) return cfg_.display_height;
                return 32U;
            });
            if (name == "SetPixelFormat") return reg_std(3, [](CpuState&) { return 1U; });
            if (name == "DescribePixelFormat") return reg_std(4, [](CpuState&) { return 1U; });
        }

        // --- OPENGL32.dll (M2 headless milestone hook on wglCreateContext; full GLES 3.2 in M3) ---
        if (dll == "opengl32.dll") {
            if (name == "wglCreateContext") {
                return reg_std(1, [this](CpuState&) {
                    ++wgl_create_count;
                    if (on_wgl_create_context) on_wgl_create_context();
                    return 0x00030001U;
                });
            }
            if (name == "wglGetCurrentContext" || name == "wglGetCurrentDC") return reg_std(0, [](CpuState&) { return 0x00030001U; });
            if (name == "wglDeleteContext" || name == "wglGetProcAddress") return reg_std(1, [](CpuState&) { return 0U; });
            if (name == "wglMakeCurrent" || name == "wglShareLists") return reg_std(2, [](CpuState&) { return 1U; });
            // Minimal safe stdcall arg counts for the remaining GL 1.x imports in M2 headless mode.
            if (name == "glGetError" || name == "glPopAttrib" || name == "glPopClientAttrib") return reg_std(0, [](CpuState&) { return 0U; });
            if (name == "glGetString") return reg_std(1, [this](CpuState& s) {
                const std::uint32_t pname = rt_.stack_arg32(s, 0U);
                if (pname == 0x1F00U) return heap_.alloc_cstr("OpenBros");
                if (pname == 0x1F01U) return heap_.alloc_cstr("OpenBros GLES3.2 Bridge");
                if (pname == 0x1F03U) return heap_.alloc_cstr("GL_ARB_vertex_array_object GL_ARB_framebuffer_object GL_ARB_shader_objects GL_ARB_vertex_buffer_object");
                return heap_.alloc_cstr("3.3.0 OpenBros-Headless");
            });
            if (name == "glGetIntegerv") return reg_std(2, [this](CpuState& s) {
                const std::uint32_t pname = rt_.stack_arg32(s, 0U);
                const GuestAddr out = rt_.stack_arg32(s, 1U);
                if (out != 0U) {
                    if (pname == 0x821BU) arena_.write<std::int32_t>(out, 3);      // GL_MAJOR_VERSION
                    else if (pname == 0x821CU) arena_.write<std::int32_t>(out, 3); // GL_MINOR_VERSION
                    else if (pname == 0x0D33U) arena_.write<std::int32_t>(out, 4096); // GL_MAX_TEXTURE_SIZE
                    else if (pname == 0x8872U) arena_.write<std::int32_t>(out, 16);   // GL_MAX_TEXTURE_IMAGE_UNITS
                    else if (pname == 0x8B4DU) arena_.write<std::int32_t>(out, 16);   // GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS
                    else if (pname == 0x8869U) arena_.write<std::int32_t>(out, 16);   // GL_MAX_VERTEX_ATTRIBS
                    else arena_.write<std::int32_t>(out, 0);
                }
                return 0U;
            });
            if (name == "glClear" || name == "glClearStencil" || name == "glDisable" || name == "glEnable" ||
                name == "glEnableClientState" || name == "glDepthFunc" || name == "glDepthMask" ||
                name == "glFrontFace" || name == "glStencilMask" || name == "glReadBuffer" ||
                name == "glPushAttrib" || name == "glPushClientAttrib") return reg_std(1, [](CpuState&) { return 0U; });
            if (name == "glAlphaFunc" || name == "glBindTexture" || name == "glBlendFunc" ||
                name == "glDeleteTextures" || name == "glGenTextures" ||
                name == "glHint" || name == "glPixelStorei") return reg_std(2, [](CpuState&) { return 0U; });
            if (name == "glDrawArrays" || name == "glStencilFunc" || name == "glStencilOp" ||
                name == "glTexEnvi" || name == "glTexParameterf" || name == "glTexParameteri") return reg_std(3, [](CpuState&) { return 0U; });
            if (name == "glClearColor" || name == "glColor4f" || name == "glColorMask" ||
                name == "glDrawElements" || name == "glGetTexLevelParameteriv" ||
                name == "glScissor" || name == "glVertexPointer" || name == "glViewport") return reg_std(4, [](CpuState&) { return 0U; });
            if (name == "glReadPixels") return reg_std(7, [](CpuState&) { return 0U; });
            if (name == "glTexImage2D" || name == "glTexSubImage2D") return reg_std(9, [](CpuState&) { return 0U; });
        }

        // --- irrKlang.dll (M4 valid ISoundEngine vtable stub; full AAudio + combat haptics in M5) ---
        if (dll == "irrklang.dll") {
            rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
                s.gpr[0] = ensure_irrklang_engine();
                rt_.return_from_import(s, 0U);
            });
            return true;
        }
        if (dll == "coherentuigt.dll") {
            // `InitializeUIGTSystem` & `URLParse` & `operator new/delete` are cdecl; member funcs are thiscall.
            const bool is_cdecl = (name == "InitializeUIGTSystem" || name.find("@@YA") != std::string::npos ||
                                   name.find("@@SA") != std::string::npos);
            rt_.register_import(slot_va, [this, is_cdecl, name](CpuState& s, GuestArena&) {
                if (name.find("??2IEventHandler") != std::string::npos) {
                    s.gpr[0] = heap_.alloc(rt_.stack_arg32(s, 0U), true);
                } else if (name.find("??3IEventHandler") != std::string::npos) {
                    heap_.free(rt_.stack_arg32(s, 0U));
                } else if (name.find("??0") == 0) {
                    s.gpr[0] = s.gpr[1];  // thiscall ctor returns `this` (ecx)
                } else {
                    s.gpr[0] = 0U;
                }
                rt_.return_from_import(s, is_cdecl ? 0U : 0U);
            });
            return true;
        }

        return false;
    }

private:
    static constexpr std::uint32_t kHwnd = 0x00010001U;
    static constexpr std::uint32_t kGwlWndProc = 0xFFFFFFFCU;  // GWL_WNDPROC (-4)

    std::uint32_t call_wnd_proc(CpuState& s, std::uint32_t proc, std::uint32_t hwnd, std::uint32_t msg,
                                std::uint32_t wparam, std::uint32_t lparam) {
        return proc != 0U ? rt_.call_guest(s, proc, {hwnd, msg, wparam, lparam}) : 0U;
    }

    std::uint32_t window_long(std::uint32_t index) const {
        if (index == kGwlWndProc) return wnd_proc_;
        const auto it = window_longs_.find(index);
        return it != window_longs_.end() ? it->second : 0U;
    }

    // An installed file opened for reading has `reader`, any other file `fp`.
    static constexpr std::uint32_t kDiskFull = 112U;  // ERROR_DISK_FULL

    [[nodiscard]] obs::platform::SaveWrites& saves() const { return *save_writes; }

    struct OpenFile {
        std::FILE* fp = nullptr;
        std::string host_path;
        std::unique_ptr<platform::ArchiveReader> reader;

        [[nodiscard]] std::size_t read(void* dst, std::size_t n) {
            return reader != nullptr ? reader->read(dst, n) : std::fread(dst, 1U, n, fp);
        }
        [[nodiscard]] bool seek(std::int64_t offset, int origin) {
            return reader != nullptr ? reader->seek(offset, origin)
                                     : std::fseek(fp, static_cast<long>(offset), origin) == 0;
        }
        [[nodiscard]] std::int64_t position() const {
            return reader != nullptr ? static_cast<std::int64_t>(reader->position())
                                     : static_cast<std::int64_t>(std::ftell(fp));
        }
        [[nodiscard]] std::int64_t size() {
            if (reader != nullptr) return static_cast<std::int64_t>(reader->size());
            const long cur = std::ftell(fp);
            std::fseek(fp, 0, SEEK_END);
            const long end = std::ftell(fp);
            std::fseek(fp, cur, SEEK_SET);
            return static_cast<std::int64_t>(end);
        }
    };

    void log_opened(const std::string& host) {
        if (opened_files++ < 32U) opened_files_log.push_back(host);
    }

    // Null if `h` is not an open file.
    [[nodiscard]] OpenFile* find_file(std::uint32_t h) {
        const auto it = open_files_.find(h);
        return it != open_files_.end() ? &it->second : nullptr;
    }

    // Null if `host` is not an installed file.
    [[nodiscard]] std::unique_ptr<platform::ArchiveReader> open_archive(const std::string& host) {
        const auto inside = [&host](const std::string& dir) {
            return !dir.empty() && host.size() > dir.size() && host[dir.size()] == '/' && host.compare(0U, dir.size(), dir) == 0;
        };
        if (!install_indexed_ || !inside(cfg_.install_host_dir) || inside(cfg_.user_docs_host_dir)) return nullptr;
        auto& file = archives_[host];
        if (file == nullptr) file = platform::SharedFile::open(host);
        return file != nullptr ? std::make_unique<platform::ArchiveReader>(file) : nullptr;
    }
    struct FindEntry {
        std::string name;
        bool is_dir = false;
        std::uint64_t size = 0U;
    };
    struct FindState {
        std::vector<FindEntry> entries;
        std::size_t idx = 0U;
    };

    std::string read_wstr(GuestAddr va) const {
        std::string out;
        for (std::uint32_t i = 0; va != 0U && i < 4096U; ++i) {
            const std::uint16_t ch = arena_.read<std::uint16_t>(va + i * 2U);
            if (ch == 0U) break;
            out.push_back(ch < 128U ? static_cast<char>(ch) : '?');
        }
        return out;
    }

    std::uint32_t write_wstr(GuestAddr buf, std::uint32_t cap, const std::string& s) {
        if (buf == 0U || cap == 0U) return 0U;
        const std::size_t n = std::min<std::size_t>(s.size(), cap - 1U);
        for (std::size_t i = 0; i < n; ++i) {
            arena_.write<std::uint16_t>(buf + static_cast<std::uint32_t>(i) * 2U,
                                        static_cast<unsigned char>(s[i]));
        }
        arena_.write<std::uint16_t>(buf + static_cast<std::uint32_t>(n) * 2U, 0U);
        return static_cast<std::uint32_t>(n);
    }

    static bool wildcard_match(const std::string& pat, const std::string& text) {
        std::size_t pi = 0, ti = 0, star = std::string::npos, match = 0;
        while (ti < text.size()) {
            const char pc = pi < pat.size() ? static_cast<char>(std::tolower(static_cast<unsigned char>(pat[pi]))) : '\0';
            const char tc = static_cast<char>(std::tolower(static_cast<unsigned char>(text[ti])));
            if (pi < pat.size() && (pc == '?' || pc == tc)) { ++pi; ++ti; }
            else if (pi < pat.size() && pc == '*') { star = pi++; match = ti; }
            else if (star != std::string::npos) { pi = star + 1U; ti = ++match; }
            else return false;
        }
        while (pi < pat.size() && pat[pi] == '*') ++pi;
        return pi == pat.size();
    }

    void write_find_data(GuestAddr fd_va, const FindEntry& e, bool wide) {
        const std::size_t sz = wide ? 592U : 320U;
        if (auto* p = arena_.guest_ptr(fd_va)) std::memset(p, 0, sz);
        arena_.write<std::uint32_t>(fd_va + 0U, e.is_dir ? 0x10U : 0x20U);
        arena_.write<std::uint32_t>(fd_va + 28U, static_cast<std::uint32_t>(e.size >> 32U));
        arena_.write<std::uint32_t>(fd_va + 32U, static_cast<std::uint32_t>(e.size & 0xFFFFFFFFU));
        if (wide) {
            write_wstr(fd_va + 44U, 260U, e.name);
        } else {
            const std::size_t n = std::min<std::size_t>(e.name.size(), 259U);
            std::memcpy(arena_.guest_ptr(fd_va + 44U), e.name.c_str(), n);
            arena_.write<char>(fd_va + 44U + static_cast<std::uint32_t>(n), '\0');
        }
    }

    std::uint32_t find_first_impl(CpuState& s, const std::string& pattern, GuestAddr fd_va, bool wide) {
        std::string norm = pattern;
        for (char& c : norm) if (c == '\\') c = '/';
        const std::size_t slash = norm.find_last_of('/');
        const std::string dir_part = slash == std::string::npos ? "." : norm.substr(0, slash);
        const std::string mask = slash == std::string::npos ? norm : norm.substr(slash + 1U);
        const std::string host_dir = map_win32_path(dir_part);

        FindState st;
        std::error_code ec;
        if (std::filesystem::is_directory(host_dir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(host_dir, ec)) {
                const std::string fname = entry.path().filename().string();
                if (!wildcard_match(mask, fname)) continue;
                // Our copies of overwritten saves: the game lists every file here, and showed each save twice.
                if (obs::platform::SaveWrites::is_own_file(fname)) continue;
                if (mod_hide_list != nullptr &&
                    (mod_hide_list->is_hidden_path(fname) ||
                     mod_hide_list->is_hidden_path(entry.path().string()))) {
                    continue;
                }
                const bool is_dir = entry.is_directory(ec);
                const std::uint64_t fsz = is_dir ? 0U : entry.file_size(ec);
                st.entries.push_back({fname, is_dir, fsz});
            }
            std::sort(st.entries.begin(), st.entries.end(),
                      [](const FindEntry& a, const FindEntry& b) {
                          return obs::platform::windows_name_less(a.name, b.name);
                      });
        }
        if (st.entries.empty()) {
            proc_.set_last_error(s.teb, 2U);
            return 0xFFFFFFFFU;
        }
        write_find_data(fd_va, st.entries[st.idx++], wide);
        const std::uint32_t h = next_handle_++;
        find_handles_[h] = std::move(st);
        return h;
    }

    GuestAddr ensure_offline_galaxy() {
        if (galaxy_obj_va_ != 0U) return galaxy_obj_va_;
        // Offline `IUser` (24 slots): `SignInGalaxy` (+0x18, 1 arg = 4B), `SignedIn` returns 0.
        const GuestAddr user_vtbl = heap_.alloc(24U * 4U, true);
        const GuestAddr user_obj = heap_.alloc(8U, true);
        const auto noop = [this](std::uint32_t arg_bytes) {
            return rt_.register_stub([this, arg_bytes](CpuState& s, GuestArena&) {
                s.gpr[0] = 0U;
                rt_.return_from_import(s, arg_bytes);
            });
        };
        const std::uint32_t noop0 = noop(0U);
        const std::uint32_t noop4 = noop(4U);
        const std::uint32_t noop8 = noop(8U);
        const std::uint32_t noop12 = noop(12U);
        for (std::uint32_t i = 0; i < 24U; ++i) arena_.write<std::uint32_t>(user_vtbl + i * 4U, noop0);
        arena_.write<std::uint32_t>(user_vtbl + 0x18U, noop4);  // IUser::SignInGalaxy(listener)
        arena_.write<std::uint32_t>(user_obj, user_vtbl);

        // Offline `IStats` (24 slots): nothing is unlocked or stored. The game calls it without a null
        // check when a campaign ends (`storeStatistics`, 0x5066f0). A `GalaxyID` is 8 bytes by value.
        const GuestAddr stats_vtbl = heap_.alloc(24U * 4U, true);
        const GuestAddr stats_obj = heap_.alloc(8U, true);
        for (std::uint32_t i = 0; i < 24U; ++i) arena_.write<std::uint32_t>(stats_vtbl + i * 4U, noop0);
        arena_.write<std::uint32_t>(stats_vtbl + 0x04U, noop8);       // RequestUserStatsAndAchievements(id)
        arena_.write<std::uint32_t>(stats_vtbl + 0x08U, noop12);      // GetStatInt(name, id)
        arena_.write<std::uint32_t>(stats_vtbl + 0x10U, noop8);       // SetStatInt(name, value)
        arena_.write<std::uint32_t>(stats_vtbl + 0x1CU, noop(20U));   // GetAchievement(name, unlocked, time, id)
        arena_.write<std::uint32_t>(stats_vtbl + 0x20U, noop4);       // SetAchievement(name)
        arena_.write<std::uint32_t>(stats_obj, stats_vtbl);           // +0x28 StoreStatsAndAchievements()

        // Offline `IGalaxy` (24 slots): `Init` (+0x08, 3 args = 12B), `GetUser` (+0x14 -> user_obj),
        // `GetStats` (+0x28 -> stats_obj), `GetListenerRegistrar` (+0x3C -> 0).
        const GuestAddr gal_vtbl = heap_.alloc(24U * 4U, true);
        const GuestAddr gal_obj = heap_.alloc(8U, true);
        for (std::uint32_t i = 0; i < 24U; ++i) arena_.write<std::uint32_t>(gal_vtbl + i * 4U, noop0);
        arena_.write<std::uint32_t>(gal_vtbl + 0x08U, noop12);  // IGalaxy::Init(id, secret, throwEx)
        arena_.write<std::uint32_t>(gal_vtbl + 0x14U, rt_.register_stub([this, user_obj](CpuState& s, GuestArena&) {
            s.gpr[0] = user_obj;
            rt_.return_from_import(s, 0U);
        }));
        arena_.write<std::uint32_t>(gal_vtbl + 0x28U, rt_.register_stub([this, stats_obj](CpuState& s, GuestArena&) {
            s.gpr[0] = stats_obj;
            rt_.return_from_import(s, 0U);
        }));
        arena_.write<std::uint32_t>(gal_obj, gal_vtbl);
        galaxy_obj_va_ = gal_obj;
        return galaxy_obj_va_;
    }

    GuestAddr ensure_irrklang_engine() {
        if (irrklang_obj_va_ != 0U) return irrklang_obj_va_;
        // Minimal `irrklang::ISoundEngine` guest vtable (48 slots):
        //   +0x00  const char* getDriverName() -> "OpenBros-AAudio"
        const GuestAddr vtbl = heap_.alloc(48U * 4U, true);
        const GuestAddr obj = heap_.alloc(16U, true);
        const GuestAddr drv_name = heap_.alloc_cstr("OpenBros-AAudio");
        const std::uint32_t noop0 = rt_.register_stub([this](CpuState& s, GuestArena&) {
            s.gpr[0] = 0U;
            rt_.return_from_import(s, 0U);
        });
        for (std::uint32_t i = 0; i < 48U; ++i) arena_.write<std::uint32_t>(vtbl + i * 4U, noop0);
        arena_.write<std::uint32_t>(vtbl + 0x00U, rt_.register_stub([this, drv_name](CpuState& s, GuestArena&) {
            s.gpr[0] = drv_name;
            rt_.return_from_import(s, 0U);
        }));
        arena_.write<std::uint32_t>(vtbl + 0x68U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            // ISoundEngine::addFileFactory(IFileFactory* factory) — thiscall, 1 arg (4 bytes).
            s.gpr[0] = 0U;
            rt_.return_from_import(s, 4U);
        }));
        arena_.write<std::uint32_t>(vtbl + 0x7CU, rt_.register_stub([this](CpuState& s, GuestArena&) {
            // ISoundEngine::setRolloffFactor(float) — verified at 0x4adcbd (thiscall, 1 arg = 4 bytes).
            s.gpr[0] = 0U;
            rt_.return_from_import(s, 4U);
        }));
        arena_.write<std::uint32_t>(obj, vtbl);
        irrklang_obj_va_ = obj;
        return irrklang_obj_va_;
    }

    struct EventObj {
        std::mutex mu;
        std::condition_variable cv;
        bool manual_reset = false;
        bool signaled = false;
        std::uint32_t pulses = 0U;  // manual events: `SetEvent` also frees who waits if `ResetEvent` follows at once
        std::uint32_t multi_waits = 0U;  // how many `WaitForMultipleObjects` include it
    };

    struct MutexObj {
        std::mutex mu;
        std::condition_variable cv;
        std::thread::id owner{};
        std::uint32_t depth = 0U;  // how often its owner has it
        std::uint32_t multi_waits = 0U;  // as above

        // With `mu` held: whether the calling thread has it now.
        [[nodiscard]] bool take() {
            if (depth != 0U && owner != std::this_thread::get_id()) return false;
            owner = std::this_thread::get_id();
            ++depth;
            return true;
        }
    };

    std::shared_ptr<MutexObj> find_mutex(std::uint32_t h) {
        std::lock_guard<std::mutex> lock(sync_mu_);
        const auto it = mutexes_.find(h);
        return it != mutexes_.end() ? it->second : nullptr;
    }

    // At the end of a guest thread, as Windows does.
    void give_up_mutexes() {
        {
            std::lock_guard<std::mutex> lock(sync_mu_);
            for (auto& [_, m] : mutexes_) {
                std::lock_guard<std::mutex> ml(m->mu);
                if (m->depth == 0U || m->owner != std::this_thread::get_id()) continue;
                m->depth = 0U;
                m->cv.notify_all();
            }
        }
        wake_multi_waits();
    }

    void signal(EventObj& ev) {
        bool in_multi_wait = false;
        {
            std::lock_guard<std::mutex> el(ev.mu);
            ev.signaled = true;
            if (ev.manual_reset) ++ev.pulses;
            ev.cv.notify_all();
            in_multi_wait = ev.multi_waits != 0U;
        }
        if (in_multi_wait) wake_multi_waits();
    }

    // Has every `WaitForMultipleObjects` look at its events again. Only for one that it waits for: the game releases
    // a mutex thousands of times a second while it starts, and waking three threads each time took 10 s of that.
    void wake_multi_waits() {
        {
            std::lock_guard<std::mutex> lock(multi_mu_);
            ++multi_signals_;
        }
        multi_cv_.notify_all();
    }

    // The one that the first argument of the call points to.
    [[nodiscard]] GuestCriticalSection critical_section(const CpuState& s) {
        return {arena_, rt_.stack_arg32(s, 0U), s.teb};
    }

    std::shared_ptr<EventObj> find_event(std::uint32_t h) {
        std::lock_guard<std::mutex> lock(sync_mu_);
        auto it = events_.find(h);
        return it != events_.end() ? it->second : nullptr;
    }

    struct InstallEntry {
        std::string host_path;
        bool is_dir = false;
    };

    void build_install_index() {
        install_index_.clear();
        install_indexed_ = false;
        if (cfg_.install_host_dir.empty()) return;
        std::error_code ec;
        const std::filesystem::path root(cfg_.install_host_dir);
        if (!std::filesystem::is_directory(root, ec) || ec) return;
        for (std::filesystem::recursive_directory_iterator it(
                 root, std::filesystem::directory_options::skip_permission_denied, ec),
             end;
             !ec && it != end; it.increment(ec)) {
            std::error_code rel_ec;
            const auto rel = std::filesystem::relative(it->path(), root, rel_ec);
            if (rel_ec) continue;
            std::string key = rel.generic_string();
            for (char& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            std::error_code dir_ec;
            install_index_[std::move(key)] = {it->path().string(), it->is_directory(dir_ec)};
        }
        install_indexed_ = true;
    }

    Runtime& rt_;
    GuestArena& arena_;
    GuestHeap& heap_;
    teb32::ProcessEnv32& proc_;
    Win32Config cfg_;
    bool install_indexed_ = false;
    std::unordered_map<std::string, InstallEntry> install_index_;
    platform::DirCache dir_cache_;
    std::unordered_map<std::string, std::shared_ptr<const platform::SharedFile>> archives_;  // by host path
    std::string cur_dir_;
    std::chrono::steady_clock::time_point start_time_;
    std::atomic<std::uint32_t> next_handle_{0x100U};
    std::atomic<bool> shutting_down_{false};
    std::mutex multi_mu_;
    std::condition_variable multi_cv_;
    std::uint64_t multi_signals_ = 0U;
    std::recursive_mutex files_mu_;
    std::uint32_t wnd_proc_ = 0U;  // guest WNDPROC of the single game window
    std::string wnd_class_;
    bool window_open_ = false;
    std::unordered_map<std::uint32_t, std::uint32_t> window_longs_;
    std::mutex sync_mu_;
    std::unordered_map<std::uint32_t, std::shared_ptr<EventObj>> events_;
    std::unordered_map<std::uint32_t, std::shared_ptr<MutexObj>> mutexes_;
    std::vector<platform::BigStackThread> worker_threads_;
    GuestAddr galaxy_obj_va_ = 0U;
    GuestAddr irrklang_obj_va_ = 0U;
    std::mt19937 rng_{std::random_device{}()};
    std::unordered_map<std::uint32_t, OpenFile> open_files_;
    std::unordered_map<std::uint32_t, FindState> find_handles_;
};

}  // namespace obs::recomp::shim
