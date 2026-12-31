// Complete 3-Image Battle Brothers Guest Session Runtime (`obs::recomp::GuestSession`).
//
// Owns the 4 GiB `GuestArena`, `GuestHeap`, `Runtime`, PE32 images (`BattleBrothers.exe`,
// `msvcp140.dll`, `vcruntime140.dll`), translated `.so` batches (`LoadedCode`), full IAT
// closure (`Ucrt32Shim`, `Win32Shim`, `OpenGl32Shim`, `CoherentUigtShim`, `IrrKlangShim`),
// and `CouiAssetArchive` (`data/*.dat` + enabled `data/*.zip`).
//
// Zero LLVM dependency: runs identically inside `libopenbros_jni.so` on ARM64 Android devices
// (loading pre-translated `arm64-v8a` `.so` batches) and on Linux x86-64 hosts.

#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "obs/audio/android_ogg_decoder.h"
#include "obs/audio/stereo_mixer.h"
#include "obs/graphics/gles32_backend.h"
#include "obs/platform/vfs.h"
#include "obs/recomp/code_loader.h"
#include "obs/recomp/coherent_coui_loader.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/game_versions.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/input_hub.h"
#include "obs/recomp/native_crt.h"
#include "obs/recomp/native_archive.h"
#include "obs/recomp/native_map_walk.h"
#include "obs/recomp/native_script_get.h"
#include "obs/recomp/native_sprite_quad.h"
#include "obs/recomp/native_sprite_sort.h"
#include "obs/recomp/native_image.h"
#include "obs/recomp/pe32_image.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/shim_coherent_uigt.h"
#include "obs/recomp/shim_irrklang.h"
#include "obs/recomp/shim_opengl32.h"
#include "obs/recomp/shim_ucrt32.h"
#include "obs/recomp/shim_win32.h"
#include "obs/recomp/teb32.h"
#include "obs/recomp/tile_info.h"
#include "obs/platform/save_writes.h"
#include "obs/platform/processor.h"
#include "obs/platform/saved_resolution.h"

namespace obs::recomp {

struct GuestSessionConfig {
    std::string install_dir;       // Path containing `win32/BattleBrothers.exe` and `data/`
    std::string user_docs_dir;     // Writable Battle Brothers Documents/saves/log directory
    std::string recomp_cache_dir;  // Directory holding translated `batch_*.so` modules
    std::string picture_cache_dir;  // For the unpacked pixels of large pictures. Empty: none are kept
    bool auto_fire_registration_finished = false;
    bool backup_saves = true;      // Keep `.bak1`..`.bak3` of a `.sav` the game overwrites
    bool native_code = true;       // Off: the game's own code in place of every `native_*.h`
};

// Things the player should hear about while the game goes on. The numbers are part of the bridge to the app.
enum class Notice : int {
    save_failed = 1,      // `detail`: the file. The save before it is still there
    unknown_game = 2,     // this version of the game was never tried
    old_translation = 3,  // the prepared package works, but a new one would be better
};

struct GuestSessionCallbacks {
    std::function<void(Notice notice, const std::string& detail)> on_notice;
    std::function<void(const std::string& url)> on_load_url;
    std::function<void(const std::string& name, const std::string& args_json)> on_trigger_event;
    std::function<void(int call_id, const std::string& result_json)> on_resolve_call;
    std::function<void(const shim::CombatHapticPulse& pulse)> on_haptic_pulse;
    std::function<void(std::size_t frame_index)> on_after_swap_buffers;
    std::function<void(const std::string& reason)> on_stop;
    std::function<bool()> page_runs;                   // false while the page cannot answer; asked on the game thread
    std::function<void(bool running)> on_guest_thread;  // on each worker thread, as it starts and ends
};

class GuestSession {
public:
    GuestSession() = default;
    // Guest worker threads run translated code on arena memory: end them before anything is freed.
    ~GuestSession() {
        if (win32_) win32_->stop_and_join();
        native_image::use_cache(nullptr);
    }

    GuestSession(const GuestSession&) = delete;
    GuestSession& operator=(const GuestSession&) = delete;

