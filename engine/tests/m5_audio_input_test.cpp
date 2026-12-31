// M5 Audio (`irrKlang` -> `StereoMixer` + `CombatHaptics`) & Unified Input Hub Test Suite.
//
// Verifies:
//   1. `decode_wav_pcm` + `StereoMixer` resampling, panning, looping, soft-limiting, volume, stop.
//   2. `CombatHapticsClassifier` on real Battle Brothers sound stems (`shield_broken`,
//      `decapitate_hit`, `armor_chainmail_impact`, `arrow_hit`, `coins`, ambience exclusion,
//      cooldown throttling, strength scaling).
//   3. 32-bit guest `IrrKlangShim` (`createIrrKlangDevice` -> `getDriverName`, `addFileFactory`,
//      `play2D` -> `StereoMixer` playback + `ISound` vtable `setVolume`/`stop`/`isFinished` +
//      haptic pulse emission).
//   4. `InputHub` Hex Touch Gestures (1-finger tap -> LMB, 250 ms hold -> hover-only tooltip,
//      1-finger drag -> left-button camera pan, 2-finger tap -> RMB, 2-finger pinch -> wheel),
//      `Win32Shim` `PeekMessageW` / `GetAsyncKeyState` bridge, and Issue #16 Unicode JSON codec.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "obs/audio/stereo_mixer.h"
#include "obs/recomp/combat_haptics.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/input_hub.h"
#include "obs/recomp/tile_info.h"
#include "obs/recomp/runtime.h"
#include "obs/recomp/shim_irrklang.h"
#include "obs/recomp/shim_win32.h"
#include "obs/recomp/teb32.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
            ++g_failures;                                                                   \
        }                                                                                   \
    } while (0)

// Builds a valid 16-bit mono PCM WAV in memory containing a 440 Hz sine tone.
std::vector<std::uint8_t> make_sine_wav(std::uint32_t sample_rate, std::uint32_t num_frames) {
    const std::uint32_t data_bytes = num_frames * 2U;
    const std::uint32_t riff_size = 36U + data_bytes;
    std::vector<std::uint8_t> out(44U + data_bytes, 0U);
    auto wr32 = [&](std::size_t o, std::uint32_t v) { std::memcpy(out.data() + o, &v, 4U); };
    auto wr16 = [&](std::size_t o, std::uint16_t v) { std::memcpy(out.data() + o, &v, 2U); };
    std::memcpy(out.data() + 0, "RIFF", 4U);
    wr32(4, riff_size);
    std::memcpy(out.data() + 8, "WAVEfmt ", 8U);
    wr32(16, 16U);
    wr16(20, 1U);   // PCM
    wr16(22, 1U);   // mono
    wr32(24, sample_rate);
    wr32(28, sample_rate * 2U);
    wr16(32, 2U);
    wr16(34, 16U);
    std::memcpy(out.data() + 36, "data", 4U);
    wr32(40, data_bytes);
    for (std::uint32_t i = 0; i < num_frames; ++i) {
        const double s = std::sin(2.0 * 3.14159265358979 * 440.0 * static_cast<double>(i) / static_cast<double>(sample_rate));
        const auto pcm = static_cast<std::int16_t>(s * 24000.0);
        std::memcpy(out.data() + 44U + i * 2U, &pcm, 2U);
    }
    return out;
}

// The parts of an Ogg Vorbis file that carry its format and length: first and last page.
std::vector<std::uint8_t> make_ogg_header(std::uint32_t rate, std::uint32_t frames) {
    std::vector<std::uint8_t> out(58U + 28U, 0U);
    std::memcpy(out.data(), "OggS", 4U);
    out[26] = 1U;   // one segment
    out[27] = 30U;  // of 30 bytes: the identification packet
    std::memcpy(out.data() + 28U, "\x01vorbis", 7U);
    out[28U + 11U] = 2U;
    std::memcpy(out.data() + 28U + 12U, &rate, 4U);
    std::memcpy(out.data() + 58U, "OggS", 4U);
    std::memcpy(out.data() + 58U + 6U, &frames, 4U);
    return out;
}

void call_vtable(obs::recomp::Runtime& rt, obs::recomp::CpuState& cpu,
                 obs::recomp::GuestAddr obj_va, std::uint32_t byte_off,
                 const std::vector<std::uint32_t>& args) {
    auto& arena = rt.arena();
    const std::uint32_t sp_before = cpu.gpr[4];
    const std::uint32_t vtbl = arena.read<std::uint32_t>(obj_va);
    const std::uint32_t fn_va = arena.read<std::uint32_t>(vtbl + byte_off);
    for (auto it = args.rbegin(); it != args.rend(); ++it) {
        cpu.gpr[4] -= 4U;
        arena.write<std::uint32_t>(cpu.gpr[4], *it);
    }
    cpu.gpr[4] -= 4U;
    arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    cpu.gpr[1] = obj_va;
    rt.hooks()->dispatch(&cpu, fn_va);
    CHECK(cpu.eip == 0x0040DEADU);
    CHECK(cpu.gpr[4] == sp_before);
}

