// Portable AudioDevice seam + Android API 29+ AAudio device (adapted from OpenWSE2).
// Feeds AAudio's real-time callback from a lock-free SPSC stereo float ring buffer so the
// `irrKlang.dll` audio mixer never blocks or allocates on the audio thread.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#ifdef __ANDROID__
#include <aaudio/AAudio.h>
#endif

namespace obs::audio {

struct AudioDeviceSpec {
    std::uint32_t sample_rate = 44100U;
    std::uint32_t channels = 2U;
    std::uint32_t buffer_frames = 1024U;
};

class AudioDevice {
public:
    virtual ~AudioDevice() = default;
    virtual bool open(const AudioDeviceSpec& requested) = 0;
    virtual void close() = 0;
    [[nodiscard]] virtual bool is_open() const noexcept = 0;
    [[nodiscard]] virtual AudioDeviceSpec spec() const noexcept = 0;
    virtual bool submit_frames(std::span<const float> interleaved_stereo) = 0;
    virtual void set_paused(bool paused) noexcept = 0;
};

class NullAudioDevice final : public AudioDevice {
public:
    bool open(const AudioDeviceSpec& requested) override {
        if (requested.sample_rate == 0U || requested.channels != 2U) return false;
        spec_ = requested;
        open_ = true;
        return true;
    }
    void close() override { open_ = false; }
    [[nodiscard]] bool is_open() const noexcept override { return open_; }
    [[nodiscard]] AudioDeviceSpec spec() const noexcept override { return spec_; }
    bool submit_frames(std::span<const float> interleaved_stereo) override {
        if (!open_ || (interleaved_stereo.size() & 1U) != 0U) return false;
        submitted_frames_ += interleaved_stereo.size() / 2U;
        return true;
    }
    void set_paused(bool paused) noexcept override { paused_ = paused; }
    [[nodiscard]] std::uint64_t submitted_frames() const noexcept { return submitted_frames_; }

private:
    AudioDeviceSpec spec_{};
    bool open_ = false;
    bool paused_ = false;
    std::uint64_t submitted_frames_ = 0U;
};

#ifdef __ANDROID__
class AAudioDevice final : public AudioDevice {
public:
    static std::atomic<std::uint64_t>& underruns() noexcept {
        static std::atomic<std::uint64_t> n{0};
        return n;
    }

    explicit AAudioDevice(bool low_latency = true) : low_latency_(low_latency) {}
    AAudioDevice(const AAudioDevice&) = delete;
    AAudioDevice& operator=(const AAudioDevice&) = delete;
    ~AAudioDevice() override { close(); }

    bool open(const AudioDeviceSpec& requested) override {
        close();
        if (requested.sample_rate == 0U || requested.channels != 2U) {
            return false;
        }
        requested_spec_ = requested;
        needs_reopen_.store(false, std::memory_order_release);
        return open_stream_internal(requested);
    }

    void close() override {
        open_ = false;
        if (stream_ != nullptr) {
            AAudioStream_requestStop(stream_);
            AAudioStream_close(stream_);
            stream_ = nullptr;
        }
        read_pos_.store(0U, std::memory_order_relaxed);
        write_pos_.store(0U, std::memory_order_relaxed);
    }

    [[nodiscard]] bool is_open() const noexcept override { return open_ && stream_ != nullptr; }
    [[nodiscard]] AudioDeviceSpec spec() const noexcept override { return spec_; }

    bool submit_frames(std::span<const float> interleaved_stereo) override {
        if (!is_open() || needs_reopen_.load(std::memory_order_acquire) ||
            (interleaved_stereo.size() & 1U) != 0U) {
            return false;
        }
        const std::size_t frames = interleaved_stereo.size() / 2U;
        if (frames == 0U) return true;
        const std::size_t r = read_pos_.load(std::memory_order_acquire);
        const std::size_t w = write_pos_.load(std::memory_order_relaxed);
        const std::size_t free_frames = ring_frames_ - (w - r);
        const std::size_t to_write = frames < free_frames ? frames : free_frames;
        if (to_write == 0U) return false;
        const std::size_t mask = ring_frames_ - 1U;
        for (std::size_t i = 0; i < to_write; ++i) {
            const std::size_t idx = ((w + i) & mask) * 2U;
            ring_[idx] = interleaved_stereo[i * 2U];
            ring_[idx + 1U] = interleaved_stereo[i * 2U + 1U];
        }
        write_pos_.store(w + to_write, std::memory_order_release);
        return to_write == frames;
    }

    // Frames to render now to keep about `target` frames queued: rendering more would only be dropped,
    // which plays sounds too fast and with gaps.
    [[nodiscard]] std::size_t frames_wanted(std::size_t target) const noexcept {
        if (!is_open() || needs_reopen_.load(std::memory_order_acquire)) return 0U;
        const std::size_t queued = write_pos_.load(std::memory_order_relaxed) - read_pos_.load(std::memory_order_acquire);
        const std::size_t goal = target < ring_frames_ ? target : ring_frames_;
        return queued < goal ? goal - queued : 0U;
    }