    // Initializes the 4 GiB `GuestArena`, mounts `CouiAssetArchive`, maps all 3 DRM-free PE32
    // binaries, closes all external IAT imports (`UNBOUND == 0`), and `dlopen`s translated `.so`
    // batches from `cfg.recomp_cache_dir`.
    bool prepare(const GuestSessionConfig& cfg,
                 obs::graphics::Gles32Backend& gles,
                 shim::InputHub& input_hub,
                 obs::audio::StereoMixer& mixer,
                 obs::platform::ModHideList& hide_list,
                 const GuestSessionCallbacks& cbs,
                 std::string* error = nullptr) {
        cfg_ = cfg;
        cbs_ = cbs;
        obs::platform::SaveWrites::remove_unfinished(cfg.user_docs_dir);
        saves_->keep_backups = cfg.backup_saves;
        saves_->on_failed = [this](const std::string& file) { notice(Notice::save_failed, file); };
        presented_frames_.store(0U, std::memory_order_release);

        // 1. Mount `coui://` + audio archive index (`data/*.dat` + enabled `data/*.zip`).
        (void)coui_archive_.mount(cfg.install_dir, &hide_list);

        // 2. Reserve 4 GiB GuestArena + heap + runtime + TEB/PEB.
        if (!arena_.init()) {
            if (error) *error = "GuestArena 4 GiB reservation failed";
            return false;
        }
        heap_ = std::make_unique<GuestHeap>(arena_);
        rt_ = std::make_unique<Runtime>(arena_);
        proc_ = std::make_unique<teb32::ProcessEnv32>(arena_);

        // 3. Load and rebase all 3 PE32 images (`BattleBrothers.exe`, `msvcp140.dll`, `vcruntime140.dll`).
        struct Spec {
            const char* rel_path;
            const char* dll_key;
            const char* tag;
            std::uint32_t base;
        };
        const Spec specs[3] = {
            {"win32/BattleBrothers.exe", "battlebrothers.exe", "bb", 0x00400000U},
            {"win32/msvcp140.dll", "msvcp140.dll", "msvcp140", 0x10000000U},
            {"win32/vcruntime140.dll", "vcruntime140.dll", "vcruntime140", 0x10100000U},
        };

        pes_.clear();
        pes_.resize(3);
        std::unordered_map<std::string, LoadedPe*> pe_by_dll;
        for (std::size_t i = 0; i < 3U; ++i) {
            auto& lp = pes_[i];
            lp.dll_key = specs[i].dll_key;
            lp.tag = specs[i].tag;
            lp.base = specs[i].base;
            std::vector<std::uint8_t> raw;
            const std::filesystem::path p = std::filesystem::path(cfg.install_dir) / specs[i].rel_path;
            if (!read_host_file(p, raw)) {
                if (error) *error = "Missing PE32 binary: " + p.string();
                return false;
            }
            lp.content_hash = content_hash64(raw.data(), raw.size());
            std::string perr;
            if (!parse_pe32(raw.data(), raw.size(), lp.img, &perr)) {
                if (error) *error = "Invalid PE32 " + p.string() + ": " + perr;
                return false;
            }
            if (!validate_unencrypted_pe32(raw.data(), raw.size(), lp.img, &perr)) {
                if (error) *error = "DRM-protected or unsupported PE32 refused (" + p.string() + "): " + perr;
                return false;
            }
            if (!map_pe32_image(raw.data(), raw.size(), lp.img, lp.base, lp.mapped, &perr)) {
                if (error) *error = "Failed to map PE32 " + p.string() + ": " + perr;
                return false;
            }
            if (!arena_.commit_range(lp.base, lp.mapped.size(), &perr)) {
                if (error) *error = "GuestArena commit failed for " + lp.tag + ": " + perr;
                return false;
            }
            std::memcpy(arena_.guest_ptr(lp.base), lp.mapped.data(), lp.mapped.size());
            for (const auto& ex : lp.img.exports) {
                if (ex.rva == 0U) continue;
                const std::uint32_t va = lp.base + ex.rva;
                if (!ex.name.empty()) lp.exports_by_name[ex.name] = va;
                lp.exports_by_ord[ex.ordinal] = va;
            }
            pe_by_dll[lp.dll_key] = &lp;
        }

        // 4. Create main thread stack + TEB + PE `.tls` template.
        constexpr std::uint32_t kStackSize = 2U * 1024U * 1024U;
        const std::uint32_t stack_base = arena_.alloc_region(kStackSize);
        if (stack_base == 0U) {
            if (error) *error = "Failed to allocate guest main stack";
            return false;
        }
        stack_top_ = stack_base + kStackSize - 0x100U;
        if (!proc_->init(pes_[0].base) || !proc_->create_thread(stack_base + kStackSize, stack_base, main_thread_)) {
            if (error) *error = "Failed to initialize guest TEB32";
            return false;
        }
        for (const auto& lp : pes_) {
            if (lp.img.dirs[9].rva != 0U) {
                std::vector<GuestAddr> tls_cbs;
                (void)proc_->attach_pe_tls(main_thread_.teb_va, lp.base + lp.img.dirs[9].rva, &tls_cbs);
            }
        }

        // 5. Instantiate shims (GL ES 3.2, irrKlang -> StereoMixer, CoherentUIGT, Win32, UCRT).
        gl_shim_ = std::make_unique<shim::OpenGl32Shim>(*rt_, *heap_, gles);
        irrklang_ = std::make_unique<shim::IrrKlangShim>(*rt_, *heap_, mixer);
        irrklang_->load_audio_file = [this](const std::string& path, std::vector<std::uint8_t>& out) {
            return coui_archive_.read_asset(path, out);
        };
        irrklang_->read_start = [this](const std::string& path, std::size_t want, std::vector<std::uint8_t>& out) {
            return coui_archive_.read_start(path, want, out);
        };
        irrklang_->read_end = [this](const std::string& path, std::size_t want, std::vector<std::uint8_t>& out) {
            return coui_archive_.read_end(path, want, out);
        };
#ifdef __ANDROID__
        irrklang_->decode_ogg_vorbis = obs::audio::decode_ogg_android;
#endif
        irrklang_->on_haptic_pulse = cbs_.on_haptic_pulse;

        coherent_ = std::make_unique<shim::CoherentUigtShim>(*rt_, *heap_);
        coherent_->auto_fire_registration_finished = cfg.auto_fire_registration_finished;
        coherent_->on_load_url = cbs_.on_load_url;
        coherent_->on_advance = [this, &input_hub] {
            const bool over_menu = input_hub.begin_frame();
            if (tile_info_.must_close(input_hub.marks_no_tile()) && cbs_.on_trigger_event) {
                cbs_.on_trigger_event("callFromSQ", std::string(shim::TileInfo::kLeaveTile));
            }
            const auto landing = input_hub.take_landing();
            if (!known_game()) return;
            if (landing) put_pointer(rt_->arena(), (*landing)[0], (*landing)[1]);
            set_pointer_over_menu(rt_->arena(), over_menu);
        };
        coherent_->on_trigger_event = [this, &input_hub](const std::string& name, const std::string& args) {
            if (!cbs_.on_trigger_event) return;
            tile_info_.pass(name, args, input_hub.marks_no_tile(),
                            [&](std::string_view a) { cbs_.on_trigger_event(name, std::string(a)); });
        };
        coherent_->on_resolve_call = cbs_.on_resolve_call;
        coherent_->page_runs = cbs_.page_runs;
        coherent_->on_no_main_menu = [this] {
            trigger_stop("The game's menus no longer answered, so the game was closed. Your last save is kept.");
        };

        shim::Win32Config wcfg{};
        wcfg.install_host_dir = cfg.install_dir;
        wcfg.user_docs_host_dir = cfg.user_docs_dir;
        wcfg.display_width = gles.metrics().logical_width;
        wcfg.display_height = gles.metrics().logical_height;
        wcfg.main_image_base = pes_[0].base;

        config_file_ = std::filesystem::path(cfg.user_docs_dir) / "Battle Brothers" / "config.cfg";
        (void)obs::platform::update_saved_resolution(config_file_, wcfg.display_width, wcfg.display_height);

        win32_ = std::make_unique<shim::Win32Shim>(*rt_, *heap_, *proc_, wcfg);
        win32_->input_hub = &input_hub;
        win32_->save_writes = saves_;
        win32_->mod_hide_list = &hide_list;
        win32_->module_bases["opengl32.dll"] = 0x70010000U;
        win32_->module_bases["battlebrothers.exe"] = pes_[0].base;
        win32_->module_bases["msvcp140.dll"] = pes_[1].base;
        win32_->module_bases["vcruntime140.dll"] = pes_[2].base;
        win32_->on_gl_get_proc = [this](const std::string& fn) { return gl_shim_->resolve_proc(fn); };
        win32_->on_guest_thread = cbs_.on_guest_thread;
        win32_->on_swap_buffers = [this, &gles]() {
            const bool ok = gles.swap_buffers();
            const std::size_t frame = presented_frames_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
            if (cbs_.on_after_swap_buffers) cbs_.on_after_swap_buffers(frame);
            return ok;
        };
        win32_->on_frame = [this](const CpuState& s) { irrklang_->notify_finished(s); };

        ucrt_ = std::make_unique<shim::Ucrt32Shim>(*rt_, *heap_);
        ucrt_->map_path = [this](const std::string& p) { return win32_->map_win32_path(p); };
        ucrt_->on_spawn_thread = [this](GuestAddr start_va, GuestAddr arg_va, std::uint32_t* tid_out) {
            return win32_->spawn_guest_thread(start_va, arg_va, tid_out);
        };
        ucrt_->files_changed = [this] { win32_->files_changed(); };
        ucrt_->save_writes = saves_;
        ucrt_->on_exit = [this](int code, const std::string& callers) {
            trigger_stop("Guest exited with code " + std::to_string(code) + (callers.empty() ? "" : " from " + callers));
        };

        // 6. Wire EVERY IAT import slot across all 3 binaries.
        std::size_t unbound = 0U;
        for (auto& lp : pes_) {
            for (const auto& imp : lp.img.imports) {
                const std::uint32_t slot_va = lp.base + imp.iat_rva;
                const std::string dl = obs::platform::ascii_lower(imp.dll);
                if (auto pit = pe_by_dll.find(dl); pit != pe_by_dll.end()) {
                    LoadedPe* target_pe = pit->second;
                    std::uint32_t target_va = 0U;
                    if (imp.by_ordinal) {
                        if (auto oit = target_pe->exports_by_ord.find(imp.ordinal);
                            oit != target_pe->exports_by_ord.end()) {
                            target_va = oit->second;
                        }
                    } else {
                        if (auto nit = target_pe->exports_by_name.find(imp.name);
                            nit != target_pe->exports_by_name.end()) {
                            target_va = nit->second;
                        }
                    }
                    if (target_va != 0U) {
                        arena_.write<std::uint32_t>(slot_va, target_va);
                        Runtime* rt_ptr = rt_.get();
                        rt_->register_import(slot_va, [rt_ptr, target_va](CpuState& s, GuestArena&) {
                            rt_ptr->hooks()->dispatch(&s, target_va);  // reports a missing target
                        }, /*patch_iat=*/false);
                        continue;
                    }
                }
                if (dl.rfind("api-ms-win-crt-", 0) == 0 || dl == "ucrtbase.dll") {
                    if (ucrt_->bind(slot_va, imp.name)) continue;
                } else if (dl == "coherentuigt.dll" && coherent_->bind_iat(slot_va, imp.name)) {
                    continue;
                } else if (dl == "irrklang.dll" && irrklang_->bind_iat(slot_va, imp.name)) {
                    continue;
                } else if (dl == "opengl32.dll" && gl_shim_->bind_iat(slot_va, imp.name)) {
                    continue;
                } else if (win32_->bind(slot_va, imp.dll, imp.name)) {
                    continue;
                }
                ++unbound;
            }
        }
        if (unbound != 0U) {
            if (error) *error = "Unbound PE32 IAT imports: " + std::to_string(unbound);
            return false;
        }

        for (const auto& lp : pes_) {
            if (lp.base == 0x10100000U && cfg.native_code) native_crt::install(*rt_, lp.exports_by_name);
        }

        // 7. Load pre-compiled `.so` batches from `cfg.recomp_cache_dir` (if directory exists).
        if (!cfg.recomp_cache_dir.empty()) {
            std::string load_err;
            if (!load_cached_batches(cfg.recomp_cache_dir, &load_err)) {
                if (error) *error = load_err;
                return false;
            }
            if (cfg.native_code) (void)native_image::install(*rt_, arena_, *heap_);
            if (cfg.native_code && !cfg.picture_cache_dir.empty()) {
                pictures_ = std::make_unique<PictureCache>(cfg.picture_cache_dir);
                native_image::use_cache(pictures_.get());
            }
            if (known_game()) {
                if (cfg.native_code) {
                    (void)native_archive::install(*rt_, arena_);
                    (void)native_sprite_sort::install(*rt_, arena_);
                    (void)native_sprite_quad::install(*rt_, arena_);
                    (void)native_map_walk::install(*rt_, arena_);
                    (void)native_script_get::install(*rt_, arena_);
                }
                hide_cursor_before_drawing();
                nap_while_loading();
                mark_no_tile_for_fingers(input_hub, gles);
            } else {
                notice(Notice::unknown_game, {});
            }
            if (oldest_translator_ < kCurrentTranslator) notice(Notice::old_translation, {});
            rt_->link();
        }
        return true;
    }

