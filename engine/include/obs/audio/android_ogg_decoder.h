// Decodes OGG Vorbis music held in memory with Android's own codecs (`AMediaExtractor` and
// `AMediaCodec`, API 28+), so that no third-party decoder has to be bundled. The music can be heard
// as soon as its start is decoded.

#pragma once

#include <cstddef>
#include <cstdint>

#include "obs/audio/stereo_mixer.h"
#include "obs/platform/perf_hint.h"

#ifdef __ANDROID__
#include <algorithm>
#include <cstring>
#include <string>

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaDataSource.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <sys/types.h>

namespace obs::audio {

struct OggMemory {
    const std::uint8_t* data;
    std::size_t size;
};

inline bool decode_ogg_android(const std::uint8_t* data, std::size_t size, DecodedPcm& out) {
    OggMemory mem{data, size};
    AMediaDataSource* src = AMediaDataSource_new();
    if (src == nullptr) return false;
    AMediaDataSource_setUserdata(src, &mem);
    AMediaDataSource_setReadAt(src, [](void* u, off64_t off, void* buf, std::size_t n) -> ssize_t {
        const auto* m = static_cast<const OggMemory*>(u);
        if (off < 0 || static_cast<std::uint64_t>(off) >= m->size) return -1;
        const std::size_t got = std::min(n, m->size - static_cast<std::size_t>(off));
        std::memcpy(buf, m->data + off, got);
        return static_cast<ssize_t>(got);
    });
    AMediaDataSource_setGetSize(src, [](void* u) -> ssize_t {
        return static_cast<ssize_t>(static_cast<const OggMemory*>(u)->size);
    });
    AMediaDataSource_setClose(src, [](void*) {});

    AMediaExtractor* ex = AMediaExtractor_new();
    AMediaCodec* codec = nullptr;
    bool ok = false;
    if (ex != nullptr && AMediaExtractor_setDataSourceCustom(ex, src) == AMEDIA_OK &&
        AMediaExtractor_getTrackCount(ex) > 0U) {
        AMediaFormat* fmt = AMediaExtractor_getTrackFormat(ex, 0U);
        const char* mime = nullptr;
        std::int32_t rate = 0;
        std::int32_t channels = 0;
        if (fmt != nullptr && AMediaFormat_getString(fmt, AMEDIAFORMAT_KEY_MIME, &mime) && std::strncmp(mime, "audio/", 6U) == 0 &&
            AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_SAMPLE_RATE, &rate) &&
            AMediaFormat_getInt32(fmt, AMEDIAFORMAT_KEY_CHANNEL_COUNT, &channels) && rate > 0 &&
            (channels == 1 || channels == 2)) {
            codec = AMediaCodec_createDecoderByType(mime);
            ok = codec != nullptr && AMediaCodec_configure(codec, fmt, nullptr, nullptr, 0U) == AMEDIA_OK &&
                 AMediaCodec_start(codec) == AMEDIA_OK;
        }
        if (fmt != nullptr) AMediaFormat_delete(fmt);
        if (ok) {
            AMediaExtractor_selectTrack(ex, 0U);
            out.sample_rate = static_cast<std::uint32_t>(rate);
            out.channels = static_cast<std::uint16_t>(channels);
            const std::size_t second = static_cast<std::size_t>(rate) * static_cast<std::size_t>(channels);
            bool relaxed = false;
            bool in_done = false;
            int idle = 0;
            for (bool done = false; !done && ok;) {
                ok = !out.is_cancelled();
                if (!in_done) {
                    const ssize_t i = AMediaCodec_dequeueInputBuffer(codec, 2000);
                    if (i >= 0) {
                        std::size_t cap = 0U;
                        std::uint8_t* buf = AMediaCodec_getInputBuffer(codec, static_cast<std::size_t>(i), &cap);
                        const ssize_t n = buf != nullptr ? AMediaExtractor_readSampleData(ex, buf, cap) : -1;
                        in_done = n < 0;
                        AMediaCodec_queueInputBuffer(codec, static_cast<std::size_t>(i), 0,
                                                     in_done ? 0U : static_cast<std::size_t>(n),
                                                     static_cast<std::uint64_t>(std::max<std::int64_t>(0, AMediaExtractor_getSampleTime(ex))),
                                                     in_done ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0U);
                        if (!in_done) AMediaExtractor_advance(ex);
                    }
                }
                AMediaCodecBufferInfo info{};
                const ssize_t o = AMediaCodec_dequeueOutputBuffer(codec, &info, 2000);
                if (o >= 0) {
                    idle = 0;
                    std::size_t cap = 0U;
                    const std::uint8_t* buf = AMediaCodec_getOutputBuffer(codec, static_cast<std::size_t>(o), &cap);
                    if (buf != nullptr && info.size > 0 && info.offset >= 0 &&
                        static_cast<std::size_t>(info.offset) + static_cast<std::size_t>(info.size) <= cap) {  // 16-bit PCM is the codec default
                        const bool room = out.growing->append(buf + info.offset, static_cast<std::size_t>(info.size) / 2U);
                        if (!room) break;  // the start of an endless track is better than no game
                        const std::size_t filled = out.growing->filled.load(std::memory_order_relaxed);
                        if (filled >= second / 4U) out.ready->store(true, std::memory_order_release);
                        if (!relaxed && filled >= second * 5U) {
                            // Enough to hear. The rest takes seconds of processor time: the game goes first.
                            (void)obs::platform::android_perf::lower_current_thread_priority();
                            relaxed = true;
                        }
                    }
                    done = (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0U;
                    AMediaCodec_releaseOutputBuffer(codec, static_cast<std::size_t>(o), false);
                } else if (o != AMEDIACODEC_INFO_TRY_AGAIN_LATER && o != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED &&
                           o != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
                    ok = false;
                } else if (++idle > 2000) {
                    ok = false;  // the codec stopped answering
                }
            }
            AMediaCodec_stop(codec);
        }
    }
    if (codec != nullptr) AMediaCodec_delete(codec);
    if (ex != nullptr) AMediaExtractor_delete(ex);
    AMediaDataSource_delete(src);
    return ok;
}

}  // namespace obs::audio
#endif
