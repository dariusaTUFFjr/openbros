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
            uiScale = o.optDouble("uiScale", d.uiScale.toDouble()).toFloat().coerceIn(0.6f, 1f),
            scaledUi = o.optBoolean("scaledUi", d.scaledUi),
            battleButtons = o.optDouble("battleButtons", d.battleButtons.toDouble()).toFloat().coerceIn(1f, 2f),
            fpsCap = o.optInt("fpsCap", d.fpsCap),
            hoverHoldMs = o.optInt("holdMs", d.hoverHoldMs).coerceIn(250, 700),
            masterVolume = o.optDouble("masterVolume", d.masterVolume.toDouble()).toFloat().coerceIn(0f, 1f),
            hapticsEnabled = o.optBoolean("hapticsEnabled", d.hapticsEnabled),
            hapticsStrength = o.optInt("hapticsStrength", d.hapticsStrength).coerceIn(10, 100),
            keyboardButton = o.optBoolean("keyboardButton", d.keyboardButton),
            fitWindows = o.optBoolean("fitWindows", d.fitWindows),
            fastCode = o.optBoolean("fastCode", d.fastCode),
            editorInGame = o.optBoolean("editorInGame", d.editorInGame)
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
                    .put("scaledUi", s.scaledUi)
                    .put("battleButtons", s.battleButtons.toDouble())
                    .put("fpsCap", s.fpsCap)
                    .put("holdMs", s.hoverHoldMs)
                    .put("masterVolume", s.masterVolume.toDouble())
                    .put("hapticsEnabled", s.hapticsEnabled)
                    .put("hapticsStrength", s.hapticsStrength)
                    .put("keyboardButton", s.keyboardButton)
                    .put("fitWindows", s.fitWindows)
                    .put("fastCode", s.fastCode)
                    .put("editorInGame", s.editorInGame)
                    .toString()
            )
            tmp.renameTo(target)
        }
    }

    /** The launcher shows the same options: take over what was last changed in the game. */
    fun mergeInto(filesDir: File, cfg: OpenBrosConfig): OpenBrosConfig {
        val s = load(filesDir) ?: return cfg
        return cfg.copy(
            uiScalePercent = Math.round(s.uiScale * 100f).coerceIn(60, 100),
            scaledUi = s.scaledUi,
            battleButtonPercent = Math.round(s.battleButtons * 100f).coerceIn(100, 200),
            fpsCap = s.fpsCap,
            combatHaptics = s.hapticsEnabled,
            fitWindows = s.fitWindows,
            fastCode = s.fastCode,
            editorInGame = s.editorInGame
        )
    }
}
