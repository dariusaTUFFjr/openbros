// Lock-safe 48 kHz Float32 Stereo Mixer & Clean-Room WAV PCM Decoder for OpenBros (M5).
//
// Designed to feed `AAudioDevice` directly on Android ARM64 (zero Java/SDL audio latency)
// while remaining 100% testable headlessly on Linux/Windows CI. Decodes Battle Brothers'
// 1,624 `.wav` SFX directly from PhysFS/VFS byte buffers (8-bit, 16-bit, 32-bit float PCM,
// mono or stereo) and supports pluggable `.ogg` Vorbis decoding for Battle Brothers' 42 music tracks.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>

namespace obs::audio {

// A long piece of 16-bit sound that is heard while a thread still fills it. Its memory never moves, and what is
// not filled yet takes none.
struct GrowingPcm {
    explicit GrowingPcm(std::size_t samples) : data(new (std::nothrow) std::int16_t[samples]), capacity(data ? samples : 0U) {}

    // False: there is no more room.
    bool append(const void* from, std::size_t samples) noexcept {
        const std::size_t old = filled.load(std::memory_order_relaxed);
        const std::size_t n = std::min(samples, capacity - old);
        if (n != 0U) std::memcpy(data.get() + old, from, n * sizeof(std::int16_t));
        filled.store(old + n, std::memory_order_release);
        return n == samples;
    }

    std::unique_ptr<std::int16_t[]> data;
    std::size_t capacity;
    std::atomic<std::size_t> filled{0U};
    std::atomic<bool> done{false};  // set after the last `append`
};

struct DecodedPcm {
    std::uint32_t sample_rate = 48000U;
    std::uint16_t channels = 2U;
    std::vector<float> samples;  // Interleaved float32 in [-1.0, 1.0]
    std::vector<std::int16_t> samples16;  // Used instead of `samples` for 16-bit sources: half the memory
    std::shared_ptr<GrowingPcm> growing;  // used instead of both for music
    // Set while a background thread still fills this buffer: voices wait silently until it is true. With `growing`,
    // the start is there by then.
    std::shared_ptr<std::atomic<bool>> ready;
    // Set when nobody will hear it any more: whoever fills it may stop.
    std::shared_ptr<const std::atomic<bool>> cancelled;

    [[nodiscard]] bool is_cancelled() const noexcept { return cancelled && cancelled->load(std::memory_order_relaxed); }