void test_wav_mixer_haptics_and_irrklang() {
    // 1. WAV decode + StereoMixer resampling (22050 Hz -> 48000 Hz) + soft limiting.
    const auto wav = make_sine_wav(22050U, 2048U);
    obs::audio::DecodedPcm pcm{};
    CHECK(obs::audio::decode_wav_pcm(wav.data(), wav.size(), pcm));
    CHECK(pcm.sample_rate == 22050U && pcm.channels == 1U && pcm.frame_count() == 2048U);

    obs::audio::StereoMixer mixer(48000U);
    auto shared_pcm = std::make_shared<obs::audio::DecodedPcm>(pcm);
    const std::uint32_t v1 = mixer.play(shared_pcm, 1.5f, -0.5f, false, false);
    const std::uint32_t v2 = mixer.play(shared_pcm, 1.5f, 0.5f, true, false);
    CHECK(v1 != 0U && v2 != 0U && mixer.active_voice_count() == 2U);

    std::vector<float> buf(512U * 2U, 0.0f);
    mixer.render(buf.data(), 512U);
    float peak = 0.0f;
    for (float s : buf) {
        CHECK(s >= -1.0f && s <= 1.0f);
        peak = std::max(peak, std::fabs(s));
    }
    CHECK(peak > 0.4f);
    mixer.stop_all();
    CHECK(mixer.active_voice_count() == 0U);

    // 2. CombatHapticsClassifier calibrated to real Battle Brothers sound stems.
    obs::recomp::shim::CombatHapticsClassifier hap;
    using K = obs::recomp::shim::CombatHapticKind;
    CHECK(obs::recomp::shim::CombatHapticsClassifier::classify_sound_name("sounds/combat/decapitate_hit_01.wav") == K::heavy_blow);
    CHECK(obs::recomp::shim::CombatHapticsClassifier::classify_sound_name("sounds/combat/shield_broken_01.wav") == K::heavy_blow);
    CHECK(obs::recomp::shim::CombatHapticsClassifier::classify_sound_name("sounds/combat/shield_hit_arrow_02.wav") == K::shield_block);
    CHECK(obs::recomp::shim::CombatHapticsClassifier::classify_sound_name("sounds/combat/armor_chainmail_impact_01.wav") == K::armor_impact);
    CHECK(obs::recomp::shim::CombatHapticsClassifier::classify_sound_name("sounds/combat/arrow_hit_03.wav") == K::melee_hit);
    CHECK(obs::recomp::shim::CombatHapticsClassifier::classify_sound_name("sounds/coins_01.wav") == K::ui_accent);
    CHECK(obs::recomp::shim::CombatHapticsClassifier::classify_sound_name("music/bandits_01.ogg") == K::none);
    CHECK(obs::recomp::shim::CombatHapticsClassifier::classify_sound_name("sounds/combat/arrow_miss_01.wav") == K::none);

    const auto p1 = hap.evaluate("sounds/combat/decapitate_hit_01.wav", 1.0f, 1000U);
    CHECK(p1.kind == K::heavy_blow && p1.duration_ms == 44U && p1.amplitude > 100U);
    // Within 45ms cooldown -> suppressed.
    const auto p2 = hap.evaluate("sounds/combat/arrow_hit_01.wav", 1.0f, 1020U);
    CHECK(p2.kind == K::none);
    // Past cooldown -> fires.
    const auto p3 = hap.evaluate("sounds/combat/shield_hit_arrow_01.wav", 1.0f, 1060U);
    CHECK(p3.kind == K::shield_block && p3.amplitude > 0U);

    // 3. 32-bit guest `IrrKlangShim` end-to-end call flow.
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));

    obs::recomp::shim::IrrKlangShim irr(rt, heap, mixer);
    irr.load_audio_file = [&](const std::string& name, std::vector<std::uint8_t>& out) {
        if (name.find("missing") != std::string::npos) return false;
        out = name.find(".ogg") != std::string::npos ? make_ogg_header(44100U, 44100U * 90U) : wav;
        return true;
    };
    std::vector<obs::recomp::shim::CombatHapticPulse> pulses;
    irr.on_haptic_pulse = [&](const obs::recomp::shim::CombatHapticPulse& p) { pulses.push_back(p); };

    const std::uint32_t iat_page = arena.alloc_region(0x1000U);
    CHECK(irr.bind_iat(iat_page, "?createIrrKlangDevice@irrklang@@YAPAVISoundEngine@1@W4E_SOUND_OUTPUT_DRIVER@1@HPBD1@Z"));

    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    const auto sp_base = arena.alloc_region(0x10000U);
    cpu.gpr[4] = sp_base + 0x8000U;

    // Call createIrrKlangDevice (cdecl)
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    rt.hooks()->import_call(&cpu, iat_page);
    const std::uint32_t eng = cpu.gpr[0];
    CHECK(eng != 0U);

    // getDriverName (+0x00)
    call_vtable(rt, cpu, eng, 0x00U, {});
    CHECK(arena.read_cstr(cpu.gpr[0]) == "OpenBros-AAudio");

    // addFileFactory (+0x68, 1 arg = 4B)
    call_vtable(rt, cpu, eng, 0x68U, {0x20012345U});
    CHECK(irr.file_factory_va() == 0x20012345U);

    // play2D("sounds/combat/decapitate_hit_01.wav", loop=1, paused=0, track=1, mode=0, fx=0)
    const std::uint32_t sname = heap.alloc_cstr("sounds/combat/decapitate_hit_01.wav");
    call_vtable(rt, cpu, eng, 0x08U, {sname, 1U, 0U, 1U, 0U, 0U});
    const std::uint32_t snd = cpu.gpr[0];
    CHECK(pulses.empty());  // the next frame passes it on, without any lock
    irr.notify_finished(cpu);
    CHECK(snd != 0U && mixer.active_voice_count() == 1U && pulses.size() == 1U && pulses[0].kind == K::heavy_blow);

    // Not paused, then ISound::stop (+0x18) + ISound::isFinished (+0x34)
    call_vtable(rt, cpu, snd, 0x14U, {});
    CHECK(cpu.gpr[0] == 0U);
    call_vtable(rt, cpu, snd, 0x34U, {});
    CHECK(cpu.gpr[0] == 0U);
    call_vtable(rt, cpu, snd, 0x18U, {});
    call_vtable(rt, cpu, snd, 0x34U, {});
    CHECK(cpu.gpr[0] == 1U && mixer.active_voice_count() == 0U);
    call_vtable(rt, cpu, snd, 0x08U, {});  // drop
    CHECK(irr.live_sound_count() == 0U);

    // 4. How the game loads a sound (0x577da0): look it up, add it, check its format and length.
    const auto fbits = [](float f) { std::uint32_t u = 0U; std::memcpy(&u, &f, 4U); return u; };
    const std::uint32_t title = heap.alloc_cstr("music/title.ogg");
    call_vtable(rt, cpu, eng, 0x20U, {title, 0U});  // getSoundSource, do not add
    CHECK(cpu.gpr[0] == 0U);
    call_vtable(rt, cpu, eng, 0x28U, {title, 0U, 1U});  // addSoundSourceFromFile
    const std::uint32_t music = cpu.gpr[0];
    CHECK(music != 0U);
    call_vtable(rt, cpu, eng, 0x20U, {title, 0U});
    CHECK(cpu.gpr[0] == music);
    const std::uint32_t fmt = heap.alloc(16U);
    call_vtable(rt, cpu, music, 0x1CU, {fmt});  // getAudioFormat
    CHECK(cpu.gpr[0] == fmt && arena.read<std::uint32_t>(fmt) == 2U && arena.read<std::uint32_t>(fmt + 8U) == 44100U);
    call_vtable(rt, cpu, music, 0x18U, {});  // getPlayLength
    CHECK(cpu.gpr[0] == 90000U);
    call_vtable(rt, cpu, music, 0x0CU, {});  // getName
    CHECK(arena.read_cstr(cpu.gpr[0]) == "music/title.ogg");
    call_vtable(rt, cpu, eng, 0x28U, {heap.alloc_cstr("sounds/missing.wav"), 0U, 1U});
    CHECK(cpu.gpr[0] == 0U);
    // A long track is started paused once and dropped again: nothing may keep playing.
    call_vtable(rt, cpu, eng, 0x04U, {music, 0U, 1U, 1U, 0U});
    CHECK(cpu.gpr[0] != 0U && mixer.active_voice_count() == 0U);
    call_vtable(rt, cpu, cpu.gpr[0], 0x08U, {});
    CHECK(irr.live_sound_count() == 0U);

    // 5. How the game plays one (0x540410): start paused, set a stop receiver, unpause when audible.
    call_vtable(rt, cpu, eng, 0x20U, {sname, 0U});
    const std::uint32_t source = cpu.gpr[0];
    CHECK(source != 0U);
    call_vtable(rt, cpu, eng, 0x04U, {source, 0U, 1U, 1U, 0U});
    const std::uint32_t s2 = cpu.gpr[0];
    CHECK(s2 != 0U);
    std::vector<std::uint32_t> events;
    const std::uint32_t receiver = heap.alloc(8U, true);
    const std::uint32_t receiver_vtbl = heap.alloc(8U, true);
    arena.write<std::uint32_t>(receiver, receiver_vtbl);
    arena.write<std::uint32_t>(receiver_vtbl + 4U, rt.register_stub([&](obs::recomp::CpuState& s, obs::recomp::GuestArena&) {
        events = {s.gpr[1], rt.stack_arg32(s, 0U), rt.stack_arg32(s, 1U), rt.stack_arg32(s, 2U)};
        rt.return_from_import(s, 12U);
    }));
    call_vtable(rt, cpu, s2, 0x70U, {receiver, 77U});
    call_vtable(rt, cpu, s2, 0x20U, {fbits(0.5f)});
    call_vtable(rt, cpu, s2, 0x1CU, {});
    CHECK(cpu.fpu_st[cpu.fpu_top] == 0.5);
    call_vtable(rt, cpu, s2, 0x14U, {});
    CHECK(cpu.gpr[0] == 1U && mixer.active_voice_count() == 0U);
    irr.notify_finished(cpu);
    CHECK(events.empty());  // paused is not finished
    call_vtable(rt, cpu, s2, 0x10U, {0U});
    CHECK(mixer.active_voice_count() == 1U);
    call_vtable(rt, cpu, s2, 0x60U, {fbits(2.0f)});  // twice as fast: 2048 frames of 22050 Hz take 2230 output frames
    std::vector<float> chunk(1000U * 2U);
    mixer.render(chunk.data(), 1000U);
    call_vtable(rt, cpu, s2, 0x58U, {});
    CHECK(cpu.gpr[0] >= 40U && cpu.gpr[0] <= 42U);
    irr.notify_finished(cpu);
    CHECK(events.empty());
    mixer.render(chunk.data(), 1000U);
    mixer.render(chunk.data(), 1000U);
    const std::uint32_t sp = cpu.gpr[4];
    irr.notify_finished(cpu);
    CHECK(events == (std::vector<std::uint32_t>{receiver, s2, 0U, 77U}) && cpu.gpr[4] == sp);
    events.clear();
    irr.notify_finished(cpu);
    CHECK(events.empty());  // told once
    call_vtable(rt, cpu, s2, 0x70U, {0U, 0U});
    call_vtable(rt, cpu, s2, 0x08U, {});

    // Sounds are read when they are first heard, not on the thread of the game, and only some are kept.
    {
        obs::audio::StereoMixer mix(48000U);
        std::mutex mu;
        std::vector<std::string> read;
        std::atomic<bool> let_music_go{false};
        std::atomic<bool> read_by_game{false};
        const auto game = std::this_thread::get_id();
        const auto ogg = make_ogg_header(44100U, 44100U);
        obs::recomp::shim::IrrKlangShim lazy(rt, heap, mix);
        lazy.max_idle_sound_bytes = 4096U * 3U / 2U;  // one and a half of these
        lazy.load_audio_file = [&](const std::string& name, std::vector<std::uint8_t>& out) {
            if (std::this_thread::get_id() == game) read_by_game = true;
            const std::lock_guard<std::mutex> lock(mu);
            read.push_back(name);
            out = name.ends_with(".ogg") ? ogg : wav;
            return true;
        };
        lazy.read_start = [&](const std::string& name, std::size_t want, std::vector<std::uint8_t>& out) {
            const auto& all = name.ends_with(".ogg") ? ogg : wav;
            out.assign(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(std::min(want, all.size())));
            return all.size();
        };
        lazy.read_end = lazy.read_start;
        lazy.decode_ogg_vorbis = [&](const std::uint8_t*, std::size_t, obs::audio::DecodedPcm& out) {
            const std::vector<std::int16_t> second(88200U, 8000);
            out.sample_rate = 44100U;
            out.channels = 2U;
            CHECK(out.growing->append(second.data(), 44100U));
            out.ready->store(true);
            while (!let_music_go) std::this_thread::yield();
            CHECK(out.growing->append(second.data(), 44100U));
            return true;
        };
        const auto wait_for = [&](auto done) {
            for (int i = 0; i < 5000 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return done();
        };
        const auto times_read = [&](const std::string& name) {
            const std::lock_guard<std::mutex> lock(mu);
            return std::count(read.begin(), read.end(), name);
        };
        std::vector<float> out(2048U);
        const auto audible = [&] {
            mix.render(out.data(), 1024U);
            return std::any_of(out.begin(), out.end(), [](float s) { return s != 0.0f; });
        };
        CHECK(lazy.bind_iat(iat_page + 4U, "createIrrKlangDevice"));
        cpu.gpr[4] -= 4U;
        arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
        rt.hooks()->import_call(&cpu, iat_page + 4U);
        const std::uint32_t engine = cpu.gpr[0];
        const auto name_of = [&](const char* name) { return heap.alloc_cstr(name); };
        const auto play_name = [&](const char* name) { call_vtable(rt, cpu, engine, 0x08U, {name_of(name), 0U, 0U, 0U, 0U, 0U}); };
        for (const char* n : {"a.wav", "b.wav", "c.wav", "t.ogg"}) {
            call_vtable(rt, cpu, engine, 0x28U, {name_of(n), 0U, 1U});
            CHECK(cpu.gpr[0] != 0U);
        }
        CHECK(read.empty());  // looked at only
        const auto play_out = [&](const char* name) {
            play_name(name);
            CHECK(wait_for(audible));
            CHECK(wait_for([&] { (void)audible(); return mix.active_voice_count() == 0U; }));
        };
        play_out("a.wav");
        play_out("a.wav");
        CHECK(times_read("a.wav") == 1);
        play_out("b.wav");
        play_out("c.wav");  // no room for all: the oldest goes
        play_out("c.wav");
        play_out("a.wav");
        CHECK(times_read("a.wav") == 2 && times_read("c.wav") == 1);
        play_name("t.ogg");
        CHECK(wait_for(audible));  // although its decoder is not done
        CHECK(!let_music_go);
        let_music_go = true;
        CHECK(wait_for([&] { (void)audible(); return mix.active_voice_count() == 0U; }));
        CHECK(times_read("t.ogg") == 1 && !read_by_game);
    }

    // 6. A sound on the map right of the listener is louder on the right.
    const std::uint32_t vec = heap.alloc(12U, true);
    call_vtable(rt, cpu, eng, 0x4CU, {vec, vec, vec, vec});
    call_vtable(rt, cpu, eng, 0x0CU, {source, fbits(500.0f), 0U, 0U, 0U, 0U, 1U, 0U});
    mixer.render(chunk.data(), 1000U);
    float left = 0.0f, right = 0.0f;
    for (std::size_t i = 0; i < 1000U; ++i) {
        left = std::max(left, std::fabs(chunk[i * 2U]));
        right = std::max(right, std::fabs(chunk[i * 2U + 1U]));
    }
    CHECK(left > 0.05f && right > left * 1.5f);

    // Without volume a sound goes on all the same, and a broken sample is silence.
    {
        obs::audio::StereoMixer quiet(48000U);
        auto pcm = std::make_shared<obs::audio::DecodedPcm>();
        pcm->sample_rate = 48000U;
        pcm->channels = 1U;
        pcm->samples16.assign(480U, 1000);
        quiet.set_output_gain(0.0f);
        const auto voice = quiet.play(pcm, 1.0f, 0.0f, false, false, 1.0f);
        std::vector<float> out(960U);
        quiet.render(out.data(), 240U);
        CHECK(quiet.position_ms(voice) == 5U && !quiet.is_finished(voice));
        quiet.render(out.data(), 240U);
        CHECK(quiet.is_finished(voice));
    }

    // 7. Every slot leaves the stack as the original does (`call_vtable` checks it for each call),
    // and the inlined release of the engine finds its reference count.
    const std::uint32_t base = eng + 4U + arena.read<std::uint32_t>(arena.read<std::uint32_t>(eng + 4U) + 4U);
    CHECK(arena.read<std::uint32_t>(base + 4U) == 1U);
    call_vtable(rt, cpu, base, 0x00U, {1U});
    CHECK(mixer.active_voice_count() == 0U);
    call_vtable(rt, cpu, eng, 0x3CU, {source});  // removeSoundSource
    call_vtable(rt, cpu, eng, 0x20U, {sname, 0U});
    CHECK(cpu.gpr[0] == 0U);
}