    // Loads all `batch_<tag>_O<N>_<idx>.so` modules present in `cache_dir`.
    bool load_cached_batches(const std::string& cache_dir, std::string* error = nullptr) {
        std::error_code ec;
        if (!std::filesystem::is_directory(cache_dir, ec) || ec) {
            if (error) *error = "Recomp cache directory does not exist: " + cache_dir;
            return false;
        }
        std::vector<std::filesystem::path> so_files;
        for (const auto& entry : std::filesystem::directory_iterator(cache_dir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec) || ec) continue;
            const std::string fname = entry.path().filename().string();
            if (fname.rfind("batch_", 0) == 0 && fname.size() > 3U &&
                fname.compare(fname.size() - 3U, 3U, ".so") == 0) {
                so_files.push_back(entry.path());
            }
        }
        std::sort(so_files.begin(), so_files.end());
        if (so_files.empty()) {
            if (error) *error = "No pre-translated batch_*.so files found in " + cache_dir;
            return false;
        }
        if (!obs::platform::processor_is_new_enough()) {
            if (error) *error = obs::platform::kProcessorTooOld;
            return false;
        }
        for (const auto& p : so_files) {
            auto lc = std::make_unique<LoadedCode>();
            std::string dl_err;
            if (!lc->load_file(p.string(), &dl_err)) {
                if (error) *error = dl_err;
                return false;
            }
            const auto* info = static_cast<const BatchInfo*>(lc->symbol("obs_batch_info"));
            LoadedPe* owner = nullptr;
            for (auto& pe : pes_) {
                if (info != nullptr && info->abi == kTranslationAbi && info->image_base == pe.base &&
                    info->image_hash == pe.content_hash && info->index < info->count) {
                    owner = &pe;
                }
            }
            if (owner == nullptr) {
                if (error) {
                    *error = "Translated file " + p.filename().string() +
                             " does not match this game copy or this version of OpenBros. "
                             "Prepare the game again: Prepare Here in Game Files, or prepare_for_phone on a PC.";
                }
                return false;
            }
            owner->batches_expected = info->count;
            if (!owner->batches.insert(info->index).second) continue;  // the same part under another name
            const auto* tbl = static_cast<const FnRow*>(lc->symbol("obs_fn_table"));
            const auto* cnt = static_cast<const std::uint64_t*>(lc->symbol("obs_fn_table_count"));
            if (tbl != nullptr && cnt != nullptr) {
                rt_->add_table(tbl, static_cast<std::size_t>(*cnt));
            }
            const auto* links = static_cast<const LinkRow*>(lc->symbol("obs_link_table"));
            const auto* link_count = static_cast<const std::uint64_t*>(lc->symbol("obs_link_table_count"));
            if (links != nullptr && link_count != nullptr) {
                rt_->add_links(links, static_cast<std::size_t>(*link_count));
            }
            const auto* made_by = static_cast<const std::uint32_t*>(lc->symbol("obs_translator_version"));
            oldest_translator_ = std::min(oldest_translator_, made_by != nullptr ? *made_by : 5U);
            loaded_batches_.push_back(std::move(lc));
        }
        for (const auto& pe : pes_) {
            if (pe.batches.empty() || pe.batches.size() != pe.batches_expected) {
                if (error) {
                    *error = "Translated files for " + pe.dll_key + " are incomplete (" +
                             std::to_string(pe.batches.size()) + " of " + std::to_string(pe.batches_expected) +
                             "). Prepare the game again: Prepare Here in Game Files, or prepare_for_phone on a PC.";
                }
                return false;
            }
        }
        return rt_->function_count() > 0U;
    }