    [[nodiscard]] bool is_ready() const noexcept { return !ready || ready->load(std::memory_order_acquire); }
    // Whether nothing more will come. Ask before `frame_count`.
    [[nodiscard]] bool is_complete() const noexcept { return !growing || growing->done.load(std::memory_order_acquire); }
    [[nodiscard]] std::size_t byte_count() const noexcept {
        return growing ? growing->filled.load(std::memory_order_relaxed) * sizeof(std::int16_t)
                       : samples.size() * sizeof(float) + samples16.size() * sizeof(std::int16_t);
    }
    [[nodiscard]] std::size_t frame_count() const noexcept {
        if (growing) return channels != 0U ? growing->filled.load(std::memory_order_acquire) / channels : 0U;
        return channels != 0U ? ((samples16.empty() ? samples.size() : samples16.size()) / channels) : 0U;
    }
    [[nodiscard]] float at(std::size_t i) const noexcept {
        if (growing) return static_cast<float>(growing->data[i]) / 32768.0f;
        return samples16.empty() ? samples[i] : static_cast<float>(samples16[i]) / 32768.0f;
    }
};

// Clean-room RIFF/WAVE PCM decoder supporting 8-bit unsigned, 16-bit signed, 24-bit signed,
// and IEEE 32-bit float WAV files (mono or stereo).
[[nodiscard]] inline bool decode_wav_pcm(const std::uint8_t* data, std::size_t size, DecodedPcm& out) {
    if (data == nullptr || size < 44U) return false;
    if (std::memcmp(data, "RIFF", 4U) != 0 || std::memcmp(data + 8U, "WAVE", 4U) != 0) return false;

    auto rd16 = [&](std::size_t off) -> std::uint16_t {
        return static_cast<std::uint16_t>(data[off] | (static_cast<std::uint16_t>(data[off + 1U]) << 8U));
    };
    auto rd32 = [&](std::size_t off) -> std::uint32_t {
        return static_cast<std::uint32_t>(data[off]) |
               (static_cast<std::uint32_t>(data[off + 1U]) << 8U) |
               (static_cast<std::uint32_t>(data[off + 2U]) << 16U) |
               (static_cast<std::uint32_t>(data[off + 3U]) << 24U);
    };

    std::uint16_t fmt_tag = 0U;
    std::uint16_t channels = 0U;
    std::uint32_t sample_rate = 0U;
    std::uint16_t bits_per_sample = 0U;
    const std::uint8_t* pcm_ptr = nullptr;
    std::size_t pcm_bytes = 0U;

    std::size_t pos = 12U;
    while (pos + 8U <= size) {
        const std::uint32_t chunk_sz = rd32(pos + 4U);
        const std::size_t payload = pos + 8U;
        if (payload > size) break;
        const std::size_t avail = std::min<std::size_t>(chunk_sz, size - payload);

        if (std::memcmp(data + pos, "fmt ", 4U) == 0 && avail >= 16U) {
            fmt_tag = rd16(payload + 0U);
            channels = rd16(payload + 2U);
            sample_rate = rd32(payload + 4U);
            bits_per_sample = rd16(payload + 14U);
        } else if (std::memcmp(data + pos, "data", 4U) == 0) {
            pcm_ptr = data + payload;
            pcm_bytes = avail;
        }
        pos = payload + chunk_sz + (chunk_sz & 1U);
    }

    if (pcm_ptr == nullptr || pcm_bytes == 0U || sample_rate == 0U || (channels != 1U && channels != 2U)) {
        return false;
    }
    out.sample_rate = sample_rate;
    out.channels = channels;
    out.samples.clear();
    out.samples16.clear();

    if (fmt_tag == 1U && bits_per_sample == 16U) {
        const std::size_t count = pcm_bytes / 2U;
        out.samples16.resize(count);  // hundreds of MiB of sounds can be loaded: keep them small
        if (count != 0U) std::memcpy(out.samples16.data(), pcm_ptr, count * 2U);
        return true;
    }
    if (fmt_tag == 1U && bits_per_sample == 8U) {
        out.samples.resize(pcm_bytes);
        for (std::size_t i = 0; i < pcm_bytes; ++i) {
            out.samples[i] = (static_cast<float>(pcm_ptr[i]) - 128.0f) / 128.0f;
        }
        return true;
    }
    if (fmt_tag == 1U && bits_per_sample == 24U) {
        const std::size_t count = pcm_bytes / 3U;
        out.samples.resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint8_t* p = pcm_ptr + i * 3U;
            std::int32_t v = static_cast<std::int32_t>(p[0]) |
                             (static_cast<std::int32_t>(p[1]) << 8) |
                             (static_cast<std::int32_t>(p[2]) << 16);
            if ((v & 0x800000) != 0) v |= static_cast<std::int32_t>(0xFF000000U);
            out.samples[i] = static_cast<float>(v) / 8388608.0f;
        }
        return true;
    }
    if (fmt_tag == 3U && bits_per_sample == 32U) {
        const std::size_t count = pcm_bytes / 4U;
        out.samples.resize(count);
        if (count != 0U) std::memcpy(out.samples.data(), pcm_ptr, count * 4U);
        for (float& x : out.samples) {
            if (!std::isfinite(x)) x = 0.0f;  // one would spoil everything that plays at the same time
        }
        return true;
    }
    return false;
}

// What `decode_wav_pcm` will find in a file of `whole` bytes, from its first ones. False: these do not tell.
[[nodiscard]] inline bool read_wav_format(const std::uint8_t* start, std::size_t size, std::size_t whole,
                                          DecodedPcm& out, std::size_t& frames) {
    if (size < 44U || std::memcmp(start, "RIFF", 4U) != 0 || std::memcmp(start + 8U, "WAVE", 4U) != 0) return false;
    const auto number = [start](std::size_t at, std::size_t bytes) {
        std::uint32_t v = 0U;
        for (std::size_t i = 0U; i < bytes; ++i) v |= static_cast<std::uint32_t>(start[at + i]) << (8U * i);
        return v;
    };
    std::uint32_t kind = 0U, channels = 0U, rate = 0U, bits = 0U;
    for (std::size_t pos = 12U; pos + 8U <= size;) {
        const std::size_t length = number(pos + 4U, 4U);
        const std::size_t payload = pos + 8U;
        if (std::memcmp(start + pos, "fmt ", 4U) == 0) {
            if (length < 16U || payload + 16U > size) return false;
            kind = number(payload, 2U);
            channels = number(payload + 2U, 2U);
            rate = number(payload + 4U, 4U);
            bits = number(payload + 14U, 2U);
        } else if (std::memcmp(start + pos, "data", 4U) == 0) {
            const bool known = (kind == 1U && (bits == 8U || bits == 16U || bits == 24U)) || (kind == 3U && bits == 32U);
            // A second one would replace it: only the usual file, where it is the last or nearly so.
            if (!known || rate == 0U || (channels != 1U && channels != 2U) || length == 0U || payload + length > whole ||
                whole - payload - length > 4096U) {
                return false;
            }
            out.channels = static_cast<std::uint16_t>(channels);
            out.sample_rate = rate;
            frames = length / (bits / 8U) / channels;
            return true;
        }
        pos = payload + length + (length & 1U);
    }
    return false;
}

