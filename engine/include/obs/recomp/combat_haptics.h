// Sound-driven combat haptics classifier for OpenBros M5 (adapted from OpenWSE2).
//
// Battle Brothers emits no native controller/phone vibration events, so the `irrKlang.dll` shim
// inspects every played sound filename (calibrated to the 108 real `sounds/combat/*` stems and
// UI accents audited in `data_001.dat`) and emits calibrated Android `VibrationEffect` pulses.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace obs::recomp::shim {

enum class CombatHapticKind : std::uint8_t {
    none = 0,
    ui_accent = 1,
    shield_block = 2,
    armor_impact = 3,
    melee_hit = 4,
    heavy_blow = 5,
};

struct CombatHapticsSettings {
    bool enabled = true;
    bool combat_impacts = true;
    bool ui_accents = true;
    int strength_percent = 65;  // 0..100, default 65%
    std::uint32_t cooldown_ms = 45U;
};

struct CombatHapticPulse {
    CombatHapticKind kind = CombatHapticKind::none;
    std::uint32_t duration_ms = 0U;
    std::uint8_t amplitude = 0U;  // Android VibrationEffect amplitude: 1..255
};

class CombatHapticsClassifier {
public:
    explicit CombatHapticsClassifier(CombatHapticsSettings settings = {})
        : settings_(sanitize(settings)) {}

    void set_settings(CombatHapticsSettings s) noexcept { settings_ = sanitize(s); }
    [[nodiscard]] const CombatHapticsSettings& settings() const noexcept { return settings_; }

    // Extracts lowercase stem and classifies real Battle Brothers sound filenames.
    [[nodiscard]] static CombatHapticKind classify_sound_name(std::string_view path) noexcept {
        std::size_t slash = path.find_last_of("/\\");
        std::string_view base = (slash == std::string_view::npos) ? path : path.substr(slash + 1U);
        std::size_t dot = base.find_last_of('.');
        if (dot != std::string_view::npos) base = base.substr(0U, dot);
        if (base.empty()) return CombatHapticKind::none;

        std::string lower;
        lower.reserve(base.size());
        for (char c : base) {
            lower.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c);
        }
        const auto has = [&](std::string_view needle) noexcept {
            return lower.find(needle) != std::string::npos;
        };

        // Never vibrate on music, ambience, misses, footsteps, or generic menu clicks.
        if (has("music") || has("ambien") || has("footstep") || has("miss") || has("wind") ||
            has("rain") || has("birds") || has("cricket") || has("hover") || has("click") ||
            has("button") || has("fortification")) {
            return CombatHapticKind::none;
        }

        // Heavy / lethal blows: decapitation, armor crush, heavy hammers, bombs, cannons, deaths.
        if (has("decapitate") || has("crush_armor") || has("hammer_strike_hit") ||
            has("cleave_hit") || has("overhead_strike") || has("split_man") || has("shatter") ||
            has("bomb") || has("cannon") || has("fire_pot") || has("acid_flask_impact") ||
            has("shield_broken")) {
            return CombatHapticKind::heavy_blow;
        }

        // Shield blocks / knockbacks / parries.
        if (has("shield_hit") || has("shield_block") || has("knockback_hit") ||
            has("parry") || has("riposte")) {
            return CombatHapticKind::shield_block;
        }

        // Armor impacts (chainmail, halfplate, leather).
        if (has("armor_chainmail_impact") || has("armor_halfplate_impact") ||
            has("armor_leather_impact") || has("armor_impact")) {
            return CombatHapticKind::armor_impact;
        }

        // Weapon & ranged hits dealt/received.
        if (has("arrow_hit") || has("bolt_shot_hit") || has("javelin_hit") ||
            has("throw_axe_hit") || has("bash_hit") || has("chop_hit") || has("cudgel_hit") ||
            has("flail_hit") || has("hook_hit") || has("impale_hit") || has("lash_hit") ||
            has("hand_hit") || has("stab_hit") || has("slash_hit") || has("thrust_hit") ||
            has("puncture") || has("_death")) {
            return CombatHapticKind::melee_hit;
        }

        // Subtle tactile accents for coins, level ups, and new combat rounds.
        if (has("coins") || has("level_up") || has("new_round")) {
            return CombatHapticKind::ui_accent;
        }

        return CombatHapticKind::none;
    }

    [[nodiscard]] CombatHapticPulse evaluate(std::string_view sound_name,
                                             float volume,
                                             std::uint64_t now_ms) noexcept {
        if (!settings_.enabled || settings_.strength_percent <= 0) return {};
        const CombatHapticKind kind = classify_sound_name(sound_name);
        if (kind == CombatHapticKind::none) return {};
        if (kind == CombatHapticKind::ui_accent && !settings_.ui_accents) return {};
        if (kind != CombatHapticKind::ui_accent && !settings_.combat_impacts) return {};

        if (has_last_pulse_ && now_ms >= last_pulse_ms_ &&
            (now_ms - last_pulse_ms_) < static_cast<std::uint64_t>(settings_.cooldown_ms)) {
            return {};
        }

        std::uint32_t base_ms = 22U;
        float base_gain = 0.65f;
        switch (kind) {
            case CombatHapticKind::ui_accent:    base_ms = 12U; base_gain = 0.35f; break;
            case CombatHapticKind::shield_block: base_ms = 20U; base_gain = 0.62f; break;
            case CombatHapticKind::armor_impact: base_ms = 24U; base_gain = 0.72f; break;
            case CombatHapticKind::melee_hit:    base_ms = 26U; base_gain = 0.78f; break;
            case CombatHapticKind::heavy_blow:   base_ms = 44U; base_gain = 1.00f; break;
            case CombatHapticKind::none:
            default: return {};
        }

        const float vol_scale = std::clamp(std::isfinite(volume) ? volume : 1.0f, 0.25f, 1.0f);
        const float user_scale = static_cast<float>(settings_.strength_percent) / 100.0f;
        const float total = std::clamp(base_gain * vol_scale * user_scale, 0.08f, 1.0f);
        const auto amp = static_cast<std::uint8_t>(
            std::clamp<int>(static_cast<int>(std::lround(total * 255.0f)), 1, 255));

        has_last_pulse_ = true;
        last_pulse_ms_ = now_ms;
        return {kind, base_ms, amp};
    }

    void reset_cooldown() noexcept {
        has_last_pulse_ = false;
        last_pulse_ms_ = 0U;
    }

private:
    static CombatHapticsSettings sanitize(CombatHapticsSettings s) noexcept {
        s.strength_percent = std::clamp(s.strength_percent, 0, 100);
        return s;
    }

    CombatHapticsSettings settings_{};
    bool has_last_pulse_ = false;
    std::uint64_t last_pulse_ms_ = 0U;
};

}  // namespace obs::recomp::shim