// The pointer stays on the map for the whole frame that took the last message, then leaves it. After a drag of
// the map no tile is marked in the meantime.
void check_pointer_leaves(obs::recomp::shim::InputHub& hub, bool dragged = false) {
    obs::recomp::shim::Win32Msg m{};
    CHECK(!hub.peek_message(m, true));
    CHECK(!hub.begin_frame() && hub.map_drag() == dragged && !hub.peek_message(m, true));
    CHECK(!hub.begin_frame() && hub.map_drag() == dragged && !hub.peek_message(m, true));
    CHECK(hub.begin_frame() && !hub.map_drag());
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseMove && m.over_page);
    CHECK(!hub.peek_message(m, true));
}

// The game sees the pointer in one frame, the press in the next and the release in the one after that.
void check_click(obs::recomp::shim::InputHub& hub, std::uint32_t down, std::uint32_t up) {
    obs::recomp::shim::Win32Msg m{};
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseMove && !m.over_page);
    for (const std::uint32_t expected : {down, up}) {
        CHECK(!hub.peek_message(m, true) && !hub.begin_frame());
        CHECK(hub.peek_message(m, true) && m.message == expected);
    }
    check_pointer_leaves(hub);
}

// What is on a tile is shown for a finger that rests, and goes when it starts to move the map.
void test_tile_info() {
    using namespace obs::recomp::shim;
    const auto call = [](const char* what) { return std::string(R"(["TooltipScreen","TooltipModule",")") + what + "\",{\"X\":1}]"; };
    TileInfo info;
    std::vector<std::string> got;
    const auto pass = [&](const std::string& args, bool busy, const char* name = "callFromSQ") {
        got.clear();
        info.pass(name, args, busy, [&](std::string_view a) { got.emplace_back(a); });
        return got.size();
    };
    const std::string enter = call("mouseEnterTile"), hover = call("mouseHoverTile"), leave(TileInfo::kLeaveTile);
    CHECK(pass(hover, false) == 1U && !info.must_close(true));  // no tile was named
    CHECK(pass(enter, true) == 0U && pass(hover, true) == 0U && !info.must_close(true));
    CHECK(pass(hover, false) == 2U && got[0] == enter && got[1] == hover);  // now the finger rests
    CHECK(pass(hover, false) == 1U);
    CHECK(!info.must_close(false) && info.must_close(true) && !info.must_close(true));
    CHECK(pass(hover, true) == 0U && pass(hover, false) == 2U);  // it rests again on the same tile
    CHECK(pass(leave, true) == 1U && !info.must_close(true) && pass(hover, false) == 1U);
    CHECK(pass(enter, false) == 1U && info.must_close(true));
    CHECK(pass(R"(["WorldScreen","","mouseEnterTile"])", true) == 1U);
    CHECK(pass(enter, true, "preloadImage") == 1U && pass("", true) == 1U);

    // A finger that creeps does not rest until it stops; a trembling one does.
    InputHub hub;
    hub.set_drag_threshold(28.0f);
    const auto shows = [&hub] {
        Win32Msg m{};
        bool moved = false;
        for (int frame = 0; frame < 6; ++frame) {
            while (hub.peek_message(m, true)) moved = moved || (m.message == wm::kMouseMove && !m.over_page);
            (void)hub.begin_frame();
        }
        return moved;
    };
    hub.set_hex_config({400U, 28.0f});
    hub.on_touch_down(0, 500.0f, 500.0f, 1000U);
    hub.on_touch_move(0, 511.0f, 500.0f, 1300U);
    hub.tick_hover(1450U);
    CHECK(!shows());
    hub.on_touch_move(0, 514.0f, 502.0f, 1500U);
    hub.tick_hover(1700U);
    CHECK(shows() && !hub.marks_no_tile());
    hub.on_touch_move(0, 560.0f, 500.0f, 1800U);  // and then moves the map
    CHECK(hub.marks_no_tile());
    hub.on_touch_up(0, 560.0f, 500.0f, 1850U);
}

