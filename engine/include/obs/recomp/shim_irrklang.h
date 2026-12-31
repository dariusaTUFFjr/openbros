// 32-bit Guest `irrKlang.dll` -> `obs::audio::StereoMixer` + `CombatHapticsClassifier` Shim (M5).
//
// Implements `irrklang::createIrrKlangDevice` and the 32-bit MSVC vtables of `ISoundEngine`,
// `ISound` and `ISoundSource`. Slot order and argument sizes were read from the vtables and `ret N`
// of the game's irrKlang.dll. Every slot pops its arguments, also those that do nothing here:
// otherwise a call would shift the game's stack.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "obs/audio/stereo_mixer.h"
#include "obs/platform/perf_hint.h"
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
        cancelled_->store(true);
        {
            std::lock_guard<std::mutex> lock(cache_mu_);
            to_load_.clear();
        }
        load_cv_.notify_all();
        if (load_thread_.joinable()) load_thread_.join();
        for (auto& [thread, _] : decode_threads_) thread.join();
    }

    // Host hooks:
    AudioLoaderFn load_audio_file;     // Reads virtual sound/music bytes from PhysFS/VFS.
    // The first or last bytes of a sound and its whole size, 0 if only the whole file can be read. With these,
    // sounds are read on threads of their own when they are first heard: the game looks at hundreds of them before
    // a battle and plays a few.
    using PartReaderFn = std::function<std::size_t(const std::string& path, std::size_t want, std::vector<std::uint8_t>& part)>;
    PartReaderFn read_start;
    PartReaderFn read_end;
    // Decoder for `music/*.ogg`. It fills `out.growing`, and sets `out.ready` once the start can be heard.
    OggDecoderFn decode_ogg_vorbis;
    std::size_t max_idle_sound_bytes = 48U << 20U;  // of sounds that are kept although nothing plays them
    std::function<void(const CombatHapticPulse&)> on_haptic_pulse;

    [[nodiscard]] CombatHapticsClassifier& haptics() noexcept { return haptics_; }
    [[nodiscard]] GuestAddr file_factory_va() const noexcept { return file_factory_va_; }
    [[nodiscard]] std::size_t play_count() const noexcept { return play_count_.load(); }
    [[nodiscard]] std::size_t live_sound_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return sounds_.size();
    }

    // Binds `irrKlang.dll!createIrrKlangDevice` at `slot_va`.
    bool bind_iat(std::uint32_t slot_va, const std::string& name) {
        if (name.find("createIrrKlangDevice") == std::string::npos) return false;
        rt_.register_import(slot_va, [this](CpuState& s, GuestArena&) {
            s.gpr[0] = ensure_engine();
            rt_.return_from_import(s, 0U);  // cdecl
        });
        return true;
    }

    // Once per frame on the game's main thread: tells the game which sounds have ended
    // (`ISoundStopEventReceiver::OnSoundStopped`). It never deletes a sound before that.
    void notify_finished(const CpuState& caller) {
        struct Ended { GuestAddr sound, receiver, user_data; bool stopped; };
        std::vector<Ended> ended;
        std::vector<CombatHapticPulse> pulses;
        {
            std::lock_guard<std::mutex> lock(mu_);
            pulses.swap(pulses_);
            for (auto& [va, snd] : sounds_) {
                if (snd.receiver == 0U || !finished(snd)) continue;
                ended.push_back({va, snd.receiver, snd.user_data, snd.stopped});
            }
        }
        if (on_haptic_pulse) {
            for (const auto& p : pulses) on_haptic_pulse(p);
        }
        for (const Ended& e : ended) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                const auto it = sounds_.find(e.sound);  // an earlier callback may have dropped it
                if (it == sounds_.end() || it->second.receiver != e.receiver) continue;
                it->second.receiver = 0U;  // only once
            }
            CpuState sub = caller;
            sub.gpr[1] = e.receiver;
            const GuestAddr fn = arena_.read<std::uint32_t>(arena_.read<std::uint32_t>(e.receiver) + 4U);
            (void)rt_.call_guest(sub, fn, {e.sound, e.stopped ? 1U : 0U, e.user_data});
            if (rt_.stopping()) return;
        }
    }