    // Executes `vcruntime140.dll` DllMain -> `msvcp140.dll` DllMain -> `BattleBrothers.exe` Entry
    // synchronously on the calling thread (which owns the EGL/GLES 3.2 context).
    bool run(std::string* stop_reason_out = nullptr) {
        if (!rt_ || pes_.size() < 3U) return false;
        const std::uint32_t main_ep = pes_[0].base + pes_[0].img.entry_rva;
        if (rt_->find(main_ep) == nullptr) {
            if (stop_reason_out) *stop_reason_out = "BattleBrothers.exe entry point not translated";
            return false;
        }

        CpuState cpu{};
        cpu.arena_base = arena_.base_address();
        cpu.hooks = rt_->hooks();
        cpu.teb = main_thread_.teb_va;
        cpu.gpr[4] = stack_top_;

        rt_->on_fault = [this](const Fault& f) {
            char buf[256];
            std::snprintf(buf, sizeof(buf), "Guest fault: %s at 0x%08x (eip=0x%08x) %s",
                          fault_name(f.kind), f.va, f.eip, f.what.c_str());
            trigger_stop(buf);  // on any guest thread
        };

        auto call_stdcall3 = [&](std::uint32_t fn_va, std::uint32_t a0, std::uint32_t a1, std::uint32_t a2) {
            if (rt_->find(fn_va) == nullptr) return;
            cpu.gpr[4] -= 4U; arena_.write<std::uint32_t>(cpu.gpr[4], a2);
            cpu.gpr[4] -= 4U; arena_.write<std::uint32_t>(cpu.gpr[4], a1);
            cpu.gpr[4] -= 4U; arena_.write<std::uint32_t>(cpu.gpr[4], a0);
            cpu.gpr[4] -= 4U; arena_.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
            (void)rt_->run_guest(cpu, fn_va, 0x0040DEADU);
        };

        // A stop makes every guest frame return (`Runtime::request_stop`), so this ends normally.
        // Each step must be skipped once the previous one was stopped.
        if (!rt_->stopping()) {
            call_stdcall3(pes_[2].base + pes_[2].img.entry_rva, pes_[2].base, 1U, 0U);
        }
        if (!rt_->stopping()) {
            call_stdcall3(pes_[1].base + pes_[1].img.entry_rva, pes_[1].base, 1U, 0U);
        }
        if (!rt_->stopping()) {
            cpu.gpr[4] -= 4U;
            arena_.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
            (void)rt_->run_guest(cpu, main_ep, 0x0040DEADU);
        }
        win32_->stop_and_join();
        std::string reason;
        {
            std::lock_guard<std::mutex> lock(stop_mu_);
            reason = stop_reason_;
        }
        if (stop_reason_out) *stop_reason_out = reason;
        if (cbs_.on_stop) cbs_.on_stop(reason);
        return true;
    }