// A map under the fingers: `camera` is the game's, which may keep it inside a world.
void test_touch_camera() {
    using namespace obs::recomp::shim;
    const auto near = [](float a, float b, float by = 0.5f) { return std::fabs(a - b) <= by; };
    struct Game {
        InputHub hub;
        PadCamera camera{1000.0f, 2000.0f, 3.0f, 1600, 800};
        float edge = 1e9f;
        void frame(float drift = 0.0f) {
            Win32Msg m{};
            while (hub.peek_message(m, true)) {
                if (m.message == wm::kMouseWheel) ++wheels;
                if (m.map_drag) camera.x += 37.0f;  // the game's own drag, whatever it does
                if (m.message == wm::kLButtonDown && !m.map_drag) ++clicks;
            }
            (void)hub.begin_frame();
            camera.x += drift;
            if (const auto wanted = hub.touch_camera(camera, 1.0f, 4.0f, 1.0f / 60.0f)) {
                camera = *wanted;
                camera.x = std::min(camera.x, edge);
                hub.touch_camera_done(camera);
            }
        }
        int wheels = 0;
        int clicks = 0;
    };

    // One finger: the place that it took hold of stays under it, at any size of the map.
    for (const float scale : {1.0f, 3.0f, 4.0f}) {
        Game g;
        g.camera.scale = scale;
        g.frame();
        g.hub.on_touch_down(0, 800.0f, 400.0f, 1000U);
        g.hub.on_touch_move(0, 820.0f, 400.0f, 1070U);
        const PadPoint place = g.camera.to_world({820.0f, 400.0f});
        for (int i = 1; i <= 20; ++i) {
            const PadPoint finger{820.0f - 11.0f * static_cast<float>(i), 400.0f + 6.0f * static_cast<float>(i)};
            g.hub.on_touch_move(0, finger.x, finger.y, 1070U + 16U * static_cast<std::uint64_t>(i));
            g.frame();
            const PadPoint under = g.camera.to_world(finger);
            CHECK(near(under.x, place.x) && near(under.y, place.y));
        }
        // Let go in motion it glides on in the same direction, ever slower, and comes to a stop.
        const float x = g.camera.x;
        const float y = g.camera.y;
        g.hub.on_touch_up(0, 600.0f, 520.0f, 1070U + 16U * 21U);
        float before = 1e9f;
        float last = x;
        for (int i = 0; i < 40; ++i) {
            g.frame();
            const float step = g.camera.x - last;
            CHECK(step > 0.0f && step < before);
            before = step;
            last = g.camera.x;
        }
        CHECK(g.camera.x > x + 60.0f * scale && g.camera.y > y + 30.0f * scale);
        for (int i = 0; i < 200; ++i) g.frame();
        last = g.camera.x;
        g.frame();
        CHECK(g.camera.x == last && g.clicks == 0);
    }

    // The way since the last frame counts, also when the finger has left before the next one.
    {
        Game g;
        g.frame();
        g.hub.on_touch_down(0, 800.0f, 400.0f, 1000U);
        g.hub.on_touch_move(0, 820.0f, 400.0f, 1070U);
        const PadPoint place = g.camera.to_world({820.0f, 400.0f});
        g.frame();
        g.hub.on_touch_move(0, 900.0f, 440.0f, 1080U);
        g.hub.on_touch_up(0, 900.0f, 440.0f, 1400U);  // after a rest: no glide
        g.frame();
        g.frame();
        const PadPoint under = g.camera.to_world({900.0f, 440.0f});
        CHECK(near(under.x, place.x) && near(under.y, place.y));

        // Nor does a second finger that lands lose it.
        g.hub.on_touch_down(0, 800.0f, 400.0f, 2000U);
        g.hub.on_touch_move(0, 820.0f, 400.0f, 2070U);
        g.frame();
        const PadPoint held = g.camera.to_world({820.0f, 400.0f});
        g.hub.on_touch_move(0, 900.0f, 400.0f, 2080U);
        g.hub.on_touch_down(1, 1100.0f, 400.0f, 2081U);
        g.frame();
        const PadPoint now = g.camera.to_world({900.0f, 400.0f});
        CHECK(near(now.x, held.x) && near(now.y, held.y));

        // The two leave one after the other: no throw.
        g.hub.on_touch_move(0, 860.0f, 400.0f, 2100U);
        g.hub.on_touch_move(1, 1140.0f, 400.0f, 2100U);
        g.hub.on_touch_up(1, 1140.0f, 400.0f, 2110U);
        g.hub.on_touch_move(0, 850.0f, 400.0f, 2120U);
        g.hub.on_touch_move(0, 830.0f, 400.0f, 2130U);
        g.hub.on_touch_move(0, 800.0f, 400.0f, 2140U);
        g.hub.on_touch_up(0, 800.0f, 400.0f, 2145U);
        g.frame();
        const float x = g.camera.x;
        for (int i = 0; i < 20; ++i) g.frame();
        CHECK(near(g.camera.x, x));
        CHECK(g.clicks == 0);
    }

    // A quick tap counts although the frame that sees its end is late and has shown the tile info already.
    {
        Game g;
        g.frame();
        g.hub.on_touch_down(0, 800.0f, 400.0f, 1000U);
        g.hub.tick_hover(3000U);
        g.hub.on_touch_up(0, 800.0f, 400.0f, 1080U);
        for (int i = 0; i < 8; ++i) g.frame();
        CHECK(g.clicks == 1);
    }

    // A finger that rested before it left throws nothing. A finger on a gliding map stops it and clicks nothing.
    {
        const auto swipe = [](Game& g, std::uint64_t at, std::uint64_t rest) {
            g.frame();
            g.hub.on_touch_down(0, 800.0f, 400.0f, at);
            for (std::uint64_t i = 1; i <= 10; ++i) {
                g.hub.on_touch_move(0, 800.0f + 20.0f * static_cast<float>(i), 400.0f, at + 60U + 10U * i);
                g.frame();
            }
            g.hub.on_touch_up(0, 1000.0f, 400.0f, at + 165U + rest);
        };
        Game rested;
        swipe(rested, 1000U, 400U);
        const float x = rested.camera.x;
        for (int i = 0; i < 30; ++i) rested.frame();
        CHECK(near(rested.camera.x, x));

        Game caught;
        swipe(caught, 1000U, 0U);
        for (int i = 0; i < 6; ++i) caught.frame();
        caught.hub.on_touch_down(0, 700.0f, 300.0f, 1300U);
        const float stopped = caught.camera.x;
        caught.hub.on_touch_up(0, 700.0f, 300.0f, 1350U);
        for (int i = 0; i < 20; ++i) caught.frame();
        CHECK(near(caught.camera.x, stopped) && caught.clicks == 0);
        caught.hub.on_touch_down(0, 700.0f, 300.0f, 2000U);
        caught.hub.on_touch_up(0, 700.0f, 300.0f, 2050U);
        for (int i = 0; i < 20; ++i) caught.frame();
        CHECK(caught.clicks == 1);

        // Something else that moves the camera ends the glide.
        Game other;
        swipe(other, 1000U, 0U);
        for (int i = 0; i < 8; ++i) other.frame();
        other.frame(500.0f);
        const float there = other.camera.x;
        other.frame();
        CHECK(other.camera.x == there);

        // At the edge of the map nothing is owed when the finger turns.
        Game edge;
        edge.edge = 1100.0f;
        edge.frame();
        edge.hub.on_touch_down(0, 800.0f, 400.0f, 1000U);
        edge.hub.on_touch_move(0, 780.0f, 400.0f, 1070U);
        edge.frame();
        for (std::uint64_t i = 1; i <= 10; ++i) {
            edge.hub.on_touch_move(0, 780.0f - 30.0f * static_cast<float>(i), 400.0f, 1070U + 10U * i);
            edge.frame();
        }
        CHECK(edge.camera.x == 1100.0f);
        edge.hub.on_touch_move(0, 490.0f, 400.0f, 1200U);
        edge.frame();
        CHECK(near(edge.camera.x, 1100.0f - 10.0f * 3.0f));
    }

    // Two fingers: the size follows their distance without steps, around the place between them, up to the
    // limits of the game, and the finger that stays goes on moving the map.
    {
        Game g;
        g.frame();
        g.hub.on_touch_down(0, 700.0f, 400.0f, 1000U);
        g.hub.on_touch_down(1, 900.0f, 400.0f, 1010U);
        g.hub.on_touch_move(1, 920.0f, 400.0f, 1020U);
        g.frame();
        const PadPoint place = g.camera.to_world({810.0f, 400.0f});
        g.hub.on_touch_move(0, 645.0f, 430.0f, 1030U);
        g.hub.on_touch_move(1, 920.0f, 430.0f, 1030U);
        g.frame();
        CHECK(near(g.camera.scale, 3.0f * 220.0f / 275.0f, 0.01f));
        const PadPoint under = g.camera.to_world({782.5f, 430.0f});
        CHECK(near(under.x, place.x) && near(under.y, place.y));
        g.hub.on_touch_move(1, 700.0f, 430.0f, 1040U);
        g.frame();
        CHECK(g.camera.scale == 4.0f);  // the smallest map
        g.hub.on_touch_move(1, 755.0f, 430.0f, 1050U);
        g.frame();
        CHECK(near(g.camera.scale, 2.0f, 0.01f));  // and back without a dead way
        CHECK(g.wheels == 0);
        g.hub.on_touch_up(0, 645.0f, 430.0f, 1060U);
        g.frame();
        const float x = g.camera.x;
        g.hub.on_touch_move(1, 805.0f, 430.0f, 1080U);
        g.frame();
        CHECK(near(g.camera.x, x - 50.0f * g.camera.scale));
        g.hub.on_touch_up(1, 805.0f, 430.0f, 1500U);
        for (int i = 0; i < 20; ++i) g.frame();
        CHECK(g.clicks == 0);
    }
}

