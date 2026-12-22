// 32-bit Guest `irrKlang.dll` -> `obs::audio::StereoMixer` + `CombatHapticsClassifier` Shim (M5).
//
// Implements `irrklang::createIrrKlangDevice` and 32-bit MSVC vtables for `ISoundEngine`,
// `ISound`, and `ISoundSource` (`getDriverName` +0x00, `play2D` +0x08/+0x0C, `play3D` +0x10/+0x14,
// `stopAllSounds` +0x18, `setAllSoundsPaused` +0x1C, `addSoundSourceFromFile` +0x24,
// `setSoundVolume` +0x40, `getSoundVolume` +0x44, `addFileFactory` +0x68, `update` +0x74).

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "obs/audio/stereo_mixer.h"
#include "obs/recomp/combat_haptics.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/runtime.h"

namespace obs::recomp::shim {

class IrrKlangShim {
public:
    using AudioLoaderFn = std::function<bool(const std::string& path, std::vector<std::uint8_t>& bytes_out)>;
    using OggDecoderFn = std::function<bool(const std::uint8_t* data, std::size_t size, obs::audio::DecodedPcm& out)>;

    IrrKlangShim(Runtime& rt, GuestHeap& heap, obs::audio::StereoMixer& mixer)
        : rt_(rt), arena_(rt.arena()), heap_(heap), mixer_(mixer) {}

    ~IrrKlangShim() {
        for (auto& t : decode_threads_) {
            if (t.joinable()) t.join();
        }
    }

    // Host hooks:
    AudioLoaderFn load_audio_file;     // Reads virtual sound/music bytes from PhysFS/VFS.
    OggDecoderFn decode_ogg_vorbis;    // Optional OGG Vorbis decoder for `music/*.ogg`.
    std::function<void(const CombatHapticPulse&)> on_haptic_pulse;

    [[nodiscard]] CombatHapticsClassifier& haptics() noexcept { return haptics_; }
    [[nodiscard]] GuestAddr file_factory_va() const noexcept { return file_factory_va_; }
    [[nodiscard]] std::size_t play_count() const noexcept { return play_count_; }

    // Binds `irrKlang.dll!createIrrKlangDevice` at `slot_va`.
    bool bind_iat(std::uint32_t slot_va, const std::string& name) {
        if (name.find("createIrrKlangDevice") == std::string::npos) return false;
        rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
            s.gpr[0] = ensure_engine();
            rt_.return_from_import(s, 0U);  // cdecl
        });
        return true;
    }

    // Plays a sound by virtual filename, decoding/caching PCM, feeding `StereoMixer`,
    // and evaluating sound-driven combat haptics. Returns guest `ISound*` if `track` is true.
    GuestAddr play_by_name(const std::string& path, bool loop, bool start_paused, bool track,
                           float volume = 1.0f, float pan = 0.0f) {
        ++play_count_;
        const auto now_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        const CombatHapticPulse pulse = haptics_.evaluate(path, volume * mixer_.master_volume(), now_ms);
        if (pulse.kind != CombatHapticKind::none && on_haptic_pulse) {
            on_haptic_pulse(pulse);
        }

        std::shared_ptr<const obs::audio::DecodedPcm> pcm = load_or_cache_pcm(path);
        const std::uint32_t voice_id = pcm ? mixer_.play(pcm, volume, pan, loop, start_paused) : 0U;
        if (!track) return 0U;
        return create_guest_sound(voice_id, volume, pan, start_paused);
    }