    // Ends the session from any thread, after `prepare` has returned. The first reason is reported.
    void request_stop(const std::string& reason = "Stopped by host") { trigger_stop(reason); }

    // After `prepare` and before `run`: the window changed its size meanwhile. The game reads the size while it
    // starts and never again, so this must not be called later.
    void set_start_size(std::uint32_t logical_w, std::uint32_t logical_h) {
        if (win32_) win32_->set_logical_display(logical_w, logical_h);
        (void)obs::platform::update_saved_resolution(config_file_, logical_w, logical_h);
    }

    bool read_coui_asset(std::string_view virtual_path, std::vector<std::uint8_t>& out) const {
        return coui_archive_.read_asset(virtual_path, out);
    }

    void enqueue_js_call(int call_id, std::string name, std::string args_json) {
        if (coherent_) coherent_->enqueue_js_call(call_id, std::move(name), std::move(args_json));
    }

    // Null before `prepare`. See `CoherentUigtShim::request_resource`.
    std::shared_ptr<shim::ResourceRequest> request_resource(std::string url) {
        return coherent_ ? coherent_->request_resource(std::move(url)) : nullptr;
    }

    // Whether the game is writing a save right now.
    [[nodiscard]] bool saving() const { return saves_->busy(); }

    // Where the guest's address 0 is in this process, for tools that measure from outside.
    [[nodiscard]] std::uint64_t guest_base() const noexcept { return arena_.base_address(); }
    [[nodiscard]] std::size_t function_count() const noexcept { return rt_ ? rt_->function_count() : 0U; }
    [[nodiscard]] std::size_t presented_frames() const noexcept { return presented_frames_.load(std::memory_order_acquire); }
    [[nodiscard]] CouiAssetArchive& coui_archive() noexcept { return coui_archive_; }
    [[nodiscard]] shim::CoherentUigtShim* coherent() noexcept { return coherent_.get(); }
    [[nodiscard]] shim::IrrKlangShim* irrklang() noexcept { return irrklang_.get(); }
    [[nodiscard]] shim::OpenGl32Shim* gl_shim() noexcept { return gl_shim_.get(); }
    [[nodiscard]] shim::Win32Shim* win32() noexcept { return win32_.get(); }

    // The game draws a cursor itself (0x51ebe9) unless its `UICursor` says that the system does (+0x18). Its
    // scripts turn that off, for example when a tap picks a skill, so it is set again right before the game
    // looks: a touch screen has no cursor, and Android shows the pointer of a mouse.
    static void hide_drawn_cursor(GuestArena& arena) {
        constexpr GuestAddr kUiManager = 0x00666A40U;
        constexpr GuestAddr kUiCursorVtable1518 = 0x0062A400U;  // GOG 1.5.1.8
        constexpr GuestAddr kUiCursorVtable1523 = 0x0062A3E8U;  // GOG 1.5.2.3
        GuestAddr p = kUiManager;
        for (const std::uint32_t next : {0x0CU, 0x08U, 0x00U}) {
            if (!arena.is_committed(p, 4U)) return;
            p = arena.read<std::uint32_t>(p);
            if (p == 0U) return;
            p += next;
        }
        if (!arena.is_committed(p, 0x1CU)) return;
        const std::uint32_t vtable = arena.read<std::uint32_t>(p);
        if (vtable != kUiCursorVtable1518 && vtable != kUiCursorVtable1523) return;
        arena.write<std::uint8_t>(p + 0x18U, 1U);
    }

    // Before this frame's `UISystem::Advance` the game reads the menu picture under the pointer and notes
    // whether it is on a menu (0x570599); it then ignores the map (0x56cb98). The menus are not in that
    // picture here, so the answer comes from the touches.
    static void set_pointer_over_menu(GuestArena& arena, bool over_menu) {
        constexpr GuestAddr kUiManager = 0x00666A40U;
        if (!arena.is_committed(kUiManager, 4U)) return;
        const GuestAddr manager = arena.read<std::uint32_t>(kUiManager);
        if (manager == 0U || !arena.is_committed(manager + 0x0CU, 4U)) return;
        const GuestAddr ui = arena.read<std::uint32_t>(manager + 0x0CU);
        if (ui != 0U && arena.is_committed(ui + 0x38U)) arena.write<std::uint8_t>(ui + 0x38U, over_menu ? 1U : 0U);
    }

    // Where the game keeps the place of the pointer (0x54ee7f), before it gets the message that says so.
    static void put_pointer(GuestArena& arena, std::int32_t x, std::int32_t y) {
        constexpr GuestAddr kInput = 0x00666A58U;  // GOG 1.5.1.8 and 1.5.2.3
        if (!arena.is_committed(kInput, 4U)) return;
        const GuestAddr input = arena.read<std::uint32_t>(kInput);
        if (input == 0U || !arena.is_committed(input + 0x24U, 8U)) return;
        arena.write<std::int32_t>(input + 0x24U, x);
        arena.write<std::int32_t>(input + 0x28U, y);
    }

private:
    [[nodiscard]] bool known_game() const noexcept {
        return !pes_.empty() && obs::recomp::known_game(pes_[0].content_hash);
    }