void test_input_hub_hex_gestures_and_unicode_labels() {
    obs::recomp::shim::InputHub hub;

    // 1. 1-finger tap -> WM_MOUSEMOVE + WM_LBUTTONDOWN + WM_LBUTTONUP
    hub.on_touch_down(0, 400.0f, 300.0f, 100U);
    hub.on_touch_up(0, 402.0f, 301.0f, 160U);
    obs::recomp::shim::Win32Msg m{};
    check_click(hub, obs::recomp::shim::wm::kLButtonDown, obs::recomp::shim::wm::kLButtonUp);

    // The next one lands at once: in the very frame in which the game may look at its map again, the pointer is
    // where the finger is and not on the last tile, and a tap marks none. The same for a rest, which marks one.
    for (const bool rests : {false, true}) {
        CHECK(!hub.take_landing());
        hub.on_touch_down(0, 900.0f, 500.0f, 170U);
        if (rests) hub.tick_hover(1000U);
        else hub.on_touch_up(0, 900.0f, 500.0f, 190U);
        CHECK(!hub.peek_message(m, true) && !hub.begin_frame());
        const auto landing = hub.take_landing();
        CHECK(landing && (*landing)[0] == 900 && (*landing)[1] == 500 && !hub.take_landing());
        CHECK(hub.marks_no_tile() == !rests);
        if (rests) {
            hub.on_touch_up(0, 900.0f, 500.0f, 1100U);
            CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseMove && !hub.marks_no_tile());
            check_pointer_leaves(hub);
        } else {
            check_click(hub, obs::recomp::shim::wm::kLButtonDown, obs::recomp::shim::wm::kLButtonUp);
        }
        CHECK(!hub.marks_no_tile());
    }
    // A controller has a cursor, so its click keeps the mark.
    hub.push_pad_click(0);
    (void)hub.begin_frame();
    CHECK(hub.take_landing() && !hub.marks_no_tile());
    CHECK(hub.peek_message(m, true));
    while (hub.pending_count() != 0U) {
        CHECK(!hub.begin_frame() && !hub.marks_no_tile());
        CHECK(hub.peek_message(m, true));
    }
    hub.push_pointer_off_world(900, 500);
    check_pointer_leaves(hub);

    // Two quick taps are two clicks: the first selects a tile, the second confirms it.
    for (const std::uint64_t at : {200U, 300U}) {
        hub.on_touch_down(0, 400.0f, 300.0f, at);
        hub.on_touch_up(0, 400.0f, 300.0f, at + 40U);
    }
    for (int tap = 0; tap < 2; ++tap) {
        CHECK(!hub.peek_message(m, true) && !hub.begin_frame());
        check_click(hub, obs::recomp::shim::wm::kLButtonDown, obs::recomp::shim::wm::kLButtonUp);
    }

    // 2. 250 ms press-and-hold -> hover tooltip ONLY (NO LMB click on release!)
    hub.on_touch_down(0, 600.0f, 350.0f, 500U);
    hub.tick_hover(760U);
    hub.on_touch_up(0, 600.0f, 350.0f, 900U);
    CHECK(!hub.peek_message(m, true) && !hub.begin_frame());  // back on the map from this frame on
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseMove);
    check_pointer_leaves(hub);  // no click

    // 3. 2-finger tap -> instant right-click (WM_RBUTTONDOWN + WM_RBUTTONUP)
    hub.on_touch_down(0, 500.0f, 400.0f, 1000U);
    hub.on_touch_down(1, 560.0f, 400.0f, 1010U);
    hub.on_touch_up(1, 560.0f, 400.0f, 1060U);
    hub.on_touch_up(0, 500.0f, 400.0f, 1070U);
    CHECK(!hub.begin_frame());
    check_click(hub, obs::recomp::shim::wm::kRButtonDown, obs::recomp::shim::wm::kRButtonUp);

    // 4. 2-finger pinch -> WM_MOUSEWHEEL zoom
    hub.on_touch_down(0, 400.0f, 400.0f, 2000U);
    hub.on_touch_down(1, 500.0f, 400.0f, 2010U);
    hub.on_touch_move(1, 530.0f, 400.0f, 2040U);  // Spread apart -> zoom in (+120)
    hub.on_touch_up(1, 530.0f, 400.0f, 2060U);
    hub.on_touch_up(0, 400.0f, 400.0f, 2070U);
    CHECK(!hub.begin_frame());
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseWheel);
    CHECK(static_cast<std::int16_t>(m.wparam >> 16U) > 0);
    check_pointer_leaves(hub);

    // Neither two fingers that move side by side, nor the end of a drag or of a long rest, is a right click.
    {
        using namespace obs::recomp::shim;
        const auto clicks = [](InputHub& h) {
            Win32Msg w{};
            int n = 0;
            for (int frame = 0; frame < 12; ++frame) {
                (void)h.begin_frame();
                while (h.peek_message(w, true)) n += w.message == wm::kRButtonDown ? 1 : 0;
            }
            return n;
        };
        const auto lift = [](InputHub& h, std::uint64_t at) {
            h.on_touch_up(1, 560.0f, 400.0f, at);
            h.on_touch_up(0, 500.0f, 400.0f, at + 5U);
        };
        InputHub side, dragged, rested;
        side.on_touch_down(0, 500.0f, 400.0f, 0U);
        side.on_touch_down(1, 560.0f, 400.0f, 5U);
        side.on_touch_move(0, 500.0f, 460.0f, 30U);
        side.on_touch_move(1, 560.0f, 460.0f, 30U);
        lift(side, 60U);
        CHECK(clicks(side) == 0);
        dragged.on_touch_down(0, 400.0f, 400.0f, 0U);
        dragged.on_touch_move(0, 500.0f, 400.0f, 100U);
        dragged.on_touch_down(1, 560.0f, 400.0f, 120U);
        lift(dragged, 150U);
        CHECK(clicks(dragged) == 0);
        rested.on_touch_down(0, 500.0f, 400.0f, 0U);
        rested.on_touch_down(1, 560.0f, 400.0f, 10U);
        lift(rested, 900U);
        CHECK(clicks(rested) == 0);
    }

    // 5. Issue #16 Non-ASCII / Unicode custom hotkey label round-trip (Cyrillic + CJK + Arabic).
    const std::string cyr = "\xD0\x91\xD0\xBE\xD0\xB9";           // "Бой"
    const std::string cjk = "\xE6\x94\xBB\xE6\x92\x83";           // "攻撃"
    const std::string ara = "\xD8\xAF\xD8\xB1\xD8\xB9";           // "درع"
    CHECK(obs::recomp::shim::decode_json_unicode(obs::recomp::shim::encode_json_unicode(cyr)) == cyr);
    CHECK(obs::recomp::shim::decode_json_unicode(obs::recomp::shim::encode_json_unicode(cjk)) == cjk);
    CHECK(obs::recomp::shim::decode_json_unicode(obs::recomp::shim::encode_json_unicode(ara)) == ara);

    // The zoom depends on the distance between the fingers, not on the number of events, and pinching back undoes it.
    for (const int parts : {1, 8, 200}) {
        obs::recomp::shim::InputHub h;
        const auto steps = [&h] {
            obs::recomp::shim::Win32Msg w{};
            int sum = 0;
            for (int frame = 0; frame < 8; ++frame) {
                (void)h.begin_frame();
                while (h.peek_message(w, true)) {
                    if (w.message == obs::recomp::shim::wm::kMouseWheel) sum += static_cast<std::int16_t>(w.wparam >> 16U) / 120;
                }
            }
            return sum;
        };
        h.on_touch_down(0, 400.0f, 400.0f, 0U);
        h.on_touch_down(1, 600.0f, 400.0f, 10U);
        const auto part = [parts](int i) { return static_cast<float>(i) / static_cast<float>(parts); };
        for (int i = 1; i <= parts; ++i) h.on_touch_move(1, 600.0f + 200.0f * part(i), 400.0f, 20U);
        CHECK(steps() == 3);  // twice the distance: 1.25 * 1.25 * 1.25
        for (int i = 1; i <= parts; ++i) h.on_touch_move(1, 800.0f - 200.0f * part(i), 400.0f, 30U);
        CHECK(steps() == -3);
        h.on_touch_move(1, 604.0f, 400.0f, 40U);
        CHECK(steps() == 0);
        h.on_touch_up(1, 604.0f, 400.0f, 50U);
        h.on_touch_up(0, 400.0f, 400.0f, 60U);
    }

    // A gesture that the system cancels must not click, and must release a drag. Characters beyond
    // U+FFFF arrive as two WM_CHAR messages.
    {
        obs::recomp::shim::InputHub h;
        h.on_touch_down(0, 100.0f, 100.0f, 0U);
        h.on_touch_cancel(20U);
        obs::recomp::shim::Win32Msg m{};
        CHECK(h.begin_frame());
        while (h.peek_message(m, true)) CHECK(m.message == obs::recomp::shim::wm::kMouseMove);
        h.on_touch_down(0, 100.0f, 100.0f, 30U);
        h.on_touch_move(0, 160.0f, 100.0f, 95U);
        h.on_touch_cancel(99U);
        int down = 0, up = 0;
        CHECK(!h.begin_frame());
        while (h.peek_message(m, true)) {
            down += m.message == obs::recomp::shim::wm::kLButtonDown ? 1 : 0;
            up += m.message == obs::recomp::shim::wm::kLButtonUp ? 1 : 0;
        }
        CHECK(down == 1 && up == 1);
        check_pointer_leaves(h, true);
        // A finger that rests and then moves drags the map, from where it became a drag and off the tiles.
        h.on_touch_down(0, 100.0f, 100.0f, 100U);
        h.tick_hover(400U);
        h.on_touch_move(0, 104.0f, 100.0f, 410U);
        h.on_touch_move(0, 120.0f, 100.0f, 420U);
        h.on_touch_move(0, 150.0f, 100.0f, 430U);
        h.on_touch_up(0, 150.0f, 100.0f, 440U);
        std::vector<std::pair<std::uint32_t, bool>> seen;
        for (int frame = 0; frame < 8; ++frame) {
            // On the map until the finger is gone, but no tile is marked.
            CHECK(h.begin_frame() == (frame >= 3) && h.map_drag() == (frame == 1 || frame == 2));
            while (h.peek_message(m, true)) {
                seen.emplace_back(m.message, m.map_drag);
                if (m.message == obs::recomp::shim::wm::kLButtonDown) CHECK(m.pt_x == 120);
            }
        }
        const std::vector<std::pair<std::uint32_t, bool>> expected{
            {obs::recomp::shim::wm::kMouseMove, false},   {obs::recomp::shim::wm::kMouseMove, true},
            {obs::recomp::shim::wm::kLButtonDown, true},  {obs::recomp::shim::wm::kMouseMove, true},
            {obs::recomp::shim::wm::kLButtonUp, true},    {obs::recomp::shim::wm::kMouseMove, false}};
        CHECK(seen == expected);
        // The first finger of a pinch moves before the second one lands, and a quick flick: no click.
        h.on_touch_down(0, 100.0f, 100.0f, 200U);
        h.on_touch_move(0, 130.0f, 100.0f, 220U);
        h.on_touch_down(1, 300.0f, 100.0f, 240U);
        h.on_touch_move(1, 360.0f, 100.0f, 260U);
        h.on_touch_up(2, 0.0f, 0.0f, 265U);  // a finger that is not part of it
        h.on_touch_up(1, 360.0f, 100.0f, 280U);
        h.on_touch_up(0, 130.0f, 100.0f, 290U);
        h.on_touch_down(0, 100.0f, 100.0f, 400U);
        h.on_touch_up(0, 180.0f, 100.0f, 430U);
        int wheel = 0;
        for (int frame = 0; frame < 24; ++frame) {
            (void)h.begin_frame();
            while (h.peek_message(m, true)) {
                CHECK(m.message == obs::recomp::shim::wm::kMouseMove || m.message == obs::recomp::shim::wm::kMouseWheel);
                wheel += m.message == obs::recomp::shim::wm::kMouseWheel ? 1 : 0;
            }
        }
        CHECK(wheel == 1 && h.pending_count() == 0U);
        // A drag that ends as soon as it began must not press and release at one place: that is a click. One
        // that comes back to where it began does not need the extra way.
        for (const bool far : {false, true}) {
            h.on_touch_down(0, 100.0f, 100.0f, 500U);
            h.on_touch_move(0, 112.0f, 100.0f, 600U);
            if (far) {
                h.on_touch_move(0, 160.0f, 100.0f, 610U);
                h.on_touch_move(0, 112.0f, 100.0f, 620U);
            }
            h.on_touch_up(0, 112.0f, 100.0f, 630U);
            std::int32_t down_x = -1, up_x = -1;
            for (int frame = 0; frame < 12; ++frame) {
                (void)h.begin_frame();
                while (h.peek_message(m, true)) {
                    if (m.message == obs::recomp::shim::wm::kLButtonDown) down_x = m.pt_x;
                    if (m.message == obs::recomp::shim::wm::kLButtonUp) up_x = m.pt_x;
                }
            }
            CHECK(down_x == 112 && up_x == (far ? 112 : 124) && h.pending_count() == 0U);
        }
        // How far a finger may slip and still tap depends on the screen.
        h.set_drag_threshold(19.0f);
        h.on_touch_down(0, 100.0f, 100.0f, 700U);
        h.on_touch_move(0, 115.0f, 100.0f, 780U);
        h.on_touch_up(0, 115.0f, 100.0f, 790U);
        int clicks = 0;
        for (int frame = 0; frame < 12; ++frame) {
            (void)h.begin_frame();
            while (h.peek_message(m, true)) clicks += m.message == obs::recomp::shim::wm::kLButtonDown && !m.map_drag ? 1 : 0;
        }
        CHECK(clicks == 1);
        h.set_drag_threshold(0.0f);  // not known: stays as it is
        CHECK(h.hex_config().drag_threshold_px == 19.0f);
        h.push_char(0x1F43AU);
        CHECK(h.peek_message(m, true) && m.wparam == 0xD83DU);
        CHECK(h.peek_message(m, true) && m.wparam == 0xDC3AU);
    }
    // A voice whose music is still being decoded stays silent, then plays.
    {
        obs::audio::StereoMixer mix(48000U);
        auto pcm = std::make_shared<obs::audio::DecodedPcm>();
        pcm->ready = std::make_shared<std::atomic<bool>>(false);
        CHECK(mix.play(pcm) != 0U);
        std::array<float, 64> buf{};
        mix.render(buf.data(), 32U);
        CHECK(buf[10] == 0.0f);
        pcm->samples16.assign(256U, 16384);
        pcm->ready->store(true);
        mix.render(buf.data(), 32U);
        CHECK(buf[10] > 0.0f);
    }

    // Music is heard while it is still decoded, waits where it catches up with that, and ends at its real end.
    {
        for (const bool quiet : {false, true}) {
            obs::audio::StereoMixer mix(48000U);
            if (quiet) mix.set_output_gain(0.0f);
            auto pcm = std::make_shared<obs::audio::DecodedPcm>();
            pcm->sample_rate = 48000U;
            pcm->channels = 2U;
            pcm->ready = std::make_shared<std::atomic<bool>>(false);
            pcm->growing = std::make_shared<obs::audio::GrowingPcm>(400U);
            const std::uint32_t voice = mix.play(pcm);
            std::array<float, 256> buf{};
            const auto heard = [&] {
                mix.render(buf.data(), 128U);
                return static_cast<int>(std::count_if(buf.begin(), buf.end(), [](float s) { return s != 0.0f; })) / 2;
            };
            const std::vector<std::int16_t> part(200U, 8000);
            CHECK(heard() == 0 && !mix.is_finished(voice));
            CHECK(pcm->growing->append(part.data(), part.size()));
            pcm->ready->store(true);
            const int first = heard();
            CHECK(heard() == 0 && !mix.is_finished(voice));
            CHECK(pcm->growing->append(part.data(), part.size()));
            const int second = heard();
            CHECK(!mix.is_finished(voice));
            CHECK(!pcm->growing->append(part.data(), 2U));  // full
            pcm->growing->done.store(true);
            const int last = heard();
            CHECK(first + second + last == (quiet ? 0 : 200) && (quiet || first >= 99));
            CHECK(heard() == 0 && mix.is_finished(voice));
        }
    }

    // 6. Win32Shim PeekMessageW & GetAsyncKeyState wired to InputHub.
    obs::recomp::GuestArena arena;
    CHECK(arena.init());
    obs::recomp::GuestHeap heap(arena);
    obs::recomp::Runtime rt(arena);
    obs::recomp::teb32::ProcessEnv32 proc(arena);
    obs::recomp::teb32::ThreadEnv32 thread{};
    CHECK(proc.create_thread(0x20000000U, 0x1FFF0000U, thread));

    obs::recomp::shim::Win32Shim win32(rt, heap, proc, {});
    win32.input_hub = &hub;
    const std::uint32_t iat = arena.alloc_region(0x1000U);
    CHECK(win32.bind(iat + 0U, "USER32.dll", "PeekMessageW"));
    CHECK(win32.bind(iat + 4U, "USER32.dll", "GetAsyncKeyState"));

    hub.push_key(0x20U /*VK_SPACE*/, true, 3000U);
    obs::recomp::CpuState cpu{};
    cpu.arena_base = arena.base_address();
    cpu.hooks = rt.hooks();
    cpu.teb = thread.teb_va;
    cpu.gpr[4] = arena.alloc_region(0x10000U) + 0x8000U;

    // GetAsyncKeyState(VK_SPACE) -> 0x8000
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x20U);
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    rt.hooks()->import_call(&cpu, iat + 4U);
    CHECK((cpu.gpr[0] & 0x8000U) != 0U);

    // PeekMessageW(&msg, 0, 0, 0, PM_REMOVE=1) -> WM_KEYDOWN VK_SPACE
    const std::uint32_t msg_va = heap.alloc(28U, true);
    for (std::uint32_t a : {1U, 0U, 0U, 0U, msg_va}) {
        cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], a);
    }
    cpu.gpr[4] -= 4U; arena.write<std::uint32_t>(cpu.gpr[4], 0x0040DEADU);
    rt.hooks()->import_call(&cpu, iat + 0U);
    CHECK(cpu.gpr[0] == 1U);
    CHECK(arena.read<std::uint32_t>(msg_va + 4U) == obs::recomp::shim::wm::kKeyDown);
    CHECK(arena.read<std::uint32_t>(msg_va + 8U) == 0x20U);
}

}  // namespace