class StereoMixer {
public:
    static constexpr std::size_t kMaxVoices = 64U;

    explicit StereoMixer(std::uint32_t output_rate = 48000U) : output_rate_(output_rate) {}

    [[nodiscard]] std::uint32_t output_rate() const noexcept { return output_rate_; }

    void set_master_volume(float vol) noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        master_volume_ = std::clamp(vol, 0.0f, 1.0f);
    }
    [[nodiscard]] float master_volume() const noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        return master_volume_;
    }

    // The launcher's volume setting, applied on top of the volume the game sets.
    void set_output_gain(float gain) noexcept {
        std::lock_guard<std::mutex> lock(mu_);
        output_gain_ = std::clamp(gain, 0.0f, 1.0f);
    }

    // Starts playback of a decoded PCM buffer. Returns a non-zero voice ID, or 0 if empty.
    std::uint32_t play(std::shared_ptr<const DecodedPcm> pcm, float volume = 1.0f,
                       float pan = 0.0f, bool loop = false, bool start_paused = false,
                       float pitch = 1.0f) {
        if (!pcm || (pcm->is_ready() && pcm->frame_count() == 0U)) return 0U;
        std::lock_guard<std::mutex> lock(mu_);
        // Evict finished voice or oldest voice if full.
        Voice* slot = nullptr;
        for (auto& v : voices_) {
            if (!v.active) { slot = &v; break; }
        }
        if (slot == nullptr) {  // full: drop the oldest one-shot, never looping music if avoidable
            for (auto& v : voices_) {
                if (slot == nullptr || (slot->loop && !v.loop) || (slot->loop == v.loop && v.id < slot->id)) slot = &v;
            }
        }

        const std::uint32_t id = next_voice_id_++;
        slot->id = id;
        slot->active = true;
        slot->paused = start_paused;
        slot->loop = loop;
        slot->volume = std::clamp(volume, 0.0f, 2.0f);
        slot->pan = std::clamp(pan, -1.0f, 1.0f);
        slot->pitch = std::clamp(pitch, 0.25f, 4.0f);
        slot->frame_pos = 0.0;
        slot->pcm = std::move(pcm);
        return id;
    }

    void stop(std::uint32_t voice_id) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) {
            if (v.active && v.id == voice_id) { v.active = false; v.pcm.reset(); break; }
        }
    }

    void stop_all() {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) { v.active = false; v.pcm.reset(); }
    }

    void set_all_paused(bool paused) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) {
            if (v.active) v.paused = paused;
        }
    }

    void set_voice_volume(std::uint32_t voice_id, float volume) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) {
            if (v.active && v.id == voice_id) { v.volume = std::clamp(volume, 0.0f, 2.0f); break; }
        }
    }

    void set_voice_paused(std::uint32_t voice_id, bool paused) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) {
            if (v.active && v.id == voice_id) { v.paused = paused; break; }
        }
    }

    void set_voice_pan(std::uint32_t voice_id, float pan) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) {
            if (v.active && v.id == voice_id) { v.pan = std::clamp(pan, -1.0f, 1.0f); break; }
        }
    }

    void set_voice_loop(std::uint32_t voice_id, bool loop) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) {
            if (v.active && v.id == voice_id) { v.loop = loop; break; }
        }
    }

    void set_voice_pitch(std::uint32_t voice_id, float pitch) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) {
            if (v.active && v.id == voice_id) { v.pitch = std::clamp(pitch, 0.25f, 4.0f); break; }
        }
    }

    // Play position in milliseconds; 0 for a voice that has ended.
    [[nodiscard]] std::uint32_t position_ms(std::uint32_t voice_id) const {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& v : voices_) {
            if (v.active && v.id == voice_id && v.pcm && v.pcm->is_ready() && v.pcm->sample_rate != 0U) {
                return static_cast<std::uint32_t>(v.frame_pos * 1000.0 / v.pcm->sample_rate);
            }
        }
        return 0U;
    }

    void set_position_ms(std::uint32_t voice_id, std::uint32_t ms) {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& v : voices_) {
            if (v.active && v.id == voice_id && v.pcm && v.pcm->is_ready()) {
                v.frame_pos = static_cast<double>(ms) * v.pcm->sample_rate / 1000.0;
                break;
            }
        }
    }

    [[nodiscard]] bool is_finished(std::uint32_t voice_id) const {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& v : voices_) {
            if (v.active && v.id == voice_id) return false;
        }
        return true;
    }

    [[nodiscard]] std::size_t active_voice_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        std::size_t n = 0U;
        for (const auto& v : voices_) {
            if (v.active) ++n;
        }
        return n;
    }

    // Renders `num_frames` interleaved stereo float32 samples into `out_stereo` (`num_frames * 2` floats).
    void render(float* out_stereo, std::size_t num_frames) {
        if (out_stereo == nullptr || num_frames == 0U) return;
        std::memset(out_stereo, 0, num_frames * 2U * sizeof(float));

        std::lock_guard<std::mutex> lock(mu_);
        const float master = master_volume_ * output_gain_;
        const bool silent = master <= 0.0001f;  // sounds go on and end all the same

        for (auto& v : voices_) {
            if (!v.active || v.paused || !v.pcm) continue;
            const auto& pcm = *v.pcm;
            if (!pcm.is_ready()) continue;
            const bool complete = pcm.is_complete();
            const std::size_t total_frames = pcm.frame_count();
            if (total_frames == 0U) {
                if (complete) v.active = false;
                continue;
            }

            const double step = (static_cast<double>(pcm.sample_rate) / static_cast<double>(output_rate_)) *
                                static_cast<double>(v.pitch);
            if (silent) {
                v.frame_pos += step * static_cast<double>(num_frames);
                if (v.frame_pos < static_cast<double>(total_frames)) continue;
                if (!complete) {
                    v.frame_pos = static_cast<double>(total_frames - 1U);
                } else if (v.loop) {
                    v.frame_pos = std::fmod(v.frame_pos, static_cast<double>(total_frames));
                } else {
                    v.active = false;
                    v.pcm.reset();
                }
                continue;
            }
            // Constant-power-like stereo pan law.
            const float gain_l = v.volume * master * std::min(1.0f, 1.0f - v.pan);
            const float gain_r = v.volume * master * std::min(1.0f, 1.0f + v.pan);

            for (std::size_t i = 0; i < num_frames; ++i) {
                if (!complete && v.frame_pos + 1.0 >= static_cast<double>(total_frames)) break;  // go on when more is there
                if (v.frame_pos >= static_cast<double>(total_frames)) {
                    if (v.loop) {
                        v.frame_pos = std::fmod(v.frame_pos, static_cast<double>(total_frames));
                    } else {
                        v.active = false;
                        v.pcm.reset();
                        break;
                    }
                }
                const std::size_t idx0 = static_cast<std::size_t>(v.frame_pos);
                const std::size_t idx1 = (idx0 + 1U < total_frames) ? (idx0 + 1U) : (v.loop ? 0U : idx0);
                const float frac = static_cast<float>(v.frame_pos - static_cast<double>(idx0));

                float l = 0.0f, r = 0.0f;
                if (pcm.channels == 1U) {
                    const float s = pcm.at(idx0) + (pcm.at(idx1) - pcm.at(idx0)) * frac;
                    l = s;
                    r = s;
                } else {
                    const float l0 = pcm.at(idx0 * 2U + 0U);
                    const float r0 = pcm.at(idx0 * 2U + 1U);
                    const float l1 = pcm.at(idx1 * 2U + 0U);
                    const float r1 = pcm.at(idx1 * 2U + 1U);
                    l = l0 + (l1 - l0) * frac;
                    r = r0 + (r1 - r0) * frac;
                }
                out_stereo[i * 2U + 0U] += l * gain_l;
                out_stereo[i * 2U + 1U] += r * gain_r;
                v.frame_pos += step;
            }
        }

        // Soft limiter: quiet samples stay as they are, loud ones come ever closer to 1 without a jump.
        constexpr float kKnee = 0.8f;
        const std::size_t total_samples = num_frames * 2U;
        for (std::size_t i = 0; i < total_samples; ++i) {
            const float x = out_stereo[i];
            if (x > kKnee || x < -kKnee) {
                const float over = (std::fabs(x) - kKnee) / (1.0f - kKnee);
                out_stereo[i] = std::copysign(kKnee + (1.0f - kKnee) * std::tanh(over), x);
            }
        }
    }

private:
    struct Voice {
        std::uint32_t id = 0U;
        bool active = false;
        bool paused = false;
        bool loop = false;
        float volume = 1.0f;
        float pan = 0.0f;
        float pitch = 1.0f;
        double frame_pos = 0.0;
        std::shared_ptr<const DecodedPcm> pcm;
    };

    std::uint32_t output_rate_ = 48000U;
    mutable std::mutex mu_;
    float master_volume_ = 1.0f;
    float output_gain_ = 1.0f;
    std::uint32_t next_voice_id_ = 1U;
    std::array<Voice, kMaxVoices> voices_{};
};

}  // namespace obs::audio