    void notice(Notice n, const std::string& detail) const {
        if (cbs_.on_notice) cbs_.on_notice(n, detail);
    }

    std::shared_ptr<obs::platform::SaveWrites> saves_ = std::make_shared<obs::platform::SaveWrites>();
    std::uint32_t oldest_translator_ = kCurrentTranslator;
    std::unique_ptr<PictureCache> pictures_;
    shim::TileInfo tile_info_;

    // 0x51ebd5, just before that check, is the only call of 0x579540.
    void hide_cursor_before_drawing() {
        constexpr GuestAddr kBeforeCursor = 0x00579540U;  // GOG 1.5.1.8 and 1.5.2.3
        static std::atomic<GuestFn> original{nullptr};
        static std::atomic<GuestArena*> arena{nullptr};
        static constexpr GuestFn kHook = [](CpuState* s) {
            hide_drawn_cursor(*arena.load(std::memory_order_acquire));
            original.load(std::memory_order_acquire)(s);
        };
        arena.store(&arena_, std::memory_order_release);
        const GuestFn translated = rt_->find(kBeforeCursor);
        if (translated == nullptr || translated == kHook) return;
        original.store(translated, std::memory_order_release);
        rt_->replace(kBeforeCursor, kHook);
    }

    // The scene that is shown, or 0. The battle's (0x666a54) and the world map's (0x7074dc) exist side by side and
    // have the same layout. What the scripts read as `isActive` (0x4cdf70) is the first byte of the tiles (+0x08).
    static GuestAddr shown_scene(GuestArena& a) {
        for (const GuestAddr place : {0x007074DCU, 0x00666A54U}) {
            const GuestAddr scene = a.is_committed(place, 4U) ? a.read<std::uint32_t>(place) : 0U;
            const GuestAddr tiles = scene != 0U && a.is_committed(scene, 0x20U) ? a.read<std::uint32_t>(scene + 0x08U) : 0U;
            if (tiles != 0U && a.is_committed(tiles, 4U) && a.read<std::uint8_t>(tiles) != 0U) return scene;
        }
        return 0U;
    }

    // How many units of the map a pixel of the screen shows: more when it is zoomed out.
    static float map_scale(GuestArena& a) {
        const GuestAddr scene = shown_scene(a);
        const GuestAddr camera = scene != 0U ? a.read<std::uint32_t>(scene + 0x14U) : 0U;
        return camera != 0U && a.is_committed(camera, 0x50U) ? std::bit_cast<float>(a.read<std::uint32_t>(camera + 0x4CU)) : 1.0f;
    }