    // Reopens the stream after the output device went away (headphones unplugged). Call from the
    // thread that submits frames. Returns true if the stream is usable.
    bool recover() {
        if (!needs_reopen_.load(std::memory_order_acquire) && is_open()) return true;
        const AudioDeviceSpec spec = requested_spec_;
        return spec.sample_rate != 0U && open(spec);
    }

    void set_paused(bool paused) noexcept override {
        paused_.store(paused, std::memory_order_release);
    }

    // Stops the stream while paused, so that the phone can rest, and starts it again. Call from the
    // thread that submits frames. Returns whether the device is paused.
    bool follow_pause() {
        const bool paused = paused_.load(std::memory_order_acquire);
        if (paused != stopped_ && is_open()) {
            const aaudio_result_t rc = paused ? AAudioStream_requestPause(stream_) : AAudioStream_requestStart(stream_);
            if (rc != AAUDIO_OK && !paused) needs_reopen_.store(true, std::memory_order_release);
            stopped_ = paused;
        }
        return paused;
    }

private:
    static aaudio_data_callback_result_t on_data(AAudioStream*, void* user_data, void* audio_data,
                                                 int32_t num_frames) {
        auto* self = static_cast<AAudioDevice*>(user_data);
        auto* out = static_cast<float*>(audio_data);
        const std::size_t want = num_frames > 0 ? static_cast<std::size_t>(num_frames) : 0U;
        if (self->paused_.load(std::memory_order_acquire)) {
            std::memset(out, 0, want * 2U * sizeof(float));
            return AAUDIO_CALLBACK_RESULT_CONTINUE;
        }
        const std::size_t w = self->write_pos_.load(std::memory_order_acquire);
        const std::size_t r = self->read_pos_.load(std::memory_order_relaxed);
        const std::size_t avail = w - r;
        const std::size_t take = want < avail ? want : avail;
        const std::size_t mask = self->ring_frames_ - 1U;
        for (std::size_t i = 0; i < take; ++i) {
            const std::size_t idx = ((r + i) & mask) * 2U;
            out[i * 2U] = self->ring_[idx];
            out[i * 2U + 1U] = self->ring_[idx + 1U];
        }
        if (take < want) {
            std::memset(out + take * 2U, 0, (want - take) * 2U * sizeof(float));
            underruns().fetch_add(1U, std::memory_order_relaxed);
        }
        self->read_pos_.store(r + take, std::memory_order_release);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    static void on_error(AAudioStream*, void* user_data, aaudio_result_t error) {
        (void)error;  // every error stops the stream
        static_cast<AAudioDevice*>(user_data)->needs_reopen_.store(true, std::memory_order_release);
    }

    bool open_stream_internal(const AudioDeviceSpec& requested) {
        AAudioStreamBuilder* builder = nullptr;
        if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || builder == nullptr) {
            return false;
        }
        AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setSampleRate(builder, static_cast<int32_t>(requested.sample_rate));
        AAudioStreamBuilder_setChannelCount(builder, 2);
        AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
        AAudioStreamBuilder_setPerformanceMode(
            builder,
            low_latency_ ? AAUDIO_PERFORMANCE_MODE_LOW_LATENCY : AAUDIO_PERFORMANCE_MODE_NONE);
        AAudioStreamBuilder_setDataCallback(builder, &AAudioDevice::on_data, this);
        AAudioStreamBuilder_setErrorCallback(builder, &AAudioDevice::on_error, this);

        AAudioStream* stream = nullptr;
        const aaudio_result_t rc = AAudioStreamBuilder_openStream(builder, &stream);
        AAudioStreamBuilder_delete(builder);
        if (rc != AAUDIO_OK || stream == nullptr) {
            return false;
        }
        ring_frames_ = 16384U;
        ring_.assign(ring_frames_ * 2U, 0.0f);
        read_pos_.store(0U, std::memory_order_relaxed);
        write_pos_.store(0U, std::memory_order_relaxed);
        stream_ = stream;
        spec_ = {static_cast<std::uint32_t>(AAudioStream_getSampleRate(stream)), 2U,
                 requested.buffer_frames};
        if (AAudioStream_requestStart(stream_) != AAUDIO_OK) {
            close();
            return false;
        }
        open_ = true;
        stopped_ = false;
        return true;
    }

    bool low_latency_ = true;
    bool stopped_ = false;
    bool open_ = false;
    AAudioStream* stream_ = nullptr;
    AudioDeviceSpec requested_spec_{};
    AudioDeviceSpec spec_{};
    std::size_t ring_frames_ = 0U;
    std::vector<float> ring_;
    std::atomic<std::size_t> read_pos_{0};
    std::atomic<std::size_t> write_pos_{0};
    std::atomic<bool> paused_{false};
    std::atomic<bool> needs_reopen_{false};
};
#endif

}  // namespace obs::audio