private:
    using Pcm = std::shared_ptr<const obs::audio::DecodedPcm>;

    struct Source {
        std::string name;
        GuestAddr name_va = 0U;
        std::uint32_t channels = 0U;
        std::uint32_t sample_rate = 0U;
        std::uint32_t frames = 0U;
        std::uint32_t stream_mode = 0U;
        bool music = false;  // Ogg Vorbis
        float default_volume = 1.0f;
        float min_distance = 1.0f;
        float max_distance = 1.0e9f;
    };

    struct Sound {
        GuestAddr source = 0U;
        std::uint32_t voice = 0U;
        std::uint32_t refs = 1U;
        float volume = 1.0f;
        float pan = 0.0f;
        float speed = 1.0f;
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float velocity[3] = {0.0f, 0.0f, 0.0f};
        float min_distance = 1.0f;
        float max_distance = 1.0e9f;
        bool positional = false;
        bool loop = false;
        bool paused = false;
        bool stopped = false;
        bool pending = false;  // started paused: nothing is decoded or mixed before the game unpauses it
        GuestAddr receiver = 0U;
        GuestAddr user_data = 0U;
    };

    static float u32_to_f32(std::uint32_t u) noexcept {
        float f = 0.0f;
        std::memcpy(&f, &u, sizeof(f));
        return f;
    }

    [[nodiscard]] float farg(const CpuState& s, std::uint32_t i) const { return u32_to_f32(rt_.stack_arg32(s, i)); }
    [[nodiscard]] bool barg(const CpuState& s, std::uint32_t i) const { return (rt_.stack_arg32(s, i) & 0xFFU) != 0U; }

    static void push_float(CpuState& s, float v) noexcept {
        s.fpu_top = static_cast<std::uint8_t>((s.fpu_top - 1U) & 7U);
        s.fpu_st[s.fpu_top] = static_cast<double>(v);
    }

    static std::uint32_t to_ms(std::uint64_t frames, std::uint32_t rate) noexcept {
        return rate != 0U ? static_cast<std::uint32_t>(frames * 1000U / rate) : 0U;
    }

    [[nodiscard]] bool finished(const Sound& snd) const { return !snd.pending && mixer_.is_finished(snd.voice); }

    // Volume and pan of a sound at a place in the world. The game works in pixels of its map. The
    // fall-off is an approximation of irrKlang's, wide enough to keep everything on screen audible.
    void apply_mix(const Sound& snd) {
        float gain = snd.volume;
        float pan = snd.pan;
        if (snd.positional) {
            constexpr float kReach = 600.0f;
            const float dx = snd.pos[0] - listener_[0];
            const float dy = snd.pos[1] - listener_[1];
            const float dist = std::sqrt(dx * dx + dy * dy);
            gain /= 1.0f + rolloff_ * dist / kReach;
            pan = 0.7f * dx / std::sqrt(dist * dist + kReach * kReach);
        }
        mixer_.set_voice_volume(snd.voice, gain);
        mixer_.set_voice_pan(snd.voice, pan);
    }

    // Starts the mixer voice of `snd`. `mu_` is held.
    void start_voice(Sound& snd) {
        snd.pending = false;
        const auto it = sources_.find(snd.source);
        if (it == sources_.end()) return;
        const std::string& name = it->second.name;
        const auto now_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        const CombatHapticPulse pulse = haptics_.evaluate(name, snd.volume * mixer_.master_volume(), now_ms);
        if (pulse.kind != CombatHapticKind::none) pulses_.push_back(pulse);  // `notify_finished` passes it on
        const Pcm pcm = it->second.music ? load_music(name, it->second) : load_or_cache_pcm(name);
        snd.voice = pcm ? mixer_.play(pcm, 0.0f, 0.0f, snd.loop, false, snd.speed) : 0U;
        apply_mix(snd);
    }

    // Finds a sound file, or registers it. Returns 0 if it does not exist or is not a known format.
    GuestAddr find_or_add_source(const std::string& name, bool add) {
        std::lock_guard<std::mutex> lock(mu_);
        if (const auto it = source_by_name_.find(name); it != source_by_name_.end()) return it->second;
        if (!add) return 0U;
        Source src;
        src.name = name;
        if (!read_format(name, src)) return 0U;
        const GuestAddr obj = heap_.alloc(16U, true);
        if (obj == 0U) return 0U;
        src.name_va = heap_.alloc_cstr(name);
        arena_.write<std::uint32_t>(obj, source_vtbl_va_);
        arena_.write<std::uint32_t>(obj + 4U, 1U);
        sources_[obj] = std::move(src);
        source_by_name_[name] = obj;
        return obj;
    }

    bool read_format(const std::string& name, Source& src) {
        std::vector<std::uint8_t> raw;
        if (read_start) {
            const std::size_t size = read_start(name, 4096U, raw);
            auto pcm = std::make_shared<obs::audio::DecodedPcm>();
            std::size_t frames = 0U;
            if (size != 0U && obs::audio::read_wav_format(raw.data(), raw.size(), size, *pcm, frames)) {
                src.channels = pcm->channels;
                src.sample_rate = pcm->sample_rate;
                src.frames = static_cast<std::uint32_t>(frames);
                return true;
            }
            std::vector<std::uint8_t> end;
            if (size != 0U && read_end && read_ogg_format(raw, raw, src) && read_end(name, kOggPage, end) != 0U &&
                read_ogg_format(raw, end, src)) {
                return true;
            }
            raw.clear();
        }
        if (!load_audio_file || !load_audio_file(name, raw)) return false;
        if (read_ogg_format(raw, raw, src)) return true;
        auto pcm = std::make_shared<obs::audio::DecodedPcm>();
        if (!obs::audio::decode_wav_pcm(raw.data(), raw.size(), *pcm)) return false;
        src.channels = pcm->channels;
        src.sample_rate = pcm->sample_rate;
        src.frames = static_cast<std::uint32_t>(pcm->frame_count());
        std::lock_guard<std::mutex> lock(cache_mu_);
        keep(name, std::move(pcm));
        return true;
    }

    struct Load {
        std::string name;
        std::shared_ptr<obs::audio::DecodedPcm> pcm;
    };

    struct Kept {
        Pcm pcm;
        std::uint64_t used = 0U;  // the larger, the later
    };

    // `cache_mu_` is held.
    void keep(const std::string& name, Pcm pcm) { pcm_cache_[name] = {std::move(pcm), ++uses_}; }

    // Forgets the sounds that were not heard for the longest time. `cache_mu_` is held.
    void forget_idle_sounds() {
        std::size_t idle = 0U;
        std::vector<std::pair<std::uint64_t, std::string>> by_age;
        for (const auto& [name, kept] : pcm_cache_) {
            if (kept.pcm.use_count() != 1 || !kept.pcm->is_ready()) continue;
            idle += kept.pcm->byte_count();
            by_age.emplace_back(kept.used, name);
        }
        if (idle <= max_idle_sound_bytes) return;
        std::sort(by_age.begin(), by_age.end());
        for (const auto& [_, name] : by_age) {
            const auto it = pcm_cache_.find(name);
            idle -= it->second.pcm->byte_count();
            pcm_cache_.erase(it);
            if (idle <= max_idle_sound_bytes) return;
        }
    }

    void load_sounds() {
        std::unique_lock<std::mutex> lock(cache_mu_);
        while (true) {
            load_cv_.wait(lock, [this] { return !to_load_.empty() || cancelled_->load(); });
            if (cancelled_->load()) return;
            Load next = std::move(to_load_.front());
            to_load_.pop_front();
            lock.unlock();
            std::vector<std::uint8_t> raw;
            obs::audio::DecodedPcm sound;
            if (load_audio_file(next.name, raw) && obs::audio::decode_wav_pcm(raw.data(), raw.size(), sound)) {
                next.pcm->sample_rate = sound.sample_rate;
                next.pcm->channels = sound.channels;
                next.pcm->samples = std::move(sound.samples);
                next.pcm->samples16 = std::move(sound.samples16);
            }
            next.pcm->ready->store(true, std::memory_order_release);
            next.pcm.reset();
            lock.lock();
            forget_idle_sounds();
        }
    }

    static constexpr std::size_t kOggPage = 65536U;  // none is longer than 65307 bytes

    // Channels, rate and length of an Ogg Vorbis file, from its first and last page: one is at the start of
    // `start`, the other in `end`.
    static bool read_ogg_format(const std::vector<std::uint8_t>& start, const std::vector<std::uint8_t>& end, Source& src) {
        const std::uint8_t* d = start.data();
        const std::size_t n = start.size();
        src.music = false;
        if (n < 58U || std::memcmp(d, "OggS", 4U) != 0) return false;
        const std::size_t id = 27U + d[26];  // the identification packet follows the page header
        if (id + 16U > n || std::memcmp(d + id, "\x01vorbis", 7U) != 0) return false;
        auto rd32 = [d](std::size_t o) {
            return static_cast<std::uint32_t>(d[o]) | (static_cast<std::uint32_t>(d[o + 1U]) << 8U) |
                   (static_cast<std::uint32_t>(d[o + 2U]) << 16U) | (static_cast<std::uint32_t>(d[o + 3U]) << 24U);
        };
        src.channels = d[id + 11U];
        src.sample_rate = rd32(id + 12U);
        d = end.data();
        for (std::size_t o = end.size() < 27U ? 0U : end.size() - 26U; o-- > 0U;) {
            if (std::memcmp(d + o, "OggS", 4U) == 0) {
                src.frames = rd32(o + 6U);
                src.music = src.channels != 0U && src.sample_rate != 0U;
                break;
            }
        }
        return src.music;
    }

    void remove_source(GuestAddr va) {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = sources_.find(va);
        if (it == sources_.end()) return;
        for (auto& [_, snd] : sounds_) {
            if (snd.source != va) continue;
            mixer_.stop(snd.voice);
            snd.pending = false;
            snd.stopped = true;
        }
        {
            std::lock_guard<std::mutex> cache_lock(cache_mu_);
            pcm_cache_.erase(it->second.name);
        }
        source_by_name_.erase(it->second.name);
        heap_.free(it->second.name_va);
        sources_.erase(it);
        heap_.free(va);
    }

    // Returns the guest `ISound*` if the game asked to track it, or 0.
    GuestAddr play(GuestAddr source, bool loop, bool paused, bool track, const float* pos) {
        ++play_count_;
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = sources_.find(source);
        if (it == sources_.end()) return 0U;
        Sound snd;
        snd.source = source;
        snd.loop = loop;
        snd.paused = snd.pending = paused;
        snd.volume = it->second.default_volume;
        snd.min_distance = it->second.min_distance;
        snd.max_distance = it->second.max_distance;
        if (pos != nullptr) {
            snd.positional = true;
            std::copy(pos, pos + 3, snd.pos);
        }
        if (!paused) start_voice(snd);
        if (!track && !paused) return 0U;
        const GuestAddr obj = heap_.alloc(16U, true);
        if (obj == 0U) return 0U;
        arena_.write<std::uint32_t>(obj, sound_vtbl_va_);
        sounds_[obj] = snd;
        return obj;
    }

    // A sound effect. Never waits for the disk if `read_start` is there: the voice begins when the sound is loaded.
    Pcm load_or_cache_pcm(const std::string& name) {
        std::lock_guard<std::mutex> lock(cache_mu_);
        if (const auto it = pcm_cache_.find(name); it != pcm_cache_.end()) {
            it->second.used = ++uses_;
            return it->second.pcm;
        }
        if (!load_audio_file) return nullptr;
        auto pcm = std::make_shared<obs::audio::DecodedPcm>();
        if (!read_start) {
            std::vector<std::uint8_t> raw;
            if (!load_audio_file(name, raw) || !obs::audio::decode_wav_pcm(raw.data(), raw.size(), *pcm)) return nullptr;
            keep(name, pcm);
            return pcm;
        }
        pcm->ready = std::make_shared<std::atomic<bool>>(false);
        keep(name, pcm);
        to_load_.push_back({name, pcm});
        if (!load_thread_.joinable()) load_thread_ = std::thread([this] { load_sounds(); });
        load_cv_.notify_one();
        return pcm;
    }

    // A track is several MiB to read, takes seconds to decode and tens of MiB then: a thread does it while the
    // track plays already, and it is kept only while something plays it.
    Pcm load_music(const std::string& name, const Source& src) {
        if (!load_audio_file || !decode_ogg_vorbis) return nullptr;
        std::lock_guard<std::mutex> lock(cache_mu_);
        if (const auto it = music_cache_.find(name); it != music_cache_.end()) {
            if (auto music = it->second.lock()) return music;
        }
        constexpr std::size_t kMost = 80U << 20U;  // 160 MiB: 15 minutes of stereo at 44.1 kHz
        const std::size_t length = static_cast<std::size_t>(src.frames) * src.channels;
        auto pcm = std::make_shared<obs::audio::DecodedPcm>();
        pcm->growing = std::make_shared<obs::audio::GrowingPcm>(length == 0U ? kMost : std::min(length + 16384U, kMost));
        pcm->ready = std::make_shared<std::atomic<bool>>(false);
        pcm->cancelled = cancelled_;
        music_cache_[name] = pcm;
        // Those of earlier tracks are done, and a thread that nobody joined keeps its memory.
        std::erase_if(decode_threads_, [](auto& t) {
            if (!t.second->load(std::memory_order_acquire)) return false;
            t.first.join();
            return true;
        });
        auto finished = std::make_shared<std::atomic<bool>>(false);
        decode_threads_.emplace_back(std::thread([this, name, pcm, finished]() mutable {
            std::vector<std::uint8_t> raw;
            if (load_audio_file(name, raw)) (void)decode_ogg_vorbis(raw.data(), raw.size(), *pcm);
            pcm->growing->done.store(true, std::memory_order_release);
            pcm->ready->store(true, std::memory_order_release);
            pcm.reset();
            finished->store(true, std::memory_order_release);
        }), finished);
        return pcm;
    }

    using Method = std::function<void(CpuState&)>;

    // A vtable whose slots pop `arg_bytes[slot]` and return 0 until `method` replaces them.
    GuestAddr make_vtbl(const char* name, std::initializer_list<std::uint32_t> arg_bytes) {
        const GuestAddr vtbl = heap_.alloc(arg_bytes.size() * 4U, true);
        std::uint32_t off = 0U;
        for (const std::uint32_t bytes : arg_bytes) {
            method(vtbl, off, bytes, [this, name, off](CpuState& s) {
                if (std::getenv("OBS_TRACE_VTABLE") != nullptr) {
                    std::fprintf(stderr, "[vtable] %s+0x%02x ret=0x%08x\n", name, off, arena_.read<std::uint32_t>(s.gpr[4]));
                }
                s.gpr[0] = 0U;
            });
            off += 4U;
        }
        return vtbl;
    }

    void method(GuestAddr vtbl, std::uint32_t off, std::uint32_t arg_bytes, Method fn) {
        arena_.write<std::uint32_t>(vtbl + off, rt_.register_stub(
            [this, arg_bytes, fn = std::move(fn)](CpuState& s, GuestArena&) {
                fn(s);
                rt_.return_from_import(s, arg_bytes);
            }));
    }

    // A method of ISound / ISoundSource: `fn` gets the object, with `mu_` held.
    template <typename Map, typename Fn>
    void object_method(GuestAddr vtbl, std::uint32_t off, std::uint32_t arg_bytes, Map& objects, Fn fn) {
        method(vtbl, off, arg_bytes, [this, &objects, fn](CpuState& s) {
            const GuestAddr self = s.gpr[1];
            s.gpr[0] = 0U;
            std::lock_guard<std::mutex> lock(mu_);
            const auto it = objects.find(self);
            if (it != objects.end()) {
                fn(s, it->second);
            } else {
                static typename Map::mapped_type none;
                none = {};
                fn(s, none);  // float getters must still leave a value on the FPU stack
            }
        });
    }

    void build_sound_vtbl() {
        const GuestAddr v = sound_vtbl_va_ = make_vtbl("ISound", {
            4, 0, 0, 0, 4, 0, 0, 0, 4, 4, 0, 0, 4, 0, 4, 0,  // +0x00 .. +0x3C
            4, 0, 12, 4, 12, 4, 0, 4, 4, 0, 0, 0, 8});       // +0x40 .. +0x70
        auto on = [this, v](std::uint32_t off, std::uint32_t bytes, auto fn) { object_method(v, off, bytes, sounds_, fn); };
        on(0x04U, 0U, [](CpuState&, Sound& o) { ++o.refs; });  // grab
        method(v, 0x08U, 0U, [this](CpuState& s) {            // drop
            const GuestAddr self = s.gpr[1];
            s.gpr[0] = 0U;
            std::lock_guard<std::mutex> lock(mu_);
            const auto it = sounds_.find(self);
            if (it == sounds_.end() || --it->second.refs != 0U) return;
            // A playing sound goes on without its object; a paused one could never be resumed.
            if (it->second.paused) mixer_.stop(it->second.voice);
            sounds_.erase(it);
            heap_.free(self);
            s.gpr[0] = 1U;
        });
        on(0x0CU, 0U, [](CpuState& s, Sound& o) { s.gpr[0] = o.source; });  // getSoundSource
        on(0x10U, 4U, [this](CpuState& s, Sound& o) {                       // setIsPaused
            o.paused = barg(s, 0U);
            if (o.pending && !o.paused) start_voice(o);
            else mixer_.set_voice_paused(o.voice, o.paused);
        });
        on(0x14U, 0U, [](CpuState& s, Sound& o) { s.gpr[0] = o.paused ? 1U : 0U; });  // getIsPaused
        on(0x18U, 0U, [this](CpuState&, Sound& o) {                                  // stop
            mixer_.stop(o.voice);
            o.pending = o.paused = false;
            o.stopped = true;
        });
        on(0x1CU, 0U, [](CpuState& s, Sound& o) { push_float(s, o.volume); });
        on(0x20U, 4U, [this](CpuState& s, Sound& o) { o.volume = farg(s, 0U); apply_mix(o); });
        on(0x24U, 4U, [this](CpuState& s, Sound& o) { o.pan = -farg(s, 0U); apply_mix(o); });  // irrKlang: +1 is left
        on(0x28U, 0U, [](CpuState& s, Sound& o) { push_float(s, -o.pan); });
        on(0x2CU, 0U, [](CpuState& s, Sound& o) { s.gpr[0] = o.loop ? 1U : 0U; });
        on(0x30U, 4U, [this](CpuState& s, Sound& o) { o.loop = barg(s, 0U); mixer_.set_voice_loop(o.voice, o.loop); });
        on(0x34U, 0U, [this](CpuState& s, Sound& o) { s.gpr[0] = finished(o) ? 1U : 0U; });
        on(0x38U, 4U, [this](CpuState& s, Sound& o) { o.min_distance = farg(s, 0U); });
        on(0x3CU, 0U, [](CpuState& s, Sound& o) { push_float(s, o.min_distance); });
        on(0x40U, 4U, [this](CpuState& s, Sound& o) { o.max_distance = farg(s, 0U); });
        on(0x44U, 0U, [](CpuState& s, Sound& o) { push_float(s, o.max_distance); });
        on(0x48U, 12U, [this](CpuState& s, Sound& o) {
            for (std::uint32_t i = 0; i < 3U; ++i) o.pos[i] = farg(s, i);
            apply_mix(o);
        });
        on(0x4CU, 4U, [this](CpuState& s, Sound& o) { return_vec3(s, o.pos); });
        on(0x50U, 12U, [this](CpuState& s, Sound& o) { for (std::uint32_t i = 0; i < 3U; ++i) o.velocity[i] = farg(s, i); });
        on(0x54U, 4U, [this](CpuState& s, Sound& o) { return_vec3(s, o.velocity); });
        on(0x58U, 0U, [this](CpuState& s, Sound& o) {  // getPlayPosition: -1 once it has ended
            s.gpr[0] = finished(o) ? 0xFFFFFFFFU : mixer_.position_ms(o.voice);
        });
        on(0x5CU, 4U, [this](CpuState& s, Sound& o) {
            mixer_.set_position_ms(o.voice, rt_.stack_arg32(s, 0U));
            s.gpr[0] = 1U;
        });
        on(0x60U, 4U, [this](CpuState& s, Sound& o) {
            o.speed = farg(s, 0U);
            mixer_.set_voice_pitch(o.voice, o.speed);
            s.gpr[0] = 1U;
        });
        on(0x64U, 0U, [](CpuState& s, Sound& o) { push_float(s, o.speed); });
        on(0x68U, 0U, [this](CpuState& s, Sound& o) {
            const auto src = sources_.find(o.source);
            if (src != sources_.end()) s.gpr[0] = to_ms(src->second.frames, src->second.sample_rate);
        });
        on(0x70U, 8U, [this](CpuState& s, Sound& o) {  // setSoundStopEventReceiver
            o.receiver = rt_.stack_arg32(s, 0U);
            o.user_data = rt_.stack_arg32(s, 1U);
        });
    }

    void return_vec3(CpuState& s, const float* v) {
        const GuestAddr out = rt_.stack_arg32(s, 0U);
        for (std::uint32_t i = 0; i < 3U; ++i) arena_.write<float>(out + i * 4U, v[i]);
        s.gpr[0] = out;
    }

    void build_source_vtbl() {
        const GuestAddr v = source_vtbl_va_ = make_vtbl("ISoundSource", {
            4, 0, 0, 0, 4, 0, 0, 4, 0, 4, 0, 4, 0, 4, 0, 0, 4, 0, 0});  // +0x00 .. +0x48
        auto on = [this, v](std::uint32_t off, std::uint32_t bytes, auto fn) { object_method(v, off, bytes, sources_, fn); };
        on(0x0CU, 0U, [](CpuState& s, Source& o) { s.gpr[0] = o.name_va; });
        on(0x10U, 4U, [this](CpuState& s, Source& o) { o.stream_mode = rt_.stack_arg32(s, 0U); });
        on(0x14U, 0U, [](CpuState& s, Source& o) { s.gpr[0] = o.stream_mode; });
        on(0x18U, 0U, [](CpuState& s, Source& o) { s.gpr[0] = to_ms(o.frames, o.sample_rate); });
        on(0x1CU, 4U, [this](CpuState& s, Source& o) {  // SAudioFormat getAudioFormat()
            const GuestAddr out = rt_.stack_arg32(s, 0U);
            arena_.write<std::uint32_t>(out, o.channels);
            arena_.write<std::uint32_t>(out + 4U, o.frames);
            arena_.write<std::uint32_t>(out + 8U, o.sample_rate);
            arena_.write<std::uint32_t>(out + 12U, 1U);  // 16-bit
            s.gpr[0] = out;
        });
        on(0x20U, 0U, [](CpuState& s, Source&) { s.gpr[0] = 1U; });  // getIsSeekingSupported
        on(0x24U, 4U, [this](CpuState& s, Source& o) { o.default_volume = farg(s, 0U); });
        on(0x28U, 0U, [](CpuState& s, Source& o) { push_float(s, o.default_volume); });
        on(0x2CU, 4U, [this](CpuState& s, Source& o) { o.min_distance = farg(s, 0U); });
        on(0x30U, 0U, [](CpuState& s, Source& o) { push_float(s, o.min_distance); });
        on(0x34U, 4U, [this](CpuState& s, Source& o) { o.max_distance = farg(s, 0U); });
        on(0x38U, 0U, [](CpuState& s, Source& o) { push_float(s, o.max_distance); });
    }

    GuestAddr ensure_engine() {
        if (engine_va_ != 0U) return engine_va_;
        build_sound_vtbl();
        build_source_vtbl();
        const GuestAddr drv_name = heap_.alloc_cstr("OpenBros-AAudio");
        const GuestAddr v = make_vtbl("ISoundEngine", {
            0, 20, 24, 32, 36, 0, 4, 4, 8, 0, 12, 16, 32, 8, 4, 4,      // +0x00 .. +0x3C
            0, 4, 0, 16, 0, 4, 4, 4, 4, 0, 4, 4, 0, 4, 0, 4, 8, 4, 0});  // +0x40 .. +0x88
        auto on = [this, v](std::uint32_t off, std::uint32_t bytes, Method fn) { method(v, off, bytes, std::move(fn)); };
        // The sound files' name overloads take one more argument, the stream mode.
        auto play_slot = [this, on](std::uint32_t off, bool by_name, bool positional) {
            const std::uint32_t flags = positional ? 4U : 1U;
            on(off, (flags + 4U + (by_name ? 1U : 0U)) * 4U, [this, by_name, positional, flags](CpuState& s) {
                const std::uint32_t what = rt_.stack_arg32(s, 0U);
                const GuestAddr source = by_name ? find_or_add_source(arena_.read_cstr(what), true) : what;
                const float pos[3] = {farg(s, 1U), farg(s, 2U), farg(s, 3U)};
                s.gpr[0] = play(source, barg(s, flags), barg(s, flags + 1U), barg(s, flags + 2U),
                                positional ? pos : nullptr);
            });
        };
        on(0x00U, 0U, [drv_name](CpuState& s) { s.gpr[0] = drv_name; });
        play_slot(0x04U, false, false);
        play_slot(0x08U, true, false);
        play_slot(0x0CU, false, true);
        play_slot(0x10U, true, true);
        on(0x14U, 0U, [this](CpuState&) {  // stopAllSounds
            std::lock_guard<std::mutex> lock(mu_);
            mixer_.stop_all();
            for (auto& [_, snd] : sounds_) {
                snd.pending = false;
                snd.stopped = true;
            }
        });
        on(0x18U, 4U, [this](CpuState& s) {  // setAllSoundsPaused
            const bool paused = barg(s, 0U);
            std::lock_guard<std::mutex> lock(mu_);
            mixer_.set_all_paused(paused);
            for (auto& [_, snd] : sounds_) {
                snd.paused = paused;
                if (snd.pending && !paused) start_voice(snd);
            }
        });
        on(0x20U, 8U, [this](CpuState& s) {  // getSoundSource(name, addIfNotFound)
            s.gpr[0] = find_or_add_source(arena_.read_cstr(rt_.stack_arg32(s, 0U)), barg(s, 1U));
        });
        on(0x24U, 0U, [this](CpuState& s) {
            std::lock_guard<std::mutex> lock(mu_);
            s.gpr[0] = static_cast<std::uint32_t>(sources_.size());
        });
        on(0x28U, 12U, [this](CpuState& s) {  // addSoundSourceFromFile(name, streamMode, preload)
            s.gpr[0] = find_or_add_source(arena_.read_cstr(rt_.stack_arg32(s, 0U)), true);
        });
        on(0x38U, 4U, [this](CpuState& s) {
            remove_source(find_or_add_source(arena_.read_cstr(rt_.stack_arg32(s, 0U)), false));
        });
        on(0x3CU, 4U, [this](CpuState& s) { remove_source(rt_.stack_arg32(s, 0U)); });
        on(0x44U, 4U, [this](CpuState& s) { mixer_.set_master_volume(farg(s, 0U)); });
        on(0x48U, 0U, [this](CpuState& s) { push_float(s, mixer_.master_volume()); });
        on(0x4CU, 16U, [this](CpuState& s) {  // setListenerPosition(pos, lookDir, velocity, up)
            const GuestAddr pos = rt_.stack_arg32(s, 0U);
            std::lock_guard<std::mutex> lock(mu_);
            for (std::uint32_t i = 0; i < 2U; ++i) listener_[i] = arena_.read<float>(pos + i * 4U);
            for (auto& [_, snd] : sounds_) {
                if (snd.positional) apply_mix(snd);
            }
        });
        on(0x64U, 0U, [](CpuState& s) { s.gpr[0] = 1U; });  // isMultiThreadRendering
        on(0x68U, 4U, [this](CpuState& s) { file_factory_va_ = rt_.stack_arg32(s, 0U); });
        on(0x70U, 0U, [](CpuState& s) { push_float(s, 1.0f); });     // default minimum distance
        on(0x78U, 0U, [](CpuState& s) { push_float(s, 1.0e9f); });  // default maximum distance
        on(0x7CU, 4U, [this](CpuState& s) {
            std::lock_guard<std::mutex> lock(mu_);
            rolloff_ = std::clamp(farg(s, 0U), 0.0f, 10.0f);
        });

        // `IRefCounted` is a virtual base: the inlined `drop()` finds it through the table at +4,
        // counts down at +12 and calls the deleting destructor in the second vtable.
        const GuestAddr base_offsets = heap_.alloc(8U, true);
        arena_.write<std::uint32_t>(base_offsets + 4U, 4U);  // +4 + 4 = the base at +8
        const GuestAddr base_vtbl = make_vtbl("IRefCounted", {4});
        method(base_vtbl, 0U, 4U, [this](CpuState&) { mixer_.stop_all(); });
        const GuestAddr obj = heap_.alloc(16U, true);
        arena_.write<std::uint32_t>(obj, v);
        arena_.write<std::uint32_t>(obj + 4U, base_offsets);
        arena_.write<std::uint32_t>(obj + 8U, base_vtbl);
        arena_.write<std::uint32_t>(obj + 12U, 1U);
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
    GuestAddr source_vtbl_va_ = 0U;
    std::atomic<std::size_t> play_count_{0U};
    mutable std::mutex mu_;  // sources, sounds and listener; taken before `cache_mu_`
    std::unordered_map<GuestAddr, Source> sources_;
    std::unordered_map<std::string, GuestAddr> source_by_name_;
    std::unordered_map<GuestAddr, Sound> sounds_;
    float listener_[2] = {0.0f, 0.0f};
    float rolloff_ = 1.0f;
    std::mutex cache_mu_;
    std::unordered_map<std::string, std::weak_ptr<const obs::audio::DecodedPcm>> music_cache_;
    std::vector<std::pair<std::thread, std::shared_ptr<std::atomic<bool>>>> decode_threads_;  // and whether each is done
    std::shared_ptr<std::atomic<bool>> cancelled_ = std::make_shared<std::atomic<bool>>(false);
    std::deque<Load> to_load_;  // with `cache_mu_`
    std::condition_variable load_cv_;
    std::thread load_thread_;
    std::vector<CombatHapticPulse> pulses_;  // with `mu_`
    std::unordered_map<std::string, Kept> pcm_cache_;  // sound effects; with `cache_mu_`
    std::uint64_t uses_ = 0U;
};

}  // namespace obs::recomp::shim