    // Moves the camera with the fingers. Its fields as 0x52b6a0 and 0x52bc10 use them: the place (+0x08), the one
    // it is on its way to (+0x10), the size of the map (+0x4C), the one it grows to (+0x50) and the limits of it.
    static void move_touch_camera(CpuState& s, Runtime& rt, shim::InputHub& input) {
        constexpr GuestAddr kKeepCameraOnMap = 0x0052C1E0U;
        constexpr GuestAddr kApplySize = 0x0052BC10U;
        static constexpr std::uint8_t kLimits[13] = {0xF3, 0x0F, 0x10, 0x49, 0x4C, 0xF3, 0x0F, 0x10, 0x81, 0x84, 0x00, 0x00, 0x00};
        GuestArena& a = rt.arena();
        static const bool known = a.is_committed(kApplySize, sizeof(kLimits)) &&
                                  std::memcmp(a.guest_ptr(kApplySize), kLimits, sizeof(kLimits)) == 0;
        if (!known) return;
        const auto follow = [&a](GuestAddr p) { return p != 0U && a.is_committed(p, 4U) ? a.read<std::uint32_t>(p) : 0U; };
        const GuestAddr scene = shown_scene(a);
        const GuestAddr camera = scene != 0U ? follow(scene + 0x14U) : 0U;
        static thread_local GuestAddr camera_was = 0U;
        if (std::exchange(camera_was, camera) != camera) input.touch_camera_forget();  // from the world into a battle
        if (camera == 0U || !a.is_committed(camera, 0xA0U)) return;

        static thread_local std::chrono::steady_clock::time_point last{};
        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now - std::exchange(last, now)).count();
        const auto number = [&](std::uint32_t at) { return std::bit_cast<float>(a.read<std::uint32_t>(camera + at)); };
        const auto set = [&](std::uint32_t at, float v) { a.write<std::uint32_t>(camera + at, std::bit_cast<std::uint32_t>(v)); };
        const auto view = [&] {
            return shim::PadCamera{number(0x08U), number(0x0CU), number(0x4CU),
                                   static_cast<std::int32_t>(a.read<std::uint32_t>(camera + 0x3CU)),
                                   static_cast<std::int32_t>(a.read<std::uint32_t>(camera + 0x40U))};
        };
        const shim::PadCamera game = view();
        const auto wanted = input.touch_camera(game, number(0x80U), number(0x84U), seconds);
        if (!wanted) return;
        const auto call = [&](GuestAddr fn) {
            const std::uint32_t before = std::exchange(s.gpr[1], camera);
            (void)rt.call_guest(s, fn, {});
            if (s.unwind_esp == 0U) s.gpr[1] = before;
        };
        if (wanted->scale != game.scale) {
            set(0x4CU, wanted->scale);
            set(0x50U, wanted->scale);
            call(kApplySize);
            if (s.unwind_esp != 0U) return;
        }
        set(0x08U, wanted->x);
        set(0x0CU, wanted->y);
        set(0x10U, wanted->x);
        set(0x14U, wanted->y);
        a.write<std::uint32_t>(camera + 0x18U, 0U);
        a.write<std::uint8_t>(camera + 0x74U, 1U);
        if (a.read<std::uint8_t>(camera + 0x71U) != 0U) call(kKeepCameraOnMap);
        if (s.unwind_esp == 0U) input.touch_camera_done(view());
    }

    // Moves the controller's cursor and the camera, before the game marks the tile under the pointer in the same
    // function. The scene has the tiles (+0x08), the camera (+0x14) and the map (+0x18), whose object
    // at +0x10 finds the tile at a point of the world; 0x5182c0 itself uses them like this.
    static void move_pad_cursor(CpuState& s, Runtime& rt, shim::InputHub& input) {
        constexpr GuestAddr kKeepCameraOnMap = 0x0052C1E0U;
        // The camera as `PadCamera` has it: its size and its scale in 0x52c180.
        static constexpr std::uint8_t kSize[3] = {0x8B, 0x43, 0x3C};
        static constexpr std::uint8_t kScale[5] = {0xF3, 0x0F, 0x59, 0x43, 0x4C};
        GuestArena& a = rt.arena();
        static const bool known = std::memcmp(a.guest_ptr(0x0052C18BU), kSize, sizeof(kSize)) == 0 &&
                                  std::memcmp(a.guest_ptr(0x0052C1B1U), kScale, sizeof(kScale)) == 0;
        if (!known) return;
        const auto follow = [&a](GuestAddr p) { return p != 0U && a.is_committed(p, 4U) ? a.read<std::uint32_t>(p) : 0U; };
        const GuestAddr scene = shown_scene(a);
        if (scene == 0U) return;
        const GuestAddr tiles = follow(scene + 0x08U);
        const GuestAddr camera = follow(scene + 0x14U);
        const GuestAddr map = follow(scene + 0x18U);
        const GuestAddr layout = map != 0U ? follow(map + 0x10U) : 0U;
        const GuestAddr methods = follow(layout);
        const GuestAddr find_tile = methods != 0U ? follow(methods + 0x10U) : 0U;
        if (tiles == 0U || camera == 0U || find_tile == 0U || !a.is_committed(camera, 0xA0U) ||
            !a.is_committed(tiles, 0x24U)) {
            return;
        }

        const auto number = [&a](GuestAddr p) { return std::bit_cast<float>(a.read<std::uint32_t>(p)); };
        const shim::PadCamera view{number(camera + 0x08U), number(camera + 0x0CU), number(camera + 0x4CU),
                                   static_cast<std::int32_t>(a.read<std::uint32_t>(camera + 0x3CU)),
                                   static_cast<std::int32_t>(a.read<std::uint32_t>(camera + 0x40U))};
        const GuestAddr found = s.gpr[4] - 32U;  // above the frame that `call_guest` makes
        const auto call = [&](GuestAddr self, GuestAddr fn, std::initializer_list<std::uint32_t> args) {
            const std::uint32_t before = std::exchange(s.gpr[1], self);
            const std::uint32_t result = rt.call_guest(s, fn, args);
            if (s.unwind_esp == 0U) s.gpr[1] = before;
            return result;
        };
        const auto size = [&](std::uint32_t at) { return static_cast<std::int32_t>(a.read<std::uint32_t>(tiles + at)); };
        const auto tile_at = [&](shim::PadPoint p) -> std::optional<shim::PadTile> {
            if (s.unwind_esp != 0U) return std::nullopt;
            (void)call(layout, find_tile, {found, std::bit_cast<std::uint32_t>(p.x), std::bit_cast<std::uint32_t>(p.y), 1U});
            if (s.unwind_esp != 0U) return std::nullopt;
            const shim::PadTile tile{static_cast<std::int32_t>(a.read<std::uint32_t>(found)),
                                     static_cast<std::int32_t>(a.read<std::uint32_t>(found + 4U))};
            // As in 0x4c4e70. The rows of the map start half a tile lower with every column.
            const std::int32_t start = tile.column / std::max(1, size(0x20U));
            const bool exists = tile.column >= 0 && tile.column < size(0x10U) && tile.row >= -start &&
                                tile.row < size(0x14U) - start;
            return exists ? std::optional(tile) : std::nullopt;
        };
        const auto frame = input.pad.frame(view, tile_at);
        if (!frame.active || s.unwind_esp != 0U) return;
        if (frame.camera.x != 0.0f || frame.camera.y != 0.0f) {
            // As the game's own 0x52be10 does: both the camera and the place that it is on its way to.
            const auto add = [&](GuestAddr p, float d) { a.write<std::uint32_t>(p, std::bit_cast<std::uint32_t>(number(p) + d)); };
            add(camera + 0x08U, frame.camera.x);
            add(camera + 0x0CU, frame.camera.y);
            add(camera + 0x10U, frame.camera.x);
            add(camera + 0x14U, frame.camera.y);
            a.write<std::uint32_t>(camera + 0x18U, 0U);
            a.write<std::uint8_t>(camera + 0x74U, 1U);
            if (a.read<std::uint8_t>(camera + 0x71U) != 0U) (void)call(camera, kKeepCameraOnMap, {});
        }
        input.push_pad_move(static_cast<std::int32_t>(std::lround(frame.pointer.x)),
                            static_cast<std::int32_t>(std::lround(frame.pointer.y)));
    }

    // 0x5182c0 marks the tile under the pointer, unless the pointer is on a menu (`set_pointer_over_menu`). It is
    // told so while a finger taps or moves the map. Only this function: scripts read the same note and would not move it.
    void mark_no_tile_for_fingers(shim::InputHub& input_hub, obs::graphics::Gles32Backend& gles) {
        constexpr GuestAddr kMarkTile = 0x005182C0U;  // GOG 1.5.1.8 and 1.5.2.3
        static constexpr std::uint8_t kCheck[11] = {0xA1, 0x40, 0x6A, 0x66, 0x00, 0x8B, 0x40, 0x0C, 0x8A, 0x40, 0x38};
        static std::atomic<GuestFn> original{nullptr};
        static std::atomic<GuestArena*> arena{nullptr};
        static std::atomic<shim::InputHub*> hub{nullptr};
        static std::atomic<GuestSession*> session{nullptr};
        static std::atomic<obs::graphics::Gles32Backend*> graphics{nullptr};
        static constexpr GuestFn kHook = [](CpuState* s) {
            GuestArena& a = *arena.load(std::memory_order_acquire);
            shim::InputHub& input = *hub.load(std::memory_order_acquire);
            Runtime& rt = *session.load(std::memory_order_acquire)->rt_;
            graphics.load(std::memory_order_acquire)->set_far_view(map_scale(a) > 1.5f);
            move_touch_camera(*s, rt, input);
            if (s->unwind_esp == 0U) move_pad_cursor(*s, rt, input);
            if (s->unwind_esp != 0U) return rt.return_from_import(*s);  // an exception went past this function
            const bool no_mark = input.marks_no_tile();
            if (no_mark) set_pointer_over_menu(a, true);
            original.load(std::memory_order_acquire)(s);
            if (no_mark) set_pointer_over_menu(a, false);
        };
        arena.store(&arena_, std::memory_order_release);
        hub.store(&input_hub, std::memory_order_release);
        graphics.store(&gles, std::memory_order_release);
        session.store(this, std::memory_order_release);
        const GuestFn translated = rt_->find(kMarkTile);
        if (translated == nullptr || translated == kHook) return;
        if (std::memcmp(arena_.guest_ptr(kMarkTile + 0x8CU), kCheck, sizeof(kCheck)) != 0) return;
        original.store(translated, std::memory_order_release);
        rt_->replace(kMarkTile, kHook);
    }

    // 0x5261b0 runs what the thread that loads pictures wants done on the main thread. Loading a save calls it
    // in a tight loop until a picture is there, which keeps taking the locks that the other thread needs.
    // Back-to-back calls that found nothing to do nap instead.
    void nap_while_loading() {
        constexpr GuestAddr kRunRequest = 0x005261B0U;  // GOG 1.5.1.8 and 1.5.2.3
        static constexpr std::uint8_t kCheck[7] = {0x83, 0xBB, 0xC0, 0x00, 0x00, 0x00, 0x00};  // cmp [ebx+0xc0],0
        static std::atomic<GuestFn> original{nullptr};
        static std::atomic<GuestArena*> arena{nullptr};
        static constexpr GuestFn kHook = [](CpuState* s) {
            static thread_local std::chrono::steady_clock::time_point last{};
            const GuestArena& a = *arena.load(std::memory_order_acquire);
            const bool work = a.read<std::uint32_t>(s->gpr[1] + 0xC0U) != 0U ||
                              a.read<std::uint32_t>(s->gpr[1] + 0xC4U) != 0U;
            if (!work && std::chrono::steady_clock::now() - last < std::chrono::microseconds(20)) {
                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
            original.load(std::memory_order_acquire)(s);
            last = std::chrono::steady_clock::now();
        };
        arena.store(&arena_, std::memory_order_release);
        const GuestFn translated = rt_->find(kRunRequest);
        if (translated == nullptr || translated == kHook) return;
        if (std::memcmp(arena_.guest_ptr(kRunRequest + 0x5EU), kCheck, sizeof(kCheck)) != 0) return;
        original.store(translated, std::memory_order_release);
        rt_->replace(kRunRequest, kHook);
    }

    struct LoadedPe {
        std::string dll_key;
        std::string tag;
        std::uint32_t base = 0U;
        Pe32Image img{};
        std::vector<std::uint8_t> mapped;
        std::uint64_t content_hash = 0U;
        std::uint32_t batches_expected = 0U;
        std::set<std::uint32_t> batches;  // the parts that are loaded
        std::unordered_map<std::string, std::uint32_t> exports_by_name;
        std::unordered_map<std::uint16_t, std::uint32_t> exports_by_ord;
    };

    static bool read_host_file(const std::filesystem::path& path, std::vector<std::uint8_t>& out) {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f.is_open()) return false;
        const auto sz = f.tellg();
        if (sz <= 0) return false;
        f.seekg(0, std::ios::beg);
        out.resize(static_cast<std::size_t>(sz));
        return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
    }

    void trigger_stop(std::string reason) {
        {
            std::lock_guard<std::mutex> lock(stop_mu_);
            if (stop_reason_.empty()) stop_reason_ = std::move(reason);
        }
        if (rt_) rt_->request_stop();
        if (win32_) win32_->wake_all();
    }

    GuestSessionConfig cfg_{};
    GuestSessionCallbacks cbs_{};
    CouiAssetArchive coui_archive_;
    GuestArena arena_;
    std::unique_ptr<GuestHeap> heap_;
    std::unique_ptr<Runtime> rt_;
    std::unique_ptr<teb32::ProcessEnv32> proc_;
    teb32::ThreadEnv32 main_thread_{};
    std::uint32_t stack_top_ = 0U;
    std::vector<LoadedPe> pes_;
    std::vector<std::unique_ptr<LoadedCode>> loaded_batches_;

    std::unique_ptr<shim::OpenGl32Shim> gl_shim_;
    std::unique_ptr<shim::IrrKlangShim> irrklang_;
    std::unique_ptr<shim::CoherentUigtShim> coherent_;
    std::unique_ptr<shim::Win32Shim> win32_;
    std::unique_ptr<shim::Ucrt32Shim> ucrt_;

    std::atomic<std::size_t> presented_frames_{0U};
    std::mutex stop_mu_;
    std::string stop_reason_;
    std::filesystem::path config_file_;
};

}  // namespace obs::recomp
