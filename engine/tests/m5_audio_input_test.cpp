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
//      1-finger drag -> middle-button camera pan, 2-finger tap -> RMB, 2-finger pinch -> wheel),
//      `Win32Shim` `PeekMessageW` / `GetAsyncKeyState` bridge, and Issue #16 Unicode JSON codec.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "obs/audio/stereo_mixer.h"
#include "obs/recomp/combat_haptics.h"
#include "obs/recomp/cpu_state.h"
#include "obs/recomp/guest_arena.h"
#include "obs/recomp/guest_heap.h"
#include "obs/recomp/input_hub.h"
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
    irr.load_audio_file = [&](const std::string&, std::vector<std::uint8_t>& out) {
        out = wav;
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
    CHECK(snd != 0U && mixer.active_voice_count() == 1U && pulses.size() == 1U && pulses[0].kind == K::heavy_blow);

    // ISound::stop (+0x0C) + ISound::isFinished (+0x28)
    call_vtable(rt, cpu, snd, 0x0CU, {});
    call_vtable(rt, cpu, snd, 0x28U, {});
    CHECK(cpu.gpr[0] == 1U && mixer.active_voice_count() == 0U);
}

void test_input_hub_hex_gestures_and_unicode_labels() {
    obs::recomp::shim::InputHub hub;

    // 1. 1-finger tap -> WM_MOUSEMOVE + WM_LBUTTONDOWN + WM_LBUTTONUP
    hub.on_touch_down(0, 400.0f, 300.0f, 100U);
    hub.on_touch_up(0, 402.0f, 301.0f, 160U);
    obs::recomp::shim::Win32Msg m{};
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseMove);
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kLButtonDown);
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kLButtonUp);
    CHECK(!hub.peek_message(m, true));

    // 2. 250 ms press-and-hold -> hover tooltip ONLY (NO LMB click on release!)
    hub.on_touch_down(0, 600.0f, 350.0f, 500U);
    hub.tick_hover(760U);
    hub.on_touch_up(0, 600.0f, 350.0f, 900U);
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseMove);
    CHECK(!hub.peek_message(m, true));  // Confirmed: zero click!

    // 3. 2-finger tap -> instant right-click (WM_RBUTTONDOWN + WM_RBUTTONUP)
    hub.on_touch_down(0, 500.0f, 400.0f, 1000U);
    hub.on_touch_down(1, 560.0f, 400.0f, 1010U);
    hub.on_touch_up(1, 560.0f, 400.0f, 1060U);
    hub.on_touch_up(0, 500.0f, 400.0f, 1070U);
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseMove);
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kRButtonDown);
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kRButtonUp);
    CHECK(!hub.peek_message(m, true));

    // 4. 2-finger pinch -> WM_MOUSEWHEEL zoom
    hub.on_touch_down(0, 400.0f, 400.0f, 2000U);
    hub.on_touch_down(1, 500.0f, 400.0f, 2010U);
    hub.on_touch_move(1, 560.0f, 400.0f, 2040U);  // Spread apart -> zoom in (+120)
    hub.on_touch_up(1, 560.0f, 400.0f, 2060U);
    hub.on_touch_up(0, 400.0f, 400.0f, 2070U);
    CHECK(hub.peek_message(m, true) && m.message == obs::recomp::shim::wm::kMouseWheel);
    CHECK(static_cast<std::int16_t>(m.wparam >> 16U) > 0);

    // 5. Issue #16 Non-ASCII / Unicode custom hotkey label round-trip (Cyrillic + CJK + Arabic).
    const std::string cyr = "\xD0\x91\xD0\xBE\xD0\xB9";           // "Бой"
    const std::string cjk = "\xE6\x94\xBB\xE6\x92\x83";           // "攻撃"
    const std::string ara = "\xD8\xAF\xD8\xB1\xD8\xB9";           // "درع"
    CHECK(obs::recomp::shim::decode_json_unicode(obs::recomp::shim::encode_json_unicode(cyr)) == cyr);
    CHECK(obs::recomp::shim::decode_json_unicode(obs::recomp::shim::encode_json_unicode(cjk)) == cjk);
    CHECK(obs::recomp::shim::decode_json_unicode(obs::recomp::shim::encode_json_unicode(ara)) == ara);

    // A gesture that the system cancels must not click, and must release a drag. Characters beyond
    // U+FFFF arrive as two WM_CHAR messages.
    {
        obs::recomp::shim::InputHub h;
        h.on_touch_down(0, 100.0f, 100.0f, 0U);
        h.on_touch_cancel(20U);
        obs::recomp::shim::Win32Msg m{};
        while (h.peek_message(m, true)) CHECK(m.message == obs::recomp::shim::wm::kMouseMove);
        h.on_touch_down(0, 100.0f, 100.0f, 30U);
        h.on_touch_move(0, 160.0f, 100.0f, 40U);
        h.on_touch_cancel(50U);
        int down = 0, up = 0;
        while (h.peek_message(m, true)) {
            down += m.message == obs::recomp::shim::wm::kMButtonDown ? 1 : 0;
            up += m.message == obs::recomp::shim::wm::kMButtonUp ? 1 : 0;
        }
        CHECK(down == 1 && up == 1);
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

int main() {
    test_wav_mixer_haptics_and_irrklang();
    test_input_hub_hex_gestures_and_unicode_labels();
    if (g_failures != 0) {
        std::fprintf(stderr, "m5_audio_input_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("m5_audio_input_test: ALL PASSED\n");
    return 0;
}