// A map of hexagons with a flat top, 100 wide and 60 high, whose columns are 75 apart.
std::optional<obs::recomp::shim::PadTile> hex_at(obs::recomp::shim::PadPoint p) {
    std::optional<obs::recomp::shim::PadTile> best;
    float nearest = 1e9f;
    const int near_column = static_cast<int>(std::lround(p.x / 75.0f));
    for (int c = near_column - 1; c <= near_column + 1; ++c) {
        const float shift = (c & 1) != 0 ? 30.0f : 0.0f;
        const int r = static_cast<int>(std::lround((p.y - shift) / 60.0f));
        const float dx = std::fabs(p.x - static_cast<float>(c) * 75.0f);
        const float dy = std::fabs(p.y - shift - static_cast<float>(r) * 60.0f);
        const float d = std::max(dy, 0.6f * dx + 0.5f * dy);  // its flat and its slanted sides
        if (d < nearest) {
            nearest = d;
            best = obs::recomp::shim::PadTile{c, r};
        }
    }
    if (best->column < 0 || best->column >= 40 || best->row < 0 || best->row >= 40) return std::nullopt;
    return best;
}

void test_pad_cursor() {
    using namespace obs::recomp::shim;
    // The camera of 0x52c180, also with an odd height.
    PadCamera camera{1500.0f, 1200.0f, 0.5f, 2090, 937};
    const PadPoint there = camera.to_screen(camera.to_world({321.0f, 654.0f}));
    CHECK(std::fabs(there.x - 321.0f) < 0.01f && std::fabs(there.y - 654.0f) < 0.01f);

    // Its search finds the middle of a tile from anywhere on it.
    for (const PadPoint d : {PadPoint{0.0f, 0.0f}, PadPoint{40.0f, 3.0f}, PadPoint{-20.0f, 25.0f}, PadPoint{10.0f, -28.0f}}) {
        const auto shape = pad_tile_shape(hex_at, {1500.0f + d.x, 1200.0f + d.y});
        CHECK(shape && std::fabs(shape->middle.x - 1500.0f) < 1.0f && std::fabs(shape->middle.y - 1200.0f) < 1.0f);
        CHECK(std::fabs(shape->half_width - 50.0f) < 1.0f && std::fabs(shape->half_height - 30.0f) < 1.0f);
    }
    CHECK(!pad_tile_shape(hex_at, {-500.0f, 0.0f}));

    // A stick near its middle does nothing; pushed to a corner it is no faster than to a side.
    CHECK(PadCursor::shape_stick(0.1f, -0.1f).x == 0.0f && PadCursor::shape_stick(0.0f, 0.0f).y == 0.0f);
    CHECK(PadCursor::shape_stick(0.4f, 0.0f).x < 0.25f && PadCursor::shape_stick(1.0f, 0.0f).x == 1.0f);
    const PadPoint corner = PadCursor::shape_stick(1.0f, 1.0f);
    CHECK(std::hypot(corner.x, corner.y) < 1.001f);

    const auto advance = [&camera](PadCursor& pad, int frames, float lx, float ly, float rx, float ry, bool snap) {
        PadCursor::Frame f{};
        for (int i = 0; i < frames; ++i) {
            pad.sticks(lx, ly, rx, ry, 1.0f / 60.0f, snap);
            f = pad.frame(camera, hex_at);
            camera.x += f.camera.x;
            camera.y += f.camera.y;
        }
        return f;
    };
    const auto tile_under = [&camera](const PadCursor::Frame& f) { return hex_at(camera.to_world(f.pointer)).value(); };

    PadCursor pad;
    CHECK(!pad.frame(camera, hex_at).active);  // no controller was used yet

    // Held still in a battle, the cursor rests on its tile and steps go to the neighbours.
    PadCursor::Frame f = advance(pad, 20, 0.0f, 0.0f, 0.0f, 0.0f, true);
    CHECK(f.active && tile_under(f) == (PadTile{20, 20}));
    pad.step(0, -1);
    f = advance(pad, 60, 0.0f, 0.0f, 0.0f, 0.0f, true);
    CHECK(tile_under(f) == (PadTile{20, 21}));
    pad.step(0, 1);
    f = advance(pad, 60, 0.0f, 0.0f, 0.0f, 0.0f, true);
    CHECK(tile_under(f) == (PadTile{20, 20}));
    // Eight steps to the right stay on the row, and the camera follows.
    const float before = camera.x;
    for (int i = 1; i <= 8; ++i) {
        pad.step(1, 0);
        f = advance(pad, 60, 0.0f, 0.0f, 0.0f, 0.0f, true);
        CHECK(tile_under(f).column == 20 + i && std::abs(tile_under(f).row - 20) <= 1);
    }
    CHECK(tile_under(f).row == 20 && camera.x > before + 50.0f);
    CHECK(f.pointer.x <= 2090.0f * 0.8f + 2.0f);
    // At the end of the map a step stays where it is.
    for (int i = 0; i < 40; ++i) {
        pad.step(1, 0);
        f = advance(pad, 30, 0.0f, 0.0f, 0.0f, 0.0f, true);
    }
    CHECK(tile_under(f).column == 39);

    // The game shows the next man, far away: the cursor comes along.
    camera = {600.0f, 600.0f, 0.5f, 2090, 936};
    f = advance(pad, 30, 0.0f, 0.0f, 0.0f, 0.0f, true);
    CHECK(tile_under(f) == (PadTile{8, 10}));

    // The stick moves freely, over time and not per event, and rests on a tile once it is let go.
    camera = {1500.0f, 1200.0f, 0.5f, 2090, 936};
    pad.center();
    f = advance(pad, 20, 0.0f, 0.0f, 0.0f, 0.0f, true);
    const float from = f.pointer.x;
    f = advance(pad, 12, 0.5f, 0.0f, 0.0f, 0.0f, true);
    CHECK(f.pointer.x > from + 20.0f && f.camera.x == 0.0f);
    f = advance(pad, 20, 0.0f, 0.0f, 0.0f, 0.0f, true);
    const auto rest = pad_tile_shape(hex_at, camera.to_world(f.pointer));
    CHECK(rest && std::fabs(rest->middle.x - camera.to_world(f.pointer).x) < 1.0f);

    // On the world map it stays where it was let go. At the edge the map moves instead, to the right.
    f = advance(pad, 240, 1.0f, 0.0f, 0.0f, 0.0f, false);
    CHECK(f.pointer.x < 2090.0f && f.camera.x > 0.0f && f.camera.y == 0.0f);
    f = advance(pad, 30, 0.0f, 0.0f, 0.0f, 0.0f, false);
    CHECK(f.camera.x == 0.0f);
    // The right stick moves the map and not the cursor; pushed up, the camera goes up in the world.
    const PadPoint still = f.pointer;
    f = advance(pad, 10, 0.0f, 0.0f, 0.0f, -1.0f, false);
    CHECK(f.camera.y > 0.0f && std::fabs(f.pointer.x - still.x) < 1.0f && std::fabs(f.pointer.y - still.y) < 1.0f);

    // Without sticks, without the pad, or with a camera that is not ready, nothing moves.
    pad.leave();
    CHECK(!pad.frame(camera, hex_at).active);
    pad.sticks(1.0f, 0.0f, 0.0f, 0.0f, 0.016f, true);
    CHECK(!pad.frame(PadCamera{}, hex_at).active);

    // A press is a move, a press and a release, at the cursor.
    InputHub hub;
    hub.push_pad_move(300, 200);
    hub.push_pad_move(310, 210);  // instead of the one that the game did not take
    CHECK(hub.pending_count() == 1U);
    hub.push_pad_click(1);
    Win32Msg m{};
    CHECK(hub.peek_message(m, true) && m.message == wm::kMouseMove && m.pt_x == 310 && m.pt_y == 210);
    bool pressed = false;
    bool released = false;
    for (int i = 0; i < 6; ++i) {
        (void)hub.begin_frame();
        while (hub.peek_message(m, true)) {
            CHECK(m.pt_x == 310 && m.pt_y == 210);
            if (m.message == wm::kRButtonDown) pressed = true;
            if (m.message == wm::kRButtonUp) released = pressed;
        }
    }
    CHECK(pressed && released);
}

int main() {
    test_wav_mixer_haptics_and_irrklang();
    test_input_hub_hex_gestures_and_unicode_labels();
    test_touch_camera();
    test_tile_info();
    test_pad_cursor();
    if (g_failures != 0) {
        std::fprintf(stderr, "m5_audio_input_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m5_audio_input_test: ALL PASSED\n");
    return 0;
}
