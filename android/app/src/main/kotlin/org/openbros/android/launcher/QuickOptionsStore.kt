package org.openbros.android.launcher

import org.json.JSONObject
import org.openbros.android.QuickOptionsState
import java.io.File

/**
 * The options changed in the in-game menu. A file and not `SharedPreferences`, because the game runs
 * in its own process and preferences are not shared reliably between processes.
 */
object QuickOptionsStore {
    private fun file(filesDir: File) = File(UserStorage.userDir(filesDir), "quick_options.json")

    fun load(filesDir: File): QuickOptionsState? = runCatching {
        val o = JSONObject(file(filesDir).readText())
        val d = QuickOptionsState()
        QuickOptionsState(
            uiScale = o.optDouble("uiScale", d.uiScale.toDouble()).toFloat().coerceIn(0.75f, 1.75f),
            fpsCap = o.optInt("fpsCap", d.fpsCap),
            hoverHoldMs = o.optInt("hoverHoldMs", d.hoverHoldMs).coerceIn(150, 400),
            showHotkeyDock = o.optBoolean("showHotkeyDock", d.showHotkeyDock),
            masterVolume = o.optDouble("masterVolume", d.masterVolume.toDouble()).toFloat().coerceIn(0f, 1f),
            hapticsEnabled = o.optBoolean("hapticsEnabled", d.hapticsEnabled),
            hapticsStrength = o.optInt("hapticsStrength", d.hapticsStrength).coerceIn(10, 100)
        )
    }.getOrNull()

    fun save(filesDir: File, s: QuickOptionsState) {
        runCatching {
            val target = file(filesDir)
            target.parentFile?.mkdirs()
            val tmp = File(target.parentFile, "${target.name}.tmp")
            tmp.writeText(
                JSONObject()
                    .put("uiScale", s.uiScale.toDouble())
                    .put("fpsCap", s.fpsCap)
                    .put("hoverHoldMs", s.hoverHoldMs)
                    .put("showHotkeyDock", s.showHotkeyDock)
                    .put("masterVolume", s.masterVolume.toDouble())
                    .put("hapticsEnabled", s.hapticsEnabled)
                    .put("hapticsStrength", s.hapticsStrength)
                    .toString()
            )
            tmp.renameTo(target)
        }
    }

    /** The launcher shows the same options: take over what was last changed in the game. */
    fun mergeInto(filesDir: File, cfg: OpenBrosConfig): OpenBrosConfig {
        val s = load(filesDir) ?: return cfg
        return cfg.copy(
            uiScalePercent = Math.round(s.uiScale * 100f).coerceIn(75, 175),
            fpsCap = s.fpsCap,
            combatHaptics = s.hapticsEnabled,
            showCombatHotkeyDock = s.showHotkeyDock
        )
    }
}