private:
    static float u32_to_f32(std::uint32_t u) noexcept {
        float f = 0.0f;
        std::memcpy(&f, &u, sizeof(f));
        return f;
    }

    std::shared_ptr<const obs::audio::DecodedPcm> load_or_cache_pcm(const std::string& path) {
        {
            std::lock_guard<std::mutex> lock(cache_mu_);
            if (auto it = pcm_cache_.find(path); it != pcm_cache_.end()) return it->second;
            if (auto it = music_cache_.find(path); it != music_cache_.end()) {
                if (auto music = it->second.lock()) return music;
            }
        }
        if (!load_audio_file) return nullptr;
        std::vector<std::uint8_t> raw;
        if (!load_audio_file(path, raw) || raw.empty()) return nullptr;

        auto pcm = std::make_shared<obs::audio::DecodedPcm>();
        bool ok = obs::audio::decode_wav_pcm(raw.data(), raw.size(), *pcm);
        if (!ok && decode_ogg_vorbis && raw.size() > 4U && std::memcmp(raw.data(), "OggS", 4U) == 0) {
            // A track takes a second or more to decode and tens of MiB: decode off the game thread,
            // and keep it only while something plays it.
            pcm->ready = std::make_shared<std::atomic<bool>>(false);
            std::lock_guard<std::mutex> lock(cache_mu_);
            music_cache_[path] = pcm;
            decode_threads_.emplace_back([decode = decode_ogg_vorbis, pcm, raw = std::move(raw)]() {
                if (!decode(raw.data(), raw.size(), *pcm)) {
                    pcm->samples.clear();
                    pcm->samples16.clear();
                }
                pcm->ready->store(true, std::memory_order_release);
            });
            return pcm;
        }
        if (!ok) return nullptr;
        std::lock_guard<std::mutex> lock(cache_mu_);
        pcm_cache_[path] = pcm;
        return pcm;
    }

    GuestAddr ensure_sound_vtbl() {
        if (sound_vtbl_va_ != 0U) return sound_vtbl_va_;
        constexpr std::uint32_t kSlots = 32U;
        sound_vtbl_va_ = heap_.alloc(kSlots * 4U, true);
        const bool trace = (std::getenv("OBS_TRACE_VTABLE") != nullptr);
        for (std::uint32_t i = 0; i < kSlots; ++i) {
            const std::uint32_t off = i * 4U;
            const std::uint32_t stub = rt_.register_stub([this, off, trace](CpuState& s, GuestArena&) {
                if (trace) {
                    const std::uint32_t ret = arena_.read<std::uint32_t>(s.gpr[4]);
                    std::fprintf(stderr, "[vtable] ISound+0x%02x ret=0x%08x\n", off, ret);
                }
                s.gpr[0] = 0U;
                rt_.return_from_import(s, 0U);
            });
            arena_.write<std::uint32_t>(sound_vtbl_va_ + off, stub);
        }

        // ISound +0x04: setIsPaused(bool)
        arena_.write<std::uint32_t>(sound_vtbl_va_ + 0x04U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            const std::uint32_t vid = arena_.read<std::uint32_t>(s.gpr[1] + 4U);
            mixer_.set_voice_paused(vid, (rt_.stack_arg32(s, 0U) & 0xFFU) != 0U);
            rt_.return_from_import(s, 4U);
        }));
        // ISound +0x0C: stop()
        arena_.write<std::uint32_t>(sound_vtbl_va_ + 0x0CU, rt_.register_stub([this](CpuState& s, GuestArena&) {
            mixer_.stop(arena_.read<std::uint32_t>(s.gpr[1] + 4U));
            rt_.return_from_import(s, 0U);
        }));
        // ISound +0x14 (verified at 0x541701): bool getIsPaused() (0 args)
        arena_.write<std::uint32_t>(sound_vtbl_va_ + 0x14U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            s.gpr[0] = 0U;
            rt_.return_from_import(s, 0U);
        }));
        // ISound +0x1C (verified at 0x541719): float getVolume() -> x87 ST(0) (0 args)
        arena_.write<std::uint32_t>(sound_vtbl_va_ + 0x1CU, rt_.register_stub([this](CpuState& s, GuestArena&) {
            s.fpu_top = static_cast<std::uint8_t>((s.fpu_top - 1U) & 7U);
            s.fpu_st[s.fpu_top] = static_cast<double>(arena_.read<float>(s.gpr[1] + 8U));
            rt_.return_from_import(s, 0U);
        }));
        // ISound +0x20 (verified at 0x4adb64 & 0x5416e3): void setVolume(float) (1 arg = 4B)
        arena_.write<std::uint32_t>(sound_vtbl_va_ + 0x20U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            const std::uint32_t vid = arena_.read<std::uint32_t>(s.gpr[1] + 4U);
            const float vol = u32_to_f32(rt_.stack_arg32(s, 0U));
            arena_.write<float>(s.gpr[1] + 8U, vol);
            mixer_.set_voice_volume(vid, vol);
            rt_.return_from_import(s, 4U);
        }));
        // ISound +0x28: isFinished() -> bool
        arena_.write<std::uint32_t>(sound_vtbl_va_ + 0x28U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            const std::uint32_t vid = arena_.read<std::uint32_t>(s.gpr[1] + 4U);
            s.gpr[0] = mixer_.is_finished(vid) ? 1U : 0U;
            rt_.return_from_import(s, 0U);
        }));
        return sound_vtbl_va_;
    }

    GuestAddr create_guest_sound(std::uint32_t voice_id, float volume, float pan, bool paused) {
        const GuestAddr obj = heap_.alloc(24U, true);
        if (obj == 0U) return 0U;
        arena_.write<std::uint32_t>(obj + 0U, ensure_sound_vtbl());
        arena_.write<std::uint32_t>(obj + 4U, voice_id);
        arena_.write<float>(obj + 8U, volume);
        arena_.write<float>(obj + 12U, pan);
        arena_.write<std::uint32_t>(obj + 16U, paused ? 1U : 0U);
        return obj;
    }

    GuestAddr ensure_engine() {
        if (engine_va_ != 0U) return engine_va_;
        constexpr std::uint32_t kSlots = 48U;
        const GuestAddr vtbl = heap_.alloc(kSlots * 4U, true);
        const GuestAddr obj = heap_.alloc(16U, true);
        const GuestAddr drv_name = heap_.alloc_cstr("OpenBros-AAudio");
        const bool trace = (std::getenv("OBS_TRACE_VTABLE") != nullptr);
        for (std::uint32_t i = 0; i < kSlots; ++i) {
            const std::uint32_t off = i * 4U;
            const std::uint32_t stub = rt_.register_stub([this, off, trace](CpuState& s, GuestArena&) {
                if (trace) {
                    const std::uint32_t ret = arena_.read<std::uint32_t>(s.gpr[4]);
                    std::fprintf(stderr, "[vtable] ISoundEngine+0x%02x ret=0x%08x\n", off, ret);
                }
                s.gpr[0] = 0U;
                rt_.return_from_import(s, 0U);
            });
            arena_.write<std::uint32_t>(vtbl + off, stub);
        }

        // +0x00: const char* getDriverName()
        arena_.write<std::uint32_t>(vtbl + 0x00U, rt_.register_stub([this, drv_name](CpuState& s, GuestArena&) {
            s.gpr[0] = drv_name;
            rt_.return_from_import(s, 0U);
        }));
        // +0x08: ISound* play2D(const char* file, bool loop, bool startPaused, bool track, E_STREAM_MODE, bool fx)
        arena_.write<std::uint32_t>(vtbl + 0x08U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            const std::string path = arena_.read_cstr(rt_.stack_arg32(s, 0U));
            const bool loop = (rt_.stack_arg32(s, 1U) & 0xFFU) != 0U;
            const bool paused = (rt_.stack_arg32(s, 2U) & 0xFFU) != 0U;
            const bool track = (rt_.stack_arg32(s, 3U) & 0xFFU) != 0U;
            s.gpr[0] = play_by_name(path, loop, paused, track);
            rt_.return_from_import(s, 24U);
        }));
        // +0x18: void stopAllSounds()
        arena_.write<std::uint32_t>(vtbl + 0x18U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            mixer_.stop_all();
            rt_.return_from_import(s, 0U);
        }));
        // +0x1C: void setAllSoundsPaused(bool paused)
        arena_.write<std::uint32_t>(vtbl + 0x1CU, rt_.register_stub([this](CpuState& s, GuestArena&) {
            mixer_.set_all_paused((rt_.stack_arg32(s, 0U) & 0xFFU) != 0U);
            rt_.return_from_import(s, 4U);
        }));
        // +0x40: void setSoundVolume(float volume)
        arena_.write<std::uint32_t>(vtbl + 0x40U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            mixer_.set_master_volume(u32_to_f32(rt_.stack_arg32(s, 0U)));
            rt_.return_from_import(s, 4U);
        }));
        // +0x44: float getSoundVolume() -> x87 ST(0)
        arena_.write<std::uint32_t>(vtbl + 0x44U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            s.fpu_top = static_cast<std::uint8_t>((s.fpu_top - 1U) & 7U);
            s.fpu_st[s.fpu_top] = static_cast<double>(mixer_.master_volume());
            rt_.return_from_import(s, 0U);
        }));
        // +0x68: void addFileFactory(IFileFactory* factory) — verified in BattleBrothers.exe @ 0x5410a0!
        arena_.write<std::uint32_t>(vtbl + 0x68U, rt_.register_stub([this](CpuState& s, GuestArena&) {
            file_factory_va_ = rt_.stack_arg32(s, 0U);
            rt_.return_from_import(s, 4U);
        }));
        // +0x7C: void setRolloffFactor(float) — verified in BattleBrothers.exe @ 0x4adcbd (1 arg = 4B)!
        const std::uint32_t noop4 = rt_.register_stub([this](CpuState& s, GuestArena&) {
            s.gpr[0] = 0U;
            rt_.return_from_import(s, 4U);
        });
        arena_.write<std::uint32_t>(vtbl + 0x7CU, noop4);
        arena_.write<std::uint32_t>(vtbl + 0x80U, noop4);
        arena_.write<std::uint32_t>(vtbl + 0x88U, noop4);

        arena_.write<std::uint32_t>(obj, vtbl);
        engine_va_ = obj;
        return engine_va_;
    }

    Runtime& rt_;
    GuestArena& arena_;
    GuestHeap& heap_;
    obs::audio::StereoMixer& mixer_;
    CombatHapticsClassifier haptics_;
    GuestAddr engine_va_ = 0U;
    GuestAddr sound_vtbl_va_ = 0U;
    GuestAddr file_factory_va_ = 0U;
    std::size_t play_count_ = 0U;
    std::mutex cache_mu_;
    std::unordered_map<std::string, std::weak_ptr<const obs::audio::DecodedPcm>> music_cache_;
    std::vector<std::thread> decode_threads_;
    std::unordered_map<std::string, std::shared_ptr<const obs::audio::DecodedPcm>> pcm_cache_;
};

}  // namespace obs::recomp::shim
